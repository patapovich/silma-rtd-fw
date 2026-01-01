#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gen_board.py (the file of a board -> board_gen.h, board_wiring.h, crt0_pins.s, bl_pin.s) and of the judge of
tools/gates/gate_board.py: the committed files are fresh; both boards have the pins the full firmware needs; the safe set-up of the
first board is that of spec/chip/rl6492/seq/gpio_safe.tsv; a file or a chip table that breaks a rule is refused; the judge sees a wrong value, a
wrong order, a write too many and too few, a wrong pin in the reset entry and a never-write rule that does not fit; a line of the
board's file taken away or changed does not get past the never-write rules."""
import collections
import csv
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.join(ROOT, 'tools', 'gates')]
import gate_board as J  # noqa: E402
import gen_board as G  # noqa: E402

A, B = 'pcb800869', 'rtd2556t_97'
Line = collections.namedtuple('Line', 'line src')
AT = Line(1, None)
CONF = 'hw/boards/%s.conf'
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
    chip = G.target.chip_of(ROOT, board)
    defs, bits = {}, {}
    for rel in ('chip/%s/sfr.h' % chip, 'chip/%s/fields.h' % chip, G.target.made_dir(board) + '/board_gen.h'):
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
    heads[name], want, extra = header(name, pins), {}, set()
    for p in pins:
        if p.kind not in G.DRIVEN:
            continue
        n = 'BOARD_PIN_%s_' % p.role.upper()
        want.update({n + 'FN_REG': p.fn_reg, n + 'FN': p.fn})
        if p.kind != 'alt':
            want.update({n + 'REG': p.level[1]} if p.level[0] == 'reg' else {n + 'BIT': p.level[1] + p.level[2]})
        extra |= {n + x for x in ('MASK', 'PORT_REG', 'PORT_MASK', 'FN_INPUT', 'FN_PWM0')}
        if p.active in (0, 1):
            want.update({n + 'ON': p.active, n + 'OFF': 1 - p.active})
        if p.safe is not None:
            want[n + 'SAFE'] = p.safe
    diff = {k: (heads[name].get(k), want.get(k)) for k in set(want) | set(heads[name]) - extra if heads[name].get(k) != want.get(k)}
    check('%s: every name of the header has the number of the tables (%d names)' % (name, len(want)), not diff, diff)
check('header: a port bit is the bit of the chip', heads[A]['BOARD_PIN_VBUS_SW_BIT'] == 0xB7)
check('header: no on and off for a pin that is only held', heads[A]['BOARD_PIN_HOLD_1_SAFE'] == 1 and 'BOARD_PIN_HOLD_1_ON' not in heads[A])
check('header: an LED can go to its PWM and back', (heads[A]['BOARD_PIN_LED1_FN_PWM0'], heads[A]['BOARD_PIN_LED1_FN_INPUT']) == (5, 0))
check('header: no name for a pin no image writes', not any('HDMI_DDC' in k for k in heads[A]))

# the step table of the first board's start says the same pins, values and order
seq = []
with open(os.path.join(ROOT, 'spec', 'chip', 'rl6492', 'seq', 'gpio_safe.tsv'), encoding='utf-8') as f:
    for r in csv.DictReader(f, delimiter='\t'):
        m = re.match(r'(?:MCU|P10):0x([0-9A-F]{4})$', r['target'])
        if r['op'] == 'SFRBIT':
            m = re.match(r'P(\d)\.(\d) ', r['target'])
            seq.append((('sfr', 0x80 + 0x10 * int(m.group(1)), int(m.group(2))), int(r['value'], 0)))
        elif r['op'] == 'W' and int(m.group(1), 16) not in (0xFE60, 0xFE61):      # what a port read gives, no pin
            seq.append((('reg', int(m.group(1), 16)), int(r['value'], 0)))
want = [w[:2] for w in J.wanted(first)]
check('safe set-up of %s = spec/chip/rl6492/seq/gpio_safe.tsv' % A, seq == want, '%s\n      %s' % (seq, want))


