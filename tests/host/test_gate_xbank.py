#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gates/gate_xbank.py rule X7 (docs/banking.md, spec/image.md BK7): on made-up
relocated listings, a nested banked call (bank 1 -> bank 1) passes when the trampoline keeps the bank in the XDATA
shadow _k_pbank; a MOVX read of FFFF (direct or after 'inc dptr') fails X7 BANKRD, and so does a trampoline that does not
name the shadow."""
import os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GATE = os.path.join(ROOT, 'tools', 'gates', 'gate_xbank.py')
fails = 0


def rst(rows):
    """listing text in the fixed columns of the SDCC .rst (address 6-11, bytes 13-29, line 34-38, text 40-)"""
    out = []
    for n, (addr, bts, text) in enumerate(rows, 1):
        a = '%06X' % addr if addr is not None else ''
        out.append('      %-6s %-17s    %5d %s' % (a, bts, n, text))
    return '\n'.join(out) + '\n'


def tramp(shadow=True, read=False):
    rows = [(None, '', '\t.globl\tsdcc_banked_call'), (None, '', '\t.globl\tsdcc_banked_ret'),
            (None, '', '\t.globl\t_k_pbank'), (None, '', '\t.area\tXSEG\t(XDATA)'), (0xE800, '', '_k_pbank:'),
            (None, '', '\t.area\tCSEG\t(CODE)'), (0x0100, '', 'sdcc_banked_call:')]
    if read:
        rows += [(0x0100, '90 FF FE', '\tmov\tdptr,#0xFFFE'), (0x0103, 'A3', '\tinc\tdptr'),
                 (0x0104, 'E0', '\tmovx\ta,@dptr'), (0x0105, 'C0 E0', '\tpush\tacc')]
    elif shadow:
        rows += [(0x0100, '90 E8 00', '\tmov\tdptr,#_k_pbank'), (0x0103, 'E0', '\tmovx\ta,@dptr')]
    rows += [(0x010E, '22', '\tret'), (0x0110, '', 'sdcc_banked_ret:')]
    if shadow:
        rows += [(0x0110, '90 E8 00', '\tmov\tdptr,#_k_pbank')]
    rows += [(0x0112, '22', '\tret')]
    return rows


def bank1(nested):
    rows = [(None, '', '\t.globl _f1'), (None, '', '\t.globl _f2'), (None, '', '\t.area BANK1   (CODE)'),
            (0x18000, '', '_f1:'), (0x18000, '02 01 10', '\tljmp\tsdcc_banked_ret'),
            (0x18003, '', '_f2:')]
    if nested:
        rows += [(0x18003, '78 00', '\tmov\tr0,#_f1'), (0x18005, '79 80', '\tmov\tr1,#(_f1 >> 8)'),
                 (0x18007, '7A 01', '\tmov\tr2,#(_f1 >> 16)'), (0x18009, '12 01 00', '\tlcall\tsdcc_banked_call')]
    rows += [(0x1800C, '02 01 10', '\tljmp\tsdcc_banked_ret')]
    return rows


def run(nested, **kw):
    with tempfile.TemporaryDirectory() as d:
        os.mkdir(os.path.join(d, 'rst')); os.mkdir(os.path.join(d, 'cinfo'))
        open(os.path.join(d, 'rst', 'kernel_bankcall.rst'), 'w').write(rst(tramp(**kw)))
        open(os.path.join(d, 'rst', 'lib_x.rst'), 'w').write(rst(bank1(nested)))
        p = subprocess.run([sys.executable, GATE, '--rst', os.path.join(d, 'rst'), '--cinfo', os.path.join(d, 'cinfo'),
                            '--common-end', '0x6FFF', '--report', os.path.join(d, 'r.txt')],
                           capture_output=True, text=True)
        return p.returncode, open(os.path.join(d, 'r.txt')).read()


def check(cond, what):
    global fails
    if not cond:
        fails += 1
        print('FAIL', what)


rc, rep = run(True)
check(rc == 0 and 'X7' not in rep, 'nested banked call with the shadow trampoline passes: %r' % rep)
rc, rep = run(False)
check(rc == 0 and 'X7' not in rep, 'bank 1 code without a banked call passes: %r' % rep)
rc, rep = run(True, read=True)
check(rc == 1 and 'X7 BANKRD' in rep and 'reads the bank register' in rep and 'sdcc_banked_call at 0x00104' in rep,
      'MOVX read of FFFF (mov dptr,#FFFE + inc dptr) fails X7: %r' % rep)
rc, rep = run(True, shadow=False)
check(rc == 1 and rep.count('does not keep the bank shadow') == 2,
      'trampoline without the shadow fails X7: %r' % rep)
print('test_gate_xbank: %s' % ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
