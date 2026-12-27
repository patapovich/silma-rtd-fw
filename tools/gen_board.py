#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_board.py [--check] - the pins of a board as a header (spec/board/README.md).

Reads the common columns of spec/board/<board>_pins.tsv of every board that has one and the register table of the board's
chip (spec/chip/<chip>/regs.tsv), and writes board/<board>/board_gen.h: for every pin that the firmware sets, by its role,
the registers, the function code and the levels that mean on, off and safe, all of them as names of the chip's register
model (chip/<chip>/fields.h, sfr.h).

Checks (load): the common columns, in every row a form the README allows; every pin function register once; a role once;
a function code that the chip's table has, under a name that fits the kind of the pin; a level register that the chip
has; an output with an active and a safe level; the steps of the safe set-up from 1 without a gap, the level of a pin
before its function, the backlight's enable before the panel's supply. tools/gates/gate_board.py holds the same table
against the generated code. The output goes through the pinned formatter; --check compares the committed files with a
fresh generation, whitespace ignored.
"""
import argparse
import collections
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import target  # noqa: E402
from style import cfmt  # noqa: E402

COLUMNS = ('fn_reg', 'level_reg', 'pin', 'board_net', 'reset', 'role', 'kind', 'fn', 'active', 'safe_level', 'level_step',
           'fn_step')
KINDS = ('out', 'od', 'in', 'alt', 'keep', 'reg', '-')
OUTPUTS = ('out', 'od')
DRIVEN = ('out', 'od', 'in', 'alt')      # the firmware writes the function register
PORT_NAMES = {'out': 'PUSH_PULL', 'od': 'OPEN_DRAIN', 'in': 'INPUT'}
FORM = {'fn_reg': r'0x10[0-9A-F]{2}', 'level_reg': r'0xFE[0-9A-F]{2}|SFR 0x[89A-F][08]\.[0-7]|-', 'role': r'[a-z][a-z0-9_]*|-',
        'fn': r'0x[0-9A-F]{2}|-', 'active': r'[01?]|-', 'safe_level': r'[01]|-', 'level_step': r'[1-9]\d*|-',
        'fn_step': r'[1-9]\d*|-'}

# fn_reg, fn, safe, level_step, fn_step: numbers or None; level: ('reg', address), ('sfr', address, bit) or None;
# active: 0, 1, '?' (not known) or None; reset: the text of the table
Pin = collections.namedtuple('Pin', 'fn_reg level pin reset role kind fn active safe level_step fn_step')


class SpecError(Exception):
    pass


def rows_of(lines, exact=True):
    """the rows of a table as dicts; a quote is a letter like any other, lines that start with # are comments; exact: every row
    has a cell for every column of the header"""
    cells = [ln.rstrip('\n').split('\t') for ln in lines if not ln.startswith('#')]
    for n, row in enumerate(cells):
        if exact and len(row) != len(cells[0]):
            raise SpecError('row %d (%s) has %d columns, the header %d' % (n, row[0], len(row), len(cells[0])))
    return [dict(zip(cells[0], row)) for row in cells[1:]]


def c_name(key):
    """the name of a register or field in the generated headers of the chip (tools/gen_regs.py)"""
    return re.sub(r'\W', '_', key).upper()


def chip_values(root, chip):
    """-> ({pin function register: {code: name}}, {level register: name of its level field}) of the chip's register table"""
    codes, levels = collections.defaultdict(dict), {}
    with open(os.path.join(root, 'spec', 'chip', chip, 'regs.tsv'), encoding='utf-8') as f:
        for r in rows_of(f, exact=False):
            if not re.fullmatch(r'0x[0-9A-F]{4}', r['addr']):
                continue
            a = int(r['addr'], 16)
            if r['page'] == '10' and r['field'] == 'fn':
                for item in filter(None, r['values'].split(';')):
                    name, code = item.split('=')
                    codes[a][int(code, 0)] = name
            elif r['page'] == 'MCU' and r['values'] == 'LOW=0;HIGH=1':
                levels[a] = c_name(r['key'])
    return codes, levels