# a copy of what the generator reads, with changed texts
def edited(board, edits, call):
    """call(root) with (path, old text, new text) changed in a copy of the board's file and of the tables of its chip"""
    chip = G.target.chip_of(ROOT, board)
    with tempfile.TemporaryDirectory() as d:
        shutil.copytree(os.path.join(ROOT, 'hw'), os.path.join(d, 'hw'))
        shutil.copytree(os.path.join(ROOT, 'spec', 'chip', chip), os.path.join(d, 'spec', 'chip', chip))
        for f in os.listdir(os.path.join(d, 'hw', 'boards')):       # the only board
            if f != board + '.conf':
                os.remove(os.path.join(d, 'hw', 'boards', f))
        for rel, old, new in edits:
            rel = os.path.join(d, rel)
            with open(rel, encoding='utf-8') as f:
                text = f.read()
            assert old in text, old
            with open(rel, 'w', encoding='utf-8') as f:
                f.write(text.replace(old, new, 1))
        return call(d)


P1, P2, B1, B2 = ('spec/chip/%s/%s.tsv' % (c, t) for t in ('pins', 'boot') for c in ('rl6492', 'rl6432'))
F1, F2 = CONF % A, CONF % B
for what, board, word, edits in (
        # the file of the board
        ('a line nobody can read', A, 'line ', [(F1, 'pin 78, push-pull, on high', 'pin 78, push, on high')]),
        ('a pin the chip does not have', A, 'panel supply: the chip has no pin 77', [(F1, 'pin 78', 'pin 77')]),
        ('an option for another use than dimming', A, 'follows an option of the board for', [(F1, 'on low, red', 'on low, red, with option dimming-wire')]),
        ('a pin with a fixed job', A, 'pin 7 has a fixed job in the chip (dp_aux_p)', [(F1, 'pin 78', 'pin 7')]),
        ('two uses of a pin', A, 'pin 45 has two uses', [(F1, 'pin 46', 'pin 45')]),
        ('a pin the register table does not know as an output', A, 'no function PUSH_PULL for pin 9', [(F1, 'pin 78', 'pin 9')]),
        ('a key line without the converter', B, 'no function SAR_ADC / KEY_ADC for P6.6', [(F2, 'P3.5, analog', 'P6.6, analog')]),
        ('another PWM than the pin has', B, 'no function PWM6 for P6.5', [(F2, 'pwm 5', 'pwm 6')]),
        ('a pin that moves with the picture', A, 'no image switches such a pin yet',
         [(F1, 'led 2  ', 'with picture 1 = pin 9, push-pull, on high\nled 2  ')]),
        # the tables of the chip
        ('another column name', A, 'the first columns are not', [(P1, '\tkind\t', '\tsort\t')]),
        ('a kind nobody knows', A, "kind = 'hold'", [(P1, 'dp_aux_p\tkeep', 'dp_aux_p\thold')]),
        ('a job without a kind', A, 'go together', [(P1, 'dp_aux_p\tkeep', 'dp_aux_p\t-')]),
        ('registers out of order', A, 'not in the order of the registers', [(P1, '\n0x1001\t', '\n0x1000\t')]),
        ('an output the safe set-up leaves alone, driven by the reset', B, 'no input after a reset', [(P2, 'P8.0\t0x00', 'P8.0\t0x01')]),
        ('no row for the first instruction', A, 'the row pins_first is missing', [(B1, 'pins_first', 'pins_zero')]),
        ('a use nobody knows', A, 'panel suply is no use', [(B1, 'enable;panel supply', 'enable;panel suply')]),
        ('an order nobody knows', B, 'pins_order one of', [(B2, 'pins_order\tpin by pin\t', 'pins_order\tany\t')])):
    try:
        edited(board, edits, lambda d: (G.load(d, board), G.setup_of(d, G.target.chip_of(d, board))))
        check('refused: ' + what, False, 'the file loads')
    except G.SpecError as e:
        check('refused: ' + what, word in str(e), e)
# the wiring of the HDMI connector and of the lanes to the panel
for what, board, word, edits in (
        ('lanes swapped or not', A, 'no value EDPTX_PNSWAP_SWAP_NONE', [(F1, 'lane polarity = swapped', 'lane polarity = normal')]),
        ('lanes in an order the register table has no values for', A, 'no value EDPTX_LANESEL32_SEL_LANE2', [(F1, 'lane order    = 0 1 2 3', 'lane order    = 0 1 3 2')]),
        ('two lanes', B, 'runs four lanes', [(F2, 'lane order    = 1 0 3 2', 'lane order    = 1 0')]),
        ('lane order not known', B, 'runs four lanes', [(F2, 'lane order    = 1 0 3 2', 'lane order    = not known')]),
        ('lane polarity not known', B, 'an image needs it', [(F2, 'lane polarity = normal', 'lane polarity = not known')]),
        ('HDMI on another channel', B, 'ddc channel = 2: every image', [(F2, 'ddc channel     = 1', 'ddc channel     = 2')]),
        ('no word about the channel', B, 'ddc channel = not there', [(F2, 'ddc channel     = 1  ', '# ')])):
    try:
        edited(board, edits, lambda d: G.render_wiring(d, G.load(d, board), board))
        check('refused: ' + what, False, 'the file loads')
    except G.SpecError as e:
        check('refused: ' + what, word in str(e), e)
