#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_fixed_map.py SDCC_BIN: host test of tools/fixed_map.py on small modules compiled here. Objects side by side pass, one
common byte is refused whoever the two owners are (global, static, a struct, a hand-written module), a named pair passes, an
object in the linker's window or outside the fixed XDATA is refused, and so is one whose size nobody tells; registers and
objects in code memory do not count."""
import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOL = os.path.join(ROOT, 'tools', 'fixed_map.py')
SDCC = os.path.join(sys.argv[1], 'sdcc')
fails = 0
X = 'static volatile unsigned char __xdata __at(%s) %s[%d]; unsigned char %s_get(void) { return %s[1]; }\n'

A = ('a', 'struct st { unsigned char k; unsigned int v[3]; };\nstruct st __xdata __at(0xDC00) blk;\n')          # DC00-DC06
SFR = ('regs', '__sfr __at(0x90) P1;\nvoid regs_set(void) { P1 = 1; }\n')
CODE = ('data', 'const unsigned char __code __at(0xDC02) far[4] = { 1, 2, 3, 4 };\n')
HAND = '\t.module hand\n\t.globl _h1\n\t.area XABS\t(ABS,XDATA)\n\t.org\t0x%X\n_h1:\n\t.ds\t8\n_h2:\t; behind it\n\t.ds\t0x10\n\t.area CSEG\t(CODE)\n\t.ds\t3\n'


def run(name, want, mods, hand=None, allow='', lost=None, says=''):
    """want: the rules that refuse the image, none = it passes"""
    global fails
    with tempfile.TemporaryDirectory(prefix='test-fixed-map-') as d:
        for m, text in mods:
            open(os.path.join(d, m + '.c'), 'w').write(text)
            cmd = [SDCC, '-c', '-mmcs51', '--model-large', '-o', os.path.join(d, m + '.rel'), os.path.join(d, m + '.c')]
            subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if m != lost:
                json.dump({'command': cmd[:4] + ['--dump-ast'] + cmd[4:]}, open(os.path.join(d, m + '.json'), 'w'))
        names = [m for m, _ in mods]
        if hand:
            open(os.path.join(d, 'hand.asm'), 'w').write(hand)
            names.append('hand')
        open(os.path.join(d, 'allow'), 'w').write('# names\n' + allow)
        r = subprocess.run([sys.executable, TOOL, '--asm', d, '--records', d, '--window', '0xE800:0xFCFF', '--allow', os.path.join(d, 'allow'),
                            '--jobs', '2', '--out', os.path.join(d, 'map')] + names, capture_output=True, text=True)
        say = r.stdout + r.stderr
        got = sorted({ln.split()[1] for ln in r.stdout.split('\n') if ln.startswith('fixed_map: ') and ln.split()[1].isupper()})
        table = open(os.path.join(d, 'map')).read() if os.path.exists(os.path.join(d, 'map')) else ''
    ok = got == sorted(want) and r.returncode == (1 if want else 0) and all(s in say + table for s in says.split('|'))
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n' + say + table))
    fails += 0 if ok else 1


run('side by side', [], [A, ('b', X % ('0xDC07', 'buf', 9, 'b', 'buf'))], says='DC00-DC06     7  blk (a)|DC07-DC0F     9  buf (b)|D700-DBFF  1280  -')
run('one common byte, a struct and a static', ['OVERLAP'], [A, ('b', X % ('0xDC06', 'buf', 9, 'b', 'buf'))],
    says='DC00-DC06 blk (a) and DC06-DC0E buf (b)')
run('one inside the other', ['OVERLAP'], [A, ('b', X % ('0xDC02', 'buf', 2, 'b', 'buf'))])
run('a pair with a reason', [], [A, ('b', X % ('0xDC02', 'buf', 2, 'b', 'buf'))], allow='buf blk the same block\n')
run('the reason of another pair', ['OVERLAP'], [A, ('b', X % ('0xDC02', 'buf', 2, 'b', 'buf'))], allow='buf blk2 the same block\n')
run('static objects of one name in two modules', ['OVERLAP'], [('b', X % ('0xDC20', 'buf', 4, 'b', 'buf')), ('c', X % ('0xDC22', 'buf', 4, 'c', 'buf'))])
run('a hand-written module', ['OVERLAP'], [A], hand=HAND % 0xDBF0, says='DBF8-DC07 h2 (hand) and DC00-DC06 blk (a)')
run('a hand-written module beside it', [], [A], hand=HAND % 0xDBE8, says='DBE8-DBEF     8  h1 (hand)|DBF0-DBFF    16  h2 (hand)')
run("in the linker's window", ['WINDOW'], [('b', X % ('0xE7FF', 'buf', 2, 'b', 'buf'))])
run('in the DDC RAM', ['PLACE'], [('b', X % ('0xDFFF', 'buf', 2, 'b', 'buf'))])
run('below the fixed XDATA', ['PLACE'], [('b', X % ('0xD6FF', 'buf', 2, 'b', 'buf'))])
run('no record of the compile', ['UNKNOWN'], [A], lost='a')
run('registers alone need none', [], [A, SFR], lost='regs')
run('code memory does not count', [], [A, CODE], says='1 XDATA objects')
print('%s: test_fixed_map (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