def _num(text, base=10):
    return None if text == '-' else int(text, base)


def _pin(r, where):
    for c, form in FORM.items():
        if not re.fullmatch(form, r[c]):
            raise SpecError('%s: %s = %r' % (where, c, r[c]))
    if r['kind'] not in KINDS:
        raise SpecError('%s: kind %r (known: %s)' % (where, r['kind'], ' '.join(KINDS)))
    level = None
    if r['level_reg'].startswith('SFR'):
        level = ('sfr', int(r['level_reg'][4:8], 16), int(r['level_reg'][-1]))
    elif r['level_reg'] != '-':
        level = ('reg', int(r['level_reg'], 16))
    return Pin(int(r['fn_reg'], 16), level, r['pin'], r['reset'], None if r['role'] == '-' else r['role'],
               r['kind'], _num(r['fn'], 16), r['active'] if r['active'] == '?' else _num(r['active']), _num(r['safe_level']),
               _num(r['level_step']), _num(r['fn_step']))


def _check_pin(p, codes, levels, where):
    """one pin against the chip and against itself"""
    def bad(why):
        raise SpecError('%s: %s' % (where, why))
    if (p.role is None) != (p.kind in ('-', 'reg')):
        bad('a role and a kind go together (role %s, kind %s)' % (p.role or '-', p.kind))
    if (p.fn is None) != (p.kind not in DRIVEN):
        bad('kind %s %s a function code' % (p.kind, 'needs' if p.fn is None else 'has no'))
    if p.fn is not None:
        name = codes.get(p.fn_reg, {}).get(p.fn)
        if name is None:
            bad('the register table of the chip has no function 0x%02X for this pin' % p.fn)
        want = PORT_NAMES.get(p.kind)
        if (name != want) if want else name in PORT_NAMES.values():
            bad('kind %s, but function 0x%02X is %s' % (p.kind, p.fn, name))
    if p.level and p.level[0] == 'reg' and p.role and p.level[1] not in levels:
        bad('the register table of the chip has no level register 0x%04X' % p.level[1])
    if p.kind in OUTPUTS:
        if p.level is None or p.active is None or p.safe is None:
            bad('an output needs level_reg, active and safe_level')
        if (p.level_step is None) != (p.fn_step is None):
            bad('level_step and fn_step of an output go together')
        if p.level_step is None and p.reset != '0x00':
            bad('an output outside the safe set-up has to be an input after a reset (0x00)')
    elif p.active is not None or p.safe is not None or p.level_step is not None:
        bad('active, safe_level and level_step belong to an output')
    if p.fn_step is not None and p.fn is None:
        bad('a step without a function code')
    if p.level_step is not None and p.level_step > p.fn_step:
        bad('the level comes after the function: the pin would start at the wrong level')


def load(root, board):
    """the checked pins of the board, in the order of the table"""
    chip = target.load(root, board).chip
    rel = 'spec/board/%s_pins.tsv' % board
    with open(os.path.join(root, rel), encoding='utf-8') as f:
        rows = rows_of(f)
    if not rows or tuple(rows[0])[:len(COLUMNS)] != COLUMNS:
        raise SpecError('%s: the first columns are not %s' % (rel, ' '.join(COLUMNS)))
    codes, levels = chip_values(root, chip)
    pins, roles = [], {}
    for r in rows:
        where = '%s: %s' % (rel, r['fn_reg'])
        p = _pin(r, where)
        if p.role:
            where += ' (%s)' % p.role
        if pins and p.fn_reg <= pins[-1].fn_reg:
            raise SpecError('%s: the rows are not in the order of the registers' % where)
        _check_pin(p, codes, levels, where)
        if p.role in roles:
            raise SpecError('%s: the role stands at 0x%04X too' % (where, roles[p.role]))
        if p.role:
            roles[p.role] = p.fn_reg
        pins.append(p)
    steps = sorted(s for p in pins for s in (p.level_step, p.fn_step) if s is not None)
    if steps != list(range(1, len(steps) + 1)):
        raise SpecError('%s: the steps of the safe set-up are not 1, 2, 3 ...: %s' % (rel, ' '.join(map(str, steps))))
    by = {p.role: p for p in pins if p.role}
    if 'bl_en' in by and 'panel_vcc' in by:
        a, b = by['bl_en'].level_step, by['panel_vcc'].level_step
        if a is None or b is None or a > b:
            raise SpecError('%s: the backlight has to be off before the panel supply (steps of bl_en and panel_vcc)' % rel)
    return pins