new = edited(B, [(F2, 'lane order    = 1 0 3 2', 'lane order    = 0 1 2 3'), (F2, 'lane polarity = normal', 'lane polarity = swapped')],
             lambda d: G.render_wiring(d, G.load(d, B), B))
check('the lanes of the file are those of the header', all(x in new for x in (
    'BOARD_EDP_PNSWAP EDPTX_PNSWAP_SWAP_ALL', '(EDPTX_LANESEL32_SEL_LANE3 | EDPTX_LANESEL32_SEL_L2_LANE2)',
    '(EDPTX_LANESEL10_SEL_LANE1 | EDPTX_LANESEL10_SEL_L0_LANE0)')), new)

try:
    with open(os.path.join(ROOT, F1), encoding='utf-8') as f:
        light = next(ln for ln in f if ln.startswith('backlight enable'))
    edited(A, [(F1, light, '')], lambda d: G.render_bl(G.load(d, A), A))
    check('refused: a board without a backlight line', False, 'the file loads')
except G.SpecError as e:
    check('refused: a board without a backlight line', 'the backlight needs' in str(e), e)

# the dimming output of the chip: channel, dark level, divider and shortest pulse from the file, the pin and the crystal
def pwm(board, edits):
    def call(d):
        text = G.render_bl_pwm(d, G.load(d, board), board, G.chip_values(d, G.target.chip_of(d, board))[0])
        return dict(re.findall(r'#define BOARD_BL_PWM_(\w+)(?:\(\))? (\S+)', text)), text
    return edited(board, edits, call)


PULSE = 'shortest pulse = 11.5 us'
for what, board, want, edits in (
        ('of the first board', A, ('PWM0', 'PWM01', 'pwm0_plain()', 'pwm_level_low(BOARD_BL_PWM_CH)', '10u', '98u'), []),
        ('of the second board', B, ('PWM5', 'PWM45', 'pwm5_plain()', 'pwm_level_high(BOARD_BL_PWM_CH)', '0u', '165u'), []),
        ('a pulse one microsecond longer', A, ('PWM0', 'PWM01', 'pwm0_plain()', 'pwm_level_low(BOARD_BL_PWM_CH)', '10u', '99u'), [(F1, '= 75 us', '= 76 us')]),
        ('a lower frequency, not reversed', B, ('PWM5', 'PWM45', 'pwm5_plain()', 'pwm_level_low(BOARD_BL_PWM_CH)', '2u', '55u'),
         [(F2, '= 3496 Hz', '= 1165 Hz'), (F2, 'pwm 5, reversed', 'pwm 5')])):
    got, _ = pwm(board, edits)
    check('dimming %s' % what, tuple(got.get(k) for k in ('CH', 'PAIR', 'PLAIN', 'DARK', 'DIV2', 'ON_MIN')) == want, got)
for what, edits, why in (('no part', [(F2, '[backlight dimming]', '[option x]\nquestion = a\nchoices = b, c\ndefault = b\n#')], 'has no part'),
                         ('a pulse nobody measured', [(F2, PULSE, 'shortest pulse = not known')], 'is not known')):
    got, text = pwm(B, edits)
    check('dimming, %s: only an image that dims by it stops' % what, not got and why in text and '#if defined(SILMA_BL_HW)' in text and '#error' in text, text)
