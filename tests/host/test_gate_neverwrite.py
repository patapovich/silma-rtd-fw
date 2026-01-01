#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: tools/gates/gate_neverwrite.py on small pieces of assembly, with the rules that tools/gen_never_write.py makes for each of
the two boards: the port pins of the SFR space (NW-SFR), by every instruction that can write one and by its machine code in the listing, and the levels of the
port pins. The other rules are planted into real images: tests/gates/selftest.sh."""
import concurrent.futures, json, os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
A, B = 'pcb800869', 'rtd2556t_97'
SDCC = ';--------\n; File Created by SDCC : free open source ISO C Compiler\n;--------\n'
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def rules_of(board):
    with tempfile.TemporaryDirectory() as d:
        subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_never_write.py'), os.path.join(ROOT, 'spec'), d], check=True,
                       stdout=subprocess.DEVNULL, env=dict(os.environ, SILMA_BOARD=board))
        with open(os.path.join(d, 'nw_rules.json')) as f:
            return json.load(f)['rules']           # (the path rules need the functions of a whole image)


def gate(rules, code, func='_f', equates='', hand=False, listing=''):
    """the messages of the gate for one function; listing: lines 'BYTES;LINE;TEXT' of the relocated listing, None = no listing at all"""
    with tempfile.TemporaryDirectory() as d:
        os.mkdir(os.path.join(d, 'obj'))
        with open(os.path.join(d, 'obj', 'm.asm'), 'w') as f:
            f.write(('' if hand else SDCC) + equates + '\t.area CSEG    (CODE)\n%s:\n' % func + ''.join('\t%s\n' % x for x in code.split('; ')) + '\tret\n')
        with open(os.path.join(d, 'rules.json'), 'w') as f:
            json.dump({'rules': rules}, f)
        open(os.path.join(d, 'x.noi'), 'w').close()
        if listing is not None:
            with open(os.path.join(d, 'obj', 'm.rst'), 'w') as f:
                for ln in listing.splitlines():
                    code_, no, text = ln.split(';')
                    f.write('      001718 %-18s[12] %4s \t%s\n' % (code_, no, text))
        p = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gates', 'gate_neverwrite.py')] + [os.path.join(d, x) for x in ('obj', 'rules.json', 'x.noi')],
                           capture_output=True, text=True)
        out = [ln for ln in p.stdout.splitlines() if not ln.startswith('#')]
        if p.returncode != (1 if out else 0) or p.stderr:
            return ['the gate broke: %s' % p.stderr[-300:]]
        return out


R = {A: rules_of(A), B: rules_of(B)}
# a made-up pin of the SFR space with values for everybody and values for named functions
MADE = [r for r in R[B] if r['key'] == 'PORT.BITS'] + [
    {'key': 'MADE', 'first': 0x92, 'last': 0x92, 'kind': 'sfrbit', 'values': [1], 'only_in': {'0x00': ['_on']}, 'source': '-'},
    {'key': 'ANY', 'first': 0xB5, 'last': 0xB5, 'kind': 'sfrbit', 'values': [], 'only_in': {'*': ['_on']}, 'source': '-'}]


def write(a, v):
    return 'mov dptr,#0x%04X; mov a,#0x%02X; movx @dptr,a' % (a, v)


# (what, rules, assembly, function, a word of the message or None for no message, equates, hand-written)
CASES = [
    ('the USB-C power off', R[A], 'clr _P3_7', '_f', None),
    ('the USB-C power off by its address', R[A], 'clr 0xB7', '_f', None),
    ('off from a carry known to be 0', R[A], 'clr c; mov _P3_7,c', '_f', None),
    ('off by jbc', R[A], 'jbc _P3_7,00101$; 00101$:', '_f', None),
    ('the USB-C power on', R[A], 'setb _P3_7', '_f', 'P3.7 = 1, VBUS'),
    ('on by its address', R[A], 'setb 0xB7', '_f', 'P3.7 = 1, VBUS'),
    ('turned round', R[A], 'cpl _P3_7', '_f', 'P3.7 = not known'),
    ('from a carry nobody knows', R[A], 'mov _P3_7,c', '_f', 'P3.7 = not known'),
    ('the port as a byte', R[A], 'mov _P3,#0x00', '_f', 'P3 written as a byte'),
    ('the port by orl', R[A], 'orl _P3,#0x80', '_f', 'P3 written as a byte'),
    ('the port by pop', R[A], 'pop _P3', '_f', 'P3 written as a byte'),
    ('the port by xch', R[A], 'xch a,0xB0', '_f', 'P3 written as a byte'),
    ('the port by djnz', R[A], 'djnz _P3,00101$; 00101$:', '_f', 'P3 written as a byte'),
    ('the port by inc', R[A], 'inc _P3', '_f', 'P3 written as a byte'),
    ('the other port as a byte', R[A], 'mov 0x90,a', '_f', 'P1 written as a byte'),
    ('a pin without a job', R[A], 'clr _P3_6', '_f', 'P3.6 = 0, PORT.BITS allows no write'),
    ('a pin without a job on the other port', R[A], 'setb 0x92', '_f', 'P1.2 = 1, PORT.BITS'),
    ('a pin by jbc', R[A], 'jbc 0xB4,00101$; 00101$:', '_f', 'P3.4 = 0, PORT.BITS'),
    ('a name of its own for the pin', R[A], 'setb _mine', '_f', 'P3.7 = 1, VBUS', '_mine\t=\t0x00b7\n'),
    ('a name of its own in hand-written assembly', R[A], 'clr PIN', '_f', 'P1.0 = 0, PORT.BITS', '\tPIN = 0x90\t; a pin\n', True),
    ('a name of its own for the page register', R[A], 'mov _mine,#0x00', '_f', 'NW-MPAGE', '_mine\t=\t0x0092\n'),
    ('a name of its own for SPC_FNC', R[A], 'mov _mine,#0x00', '_f', 'CORE.WRS', '_mine\t=\t0x008f\n'),
    ('the timer flag with the bit address of SPC_FNC', R[A], 'clr _TF1; jbc _TF1,00101$; 00101$:', '_f', None, '_TF1\t=\t0x008f\n'),
    ('a bit variable and a register that are no port', R[A], 'clr _k_flag; setb _EA; pop psw; pop b; pop ar7; xch a,_k_byte', '_f', None, '_EA\t=\t0x00af\n'),
    ('P3.7 on a board that has no job for it', R[B], 'clr _P3_7', '_f', 'P3.7 = 0, PORT.BITS'),
    ('a line of the HDMI connector', R[B], 'clr _P3_2', '_f', 'P3.2 = 0, PORT.BITS'),
    ('a rule set without the ports', [r for r in R[B] if r['kind'] != 'sfrbit'], 'clr _P1_0', '_f', 'P1.0 has no never-write rule'),
    ('a made-up pin: the free level', MADE, 'setb _P1_2', '_f', None),
    ('a made-up pin: the level of one function', MADE, 'clr _P1_2', '_on', None),
    ('a made-up pin: that level elsewhere', MADE, 'clr _P1_2', '_f', 'P1.2 = 0, MADE allows 1; 0x00 only in _on'),
    ('a made-up pin: a level nobody knows', MADE, 'mov _P1_2,c', '_on', 'P1.2 = not known'),
    ('a made-up pin: any level', MADE, 'mov _P3_5,c', '_on', None),
    ('a made-up pin: any level elsewhere', MADE, 'mov _P3_5,c', '_f', 'P3.5 = not known, ANY'),
    ('pin 38 released', R[A], write(0xFE07, 1), '_f', None),
    ('pin 38 low', R[A], write(0xFE07, 0), '_gpio_safe_init', 'HOLD1'),
    ('the level of a pin without a row', R[A], write(0xFE22, 0), '_f', 'PORT.UNUSED'),
    ('an LED, free on the first board', R[A], write(0xFE0E, 0) + '; ' + write(0xFE0F, 1), '_f', None),
    ('the amplifier released', R[A], write(0xFE24, 0), '_audio_amp_mute', 'M1A.AMP'),
    ('the amplifier pin open drain', R[A], write(0x1034, 2), '_gpio_safe_init', None),
    ('the amplifier pin driven', R[A], write(0x1034, 1), '_gpio_safe_init', 'M1A.AMP'),
    ('the hot plug shown', R[A], write(0xFE04, 0), '_board_hdmi_hpd', None),
    ('the hot plug shown at the start', R[A], write(0xFE04, 0), '_gpio_safe_init', 'M1B.HPD'),
    ('the hot plug from another function', R[A], write(0xFE04, 1), '_f', 'M1B.HPD'),
    ('a number in another base', R[A], 'setb 183', '_f', 'writes P3.7 in a form the gate does not read', '', True, 'D2 B7;6;setb 183'),
    ('half of an __sfr16', R[A], 'mov ((_w >> 8) & 0xFF),#0x80', '_f', 'writes P3 in a form', '_w\t=\t0xb0b0\n', False, '75 B0 80;7;mov ((_w >> 8) & 0xFF),#0x80'),
    ('the target of a move between two addresses', R[A], 'mov (0x90),0x20', '_f', 'writes P1 in a form', '', True, '85 20 90;6;mov (0x90),0x20'),
    ('the source of a move between two addresses', R[A], 'mov 0x20,(0x90)', '_f', None, '', True, '85 90 20;6;mov 0x20,(0x90)'),
    ('DPS by a sum', R[A], 'inc 0x80+6', '_f', 'writes DPS in a form', '', True, '05 86;6;inc 0x80+6'),
    ('a write the gate has judged already', R[A], 'clr _P3_7', '_f', None, '', False, 'C2 B7;6;clr _P3_7'),
    ('a module without its listing', R[A], 'nop', '_f', 'no listing m.rst', '', False, None),
    ('a carry set in upper case', R[A], 'clr c; SETB C; mov _P3_7,C', '_f', 'P3.7 = not known'),
    ('a variable with the name p3', R[A], 'mov _p3,a', '_f', None),
    ('a level after a write to a bit of A', R[A], 'clr a; setb acc.0; mov dptr,#0xFE07; movx @dptr,a', '_f', 'HOLD1'),
    ('a level after a write to a bit of A by its number', R[A], 'mov a,#1; clr 0xE0; mov dptr,#0xFE07; movx @dptr,a', '_f', 'HOLD1'),
    ('a value in upper case', R[A], 'mov a,#1; mov A,#0; mov DPTR,#0xFE07; movx @DPTR,A', '_f', 'HOLD1')]
with concurrent.futures.ThreadPoolExecutor(4) as pool:
    for case, got in zip(CASES, pool.map(lambda c: gate(c[1], c[2], c[3], *c[5:]), CASES)):
        check(got == [] if case[4] is None else len(got) == 1 and case[4] in got[0], '%s: %r, not %r' % (case[0], got, case[4]))
print('%s: test_gate_neverwrite (%d cases, %d failures)' % ('FAIL' if fails else 'PASS', len(CASES), fails))
sys.exit(1 if fails else 0)
