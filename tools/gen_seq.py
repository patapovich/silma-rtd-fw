#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_seq.py [--spec DIR] [--out DIR] [--json FILE] [--check] [--with dp]

Step tables for the sequencer from the sequence files (spec/chip/seq.md, "Step tables").

The files of a chip lie in spec/chip/<chip>/seq/: tables.tsv names the tables of every image, tables_dp.tsv those of the DP
receiver, linked only by the DP build (make DP=1, chip/<chip>/seq_tables_dp.c and .h; --with dp puts them into the JSON
for that build's gates). The rows name the registers of their chip. Another chip than that of target.py's first board
may name a sequence of the first chip in its tables.tsv: every step is carried over by the functional name of its
register (carry() below) and refused when the register or a field is not the same there. A sequence of its own is not
carried, and no name may stand in both folders.

A table is a run of steps of one sequence file. Every step of a table must have a table form; a step that has none is
REFUSED: the generator stops with an error that names the file, the step and the rule, and the step stays C. Rules
(one id each, quoted in the error):

  SEQ-OP       the op has no table form (only W, RMW, POLL, WAIT and NOTE do; NOTE adds no step)
  SEQ-CORE     SFR, SFRBIT or CAL step: core registers and procedures stay C
  SEQ-CTX      ctx is not main: the sequencer runs in the main context only
  SEQ-TIMING   the step has an atomic_group or a max_gap_us: a table gives no bound on the time between steps
  SEQ-KIND     value_kind read-derived, or unknown
  SEQ-PARAM    a profile or calibrated value, or a derived value without a number, has no param slot
  SEQ-TARGET   the target is not one register (MCU:0xAAAA or P<page>:0xAAAA)
  SEQ-KEY      no key, the key is not in spec/chip/<chip>/regs.tsv, or its address is not the target's
  SEQ-ACCESS   a written bit belongs to a W1C field (only through the clear helper) or an RO field (allowed
               only in a whole-byte write that gives the RO bits their write value)
  SEQ-NW       the register has a never-write rule of any kind (static values, funcs, rmw, order, rstvcc,
               crt0, isr, hold, LAB): the gate checks those at the writing function, which a table hides. One
               exception: an RMW step with exactly a (mask, value) pair of the register's own rmw rule; gate
               neverwrite then checks that the rule gives this pair to every function that runs the table
  SEQ-FLASH    flash controller 0xFF60-0xFF7F or the bank register 0xFFFF
  SEQ-CLK      an MCU clock, cache, flash read mode or flash divider register, or an M2PLL control
  SEQ-ISR      an interrupt handler also writes the register
  SEQ-WAIT     a wait or poll timeout that is not a number of us or ms, or a poll without an error code
  SEQ-VALUE    a mask or value that is not one byte
  SEQ-VALUES   a step writes a field value above 1 that has no row in field_values.tsv, or one that regs.tsv contradicts
  SEQ-CARRY    another chip: the register has no row there, or its bits under the mask are other fields

What the field values mean stands in two more files of the chip: field_inputs.tsv has named quantities with their unit
and source, field_values.tsv one row per value a table writes: named (column values of regs.tsv), computed (a formula
of the quantities, which goes into the generated C in place of the number) or open (meaning not known: the number
stays), and what makes the value right (class Values below).

Outputs: chip/<chip>/seq_tables.c and .h (committed, D-R4; --check compares them with a fresh generation and
fails when they are stale) and, with --json, every table row for the gates (S2.1c) and the spec player.
"""
import argparse
import ast
import collections
import csv
import fnmatch
import glob
import hashlib
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_never_write  # noqa: E402
import gen_regs  # noqa: E402
from style import cfmt  # noqa: E402
import target  # noqa: E402

CHIP = target.load(ROOT).chip
Chip = collections.namedtuple('Chip', 'name regs nw isr')     # what step_of() asks about a chip
TABLE_COLS = ('table', 'file', 'steps', 'note')

# opcodes of the step stream: the numbers of lib/seq.h (the sequencer); seq_tables.c asserts them
OPS = [('END', 0, 'end of the table'),
       ('W', 1, 'addr_hi addr_lo value: write the byte'),
       ('WP', 2, 'addr_hi addr_lo slot: write params[slot]'),
       ('RMW', 3, 'addr_hi addr_lo mask value: (reg & ~mask) | value'),
       ('RMWP', 4, 'addr_hi addr_lo mask slot: (reg & ~mask) | (params[slot] & mask)'),
       ('POLL', 5, 'addr_hi addr_lo mask value tmo_lo tmo_hi err: poll, tmo in us'),
       ('WAIT_US', 6, 'us: busy wait, at most 50 us'),
       ('WAIT_MS', 7, 'ms_lo ms_hi: return WAIT(ms) to the calling service'),
       ('WAIT_MSP', 8, 'slot: return WAIT(params[slot]) to the calling service')]
OPC = {n: v for n, v, _ in OPS}

# SEQ-FLASH and SEQ-CLK: fixed address sets (design:register-model; CONTRIBUTING coding rule 11)
FLASH = [(0xFF60, 0xFF7F, 'flash controller'), (0xFFFF, 0xFFFF, 'code bank')]
CLOCK = [(0xFDA0, 0xFDA1, 'MCU clock'), (0xFF6C, 0xFF6C, 'flash divider'), (0xFFE9, 0xFFE9, 'MCU clock / cache'),
         (0xFFED, 0xFFEE, 'MCU clock / flash read mode')]
CLOCK_RULES = ('M1A.M2PLL',)

# register writes in interrupt code: NAME =, NAME |=, reg_xxx(NAME, ...); NAME is a register macro or a hex name
ISR_WRITE = re.compile(r'\b([A-Z][A-Z0-9_]+)\s*(?:\||&|\^)?=[^=]|reg_(?!rd|get|test|is)\w*\(\s*([A-Z][A-Z0-9_]+)')


class Refused(Exception):
    pass


def die(msg):
    sys.stderr.write('gen_seq: %s\n' % msg)
    sys.exit(1)


def hexbyte(s, what):
    s = s.strip()
    if not re.fullmatch(r'0x[0-9A-Fa-f]{1,2}', s):
        raise Refused('SEQ-VALUE  %s %r is not one byte (0xNN)' % (what, s))
    return int(s, 16)


def isr_written(root, chip):
    """addresses written by interrupt code (kernel/isr_*.c, kernel/tick.s). The debug slave's poke path
    (DEBUG builds) is not counted: a poke is a manual bench write, as for the C code today"""
    names = {}
    # register names of the generated header: <NAME>_REG 0xNNNNu, and the aliases <NAME>_REG <OTHER>_REG
    alias = {}
    for h in glob.glob(os.path.join(root, 'chip', chip, 'fields.h')):
        for m in re.finditer(r'#define\s+(\w+_REG)\s+(?:0x([0-9A-Fa-f]{4})u?\b|(\w+_REG)\b)', open(h).read()):
            if m.group(2):
                names[m.group(1)] = int(m.group(2), 16)
            else:
                alias[m.group(1)] = m.group(3)
    for n, t in alias.items():
        if t in names:
            names[n] = names[t]
    out = {}
    for f in sorted(glob.glob(os.path.join(root, 'kernel', 'isr_*.c')) + [os.path.join(root, 'kernel', 'tick.s')]):
        if not os.path.exists(f):
            continue
        for m in ISR_WRITE.finditer(open(f).read()):
            n = m.group(1) or m.group(2)
            a = names.get(n)
            if a is None and re.fullmatch(r'F[0-9A-F]{3}', n):
                a = int(n, 16)
            if a is not None:
                out.setdefault(a, os.path.relpath(f, root))
    return out


# A set whose driver writes registers that a never-write rule opens for it: the rules of its build switch are the ones that count, and a
# 'funcs' rule refuses no step of it. The gate still holds every row to the functions the rule names (seqsites.py)
OPENED = ('mem',)


def nw_ranges(spec, switch=None):
    """(first, last, key, kind, pairs) of every never-write rule, from the rule set the gate uses; pairs = the
    (mask, value) pairs of an rmw rule, else empty. switch: the rules of the images with this build switch, without those that
    only name the functions"""
    rules = gen_never_write.build(spec) if hasattr(gen_never_write, 'build') else None
    if rules is None:
        import contextlib
        import io
        import tempfile
        with tempfile.TemporaryDirectory(prefix='gen_seq_nw_') as tmp:
            old = sys.argv
            sys.argv = ['gen_never_write.py', spec, tmp] + (['--with', switch] if switch else [])
            try:
                with contextlib.redirect_stdout(io.StringIO()):
                    gen_never_write.main()
            finally:
                sys.argv = old
            with open(os.path.join(tmp, 'nw_rules.json')) as fh:
                rules = json.load(fh)
    out = []

    def walk(x, sect, key):
        if isinstance(x, dict):
            key = x.get('key', key)
            if isinstance(x.get('first'), int) and isinstance(x.get('last'), int):
                kd = x.get('kind', sect)
                if kd == 'sfrbit' or switch and kd == 'funcs':      # (bit addresses of the SFR space, no step writes there)
                    return
                pairs = {tuple(p) for ps in x['only_in'].values() for p in ps} if kd == 'rmw' else set()
                out.append((x['first'], x['last'], key, kd, pairs))
            for k, v in x.items():
                if k in ('reg', 'addr') and isinstance(v, int):
                    out.append((v, v, key, sect, set()))
                walk(v, sect, key)
        elif isinstance(x, list):
            if len(x) == 2 and all(isinstance(v, int) for v in x) and sect in ('rstvcc', 'crt0', 'order', 'hold'):
                if 0 <= x[0] <= 0xFFFF and x[0] > 0xFF:
                    out.append((x[0], x[0], key, sect, set()))
            for v in x:
                walk(v, sect, key)
    for sect, v in rules.items():
        walk(v, sect, sect)
    return out


def nw_refusal(nw, addr, op, mask, value):
    """(key, kind) of the never-write rule that refuses this write, or None. A single-register rule stands before a
    range over it (the gate's choice); more than one single-register rule always refuses"""
    hits = [x for x in nw if x[0] <= addr <= x[1]]
    own = [x for x in hits if x[0] == x[1]]
    if len(own) == 1 and op == 'RMW' and re.fullmatch(r'0x[0-9A-Fa-f]{1,2}', value) \
            and (mask, int(value, 16)) in own[0][4]:
        return None
    return (own or hits)[0][2:4] if hits else None


TGT = re.compile(r'(MCU|P[0-9A-Fa-f]{2}):0x([0-9A-Fa-f]{4})')


def wait_us(s):
    """'>= 45 ms', '50 ms', '>= 10 us, then up to 1 ms' -> the last number in us"""
    m = re.findall(r'(\d+)\s*(us|ms)\b', s)
    if not m:
        return None
    n, u = m[-1]
    return int(n) * (1000 if u == 'ms' else 1)


def bit_fields(rows):
    """register rows -> per bit 7:0 the fields that own it (a register may name its bits twice): (last part of the
    key, lowest bit, access); every reserved field is the same one"""
    out = [set() for _ in range(8)]
    for x in rows:
        if x['_field']:
            lo = (x['_mask'] & -x['_mask']).bit_length() - 1
            for b in range(8):
                if x['_mask'] >> b & 1:
                    out[b].add(('-', 0, 'RSV') if x['access'] == 'RSV' else (x['key'].split('.')[-1], lo, x['access']))
    return out


def carry(r, home, here):
    """a row written for the chip home -> the same step on the chip here; raises Refused. The register is the one of
    the same functional name there, without a name the one at the same key; every bit the step touches has to belong
    to a field of the same name, place and access. A whole-byte write also goes to a register whose byte one of the two
    tables leaves undivided, if it writes 0 to the bits reserved there. The value is home's: nothing says that it was
    tried on the other chip"""
    if r['op'] not in ('W', 'RMW', 'POLL'):
        return r
    akey = '.'.join(r['key'].split('.')[:2])
    rows = [x for x in home.regs if '.'.join(x['key'].split('.')[:2]) == akey]
    name = next((x['name'] for x in rows if x['name']), '')
    there = [x for x in here.regs if (x['name'] == name if name else '.'.join(x['key'].split('.')[:2]) == akey)]
    if not there:
        raise Refused('SEQ-CARRY  %s (%s) has no row in spec/chip/%s/regs.tsv' % (name or 'register', akey, here.name))
    mask = 0xFF if r['op'] == 'W' else hexbyte(r['mask'], 'mask')
    a, b = bit_fields(rows), bit_fields(there)
    bad = [i for i in range(7, -1, -1) if mask >> i & 1 and a[i] != b[i] and not a[i] & b[i]]
    if bad and r['op'] == 'W' and any(len(set().union(*x)) == 1 and all(x) for x in (a, b)):
        val = r['value'].strip()     # undivided on one side
        zero = re.fullmatch(r'0x[0-9A-Fa-f]{1,2}', val) and int(val, 16)
        bad = [i for i in bad if ('-', 0, 'RSV') in b[i] and (zero is None or zero >> i & 1)]
    if bad:
        n = bad[0]
        raise Refused('SEQ-CARRY  %s bit %d is %s on %s, %s on %s' % (name or akey, n, sorted(a[n]), home.name,
                                                                      sorted(b[n]), here.name))
    key = '.'.join(there[0]['key'].split('.')[:2])
    tail = r['key'].split('.')[2:]
    if tail and not any(x['key'] == '.'.join([key] + tail) for x in there):
        tail = []
    addr = there[0]['_addr']
    return dict(r, key='.'.join([key] + tail), target='%s:0x%04X' % (key.split('.')[0], addr))


def step_of(f, r, chip):
    """one spec row -> (op, address, operand bytes, json row); raises Refused"""
    regs, nw, isr = chip.regs, chip.nw, chip.isr
    op = r['op']
    if op == 'NOTE':
        return None
    if op in ('SFR', 'SFRBIT', 'CAL'):
        raise Refused('SEQ-CORE   op %s stays C' % op)
    if op not in ('W', 'RMW', 'POLL', 'WAIT'):
        raise Refused('SEQ-OP     op %s has no table form' % op)
    if r['ctx'] != 'main':
        raise Refused('SEQ-CTX    ctx %s (tables run in the main context only)' % r['ctx'])
    if r['atomic_group'] != '-' or r['max_gap_us'] != '-':
        raise Refused('SEQ-TIMING atomic_group %s / max_gap_us %s' % (r['atomic_group'], r['max_gap_us']))
    kind, param = r['value_kind'], r.get('param', '-') or '-'
    if kind not in ('const', 'derived', 'profile', 'calibrated'):
        raise Refused('SEQ-KIND   value_kind %s' % kind)
    row = {'op': op, 'value_kind': kind, 'param': param, 'key': r.get('key', '-'), 'ctx': r['ctx'],
           'atomic_group': r['atomic_group'], 'max_gap_us': r['max_gap_us']}
    if op == 'WAIT':
        us = wait_us(r['wait'])
        if kind in ('profile', 'calibrated') or (kind == 'derived' and us is None):
            if param == '-':
                raise Refused('SEQ-PARAM  %s wait without a param slot' % kind)
            row.update(op='WAIT_MSP', slot=param)
            return row
        if us is None:
            raise Refused('SEQ-WAIT   wait %r is not a number of us or ms' % r['wait'])
        if us <= 50:
            row.update(op='WAIT_US', us=us)
        else:
            if us % 1000:
                raise Refused('SEQ-WAIT   wait %r above 50 us is not whole ms' % r['wait'])
            row.update(op='WAIT_MS', ms=us // 1000)
        return row
    m = TGT.fullmatch(r['target'].strip())
    if not m:
        raise Refused('SEQ-TARGET target %r is not one register' % r['target'])
    addr = int(m.group(2), 16)
    row['addr'] = addr
    for lo, hi, what in FLASH:
        if lo <= addr <= hi:
            raise Refused('SEQ-FLASH  0x%04X (%s)' % (addr, what))
    key = row['key']
    at = [x for x in regs if x['_addr'] == addr]
    if not at:
        raise Refused('SEQ-KEY    0x%04X has no row in spec/chip/%s/regs.tsv' % (addr, chip.name))
    named = [x for x in regs if x['key'] == key or x['key'].startswith(key + '.')]
    if key in ('', '-') or not named:
        raise Refused('SEQ-KEY    key %r is not in spec/chip/%s/regs.tsv' % (key, chip.name))
    if any(x['_addr'] != addr for x in named):
        raise Refused('SEQ-KEY    key %s is at 0x%04X, target is 0x%04X' % (key, named[0]['_addr'], addr))
    mask = 0xFF
    if op in ('RMW', 'POLL'):
        mask = hexbyte(r['mask'], 'mask')
        row['mask'] = mask
    if op != 'POLL':
        for x in at:
            if not (x['_field'] and x['_mask'] & mask and x['access'] in ('RO', 'W1C')):
                continue
            if op == 'W' and x['access'] == 'RO' and re.fullmatch(r'0x[0-9A-Fa-f]{1,2}', r['value'].strip()) \
                    and int(r['value'], 16) & x['_mask'] == gen_regs.wv(x):
                continue    # whole-byte write: the RO bits get their write value (gate access, same rule)
            raise Refused('SEQ-ACCESS %s is %s' % (x['key'], x['access']))
        for lo, hi, what in CLOCK:
            if lo <= addr <= hi:
                raise Refused('SEQ-CLK    0x%04X (%s)' % (addr, what))
        hit = nw_refusal(nw, addr, op, mask, r['value'].strip())
        if hit:
            raise Refused('SEQ-NW     0x%04X has never-write rule %s (%s)' % ((addr,) + hit))
        for x in at:
            if any(c in x['rules'] for c in CLOCK_RULES):
                raise Refused('SEQ-CLK    0x%04X (%s, rule %s)' % (addr, x['key'], x['rules']))
        if addr in isr:
            raise Refused('SEQ-ISR    0x%04X is also written by %s' % (addr, isr[addr]))
    if op == 'POLL':
        us = wait_us(r['wait'])
        if us is None or us > 0xFFFF:
            raise Refused('SEQ-WAIT   poll timeout %r' % r['wait'])
        err = r.get('err', '-')
        row.update(value=hexbyte(r['value'], 'value'), timeout_us=us, err=hexbyte(err, 'err') if err != '-'
                   else None)
        if row['err'] is None:
            raise Refused('SEQ-WAIT   poll without an error code (column err)')
        return row
    if kind in ('profile', 'calibrated') or (kind == 'derived' and not re.fullmatch(r'0x[0-9A-Fa-f]{1,2}',
                                                                                  r['value'].strip())):
        if param == '-':
            raise Refused('SEQ-PARAM  %s value without a param slot' % kind)
        row.update(op=op + 'P', slot=param)
        return row
    row['value'] = hexbyte(r['value'], 'value')
    return row


def select(rows, spec_steps, where):
    ids = [r['step'] for r in rows]
    out = []
    for part in spec_steps.split(','):
        a, _, b = part.strip().partition('-')
        b = b or a
        if a not in ids or b not in ids or ids.index(b) < ids.index(a):
            die('%s: steps %r not in the file order' % (where, part))
        out += rows[ids.index(a):ids.index(b) + 1]
    return out


def load_chip(spec, name, switch=None):
    regs = gen_regs.load(name, os.path.join(spec, 'chip', name, 'regs.tsv'))
    for x in regs:
        x['_addr'] = int(x['addr'], 16) if re.fullmatch(r'0x[0-9A-Fa-f]{4}', x['addr']) and x['page'] != 'SFR' else -1
    return Chip(name, regs, nw_ranges(spec, switch), isr_written(os.path.dirname(os.path.abspath(spec)), name))


def seq_dir(spec, chip):
    return os.path.join(spec, 'chip', chip, 'seq')


def seq_file(spec, name, home):
    """(path, True when its steps are carried over) of a sequence: the chip's own, or one of the chip home (None: CHIP is
    that chip)"""
    own = os.path.join(seq_dir(spec, CHIP), name + '.tsv')
    if not home:
        return own, False
    first = os.path.join(seq_dir(spec, home.name), name + '.tsv')
    if os.path.exists(own) and os.path.exists(first):
        die('%s and %s: one name for two sequences' % (own, first))
    return (own, False) if os.path.exists(own) else (first, True)


def generate(spec, manifest='tables.tsv', switch=None, values=None):
    here = load_chip(spec, CHIP, switch if switch in OPENED else None)
    first = target.first(ROOT)[1]
    home = load_chip(spec, first) if CHIP != first else None
    regs = here.regs
    man = os.path.join(seq_dir(spec, CHIP), manifest)
    tables, errs = [], []
    trows = list(csv.DictReader(open(man, newline=''), delimiter='\t'))
    for t in trows:
        if tuple(t) != TABLE_COLS:
            die('%s: columns must be %s' % (man, ' '.join(TABLE_COLS)))
        if not re.fullmatch(r'[a-z][a-z0-9_]*', t['table']) or t['table'] in [x['table'] for x in tables]:
            die('%s: table name %r (lower case C identifier, unique)' % (man, t['table']))
        path, carried = seq_file(spec, t['file'], home)
        if not os.path.exists(path):
            die('%s: table %s: no file seq/%s.tsv' % (man, t['table'], t['file']))
        rows = list(csv.DictReader(open(path, newline=''), delimiter='\t'))
        steps, slots = [], []
        for r in select(rows, t['steps'], 'table ' + t['table']):
            try:
                if carried:
                    step_of(t['file'], r, home)     # what the first chip refuses is refused here too
                    r = carry(r, home, here)
                s = step_of(t['file'], r, here)
            except Refused as e:
                errs.append('seq/%s.tsv step %s (table %s): REFUSED %s' % (t['file'], r['step'], t['table'], e))
                continue
            if s is None:
                continue
            s['step'] = r['step']
            s.update(file=t['file'], what=r.get('name', ''), words=reg_words(s, regs) if 'addr' in s else '')
            if 'slot' in s and s['slot'] not in slots:
                slots.append(s['slot'])
            if carried:
                s.pop('evidence', None)     # it was seen on the first chip, not on this one
            steps.append(s)
        tables.append({'table': t['table'], 'file': t['file'], 'range': t['steps'], 'steps': steps,
                       'params': slots})
        for s in steps:   # the step macro of lib/seq.h and the bare bits it still holds
            try:
                s['macro'], s['bare'] = step_macro(s, tables[-1], regs, values)
            except Refused as e:
                errs.append('seq/%s.tsv step %s (table %s): REFUSED %s' % (t['file'], s['step'], t['table'], e))
    if errs:
        die('%d step(s) refused (spec/chip/seq.md, "Step tables"; the step stays C or leaves the table):\n  %s'
            % (len(errs), '\n  '.join(errs)))
    return tables


def encode(s, slots):
    op, a = s['op'], s.get('addr', 0)
    ah, al = '0x%02X' % (a >> 8), '0x%02X' % (a & 0xFF)
    h = '0x%02X'.__mod__
    if op == 'W':
        return [ah, al, h(s['value'])]
    if op == 'WP':
        return [ah, al, str(slots.index(s['slot']))]
    if op == 'RMW':
        return [ah, al, h(s['mask']), h(s['value'])]
    if op == 'RMWP':
        return [ah, al, h(s['mask']), str(slots.index(s['slot']))]
    if op == 'POLL':
        t = s['timeout_us']
        return [ah, al, h(s['mask']), h(s['value']), h(t & 0xFF), h(t >> 8), h(s['err'])]
    if op == 'WAIT_US':
        return [str(s['us'])]
    if op == 'WAIT_MS':
        return [h(s['ms'] & 0xFF), h(s['ms'] >> 8)]
    return [str(slots.index(s['slot']))]


WRITABLE = ('RW', 'WO', 'RW4')


def num(v):
    return '%du' % v if v < 10 else '0x%Xu' % v


def reg_names(s, regs):
    """register key of a step -> (functional name or None, address name P<pg>_<reg>, field rows): gen_regs.py
    generates the macros under both"""
    akey = '.'.join(s['key'].split('.')[:2])
    rows = [x for x in regs if x['key'] == akey or x['key'].startswith(akey + '.')]
    fname = next((x['name'] for x in rows if x.get('name')), '')
    return fname or None, gen_regs.cname(akey), [x for x in rows if x['_field']]


# the columns of the two files; one more column behind them may name the source of the row
VALUE_COLS = ('key', 'value', 'tables', 'class', 'expr', 'right', 'basis')
INPUT_COLS = ('name', 'value', 'unit', 'meaning')
RIGHT = ('factory', 'standard', 'measured', 'differs', 'unproven')
MAX_BARE = 8     # largest plain number in a formula (a shift, a low mask); 0xF and 0xFF are the byte masks


class Values:
    """field_values.tsv and field_inputs.tsv of a chip: what each field value of its step tables means"""
    BIN = {ast.Add: lambda a, b: a + b, ast.Sub: lambda a, b: a - b, ast.Mult: lambda a, b: a * b,
           ast.RShift: lambda a, b: a >> b, ast.LShift: lambda a, b: a << b, ast.BitAnd: lambda a, b: a & b}

    def __init__(self, spec, chip):
        d = os.path.join(spec, 'chip', chip)
        self.path = os.path.join(d, 'field_values.tsv')
        self.inputs = {r['name']: r for r in self.read(os.path.join(d, 'field_inputs.tsv'), INPUT_COLS)}
        with open(os.path.join(d, 'regs.tsv'), newline='') as f:
            regs = {r['name'] for r in csv.DictReader(f, delimiter='\t')}
        for n in regs & set(self.inputs):     # its #define would replace the register's name in the step macros
            die('%s: quantity %s has the name of a register' % (d, n))
        self.rows = self.read(self.path, VALUE_COLS)
        self.used = set()       # the input names the current set's formulas took
        for n, r in enumerate(self.rows, 2):
            r['hit'] = False
            if r['class'] not in ('named', 'computed', 'open') or r['right'] not in RIGHT or not r['basis'].strip():
                die('%s:%d: class named, computed or open; right one of %s; a basis' % (self.path, n, ' '.join(RIGHT)))
            if r['class'] == 'computed' and self.calc(r['expr']) != int(r['value'], 0):
                die('%s:%d: %s is %s, not %s' % (self.path, n, r['expr'], self.calc(r['expr']), r['value']))

    @staticmethod
    def read(path, cols):
        if not os.path.exists(path):
            return []
        rows = list(csv.DictReader(open(path, newline=''), delimiter='\t'))
        if rows and (tuple(rows[0])[:len(cols)] != cols or len(rows[0]) > len(cols) + 1):
            die('%s: columns must be %s' % (path, ' '.join(cols)))
        return rows

    def calc(self, expr):
        """the value of a formula: names of field_inputs.tsv, + - * / >> << & and small numbers; a division leaves no rest"""
        def ev(n):
            if isinstance(n, ast.Name) and n.id in self.inputs:
                v = self.inputs[n.id]['value']
                return int(v, 0) if v[:1].isdigit() else self.calc(v)
            if isinstance(n, ast.Constant) and type(n.value) is int and (n.value <= MAX_BARE or n.value in (0xF, 0xFF)):
                return n.value
            if isinstance(n, ast.BinOp) and type(n.op) in self.BIN:
                return self.BIN[type(n.op)](ev(n.left), ev(n.right))
            if isinstance(n, ast.BinOp) and isinstance(n.op, ast.Div):
                q, rest = divmod(ev(n.left), ev(n.right))
                if not rest:
                    return q
            die('%s: formula %r: %s' % (self.path, expr, ast.unparse(n)))
        return ev(ast.parse(expr, mode='eval').body)

    def find(self, key, v, table):
        for r in self.rows:
            if int(r['value'], 0) == v and fnmatch.fnmatchcase(key, r['key']) and \
               (r['tables'] == '*' or table in r['tables'].split(',')):
                r['hit'] = True
                return r
        return None

    def term(self, f, v, name, table):
        """the formula of a written value or None; Refused when the row and regs.tsv disagree or a row is missing"""
        r = self.find(f['key'], v, table)
        what = 'value %d of %s' % (v, f['key'])
        if r is None:
            if v > 1:
                raise Refused('SEQ-VALUES %s: no row in field_values.tsv' % what)
            return None
        if (r['class'] == 'named') != (name is not None) or name is not None and r['expr'] != name:
            raise Refused('SEQ-VALUES %s: %s %s in field_values.tsv, %s in regs.tsv' % (what, r['class'], r['expr'], name))
        if r['class'] != 'computed':
            return None
        self.take(r['expr'])
        return r['expr']

    def take(self, expr):
        """the inputs of a formula, and those of a quantity that is a formula itself"""
        for n in re.findall(r'\b[A-Z][A-Z0-9_]*', expr):
            if n not in self.used:
                self.used.add(n)
                self.take(self.inputs[n]['value'])

    def defines(self):
        """the #define lines of the inputs the set used, each with its meaning, unit and source"""
        out = []
        for n, r in self.inputs.items():
            if n in self.used:
                unit = ' (%s)' % r['unit'] if r['unit'] != '-' else ''
                v = r['value'] + 'ul' if r['value'][:1].isdigit() else '(%s)' % r['value']
                src = ''.join(': ' + x.split(';')[0] for x in list(r.values())[len(INPUT_COLS):])
                out += ['/* %s%s%s */' % (r['meaning'], unit, src), '#define %s %s' % (n, v)]
        self.used = set()
        return out

    def stale(self):
        return ['%s value %s (%s)' % (r['key'], r['value'], r['tables']) for r in self.rows if not r['hit']]


def field_terms(fn, fields, mask, value, how, values=None, table=''):
    """value bits under mask -> (terms, mask terms, leftover bits): one term per field that lies wholly inside the
    mask, by name where regs.tsv names the value; how 'w' (written: SEQ_FN / SEQ_FV, writable fields; RO and RSV
    fields only with their write value != 0) or 'r' (compared: SEQ_FN_RD / reg_fval)"""
    terms, mterms, done = [], [], 0
    for f in sorted(fields, key=lambda x: -x['_mask']):
        m = f['_mask']
        if not m & mask or m & ~mask or m & done or (m >> ((m & -m).bit_length() - 1)) & ((m >> ((m & -m).bit_length() - 1)) + 1):
            continue   # outside the mask, partly inside, already taken or not contiguous: stays in the leftover
        sh = (m & -m).bit_length() - 1
        v = (value & m) >> sh
        # gen_regs.py: P<pg>_<reg>_<FIELD.KEY> under the address name, <NAME>_<LAST KEY PART> under a functional one
        fm = gen_regs.cname(f['key']) if fn is None else fn + '_' + gen_regs.cname(f['key'].split('.')[-1])
        wr = f['access'] in WRITABLE
        done |= m
        mterms.append(fm + '_MASK')
        if how == 'w' and not wr and not v:
            continue
        nm = value_name(f, v)
        if not re.fullmatch(r'\d+|0x[0-9A-F]+', nm):
            nv = '%s_%s' % (fm, gen_regs.cname(nm))
            terms.append('%s(%s, %s)' % ('SEQ_FN' if how == 'w' and wr else 'SEQ_FN_RD', fm, nv))
            if values and how == 'w':
                values.term(f, v, nm, table)
        elif values and how == 'w' and (ex := values.term(f, v, None, table)):
            terms.append('SEQ_FV(%s, %s)' % (fm, ex))
        else:
            terms.append('%s(%s, %s)' % ('SEQ_FV' if how == 'w' and wr else 'reg_fval', fm, num(v)))
    return terms, mterms, mask & ~done


def step_macro(s, t, regs, values=None):
    """one step -> its lib/seq.h step macro (the same bytes as encode()) and the count of bare bits it still holds"""
    op = s['op']
    if op in ('WAIT_US', 'WAIT_MS'):
        return 'SEQ_%s(%du)' % (op, s['us' if op == 'WAIT_US' else 'ms']), 0
    slot = 'SEQ_%s_P_%s' % (t['table'].upper(), re.sub(r'\W', '_', s.get('slot') or '').upper())
    if op == 'WAIT_MSP':
        return 'SEQ_WAIT_MSP(%s)' % slot, 0
    fn, base, fields = reg_names(s, regs)
    base = fn or base
    mask = s.get('mask', 0xFF)
    if op == 'WP':
        return 'SEQ_WP(%s, %s)' % (base, slot), 0
    terms, mterms, left = field_terms(fn, fields, mask, s.get('value', 0), 'r' if op == 'POLL' else 'w',
                                      values, t['table'])
    bare = bin(left).count('1')
    if left:
        mterms.append('0x%02Xu' % left)
        if s.get('value', 0) & left:
            terms.append('0x%02Xu' % (s['value'] & left))
    mexpr = ' | '.join(mterms)
    vexpr = ' | '.join(terms) or '0u'
    if op == 'RMWP':
        return 'SEQ_RMWP(%s, %s, %s)' % (base, mexpr, slot), bare
    if op == 'W':
        return 'SEQ_W(%s, %s)' % (base, vexpr), bare
    if op == 'RMW':
        return 'SEQ_RMW(%s, %s, %s)' % (base, mexpr, vexpr), bare
    return 'SEQ_POLL(%s, %s, %s, %du, 0x%02Xu)' % (base, mexpr, vexpr, s['timeout_us'], s['err']), bare


def value_name(row, v):
    """field row, field value -> the value's name from column values (NAME=v;...), else the number"""
    for nv in filter(None, (row.get('values') or '').split(';')):
        n, _, x = nv.partition('=')
        if x.strip() and int(x.strip(), 0) == v:
            return n.strip()
    return '0x%X' % v if v > 9 else str(v)


def reg_words(s, regs):
    """functional words of one step: NAME.FIELD=VALUE (value names from regs.tsv), the key where no name"""
    key, op = s.get('key', '-'), s['op']
    rows = [x for x in regs if x['key'] == key or x['key'].startswith(key + '.')]
    name = next((x['name'] for x in rows if x.get('name')), '') or '.'.join(key.split('.')[:2])
    fields = [x for x in rows if x['_field']]
    if 'value' not in s or op not in ('W', 'RMW', 'POLL'):
        f = fields[0] if len(fields) == 1 and fields[0]['key'] == key else None
        return '%s.%s' % (name, f['field'].upper()) if f else name
    mask = s.get('mask', 0xFF)
    parts = []
    for f in sorted(fields, key=lambda x: -x['_mask']):
        if not f['_mask'] & mask or f['_mask'] & ~mask:
            continue
        sh = (f['_mask'] & -f['_mask']).bit_length() - 1
        parts.append('%s=%s' % (f['field'].upper(), value_name(f, (s['value'] & f['_mask']) >> sh)))
    if not parts or len(parts) > 2:
        return '%s=0x%02X' % (name, s['value']) if op == 'W' else '%s&0x%02X=0x%02X' % (name, mask, s['value'])
    return name + '.' + ','.join(parts)


def step_range(t):
    """the steps of a table as tables.tsv gives them, in words for a comment"""
    return 'step%s %s' % ('s' if len(t['steps']) > 1 else '', t['range'].replace(',', ', '))


def comment(s):
    """step comment: the meaning in words, cut at a word to the 100-column limit; the sequence file and its steps
    stand once, above the table (gate stepref)"""
    what = re.split(r' \(|;', s.get('what') or '')[0]          # the meaning before its first aside
    if what in ('', '-'):
        what = s.get('words') or s['op']
    room = 100 - 8 - len('/*  */')
    words = what.split()
    while words and len(' '.join(words)) > room:
        words.pop()
    return '/* %s */' % ' '.join(words).rstrip(',:')


HDR = '''/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Generated by tools/gen_seq.py from spec/chip/%s/seq/%s and the sequence files; do not edit.
 * Step stream: one opcode byte, then its operands (spec/chip/seq.md, "Step tables").
 */
'''

# the step table sets: (manifest in spec/chip/<chip>/seq/, output stem in chip/<chip>/, build switch that links it or None).
# tables.tsv goes into every image; a set with a switch is linked only by the builds that turn it on (Makefile), so
# the images without it keep their bytes. Every set is generated and checked in every build.
SETS = (('tables.tsv', 'seq_tables', None), ('tables_dp.tsv', 'seq_tables_dp', 'dp'),
        ('tables_vga.tsv', 'seq_tables_vga', 'vga'), ('tables_mem.tsv', 'seq_tables_mem', 'mem'),
        ('tables_hdmi2.tsv', 'seq_tables_hdmi2', 'hdmi2'))


def render(tables, manifest='tables.tsv', stem='seq_tables', defines=()):
    # the opcode numbers come from the sequencer's header (lib/seq.h); the .c checks that they are OPS
    guard = 'CHIP_%s_%s_H' % (CHIP.upper(), stem.upper())
    hdr = HDR % (CHIP, manifest)
    h = [hdr, '#ifndef ' + guard, '#define ' + guard, '', '#include "lib/seq.h"', '']
    c = [hdr.replace('/* SPDX', '// SPDX', 1).replace(' */\n/* Copyright', '\n/* Copyright', 1),
         '#include "%s.h"' % stem, '#include "chip/%s/fields.h"' % CHIP, '',
         '/* the opcode numbers of tools/gen_seq.py must be the sequencer\'s (lib/seq.h) */']
    c += ['STATIC_ASSERT(SEQ_OP_%s == %du, "opcode %s of tools/gen_seq.py");' % (n, v, n) for n, v, _ in OPS]
    c.append('')
    if defines:
        c += ['/* the quantities the field values below are computed from (spec/chip/%s/field_inputs.tsv) */' % CHIP, '']
        c += list(defines) + ['']
    for t in tables:
        up = t['table'].upper()
        h.append('/* seq/%s.tsv %s */' % (t['file'], step_range(t)))
        defs = [('SEQ_%s_P_%s' % (up, re.sub(r'\W', '_', s).upper()), i) for i, s in enumerate(t['params'])]
        defs.append(('SEQ_%s_NPARAMS' % up, len(t['params'])))
        w = max(len(n) for n, _ in defs)
        for n, v in defs:
            h.append('#define %-*s %du' % (w, n, v))
        h.append('extern SEQ_CODE const uint8_t seq_%s[];' % t['table'])
        h.append('')
        c += ['/*', ' * Generated table, seq/%s.tsv %s:' % (t['file'], step_range(t)),
              ' * one step macro of lib/seq.h per step, its meaning and the source of its value above it', ' */']
        c.append('SEQ_CODE const uint8_t seq_%s[] = {' % t['table'])
        for s in t['steps']:
            c.append('\t' + comment(s))
            c.append('\t' + s['macro'] + ',')
        c.append('\tSEQ_END,')
        c.append('};')
        c.append('')
    h.append('#endif /* %s */' % guard)
    return '\n'.join(h) + '\n', '\n'.join(c).rstrip('\n') + '\n'


def table_sets(spec):
    """the sets the chip has a manifest for (the RL6432: no DP receiver, no analog input)"""
    return [s for s in SETS if s[2] is None or os.path.exists(os.path.join(seq_dir(spec, CHIP), s[0]))]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--spec', default=os.path.join(ROOT, 'spec'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'chip', CHIP))
    ap.add_argument('--json')
    ap.add_argument('--check', action='store_true', help='fail if the committed tables are stale')
    ap.add_argument('--with', dest='switches', action='append', default=[], choices=[s for _, _, s in SETS if s],
                    help='the JSON also carries the tables of this switched set (the build links them)')
    a = ap.parse_args()
    files, tables, seen, linked = {}, [], set(), []
    values = Values(a.spec, CHIP)
    for manifest, stem, switch in table_sets(a.spec):
        ts = generate(a.spec, manifest, switch, values)
        dup = sorted({t['table'] for t in ts} & seen)
        if dup:
            die('%s: table name(s) %s already in an earlier set (one name per table)' % (manifest, dup))
        seen.update(t['table'] for t in ts)
        hdr, src = render(ts, manifest, stem, values.defines())
        files.update({stem + '.h': hdr, stem + '.c': src})
        if switch is None or switch in a.switches:
            tables += ts
            linked += [stem + '.h', stem + '.c']
    if values.stale():
        die('%s: no table writes %s' % (values.path, '; '.join(values.stale())))
    # generated C goes through the pinned formatter (tools/style/cfmt.py): in the layout by construction
    files = cfmt.format_generated(files, 'gen_seq')
    if a.check:
        stale = [n for n, txt in files.items() if not os.path.exists(os.path.join(a.out, n)) or
                 not cfmt.fresh(open(os.path.join(a.out, n)).read(), txt)]
        if stale:
            die('stale %s in %s: run "make seq" and commit' % (', '.join(stale), os.path.relpath(a.out, ROOT)))
    else:
        for n, txt in files.items():
            with open(os.path.join(a.out, n), 'w') as fh:
                fh.write(txt)
    if a.json:
        os.makedirs(os.path.dirname(os.path.abspath(a.json)), exist_ok=True)
        with open(a.json, 'w') as fh:
            # inputs: the gates (tools/gates/seqsites.py) refuse the rows when one of these files changed later
            ins = sorted(glob.glob(os.path.join(a.spec, 'chip', '*', 'seq', '*.tsv'))) + [os.path.join(a.out, x) for x in linked]
            ins += sorted(glob.glob(os.path.join(a.spec, 'chip', '*', 'field_*.tsv')))
            ins.append(os.path.abspath(__file__))
            hs = {os.path.relpath(p, ROOT): hashlib.sha256(open(p, 'rb').read()).hexdigest() for p in ins}
            json.dump({'chip': CHIP, 'ops': {n: v for n, v, _ in OPS}, 'inputs': hs, 'tables': tables}, fh,
                      indent=1)
            fh.write('\n')
    print('gen_seq: %d tables, %d steps' % (len(tables), sum(len(t['steps']) for t in tables)))


if __name__ == '__main__':
    main()