for what, board, word, edits in (
        ('a frequency between two dividers', B, 'the nearest one the output makes is 1748 Hz', [(F2, '= 3496 Hz', '= 2200 Hz')]),
        ('a frequency above the crystal', B, 'gives 0.9 Hz to 3496 Hz', [(F2, '= 3496 Hz', '= 20000 Hz')]),
        ('a pulse longer than a period', B, 'longer than a period', [(F2, PULSE, 'shortest pulse = 300 us')]),
        ('the part without the pin', B, 'needs a pin with the chip', [(F2, 'backlight dimming   = P6.5, push-pull, pwm 5, reversed\n', '')]),
        ('a board that works, dims and has no numbers', B, 'needs the part [backlight dimming]',
         [(F2, 'status  = test images only', 'status  = works'), (F2, '[backlight dimming]', '[option x]\nquestion = a\nchoices = b, c\ndefault = b\n#')])):
    try:
        pwm(board, edits)
        check('refused: ' + what, False, 'the file loads')
    except G.SpecError as e:
        check('refused: ' + what, word in str(e), e)

# how a dimming pin drives: the board's file says it, the register table of the chip has the code
for mode, name in (('push-pull', 'PWM5'), ('open drain', 'PWM5_OD')):
    pin, codes = edited(B, [(F2, 'P6.5, push-pull, pwm 5', 'P6.5, %s, pwm 5' % mode)], lambda d: (by_role(G.load(d, B))['bl_pwm'], G.chip_values(d, G.target.chip_of(d, B))[0]))
    check('a dimming pin that is %s' % mode, codes[pin.fn_reg][pin.fn] == name, codes[pin.fn_reg][pin.fn])


# a pin that goes with an option keeps its state after a reset; the same pin on every copy is set up with the others
def steps(edits):
    return edited(A, edits, lambda d: [p.role for _n, _w, p in G.safe_writes(G.load(d, A))])


check('a pin of an option is not in the safe set-up', 'bl_pwm' not in steps([]) and 'bl_pwm' in steps([(F1, ', with option dimming-wire', '')]), steps([]))


# the interrupt inputs: off for a line held low, a first image always on; unknown stops every other image
def lines(board, edits):
    text = edited(board, edits, lambda d: G.render_wiring(d, G.load(d, board), board))
    return re.sub(r'\s+', ' ', text[text.index('first_int1.c)') + 13:]).replace(' */ ', ' ', 1)


HELD = 'interrupt lines = held low '
first_on = '#ifdef SILMA_FIRST #define BOARD_EXT_INT_LINES 1u #else %s #endif #endif'
for what, board, edits, want in (
        ('quiet', A, [], '#define BOARD_EXT_INT_LINES 1u #endif'), ('held low', B, [], first_on % '#define BOARD_EXT_INT_LINES 0u'),
        ('not known', B, [(F2, HELD, 'interrupt lines = not known ')], first_on % '#error "interrupt lines of the board file: an image needs quiet or held low"')):
    got = lines(board, edits)
    check('interrupt lines ' + what, got.startswith(' ' + want), got)
for what, edits in (('left out', [(F2, HELD, '# ')]), ('not known on a board that works', [(F2, HELD, 'interrupt lines = not known '), (F2, 'status  = test images only', 'status  = works')])):
    try:
        lines(B, edits)
        check('refused: interrupt lines ' + what, False, 'the file loads')
    except G.SpecError as e:
        check('refused: interrupt lines ' + what, 'interrupt lines' in str(e), e)


# the CEC wire: a byte of RAM without a line, else the pin in its open drain function, let go at the start
def cec(board, edits):
    def call(d):
        pins, setup = G.load(d, board), G.setup_of(d, G.target.chip_of(d, board))
        return G.render_cec(pins, setup, board), by_role(pins).get('cec'), G.render(pins, setup, board, G.chip_values(d, G.target.chip_of(d, board)))
    return edited(board, edits, call)


for board in (A, B):
    text, pin, _ = cec(board, [])
    check('cec line, %s: no pin, a byte of RAM' % board, pin is None and 'BOARD_CEC_RAM 1' in text and 'reg_wr' not in text, text)
WIRE = [(F1, 'hold 1              = pin 38, open drain, released', 'cec line = pin 38, open drain')]
text, pin, head = cec(A, WIRE)
check('cec line on a pin: open drain and let go', (pin.kind, pin.active, pin.safe) == ('od', 0, 1), pin)
check('cec line on a pin: no byte of RAM', 'cec_wire' not in text and 'BOARD_CEC_RAM' not in text and 'reg_wr(BOARD_PIN_CEC_REG, BOARD_PIN_CEC_ON)' in text, text)
check('cec line on a pin: every name it uses is in board_gen.h', all('#define %s ' % n in head for n in set(re.findall(r'BOARD_PIN_CEC_\w+', text)) | {'BOARD_PIN_CEC_MASK'}), head)
try:
    cec(B, [(F2, 'led 2  ', 'cec line = P6.0, open drain\nled 2  ')])
    check('refused: a cec line on a chip whose pins cannot be read', False, 'the file loads')
