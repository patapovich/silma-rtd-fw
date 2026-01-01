#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""tools/asm_flatten.py: the macros of a board's file are written out where the source names them, comments included,
another .include stays, and a macro file it cannot take as meant is refused. Every board of the tree has a
crt0_pins.s with the macros and constants that kernel/crt0.s and loader/ldr_crt0.s use."""
import glob
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOL = os.path.join(ROOT, 'tools', 'asm_flatten.py')
SRC = '\t.include\t"layout.inc"\n\t.include\t"pins.s"\n_x:\n\tpins_a\n\tnop\n\tpins_b\t; b\n\tret\n'
PINS = '; head\n\n\t.macro\tpins_a\n\tclr\t0xB7\t; off\n\t.endm\n\n\t.macro\tpins_b\n\t.endm\n'
fails = 0


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail).strip()[-600:]))
    fails += 0 if ok else 1


def run(src, pins):
    with tempfile.TemporaryDirectory() as d:
        for n, t in (('in.s', src), ('pins.s', pins)):
            with open(os.path.join(d, n), 'w') as fh:
                fh.write(t)
        p = subprocess.run([sys.executable, TOOL, 'in.s', 'out.asm', 'pins.s'], cwd=d, capture_output=True, text=True)
        out = ''
        if p.returncode == 0:
            with open(os.path.join(d, 'out.asm')) as fh:
                out = fh.read()
        return p.returncode, out, p.stderr


rc, out, err = run(SRC, PINS)
check('macros written out', rc == 0 and out == '\t.include\t"layout.inc"\n_x:\n\tclr\t0xB7\t; off\n\tnop\n\tret\n', out + err)
rc, out, err = run(SRC + '\tmov\tdptr,#PIN_A\t; PIN_A\n\tmov\ta,#PIN_AB\n', PINS + '\tPIN_A = 0xFE21\t; a pin\n')
check('a constant gives its number, in the code only', rc == 0 and
      out.endswith('\tret\n\tmov\tdptr,#0xFE21\t; PIN_A\n\tmov\ta,#PIN_AB\n'), out + err)
rc, out, err = run('\tnop\n', PINS)
check('a file without the include is copied', rc == 0 and out == '\tnop\n', out + err)
rc, out, err = run(SRC.replace('\tpins_b\t; b\n', '\t; left out: pins_b\n'), PINS)
check('a macro left out by name', rc == 0 and '; left out: pins_b' in out, out + err)
for name, src, pins, say in (
        ('a macro left out and used', SRC + '; left out: pins_b\n', PINS, 'left out, but'),
        ('an unknown name left out', SRC + '; left out: pins_c\n', PINS, 'left out, but'),
        ('a macro that no line uses', SRC.replace('\tpins_b\t; b\n', ''), PINS, 'not used'),
        ('a constant that no line uses', SRC, PINS + 'PIN_A = 0xFE21\n', 'not used'),
        ('code outside a macro', SRC, PINS + '\tnop\n', 'outside a macro'),
        ('a macro without its end', SRC, PINS + '\t.macro\tpins_c\n', 'no .endm'),
        ('a macro inside a macro body', SRC, PINS.replace('\tclr\t0xB7\t; off\n', '\tpins_b\n'), 'uses macro')):
    rc, out, err = run(src, pins)
    check(name + ' is refused', rc != 0 and say in err, err)
CRT0 = ('kernel/crt0.s', 'loader/ldr_crt0.s')
PIN_FILES = sorted(glob.glob(os.path.join(ROOT, 'build', 'board', '*', 'crt0_pins.s')))      # tools/board_files.py
check('the pins of every board are made', len(PIN_FILES) >= 2, PIN_FILES)
for b in PIN_FILES:
    for crt0 in CRT0:
        p = subprocess.run([sys.executable, TOOL, os.path.join(ROOT, crt0), os.devnull, b], capture_output=True, text=True)
        check('%s with the pins of %s' % (crt0, os.path.basename(os.path.dirname(b))), p.returncode == 0, p.stderr)
print('test_asm_flatten: %s' % ('FAIL %d' % fails if fails else 'ok'))
sys.exit(1 if fails else 0)
