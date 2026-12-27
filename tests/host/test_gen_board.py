#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gen_board.py (the pin table of a board -> board_gen.h) and of the judge of tools/gates/gate_board.py:
the committed headers are fresh; both boards have the pins the full firmware needs; the safe set-up of the first board is
that of spec/seq/gpio_safe.tsv; a table that breaks a rule is refused; the judge sees a wrong value, a wrong order, a
write too many and too few, a wrong pin in the reset entry and a never-write rule that does not fit."""
import collections
import csv
import os
import re
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.join(ROOT, 'tools', 'gates')]
import gate_board as J  # noqa: E402
import gen_board as G  # noqa: E402

A, B = 'pcb800869', 'rtd2556t_97'
Line = collections.namedtuple('Line', 'line src')
AT = Line(1, None)
fails = 0


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail)))
    fails += 0 if ok else 1


def by_role(pins):
    return {p.role: p for p in pins if p.role}


for rel, text in G.generate(ROOT).items():
    with open(os.path.join(ROOT, rel), encoding='utf-8') as f:
        check('%s is fresh' % rel, ''.join(f.read().split()) == ''.join(text.split()))

first, second = G.load(ROOT, A), G.load(ROOT, B)
for name, pins in ((A, first), (B, second)):
    need = {'panel_vcc', 'bl_en', 'bl_pwm', 'hdmi_hpd', 'hdmi_ddc_scl', 'hdmi_ddc_sda', 'flash_protect', 'edp_aux_p', 'edp_aux_n', 'edp_hpd'}
    check('%s: the pins of picture, light and flash are there' % name, need <= set(by_role(pins)), need - set(by_role(pins)))
a, b = by_role(first), by_role(second)
check('the panel supply: high = on on one board, low = on on the other', (a['panel_vcc'].active, b['panel_vcc'].active) == (1, 0))
check('off is the safe level of supply and light', all(p.safe == 1 - p.active for r in (a, b) for p in (r['panel_vcc'], r['bl_en'])))


def header(board, pins):
    """{name: number} of the generated header, by the generated headers of the chip"""
    chip = G.target.load(ROOT, board).chip
    defs, bits = {}, {}
    for rel in ('chip/%s/sfr.h' % chip, 'chip/%s/fields.h' % chip, 'board/%s/board_gen.h' % board):
        with open(os.path.join(ROOT, rel), encoding='utf-8') as f:
            for ln in f:
                m = re.match(r'#define\s+(\w+)\s+(\w+)\s*$', ln)
                if m:
                    defs[m.group(1)] = m.group(2)
                m = re.match(r'__sbit __at\((0x[0-9A-F]{2})\) (\w+);', ln)
                if m:
                    bits[m.group(2)] = m.group(1)

    def number(x):
        while x in defs:
            x = defs[x]
        x = bits.get(x, x)
        return int(x.rstrip('u'), 0) if re.fullmatch(r'(0x[0-9A-Fa-f]+|\d+)u?', x) else x
    return {k: number(k) for k in defs if k.startswith('BOARD_PIN_')}


heads = {}
for name, pins in ((A, first), (B, second)):
    heads[name], want = header(name, pins), {}
    for p in pins:
        if p.kind not in G.DRIVEN:
            continue
        n = 'BOARD_PIN_%s_' % p.role.upper()
        want.update({n + 'FN_REG': p.fn_reg, n + 'FN': p.fn})
        if p.kind != 'alt':
            want.update({n + 'REG': p.level[1]} if p.level[0] == 'reg' else {n + 'BIT': p.level[1] + p.level[2]})
        if p.active in (0, 1):
            want.update({n + 'ON': p.active, n + 'OFF': 1 - p.active})
        if p.safe is not None:
            want[n + 'SAFE'] = p.safe
    diff = {k: (heads[name].get(k), want.get(k)) for k in set(want) | set(heads[name]) if heads[name].get(k) != want.get(k)}
    check('%s: every name of the header has the number of the table (%d names)' % (name, len(want)), not diff, diff)
check('header: a port bit is the bit of the chip', heads[A]['BOARD_PIN_VBUS_SW_BIT'] == 0xB7)
check('header: no on and off where the table does not know them', heads[A]['BOARD_PIN_VCCK_OFF_SAFE'] == 1 and 'BOARD_PIN_VCCK_OFF_ON' not in heads[A])
check('header: no name for a pin no image writes', not any('HDMI_DDC' in k for k in heads[A]))

# the step table of the first board's start says the same pins, values and order
seq = []
with open(os.path.join(ROOT, 'spec', 'seq', 'gpio_safe.tsv'), encoding='utf-8') as f:
    for r in csv.DictReader(f, delimiter='\t'):
        m = re.match(r'(?:MCU|P10):0x([0-9A-F]{4})$', r['target'])
        if r['op'] == 'SFRBIT':
            m = re.match(r'P(\d)\.(\d) ', r['target'])
            seq.append((('sfr', 0x80 + 0x10 * int(m.group(1)), int(m.group(2))), int(r['value'], 0)))
        elif r['op'] == 'W' and int(m.group(1), 16) not in (0xFE60, 0xFE61):      # what a port read gives, no pin
            seq.append((('reg', int(m.group(1), 16)), int(r['value'], 0)))
want = [w[:2] for w in J.wanted(first)]
check('safe set-up of %s = spec/seq/gpio_safe.tsv' % A, seq == want, '%s\n      %s' % (seq, want))


# refused tables
def edited(board, *edits):
    """load() of the board's table with (register, column, value) changed"""
    with tempfile.TemporaryDirectory() as d:
        for x in ('spec/board', 'spec/chip', 'board'):
            os.makedirs(os.path.join(d, x))
        chip = G.target.load(ROOT, board).chip
        os.symlink(os.path.join(ROOT, 'spec', 'chip', chip), os.path.join(d, 'spec', 'chip', chip))
        os.symlink(os.path.join(ROOT, 'board', board), os.path.join(d, 'board', board))
        rel = os.path.join('spec', 'board', board + '_pins.tsv')
        with open(os.path.join(ROOT, rel), encoding='utf-8') as f:
            lines = [ln.split('\t') for ln in f.read().split('\n')]
        head = next(ln for ln in lines if ln[0].endswith('fn_reg'))
        for reg, col, val in edits:
            row = head if reg == 'head' else next(ln for ln in lines if ln[0] == reg)
            row[head.index(col)] = val
        with open(os.path.join(d, rel), 'w', encoding='utf-8') as f:
            f.write('\n'.join('\t'.join(ln) for ln in lines))
        return G.load(d, board)