except G.SpecError as e:
    check('refused: a cec line on a chip whose pins cannot be read', 'has to read the level' in str(e), e)

# chip, sound, way of dimming, first image only and frame memory: what the build asks about a board comes from its file alone (tools/target.py)
MEMORY = 'frame memory    = used '
DIMS = 'backlight dimming   = P6.5, push-pull, pwm 5, reversed\n'
for what, board, edits, want in (
        ('the first board', A, [], ('rl6492', 'dac', 'soft-pwm', False, False)),
        ('the second board', B, [], ('rl6432', 'none', 'hw-pwm', True, True)),
        ('another chip', B, [(F2, 'chip    = RTD2556T\n', 'chip    = RTD2556VD\n'), (F2, MEMORY, '# ')], ('rl6492', 'none', 'hw-pwm', True, False)),
        ('no line for the frame memory', B, [(F2, MEMORY, '# ')], ('rl6432', 'none', 'hw-pwm', True, False)),
        ('frame memory = none', B, [(F2, MEMORY, 'frame memory    = none ')], ('rl6432', 'none', 'hw-pwm', True, False)),
        ('a board that works', B, [(F2, 'status  = test images only', 'status  = works')], ('rl6432', 'none', 'hw-pwm', False, True)),
        ('no line for the dimming', B, [(F2, DIMS, '')], ('rl6432', 'none', 'soft-pwm', True, True)),
        ('dimming by a wire that only some copies have', B, [(F2, DIMS, DIMS.replace('\n', ', with option x\n'))], ('rl6432', 'none', 'soft-pwm', True, True)),
        ('the first board, the wire on every copy', A, [(F1, ', with option dimming-wire', '')], ('rl6492', 'dac', 'hw-pwm', False, False))):
    got = edited(board, edits, lambda d: G.target.facts(d, board))
    check('the facts of ' + what, tuple(got) == want, got)
# the parts of the board, as words (tools/target.py has()): the build takes its modules by them, and a line of the file is all it needs
SECOND = 'hdmi 2 = test images only '
for what, board, edits, want in (
        ('the first board', A, [], ('hdmi', 'usb-c')), ('the second board', B, [], ('hdmi', 'hdmi2', 'framemem')),
        ('without its frame memory', B, [(F2, MEMORY, '# ')], ('hdmi', 'hdmi2')),
        ('without its second connector', B, [(F2, SECOND, '# ')], ('hdmi', 'framemem')),
        ('with USB-C and an analog input too', B, [(F2, SECOND, 'usb-c = new\nvga = new\n# ')], ('hdmi', 'usb-c', 'vga', 'framemem'))):
    got = edited(board, edits, lambda d: G.target.has(d, board))
    check('the parts of ' + what, got == want, got)
for what, edit, words in (
        ('a chip without a file', (F2, 'chip    = RTD2556T\n', 'chip    = RTD2556X\n'), 'no file of hw/chips/ has this name'),
        ('a sound nobody knows', (F2, 'audio   = none', 'audio   = not known'), 'an image needs one of dac, dout, none'),
        ('the frame memory of a chip that has none', (F2, 'chip    = RTD2556T\n', 'chip    = RTD2556VD\n'), 'frame memory = used: the chip RTD2556VD has none'),
        ('a mistake in the file', (F2, 'crystal = 14.318 MHz', 'crystal = 14.318'), 'write a number and MHz')):
    try:
        got = edited(B, [edit], lambda d: G.target.facts(d, B))
        check('refused: ' + what, False, got)
    except SystemExit as e:
        check('refused: ' + what, words in str(e) and F2 in str(e), e)

# a second HDMI connector: the file says it in three places, and the images serve its list of timings on one channel only
check('no second HDMI connector', not edited(A, [], lambda d: G.second_hdmi(d, A)))
check('a second HDMI connector', edited(B, [], lambda d: G.second_hdmi(d, B)) == (3, 1, 1))
got = edited(B, [], lambda d: G.render_wiring(d, G.load(d, B), B))
check('its wiring', all('#define BOARD_HDMI2_%s\n' % x in got for x in ('PORT 3u', 'SWAP_BR 1u', 'SWAP_PN 1u')), got)
for board, value in ((A, 0), (B, 1)):
    check('%s: BOARD_HDMI2 %d' % (board, value), '#define BOARD_HDMI2 %d\n' % value in edited(board, [], lambda d, b=board: G.render_wiring(d, G.load(d, b), b)))
