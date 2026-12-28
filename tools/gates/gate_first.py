#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_first.py FIRST_DIR CHIP [TABLE ...] - every write of a first image is a row of TABLE (spec/first.md)

Without TABLE: spec/first/writes.tsv. The core image adds spec/first/writes_core.tsv and writes_ctest.tsv, every other
image its own tables (Makefile FIRST_WRITES).

FIRST_DIR is the folder of 'make first': obj/*.asm and *.rst, first.lk, first.noi, first.map. The gate walks the assembly of the
linked modules (asmscan.track2) and stops on
  - a MOVX write to an address outside the rows of CHIP, or with a value the row does not list,
  - a MOVX write whose address it cannot work out, unless the function has a PTR row,
  - a MOVX through R0 or R1 (which page it reaches is a chip fact not measured on a new chip) without an RI row for the
    function,
  - a write to a port register or a port bit without an SFR row or a PTR row for the function,
  - a step table of chip/<chip>/seq_tables.c that a module names without a SEQ row (the row says that its steps were looked
    at; that the table is the one of its sequence is the gate gen's check),
  - a library module without a LIB row: its code is not in obj/, so the walk does not see its writes.
A row that no write uses is an error too: the table says what the image does, not what it might do.
"""
import csv
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asmscan  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_spec  # noqa: E402

TABLE = os.path.join(ROOT, 'spec', 'first', 'writes.tsv')
COLS = ['chip', 'target', 'values', 'reason']
SPAN = re.compile(r'^0x([0-9A-F]{4})(?:\.\.0x([0-9A-F]{4}))?$')
PORTS = (0x80, 0x90, 0xA0, 0xB0)            # P0 to P3: the bits of a port have the addresses port .. port + 7
BIT_OPS = ('setb', 'clr', 'cpl', 'c0', 'c?')
SEQ_MOD = 'seq_tables'                      # the end of the name of the module with the step tables


def read_rows(path, chip, link):
    """the rows of one chip: dicts with spans (MOVX), bit / ptr (else None), values (None = any), used"""
    out = []
    with open(path) as fh:
        rd = csv.DictReader((ln for ln in fh if not ln.startswith('#')), delimiter='\t')
        if rd.fieldnames != COLS:
            raise SystemExit('gate_first: %s: columns %r, expected %r' % (path, rd.fieldnames, COLS))
        for r in rd:
            if None in r.values() or None in r or not r['reason'].strip():
                raise SystemExit('gate_first: %s: %r: four columns, the reason too' % (path, r['target']))
            if r['chip'] not in ('-', chip):
                continue
            row = {'target': r['target'], 'spans': [], 'bit': None, 'ptr': None, 'lib': None, 'seq': None, 'ri': None, 'values': None, 'used': False}
            kind, _, rest = r['target'].partition(':')
            if r['target'] == 'LINK':
                row['spans'] = [link]
            elif kind == 'PTR':
                row['ptr'] = rest
            elif kind == 'LIB':
                row['lib'] = rest
            elif kind == 'SEQ':
                row['seq'] = rest
            elif kind == 'RI':
                row['ri'] = rest
            elif kind == 'SFR':
                row['bit'] = (int(rest, 16), r['values'])
            else:
                for part in rest.split(','):
                    m = SPAN.match(part)
                    if not m:
                        raise SystemExit('gate_first: %s: cannot read the target %r' % (path, r['target']))
                    lo = int(m.group(1), 16)
                    row['spans'].append((lo, int(m.group(2), 16) if m.group(2) else lo))
            if row['spans'] and r['values'] != '-':
                row['values'] = {int(v, 16) for v in r['values'].split()}
            out.append(row)
    return out


def sfr_syms(obj):
    """symbol -> address of the special function registers and bits named in the assembly"""
    out = {}
    for p in glob.glob(os.path.join(obj, '*.asm')):
        with open(p, errors='replace') as fh:
            for ln in fh:
                m = re.match(r'^\s*(_\w+)\s*=\s*(0x[0-9A-Fa-f]+)', ln)
                if m:
                    out[m.group(1)] = int(m.group(2), 16)
    return out


def port_of(dest, value, sfr):
    """the port register or bit address a direct write reaches, or None; an operand it cannot read is None as well
    only when it is an indirect one ('@r0': internal RAM, never a special function register)"""
    m = re.match(r'^(\w+)(?:\.(\d))?$', dest)
    if not m:
        return None
    name = m.group(1)
    a = int(name, 16) if re.match(r'^0x[0-9A-Fa-f]+$', name) else sfr.get(name)
    if a is None:
        return None
    a += int(m.group(2) or 0)
    bit = value in BIT_OPS and isinstance(value, str)
    return a if (a & 0xF8 if bit else a) in PORTS else None


def check(funcs, noi, rst, sfr, rows):
    """-> (list of findings, number of writes looked at)"""
    bad, n = [], 0
    for f in funcs:
        syms = dict(noi)
        syms.update(rst.get(f.module, {}))
        for ev, ins, tgt, val in asmscan.track2(f, syms):
            where = '%s %s line %d (%s)' % (f.module, f.name, ins.line, ins.text)
            if ev == 'ri':
                hit = [r for r in rows if r['ri'] == '%s:%s' % (f.module, f.name)]
                if not hit:
                    bad.append('%s: MOVX through R0 / R1' % where)
                for r in hit:
                    r['used'] = True
            elif ev == 'sfr':
                a = port_of(tgt, val, sfr)
                if a is None:
                    continue
                n += 1
                hit = [r for r in rows if r['bit'] == (a, val) or r['ptr'] == '%s:%s' % (f.module, f.name)]
                for r in hit:
                    r['used'] = True
                if not hit:
                    bad.append('%s: port 0x%02X written (%s)' % (where, a, val))
            elif ev == 'wr':
                n += 1
                ptr = [r for r in rows if r['ptr'] == '%s:%s' % (f.module, f.name)]
                if tgt.ranges is None:
                    hit = ptr
                    if not hit:
                        bad.append('%s: the address is not known' % where)
                    for r in hit:
                        r['used'] = True
                    continue
                for lo, hi in tgt.ranges:
                    hit = [r for r in rows if any(a <= lo and hi <= b for a, b in r['spans'])]
                    ok = [r for r in hit if r['values'] is None or (val is not None and set(val) <= r['values'])]
                    for r in ok:
                        r['used'] = True
                    if not hit and ptr and lo != hi:     # a base and an index: a pointer too
                        for r in ptr:
                            r['used'] = True
                    elif not hit:
                        bad.append('%s: 0x%04X-0x%04X is in no row' % (where, lo, hi))
                    elif not ok:
                        bad.append('%s: 0x%04X = %s, not a value of the row' % (
                            where, lo, 'unknown' if val is None else ' '.join('%02X' % v for v in sorted(val))))
    return bad, n


def tables_named(obj, mods):
    """the step tables of the module SEQ_MOD that another linked module names"""
    text = {}
    for m in mods:
        with open(os.path.join(obj, m + '.asm'), errors='replace') as fh:
            text[m] = '\n'.join(ln.partition(';')[0] for ln in fh)
    have = {t for m in mods if m.endswith(SEQ_MOD) for t in re.findall(r'^_(\w+):', text[m], re.M)}
    return {t for m in mods if not m.endswith(SEQ_MOD) for t in re.findall(r'\b_(\w+)\b', text[m])} & have


def libraries(map_text):
    """the library modules of the linker's map: a '[ name.rel ]' line each, after the title of that part"""
    if 'Files Linked' not in map_text:
        raise SystemExit('gate_first: the map has no list of the linked files')
    return re.findall(r'^\s*\[ (\w+)\.rel \]\s*$', map_text.partition('Libraries Linked')[2], re.M)


def linked(lk_text):
    """the modules of the linker's command file; obj/ may hold others from an earlier build"""
    return {os.path.basename(x)[:-4] for x in re.findall(r'^(\S+\.rel)$', lk_text, re.M)}


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    d, chip = argv[1], argv[2]
    obj = os.path.join(d, 'obj')
    lo, hi = board_spec.xram_link(ROOT, chip)
    rows = [r for t in argv[3:] or [TABLE] for r in read_rows(t, chip, (lo, hi))]
    with open(os.path.join(d, 'first.lk')) as fh:
        mods = linked(fh.read())
    funcs = [f for f in asmscan.load(obj) if f.module in mods]
    miss = [m for m in sorted(mods) if not os.path.exists(os.path.join(obj, m + '.asm'))]
    noi = asmscan.load_noi(os.path.join(d, 'first.noi'))
    rst = asmscan.load_rst_syms(obj)
    if not funcs or not noi or not rst or miss:
        raise SystemExit('gate_first: %s: assembly, .noi or .rst files are missing %s' % (d, ' '.join(miss)))
    bad, n = check(funcs, noi, rst, sfr_syms(obj), rows)
    with open(os.path.join(d, 'first.map'), errors='replace') as fh:
        libs = libraries(fh.read())
    for r in rows:
        r['used'] = r['used'] or r['lib'] in libs
    tabs = tables_named(obj, mods)
    for r in rows:
        r['used'] = r['used'] or r['seq'] in tabs
    bad += ['step table %s is played: no SEQ row' % x for x in sorted(tabs - {r['seq'] for r in rows})]
    bad += ['library module %s in the link: no LIB row' % x for x in libs if x not in {r['lib'] for r in rows}]
    bad += ['row %s: no write uses it' % r['target'] for r in rows if not r['used']]
    for b in bad:
        print('gate_first: ' + b)
    print('gate_first: %s: %d writes in %d functions, %d findings' % ('FAIL' if bad else 'ok', n, len(funcs), len(bad)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