for what, board, word, edits in (
        ('another column name', A, 'the first columns are not', [('head', 'kind', 'sort')]),
        ('a kind nobody knows', A, "kind 'push'", [('0x1031', 'kind', 'push')]),
        ('a level that is no level', A, 'safe_level', [('0x1031', 'safe_level', '2')]),
        ('a role twice', A, 'the role stands at 0x101E too', [('0x101F', 'role', 'led1')]),
        ('a role without a kind', B, 'go together', [('0x1034', 'role', 'amp_mute')]),
        ('a code the chip does not have', B, 'no function 0x07', [('0x1022', 'fn', '0x07')]),
        ('a code of another kind', A, 'is PUSH_PULL', [('0x1033', 'fn', '0x01')]),
        ('an alternate function that is a port', B, 'kind alt, but function 0x02 is OPEN_DRAIN', [('0x1025', 'fn', '0x02')]),
        ('a level register the chip does not have', A, 'no level register 0xFE7F', [('0x1031', 'level_reg', '0xFE7F')]),
        ('an output without an active level', B, 'needs level_reg, active', [('0x1033', 'active', '-')]),
        ('a safe level of an input', A, 'belong to an output', [('0x1015', 'safe_level', '0')]),
        ('a driven output outside the safe set-up', B, 'has to be an input after a reset', [('0x1030', 'reset', '0x01')]),
        ('a level without its function', B, 'go together', [('0x1022', 'fn_step', '-')]),
        ('a gap in the steps', A, 'are not 1, 2, 3', [('0x103B', 'fn_step', '21')]),
        ('the function before the level', B, 'the level comes after', [('0x1024', 'level_step', '2'), ('0x1024', 'fn_step', '1')]),
        ('the panel supply before the light', A, 'backlight has to be off before', [('0x1031', 'level_step', '5'), ('0x1033', 'level_step', '6')])):
    try:
        edited(board, *edits)
        check('refused: ' + what, False, 'the table loads')
    except G.SpecError as e:
        check('refused: ' + what, word in str(e), e)