LINE2 = next(ln for ln in open(os.path.join(ROOT, F2)).read().splitlines(True) if ln.startswith('hdmi hot plug 2 '))
for what, word, old, text in (
        ('another channel', '[hdmi 2] ddc channel = 2', 'ddc channel     = 3', 'ddc channel     = 2'),
        ('the port of the first one', '[hdmi 2] receiver port = 2', 'receiver port   = 3', 'receiver port   = 2'),
        ('no hot plug', 'not there: [pins] hdmi hot plug 2', LINE2, '')):
    try:
        edited(B, [(F2, old, text)], lambda d: G.second_hdmi(d, B))
        check('second HDMI connector: ' + what, False, 'taken')
    except G.SpecError as e:
        check('second HDMI connector: ' + what, word in str(e), str(e))
# an analog input: the file says it, and the generator takes only what the driver can use (spec/vga/README.md "On a board")
PORT = 'vga   = new\n\n[vga]\nsyncs       = separate\ntiming list = chip\n\n[hdmi]\n'
check('no analog input: no file for it', not edited(A, [], lambda d: G.vga_port(d, A)))
check('an analog input', edited(A, [(F1, '\n[hdmi]\n', PORT)], lambda d: G.vga_port(d, A)))
made = edited(A, [(F1, '\n[hdmi]\n', PORT)], lambda d: G.generate(d))
check('an analog input: vga_cfg.h beside the other files', '#define BOARD_VGA_PORT 1' in made.get(G.target.made_dir(A) + '/vga_cfg.h', ''), sorted(made))
check('no analog input: no vga_cfg.h', not any(k.endswith('vga_cfg.h') for k in G.generate(ROOT)))
for what, word, text in (
        ('composite sync', '[vga] syncs = composite', PORT.replace('separate', 'composite')),
        ('a memory chip with the timings', '[vga] timing list = own memory', PORT.replace('= chip', '= own memory')),
        ('the part without the input', '[inputs] vga', PORT.replace('vga   = new\n', '')),
        ('the input without the part', '[vga] syncs = not there', 'vga   = new\n\n[hdmi]\n')):
    try:
        edited(A, [(F1, '\n[hdmi]\n', text)], lambda d: G.vga_port(d, A))
        check('refused: ' + what, False, 'the file loads')
    except G.SpecError as e:
        check('refused: ' + what, word in str(e), e)

# what the file may not decide: the light is off before the supply whatever the order of the lines
with open(os.path.join(ROOT, F1), encoding='utf-8') as f:
    lines = [ln for ln in f if ln.startswith(('backlight enable', 'panel supply'))]
swapped = edited(A, [(F1, ''.join(lines), ''.join(reversed(lines)))], lambda d: G.load(d, A))
steps = by_role(swapped)
check('the supply line before the light line: the light is still off first', steps['bl_en'].level_step < steps['panel_vcc'].level_step)

# a wrong line of the first board against the never-write rules as they are
with tempfile.TemporaryDirectory() as d:
    subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_never_write.py'), os.path.join(ROOT, 'spec'), d], check=True,
                   capture_output=True)
    with open(os.path.join(d, 'nw_rules.json'), encoding='utf-8') as f:
        real = json.load(f)['rules']
check('rules: the file as it is', J.check_rules(first, real) == [], J.check_rules(first, real))
with open(os.path.join(ROOT, F1), encoding='utf-8') as f:
    led = next(ln for ln in f if ln.startswith('led 1'))
for what, word, edit in (('a line taken away', '0x101E (no role): kind -', (F1, led, '')),
                         ('another drive', '0x1033 (bl_en)', (F1, 'pin 79, open drain', 'pin 79, push-pull'))):
    got = J.check_rules(edited(A, [edit], lambda d: G.load(d, A)), real)
    check('rules: ' + what, len(got) == 1 and word in got[0], got)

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
for what, bad, word in (('switches the supply on', [(vcc, 1, AT)], "panel_vcc: 0x00 by the board's file"),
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
