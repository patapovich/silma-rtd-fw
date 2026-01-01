#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""tools/asm_flatten.py: the macros of a board's file are written out where the source names them, comments included,
another .include stays, and a macro file it cannot take as meant is refused. Every board of the tree has a
crt0_pins.s with the macros and constants that kernel/crt0.s uses."""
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
for name, src, pins, say in (
        ('a macro that no line uses', SRC.replace('\tpins_b\t; b\n', ''), PINS, 'not used'),
        ('a constant that no line uses', SRC, PINS + 'PIN_A = 0xFE21\n', 'not used'),
        ('code outside a macro', SRC, PINS + '\tnop\n', 'outside a macro'),
        ('a macro without its end', SRC, PINS + '\t.macro\tpins_c\n', 'no .endm'),
        ('a macro inside a macro body', SRC, PINS.replace('\tclr\t0xB7\t; off\n', '\tpins_b\n'), 'uses macro')):
    rc, out, err = run(src, pins)
    check(name + ' is refused', rc != 0 and say in err, err)
crt0 = os.path.join(ROOT, 'kernel', 'crt0.s')
for b in sorted(glob.glob(os.path.join(ROOT, 'board', '*', 'board.mk'))):
    pins = os.path.join(os.path.dirname(b), 'crt0_pins.s')
    p = subprocess.run([sys.executable, TOOL, crt0, os.devnull, pins], capture_output=True, text=True)
    check('crt0 with the pins of ' + os.path.basename(os.path.dirname(b)), p.returncode == 0, p.stderr)
print('test_asm_flatten: %s' % ('FAIL %d' % fails if fails else 'ok'))
sys.exit(1 if fails else 0)