def safe_writes(pins):
    """the writes of the safe set-up in order: [(step, 'level' or 'fn', Pin)]"""
    out = [(p.level_step, 'level', p) for p in pins if p.level_step is not None]
    out += [(p.fn_step, 'fn', p) for p in pins if p.fn_step is not None]
    return sorted(out, key=lambda w: w[0])


def boards(root):
    return [os.path.basename(p)[:-len('_pins.tsv')] for p in sorted(glob.glob(os.path.join(root, 'spec', 'board', '*_pins.tsv')))]


def render(pins, board, chip_names):
    codes, levels = chip_names
    out = ['/* SPDX-License-Identifier: GPL-2.0-or-later */',
           '/* Copyright (C) 2026 The Silma authors */',
           '/*',
           ' * Generated by tools/gen_board.py from spec/board/%s_pins.tsv:' % board,
           ' * do not edit (make boardgen). The pins the firmware sets, by their role: function register and code, and of a',
           ' * port pin the level register (or the port bit of the SFR space) and the levels for on, off and safe. A user',
           ' * includes chip_fields.h (chip_sfr.h for a port bit) first.',
           ' */',
           '#ifndef BOARD_GEN_H',
           '#define BOARD_GEN_H']
    for p in pins:
        if p.kind not in DRIVEN:
            continue
        n = 'BOARD_PIN_%s' % p.role.upper()
        out += ['', '/* pin %s */' % p.pin]
        fn = 'P10_%02X' % (p.fn_reg & 0xFF)
        out += ['#define %s_FN_REG %s_REG' % (n, fn), '#define %s_FN %s_FN_%s' % (n, fn, codes[p.fn_reg][p.fn])]
        if p.kind == 'alt' or p.level is None:
            continue
        if p.level[0] == 'reg':
            out.append('#define %s_REG MCU_%04X_REG' % (n, p.level[1]))
            names = [levels[p.level[1]] + x for x in ('_LOW', '_HIGH')]
        else:
            out.append('#define %s_BIT P%d_%d' % (n, (p.level[1] - 0x80) >> 4, p.level[2]))
            names = ['0', '1']
        if p.active in (0, 1):
            out += ['#define %s_ON %s' % (n, names[p.active]), '#define %s_OFF %s' % (n, names[1 - p.active])]
        if p.safe is not None:
            out.append('#define %s_SAFE %s' % (n, names[p.safe]))
    out += ['', '#endif /* BOARD_GEN_H */', '']
    return '\n'.join(out)


def generate(root):
    """{path of the header: text} for every board with a pin table"""
    return cfmt.format_generated({'board/%s/board_gen.h' % b: render(load(root, b), b, chip_values(root, target.load(root, b).chip))
                                  for b in boards(root)}, 'gen_board.py')


def main():
    cli = argparse.ArgumentParser(prog='gen_board.py', epilog=__doc__.split('\n')[0])
    cli.add_argument('--check', action='store_true')
    cli.add_argument('--root', default=ROOT)
    a = cli.parse_args()
    try:
        files = generate(a.root)
    except SpecError as e:
        sys.exit('gen_board: %s' % e)
    for rel, text in files.items():
        path = os.path.join(a.root, rel)
        if not a.check:
            with open(path, 'w', encoding='utf-8') as f:
                f.write(text)
            continue
        old = ''
        if os.path.exists(path):
            with open(path, encoding='utf-8') as f:
                old = f.read()
        if ''.join(old.split()) != ''.join(text.split()):
            sys.exit('gen_board: %s differs from a fresh generation (make boardgen)' % rel)


if __name__ == '__main__':
    main()
