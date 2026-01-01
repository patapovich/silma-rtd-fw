#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_regmodel.py SDCC_BIN   (make host-test)

The access helpers of hal/reg.h with the generated chip/rl6492/fields.h on the target compiler (SDCC 4.6.5, the
build's flags): the allowed forms compile to the expected accesses, every forbidden form stops the compile.
  ok forms   reg_fwr of a whole-byte field: one write, no read; reg_fwr of a field whose register keeps other bits:
             one read, one write; reg_clear of a W1C field: the flag bit written 1, the other W1C bits 0; reg_ack_rb:
             one read, one write; reg_wr_byte with a W1C clear: one write, no read; reg_frd: one read
  forbidden  an RO field written (no _WR_OK), a W1C field through reg_fwr (no _WR_OK), reg_clear of an RW field (no
             _W1C_OK), a constant value outside its field, an RO bit in the byte composer, a run-time value through
             the constant form, an index-port field through the direct write (no _REG)
"""
import os, re, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SDCC = os.path.join(sys.argv[1], 'sdcc')
FLAGS = ['-mmcs51', '--model-large', '--std-c11', '--opt-code-size', '-I' + ROOT]
HEAD = '#include "hal/reg.h"\n#include "chip/rl6492/fields.h"\nuint8_t XDATA silma_t_v;\n'
fails = 0


def check(cond, msg):
    global fails
    print('%s %s' % ('ok  ' if cond else 'FAIL', msg))
    if not cond:
        fails += 1


def compile_(body, d, name):
    src = os.path.join(d, name + '.c')
    open(src, 'w').write(HEAD + body)
    r = subprocess.run([SDCC] + FLAGS + ['-S', src, '-o', os.path.join(d, name + '.asm')], capture_output=True,
                       text=True, cwd=d)
    return r, (open(os.path.join(d, name + '.asm')).read() if r.returncode == 0 else '')


def func(asm, name):
    m = re.search(r'^_%s:\n(.*?)^\s+ret' % name, asm, re.S | re.M)
    return m.group(1) if m else ''


OK = r'''
void t_whole(void) { reg_fwr(P01_E0_M, 0x2Fu); }
void t_keep(void) { reg_fwr(P9D_F5_INT_EN, 0u); }
void t_clear(void) { reg_clear(P9D_F5_INT_TOGGLE); }
void t_ackrb(void) { reg_ack_rb(P9D_B1); }
void t_byte(void) { reg_wr_byte(P9D_B1, P9D_B1_ALPM_FAIL_CLEAR | P9D_B1_DONE_CLEAR | P9D_B1_RX_ERR_CLEAR | P9D_B1_SHORT_CLEAR | P9D_B1_NACK_CLEAR | P9D_B1_RETRY_LIMIT_CLEAR | P9D_B1_TIMEOUT_CLEAR); }
void t_rd(void) { silma_t_v = reg_frd(P9D_A2_FSM); }
void t_rt(void) { reg_fwr_rt(P01_E0_M, silma_t_v); }
'''
with tempfile.TemporaryDirectory() as d:
    r, asm = compile_(OK, d, 'ok')
    check(r.returncode == 0, 'allowed forms compile' + ('' if r.returncode == 0 else ': ' + r.stderr[-300:]))
    if r.returncode == 0:
        rd = lambda f: len(re.findall(r'movx\s+a,@dptr', func(asm, f)))
        wr = lambda f: len(re.findall(r'movx\s+@dptr,a', func(asm, f)))
        const = lambda f, v: re.search(r'mov\s+a,#0x%02x\b' % v, func(asm, f), re.I) is not None
        check(rd('t_whole') == 0 and wr('t_whole') == 1 and const('t_whole', 0x2F), 'whole-byte field: one write 0x2F, no read')
        check(rd('t_keep') == 1 and wr('t_keep') == 1, 'field with kept bits: one read, one write')
        check(rd('t_clear') == 1 and wr('t_clear') == 1 and re.search(r'mov\s+a,#0xbf', func(asm, 't_clear'), re.I)
              and re.search(r'orl\s+a,#0x40', func(asm, 't_clear'), re.I), 'reg_clear: the RW and unspecified bits '
              'kept (AND 0xBF), the W1C bit 6 written 1')
        check(rd('t_ackrb') == 1 and wr('t_ackrb') == 1, 'reg_ack_rb: one read, one write')
        check(rd('t_byte') == 0 and wr('t_byte') == 1 and const('t_byte', 0x7F), 'byte composer: one write 0x7F, no read')
        check(rd('t_rd') == 1, 'reg_frd: one read')
        check(rd('t_rt') == 1 and wr('t_rt') == 1, 'run-time value: the variable read, one write, no register read')
    BAD = [
        ('RO field written', 'void t(void) { reg_fwr(P9D_A2_FSM, 1u); }', 'P9D_A2_FSM_WR_OK'),
        ('W1C field through reg_fwr', 'void t(void) { reg_fwr(P9D_B1_DONE, 1u); }', 'P9D_B1_DONE_WR_OK'),
        ('reg_clear of an RW field', 'void t(void) { reg_clear(P01_E0_M); }', 'P01_E0_M_W1C_OK'),
        ('constant outside its field', 'void t(void) { reg_fwr(P9D_F5_INT_EN, 2u); }', 'incomplete type'),
        ('RO bit in the byte composer', 'void t(void) { reg_wr_byte(P9D_A2, 0x10u); }', 'incomplete type'),
        ('run-time value through the constant form', 'void t(void) { reg_fwr(P9D_F5_INT_EN, silma_t_v); }',
         'not a constant'),
        ('index-port field through the direct write', 'void t(void) { reg_fwr(P00_25_I00_VSD_INIT, 1u); }', '_REG'),
    ]
    for k, (what, body, text) in enumerate(BAD):
        r, _ = compile_(body + '\n', d, 'bad%d' % k)
        check(r.returncode != 0 and text in (r.stdout + r.stderr), 'does not compile: %s (%s)' % (
            what, (r.stdout + r.stderr).strip().splitlines()[0] if r.returncode else 'compiled'))
print('%s: test_regmodel (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
