#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gen_regs.py (spec/chip/README.md):
  * the committed chip/rl6492/fields.h and sfr.h equal a fresh generation (as gate gen) and generation is
    deterministic
  * sfr.h declares the same SFR and bit names at the same addresses as the hand-written header it replaced
  * on a made-up table: the register masks (no-keep, no-write, W1C, fixed write values), the per-field keep masks
    and access tokens (_WR_OK only for RW/WO/RW4, _W1C_OK only for W1C), named values
  * refused: an unknown access spelling, RW4 without an apply key, a duplicate key, bits outside one byte, a named
    value that does not fit its field
"""
import os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GEN = os.path.join(ROOT, 'tools', 'gen_regs.py')
fails = 0
COLS = ['key', 'page', 'addr', 'port', 'name', 'field', 'bits', 'access', 'reset', 'values', 'write_value',
        'apply', 'side_effect', 'meaning', 'rules', 'decl', 'use', 'use_note', 'notes']


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def run(*a):
    return subprocess.run([sys.executable, GEN] + list(a), capture_output=True, text=True)


def table(d, rows):
    p = os.path.join(d, 'regs.tsv')
    with open(p, 'w') as f:
        f.write('\t'.join(COLS) + '\n')
        for r in rows:
            f.write('\t'.join(r.get(c, '') for c in COLS) + '\n')
    return p


def row(key, addr, bits, access, **kw):
    pg = 'MCU' if addr >= 0xFD00 else '%02X' % (addr >> 8)
    return dict(dict(key=key, page=pg, addr='0x%04X' % addr, field=key.split('.')[-1], bits=bits,
                     access=access, meaning='test field', use='m0'), **kw)


# 1. committed headers fresh, deterministic
r = run('--check')
check(r.returncode == 0, 'committed headers equal a fresh generation: ' + r.stdout + r.stderr)
with tempfile.TemporaryDirectory() as d:
    a, b = os.path.join(d, 'a'), os.path.join(d, 'b')
    run('--out', a)
    run('--out', b)
    check(all(open(os.path.join(a, f)).read() == open(os.path.join(b, f)).read() for f in ('fields.h', 'sfr.h')),
          'generation is deterministic')

# 2. sfr.h: the names and addresses of the hand-written header (refactor S1 baseline)
OLD = {('sfr', 'SP', 0x81), ('sfr', 'DPL', 0x82), ('sfr', 'DPH', 0x83), ('sfr', 'DPS', 0x86), ('sfr', 'PCON', 0x87),
       ('sfr', 'TCON', 0x88), ('sfr', 'TMOD', 0x89), ('sfr', 'CKCON', 0x8E), ('sfr', 'EXIF', 0x91), ('sfr', 'IE', 0xA8),
       ('sfr', 'P3', 0xB0), ('sfr', 'IP', 0xB8), ('sfr', 'T2CON', 0xC8), ('sfr', 'RCAP2L', 0xCA),
       ('sfr', 'RCAP2H', 0xCB), ('sfr', 'TL2', 0xCC), ('sfr', 'TH2', 0xCD), ('sfr', 'PSW', 0xD0), ('sfr', 'EIE', 0xE8),
       ('sfr', 'EIP', 0xF8), ('sbit', 'EA', 0xAF), ('sbit', 'ET2', 0xAD), ('sbit', 'EX1', 0xAA), ('sbit', 'EX0', 0xA8),
       ('sbit', 'TF2', 0xCF), ('sbit', 'EXF2', 0xCE), ('sbit', 'TR2', 0xCA), ('sbit', 'P3_7', 0xB7),
       ('sbit', 'EX2', 0xE8),
       # the backlight PWM (spec/chip/rl6492/seq/bl_pwm.tsv), not in the hand-written header
       ('sfr', 'TL0', 0x8A), ('sfr', 'TH0', 0x8C), ('sbit', 'TR0', 0x8C), ('sfr', 'TL1', 0x8B), ('sfr', 'TH1', 0x8D), ('sbit', 'TF1', 0x8F), ('sbit', 'TR1', 0x8E), ('sbit', 'ET1', 0xAB),
       # a pin of port 1 the learner is told of (spec/learn/README.md)
       ('sfr', 'P1', 0x90),
       # never written (spec/chip/rl6492/never_write.tsv CORE.WRS): declared so that the gate sees a write by its name (BL-145)
       ('sfr', 'SPC_FNC', 0x8F)}
import re
got, core, dump, in_core = set(), set(), [], False
for ln in open(os.path.join(ROOT, 'chip', 'rl6492', 'sfr.h')):
    if ln.startswith('#ifdef SILMA_SFR_CORE_TEST'):
        in_core = True
    elif ln.startswith('#endif /* SILMA_SFR_CORE_TEST */'):
        in_core = False
    m = re.match(r'^__(sfr|sbit) __at\((0x[0-9A-F]+)\) (\w+);', ln)
    if m:
        if not m.group(3).startswith('CT_SFR_'):
            (core if in_core else got).add((m.group(1), m.group(3), int(m.group(2), 16)))
    d = re.match(r'^\tSFR_DUMP_DST\[0x[0-9A-F]{2}\] = CT_SFR_([0-9A-F]{2});', ln)
    if d and in_core:
        dump.append(int(d.group(1), 16))
check(got == OLD, 'sfr.h declarations = the hand-written ones (missing %s, extra %s)' % (OLD - got, got - OLD))
# 2b. the DEBUG core test part (spec/core_test.md): the SFR rows without a decl, and one read per direct address
CORE = {('sfr', n, a) for n, a in (('DPL1', 0x84), ('DPH1', 0x85), ('MPAGE', 0x92), ('SCON0', 0x98),
                                   ('SBUF0', 0x99), ('P2', 0xA0), ('SCON1', 0xC0), ('SBUF1', 0xC1), ('TA', 0xC7),
                                   ('EICON', 0xD8))}
check(core == CORE, 'sfr.h core test declarations (missing %s, extra %s)' % (CORE - core, core - CORE))
check(dump == list(range(0x80, 0x100)), 'sfr.h core test dump reads 0x80-0xFF once each, in order')

# 3. a made-up table
with tempfile.TemporaryDirectory() as d:
    rows = [row('P12.34.en', 0x1234, '7', 'RW', name='SYS_TEST_CTRL'), row('P12.34.flag', 0x1234, '6', 'W1C'),
            row('P12.34.st', 0x1234, '5:4', 'RO'), row('P12.34.rsv', 0x1234, '3', 'RSV', write_value='1'),
            row('P12.34.go', 0x1234, '2', 'WO'), row('P12.34.mode', 0x1234, '1:0', 'RW4', apply='P12.34.go',
                                                       values='OFF=0;FAST=3')]
    r = run('--spec', table(d, rows), '--out', d)
    check(r.returncode == 0, 'made-up table generates: ' + r.stderr)
    h = open(os.path.join(d, 'fields.h')).read() if r.returncode == 0 else ''
    defs = dict(re.findall(r'^#define (\w+)\s+(.+)$', h, re.M))
    want = {'SYS_TEST_CTRL_REG': '0x1234u', 'SYS_TEST_CTRL_NOKEEP_MASK': '0x7Cu', 'SYS_TEST_CTRL_NOWR_MASK': '0x38u',
            'SYS_TEST_CTRL_W1C_MASK': '0x40u', 'SYS_TEST_CTRL_FIXED': '0x08u', 'SYS_TEST_CTRL_ACKRB_OK': '1',
            'SYS_TEST_CTRL_EN_WR_OK': '1', 'SYS_TEST_CTRL_EN_KEEP': '0x03u', 'SYS_TEST_CTRL_EN_FIXED': '0x08u',
            'SYS_TEST_CTRL_FLAG_W1C_OK': '1', 'SYS_TEST_CTRL_FLAG_CLEAR': '0x40u', 'SYS_TEST_CTRL_FLAG_KEEP': '0x83u',
            'SYS_TEST_CTRL_GO_WR_OK': '1', 'SYS_TEST_CTRL_MODE_WR_OK': '1', 'SYS_TEST_CTRL_MODE_KEEP': '0x80u',
            'SYS_TEST_CTRL_MODE_FAST': '0x03u', 'SYS_TEST_CTRL_MODE_OFF': '0x00u', 'SYS_TEST_CTRL_ST_SHIFT': '4', 'SYS_TEST_CTRL_ST_WIDTH': '2'}
    for k, v in want.items():
        check(defs.get(k) == v, '%s = %s (got %s)' % (k, v, defs.get(k)))
    check('SYS_TEST_CTRL (P12.34)' in h, 'block comment carries the name and the address key')
    check('P12_34' not in h, 'a register with a functional name has no macro under its address')
    for k in ('ST_WR_OK', 'RSV_WR_OK', 'FLAG_WR_OK', 'EN_W1C_OK', 'ST_W1C_OK'):
        check('SYS_TEST_CTRL_' + k not in defs, 'SYS_TEST_CTRL_%s not defined' % k)
    # without a functional name: the same macros under the address name
    r = run('--spec', table(d, [dict(x, name='') for x in rows]), '--out', d)
    h = open(os.path.join(d, 'fields.h')).read() if r.returncode == 0 else ''
    defs = dict(re.findall(r'^#define (\w+)\s+(.+)$', h, re.M))
    for k, v in want.items():
        k = 'P12_34' + k[len('SYS_TEST_CTRL'):]
        check(defs.get(k) == v, '%s = %s (got %s)' % (k, v, defs.get(k)))
    bad = [('unknown access', [row('P12.34.x', 0x1234, '0', 'R/W')]),
           ('RW4 without apply', [row('P12.34.x', 0x1234, '0', 'RW4')]),
           ('duplicate key', [row('P12.34.x', 0x1234, '0', 'RW'), row('P12.34.x', 0x1234, '1', 'RW')]),
           ('bits outside a byte', [row('P12.34.x', 0x1234, '9:0', 'RW')]),
           ('named value too wide', [row('P12.34.x', 0x1234, '1:0', 'RW', values='BIG=4')]),
           ('name without a listed prefix', [row('P12.34.x', 0x1234, '0', 'RW', name='FOO_CTRL')]),
           ('name with a page', [row('P12.34.x', 0x1234, '0', 'RW', name='SYS_P12_CTRL')]),
           ('name with an address', [row('P12.34.x', 0x1234, '0', 'RW', name='SYS_CTRL_3A')]),
           ('two names, one register', [row('P12.34.x', 0x1234, '0', 'RW', name='SYS_A_CTRL'),
                                        row('P12.34.y', 0x1234, '1', 'RW', name='SYS_B_CTRL')]),
           ('one name, two registers', [row('P12.34.x', 0x1234, '0', 'RW', name='SYS_A_CTRL'),
                                        row('P12.35.x', 0x1235, '0', 'RW', name='SYS_A_CTRL')])]
    for what, rr in bad:
        r = run('--spec', table(d, rr), '--out', os.path.join(d, 'x'))
        check(r.returncode != 0 and 'gen_regs:' in r.stderr, 'refused: %s (%s)' % (what, r.stderr.strip()))
    # a column of register database names never comes back
    p = table(d, rows)
    t = open(p).read().split('\n')
    open(p, 'w').write('\n'.join([t[0] + '\tchip_reg'] + [x + '\tTEST' for x in t[1:] if x]) + '\n')
    r = run('--spec', p, '--out', os.path.join(d, 'x'))
    check(r.returncode != 0 and 'GEN-NAME column chip_reg' in r.stderr, 'refused: column chip_reg (%s)' % r.stderr.strip())
    # the private list (environment): a name on it is refused, the repo holds no list
    lst = os.path.join(d, 'private.txt')
    open(lst, 'w').write('# test list\nSYS_TEST_CTRL_EN\n')
    r = subprocess.run([sys.executable, GEN, '--spec', table(d, rows), '--out', os.path.join(d, 'y')],
                       capture_output=True, text=True, env=dict(os.environ, SILMA_CHIP_REG_NAMES=lst))
    check(r.returncode != 0 and 'GEN-NAME' in r.stderr, 'refused: field name on the private list (%s)' % r.stderr.strip())
print('%s: test_gen_regs (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