# the judge of the gate
for name, pins in ((A, first), (B, second)):
    w = [(place, v, AT) for place, v, _role in J.wanted(pins)]
    n = len(w)
    check('judge, %s: the right writes' % name, J.check_safe(pins, w) == [], J.check_safe(pins, w))
    for what, bad, word in (('a wrong value', w[:1] + [(w[1][0], w[1][1] ^ 1, AT)] + w[2:], 'step 2 '),
                            ('two writes in the other order', [w[1], w[0]] + w[2:], 'step 1 '),
                            ('a value it cannot follow', w[:-1] + [(w[-1][0], None, AT)], 'step %d ' % n),
                            ('an address it cannot follow', w + [(None, 0, AT)], 'no step for: an unknown address'),
                            ('a write too many', w + [(('reg', 0x1002), 1, AT)], 'no step for: 0x1002'),
                            ('a write too few', w[:-1], 'step %d ' % n)):
        got = J.check_safe(pins, bad)
        check('judge, %s: %s' % (name, what), len(got) == 1 and word in got[0], got)
vcc, light = ('reg', 0xFE21), ('reg', 0xFE23)
check('judge: a reset entry that switches light and supply off', J.check_crt0(first, [(light, 1, AT), (vcc, 0, AT), (('reg', 0x1031), 1, AT)]) == [])
for what, bad, word in (('switches the supply on', [(vcc, 1, AT)], 'panel_vcc: 0x00 in the table'),
                        ('writes the function first', [(('reg', 0x1031), 1, AT), (vcc, 0, AT)], 'function before the level'),
                        ('writes a pin without a job', [(('reg', 0x1002), 1, AT)], 'gives no value'),
                        ('writes a whole port', [(('sfr', 0xB0, None), 0, AT)], 'gives no value')):
    got = J.check_crt0(first, bad)
    check('judge: a reset entry that ' + what, len(got) == 1 and word in got[0], got)


def rule(key, a, kind, vals=(), only=()):
    return {'key': key, 'first': a, 'last': a, 'kind': kind, 'values': list(vals), 'only_in': {'0x%02X' % v: ['_f'] for v in only}}


some = [p for p in first if p.role in ('panel_vcc', 'hdmi_ddc_scl')]
right = [rule('S', 0xFE21, 'one_of', [0], [1]), rule('F', 0x1031, 'one_of', [1]), rule('D', 0x1040, 'refuse')]
check('judge: rules that fit', J.check_rules(some, right) == [], J.check_rules(some, right))
for what, k, bad in (('a rule that takes another code', 1, rule('F', 0x1031, 'one_of', [2])), ('a rule without the safe level', 0, rule('S', 0xFE21, 'one_of', [], [1])),
                     ('a pin nobody may write, but allowed', 2, rule('D', 0x1040, 'one_of', [0])), ('no rule', 1, rule('X', 0, 'refuse'))):
    got = J.check_rules(some, right[:k] + [bad] + right[k + 1:])
    check('judge: ' + what, len(got) == 1 and 'BD-RULE' in got[0], got)
check('judge: port names and bit addresses', (J.sfr_place('_P3_7', True), J.sfr_place('0xB7', True), J.sfr_place('_P3', False), J.sfr_place('0x92', False),
                                              J.sfr_place('0x92', True)) == (('sfr', 0xB0, 7), ('sfr', 0xB0, 7), ('sfr', 0xB0, None), None, ('sfr', 0x90, 2)))

print('RESULT %s (%d failed)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
