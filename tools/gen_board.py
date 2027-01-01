#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_board.py [--check] | --crt0 BOARD - what the C and assembler sources know of a board, from the file a person writes.

Reads hw/boards/<board>.conf (hw/README.md) of every board of the firmware, the pins of its chip (spec/chip/<chip>/pins.tsv) and
the chip's rules for the start (spec/chip/<chip>/boot.tsv, rows pins_*), and makes:
  build/board/<board>/board_gen.h   every pin the firmware sets, by its role: the registers, the function code and the levels that mean on,
                              off and safe, all of them as names of the chip's register model (chip/<chip>/fields.h, sfr.h); the
                              writes of the safe set-up in their order
  build/board/<board>/board_wiring.h   the LEDs (how many, which one a colour lights), how the HDMI connector and the lanes to the panel are wired
  build/board/<board>/crt0_pins.s   the pins of the reset entry (kernel/crt0.s, loader/ldr_crt0.s)
  build/board/<board>/bl_pin.s      the backlight pin of the Timer1 handler (kernel/isr_timer1.s)
  build/board/<board>/first_writes.tsv  the pins a first image writes (tools/gates/gate_first.py)
  build/board/<board>/bl_pwm_cfg.h  the dimming output of the chip for hal/bl_hw.c: channel, level of the dark part, divider and the counts of the
                              shortest pulse, reckoned from the part [backlight dimming] and the crystal
  build/board/<board>/board.h       what the sources include of a board: board_wiring.h, the lists of timings, the hot plug
  build/board/<board>/cec_pin.h     the HDMI CEC wire of the DEBUG images: the pin "cec line", or a byte of RAM for a board without one
  build/board/<board>/vga_cfg.h     only for a board with an analog input: what an image with VGA=1 knows of the port (spec/vga/README.md)
--crt0 prints the bytes of the two macros board_pins_first and board_pins_mapped, for the gate imgcheck.

The board's file says which pin does what and which level means it. What is safe for a use, what comes first and which code a pin
function has is known here and in the chip's tables.

Checks (load): every line of [pins] as conf.py takes it; a pin the chip has, free for a choice of the board, used once; a function
code that the chip's register table has for it; a level register for an output; a job only one pin can have. An output that
the safe set-up leaves alone has to be an input after a reset. tools/gates/gate_board.py holds the same pins against the generated
code. tools/board_files.py runs it when make starts; --check compares the files there with a fresh generation.
"""
import argparse
import collections
import itertools
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_files  # noqa: E402
import board_spec  # noqa: E402
import target  # noqa: E402
from silmalib import conf  # noqa: E402

CHIP_COLUMNS = ('fn_reg', 'level_reg', 'pin', 'reset', 'job', 'kind', 'fn')
OUTPUTS = ('out', 'od')
DRIVEN = ('out', 'od', 'in', 'alt')      # the firmware writes the function register
PORT_NAMES = {'out': 'PUSH_PULL', 'od': 'OPEN_DRAIN', 'in': 'INPUT'}
KINDS = {'push-pull': 'out', 'open drain': 'od', 'input': 'in', 'analog': 'alt'}
ADC_NAMES = ('SAR_ADC', 'KEY_ADC')       # the function of a line of the key converter in the two register tables
FORM = {'fn_reg': r'0x10[0-9A-F]{2}', 'level_reg': r'0xFE[0-9A-F]{2}|SFR 0x[89A-F][08]\.[0-7]|-', 'job': r'[a-z][a-z0-9_]*|-',
        'kind': r'alt|keep|reg|-', 'fn': r'0x[0-9A-F]{2}|-'}
# the use of a pin in a board file -> its role in the names of the sources
USES = {'usb-c power out': 'vbus_sw', 'hdmi hot plug': 'hdmi_hpd', 'hdmi hot plug 2': 'hdmi_hpd2', 'flash write protect': 'flash_protect', 'backlight enable': 'bl_en',
        'panel supply': 'panel_vcc', 'amplifier mute': 'amp_mute', 'led 1': 'led1', 'led 2': 'led2', 'hdmi 5 V detect': 'hdmi_5v',
        'display supply': 'ga_supply', 'backlight dimming': 'bl_pwm', 'buttons': 'keys', 'buttons 2': 'keys2', 'cec line': 'cec'}
SAFE_IS = ('protect', 'mute')            # the level these words name is the safe one; of 'on' and 'show' it is the other
SUPPLY, LIGHT = 'panel supply', 'backlight enable'
LEDS = ('led 1', 'led 2')
DIMMING, OPTION = 'backlight dimming', 'with option '
READ_BACK = ('hdmi_5v', 'hdmi_hpd', 'flash_protect', 'panel_vcc', 'bl_en', 'amp_mute', 'vbus_sw')     # gpio_pin_levels()
PORT_READS = {0xB0: 0xFFE3}            # port of the SFR space: where its pins are read (spec/chip/<chip>/regs.tsv, SYS_PIN_PORT3)
ORDERS = ('levels first', 'pin by pin')
READS = ('pins', 'latches')
# the routing registers of the link to the panel, the same names in both chips: the field for lane 0, 1, 2, 3 of the panel
LANE_FIELDS = (('LANESEL10', 'SEL_L0'), ('LANESEL10', 'SEL'), ('LANESEL32', 'SEL_L2'), ('LANESEL32', 'SEL'))
DDC_CHANNEL = '1'                        # ip/ddc, ip/dbgslave: the first connector is on DDC1 (a first image goes round the channels)
DDC_SECOND = '3'                         # ip/ddc/ddc_second.c: the list of timings of the second one is on DDC3
HPD_SECOND = 'hdmi hot plug 2'
# what the analog input's driver can do so far: line of [vga], the only value, why no other
VGA_LINES = (('syncs', 'separate', 'the driver knows H and V sync on their own two pins only'),
             ('timing list', 'chip', 'the image answers for the list of timings itself; a memory chip on the same two wires would answer as well'))
INT_LINES = ('quiet', 'held low')        # what the file says of the external lines INT0 and INT1 of the chip
PNSWAP = {'normal': 'EDPTX_PNSWAP_SWAP_NONE', 'swapped': 'EDPTX_PNSWAP_SWAP_ALL'}

# fn_reg, fn, safe, level_step, fn_step: numbers or None; level: ('reg', address), ('sfr', address, bit) or None;
# active: 0, 1 or None (no level, or a pin that is only held); reset: the text of the chip's table; use, words: of the board's
# file. Of a pin with a fixed job in the chip use is None
Pin = collections.namedtuple('Pin', 'fn_reg level pin reset role kind fn active safe level_step fn_step use words')
Setup = collections.namedtuple('Setup', 'first restart start order read')


class SpecError(Exception):
    pass


def rows_of(lines, exact=True):
    """the rows of a table as dicts; a quote is a letter like any other, lines that start with # are comments; exact: every row
    has a cell for every column of the header"""
    cells = [ln.rstrip('\n').split('\t') for ln in lines if not ln.startswith('#')]
    for n, row in enumerate(cells):
        if exact and len(row) != len(cells[0]):
            raise SpecError('row %d (%s) has %d columns, the header %d' % (n, row[0], len(row), len(cells[0])))
    return [dict(zip(cells[0], row)) for row in cells[1:]]


def c_name(key, name=''):
    """the name of a register or field in the generated headers of the chip (tools/gen_regs.py); name: the
    functional name of the register"""
    if name:
        key = '.'.join([name] + key.split('.')[2:][-1:])
    return re.sub(r'\W', '_', key).upper()


def chip_values(root, chip):
    """-> ({pin function register: {code: name}}, {level register: name of its level field}, {register: name}) of the
    chip's register table"""
    with open(os.path.join(root, 'spec', 'chip', chip, 'regs.tsv'), encoding='utf-8') as f:
        rows = [r for r in rows_of(f, exact=False) if re.fullmatch(r'0x[0-9A-F]{4}', r['addr']) and not r['port'] and
                r['page'] in ('10', 'MCU')]
    functional = {r['addr']: r['name'] for r in rows if r['name']}      # it may stand on one row of the register only
    codes, levels, names = collections.defaultdict(dict), {}, {}
    for r in rows:
        a, name = int(r['addr'], 16), functional.get(r['addr'], '')
        names[a] = c_name('.'.join(r['key'].split('.')[:2]), name)
        if r['page'] == '10' and r['field'] == 'fn':
            for item in filter(None, r['values'].split(';')):
                value, code = item.split('=')
                codes[a][int(code, 0)] = value
        elif r['page'] == 'MCU' and r['values'] == 'LOW=0;HIGH=1':
            levels[a] = c_name(r['key'], name)
    return codes, levels, names


def link_names(root, chip):
    """the names of the values that the chip's register table has for its link to the panel"""
    with open(os.path.join(root, 'spec', 'chip', chip, 'regs.tsv'), encoding='utf-8') as f:
        rows = [r for r in rows_of(f, exact=False) if r['name'].startswith('EDPTX_') and '=' in r['values']]
    return {'%s_%s_%s' % (r['name'], c_name(r['field']), v.split('=')[0]) for r in rows for v in r['values'].split(';')}


def chip_pins(root, chip):
    """the rows of spec/chip/<chip>/pins.tsv as [Pin]: a pin with a fixed job has a role, the others have none"""
    rel = 'spec/chip/%s/pins.tsv' % chip
    with open(os.path.join(root, rel), encoding='utf-8') as f:
        rows = rows_of(f)
    if not rows or tuple(rows[0])[:len(CHIP_COLUMNS)] != CHIP_COLUMNS:
        raise SpecError('%s: the first columns are not %s' % (rel, ' '.join(CHIP_COLUMNS)))
    pins = []
    for r in rows:
        where = '%s: %s' % (rel, r['fn_reg'])
        for c, form in FORM.items():
            if not re.fullmatch(form, r[c]):
                raise SpecError('%s: %s = %r' % (where, c, r[c]))
        if (r['job'] == '-') != (r['kind'] in ('-', 'reg')) or (r['fn'] == '-') != (r['kind'] != 'alt'):
            raise SpecError('%s: a job, its kind and its function code go together' % where)
        level = None
        if r['level_reg'].startswith('SFR'):
            level = ('sfr', int(r['level_reg'][4:8], 16), int(r['level_reg'][-1]))
        elif r['level_reg'] != '-':
            level = ('reg', int(r['level_reg'], 16))
        p = Pin(int(r['fn_reg'], 16), level, r['pin'], r['reset'], None if r['job'] == '-' else r['job'], r['kind'],
                None if r['fn'] == '-' else int(r['fn'], 16), None, None, None, None, None, ())
        if pins and p.fn_reg <= pins[-1].fn_reg:
            raise SpecError('%s: the rows are not in the order of the registers' % where)
        pins.append(p)
    return pins


def setup_of(root, chip):
    """the rules of the chip for the start: uses made safe by the first instruction, in the reset entry, in the safe set-up"""
    rows, rel = board_spec.boot(root, chip), 'spec/chip/%s/boot.tsv' % chip
    out = []
    for key in ('pins_first', 'pins_restart', 'pins_start', 'pins_order', 'pins_read'):
        if key not in rows:
            raise SpecError('%s: the row %s is missing' % (rel, key))
        out.append(rows[key])
    uses = [None if v == 'all' else [] if v == 'none' else v.split(';') for v in out[:3]]
    for v in uses:
        for use in v or ():
            if use not in USES:
                raise SpecError('%s: %s is no use of a pin (USES of tools/gen_board.py)' % (rel, use))
    if uses[0] is None or uses[1] is None or len(uses[0]) > 1 or out[3] not in ORDERS or out[4] not in READS:
        raise SpecError('%s: pins_first is one use or none, pins_restart a list or none, pins_order one of %s, pins_read one of %s' % (
            rel, ' / '.join(ORDERS), ' / '.join(READS)))
    return Setup(*uses, *out[3:])


def role_of(use):
    return USES.get(use) or use.replace(' ', '_')


def _pwm_names(name, mode, names):
    """the functions of a pin that are this dimming output: the plain name drives it both ways, a longer one (PWM5_..) only low.
    The chip has both on most pins, so the board's file says which one"""
    return [n for n in names if (n == name if mode == 'push-pull' else n.startswith(name + '_'))]


def _placed(use, line, chip, codes, levels, where):
    """the pin of one line of [pins] on the chip"""
    def bad(why):
        raise SpecError('%s: %s: %s' % (where, use, why))
    if use.startswith('with picture '):
        bad('no image switches such a pin yet')
    c = conf.pin(line)
    name = c['pin'][4:] if c['pin'].startswith('pin ') else c['pin']
    at = [p for p in chip if p.pin == name]
    if len(at) != 1:
        bad('the chip has no %s' % c['pin'])
    p = at[0]
    if p.role or p.kind == 'reg':
        bad('%s has a fixed job in the chip (%s)' % (c['pin'], p.role))
    pwm = [w for w in c['extra'] if w.startswith('pwm ')]
    kind = 'alt' if pwm else KINDS[c['mode']]
    want = _pwm_names(pwm[0].upper().replace(' ', ''), c['mode'], codes.get(p.fn_reg, {}).values()) if pwm else ADC_NAMES if c['mode'] == 'analog' else (PORT_NAMES[kind],)
    fn = [code for code, n in codes.get(p.fn_reg, {}).items() if n in want]
    if len(fn) != 1:
        bad('the register table of the chip has no function %s for %s' % (' / '.join(want or [pwm[0].upper().replace(' ', '')]), c['pin']))
    if any(w.startswith(OPTION) for w in c['extra']) and use != DIMMING:
        bad('with option: an image follows an option of the board for "%s" only' % DIMMING)
    active = safe = None
    if kind in OUTPUTS:
        if p.level is None or (p.level[0] == 'reg' and p.level[1] not in levels):
            bad('the tables of the chip have no level register for %s' % c['pin'])
        held = [w for w in c['extra'] if w in ('released', 'low', 'high')]
        if held:
            safe = 0 if held[0] == 'low' else 1
        else:
            active = 1 if c['level'] == 'high' else 0
            safe = active if c['word'] in SAFE_IS else 1 - active
    return p._replace(role=role_of(use), kind=kind, fn=fn[0], active=active, safe=safe, use=use, words=tuple(c['extra']))


def _steps(pins, setup):
    """the places of the safe set-up: [(what, pin)]. A level comes before its function, the backlight's enable before the supply. A pin
    that only some copies of the board use (with option) keeps its state after a reset"""
    todo = [p for p in pins if (setup.start is None or p.use in setup.start) and not any(w.startswith(OPTION) for w in p.words)]
    todo.sort(key=lambda p: p.use not in setup.first)
    uses = [p.use for p in todo]
    if LIGHT in uses and SUPPLY in uses and uses.index(LIGHT) > uses.index(SUPPLY):
        todo.insert(uses.index(SUPPLY), todo.pop(uses.index(LIGHT)))
    if setup.order == 'levels first':
        return [('level_step', p) for p in todo if p.kind in OUTPUTS] + [('fn_step', p) for p in sorted(todo, key=lambda p: p.fn_reg)]
    # pin by pin; the LEDs are one group: both dark before the first of them becomes an output
    groups = [list(g) for _, g in itertools.groupby(todo, key=lambda p: 'leds' if p.use in LEDS else p.use)]
    return [(what, p) for g in groups for what in ('level_step', 'fn_step') for p in g if what == 'fn_step' or p.kind in OUTPUTS]


def load(root, board):
    """the checked pins of the board's chip, in the order of the registers: those of the board's file and the fixed ones"""
    rel = 'hw/boards/%s.conf' % board
    try:
        c = conf.read(os.path.join(root, rel), 'board', rel)
        wrong = conf.problems(c)
        if wrong:
            raise conf.ConfError(rel, *wrong[0])
    except conf.ConfError as e:
        raise SpecError(str(e)) from None
    chip = target.chip_of(root, board)
    pins, setup = chip_pins(root, chip), setup_of(root, chip)
    codes, levels = chip_values(root, chip)[:2]
    mine = [_placed(use, v.raw, pins, codes, levels, '%s line %d' % (rel, v.line)) for use, v in c.sections['pins'].items()]
    taken = {}
    for p in mine:
        if p.fn_reg in taken:
            raise SpecError('%s: pin %s has two uses: %s, %s' % (rel, p.pin, taken[p.fn_reg], p.use))
        taken[p.fn_reg] = p.use
    place = {(p.fn_reg, what): n for n, (what, p) in enumerate(_steps(mine, setup), 1)}
    byreg = {p.fn_reg: p._replace(level_step=place.get((p.fn_reg, 'level_step')), fn_step=place.get((p.fn_reg, 'fn_step'))) for p in mine}
    out = [byreg.get(p.fn_reg, p) for p in pins]
    for p in out:
        if p.fn is not None and p.use is None and p.fn not in codes.get(p.fn_reg, {}):
            raise SpecError('spec/chip/%s/pins.tsv: 0x%04X: the register table has no function 0x%02X' % (chip, p.fn_reg, p.fn))
        if p.kind in OUTPUTS and p.level_step is None and p.reset != '0x00':
            raise SpecError('%s: %s: the safe set-up leaves pin %s alone, and it is no input after a reset' % (rel, p.use, p.pin))
    return out


def safe_writes(pins):
    """the writes of the safe set-up in order: [(step, 'level' or 'fn', Pin)]"""
    out = [(p.level_step, 'level', p) for p in pins if p.level_step is not None]
    out += [(p.fn_step, 'fn', p) for p in pins if p.fn_step is not None]
    return sorted(out, key=lambda w: w[0])


def _wiring(root, board):
    """the lines of [hdmi] as numbers"""
    c = conf.read(os.path.join(root, 'hw', 'boards', board + '.conf'), 'board')
    port, br, pn, ddc = (c.get('hdmi', k) for k in ('receiver port', 'swap blue-red', 'swap polarity', 'ddc channel'))
    if ddc != DDC_CHANNEL:
        raise SpecError('hw/boards/%s.conf: ddc channel = %s: every image serves the timing list, the settings bus and the debug access on '
                        'channel %s of the chip' % (board, ddc or 'not there', DDC_CHANNEL))
    return int(port), int(br == 'yes'), int(pn == 'yes')


def second_hdmi(root, board):
    """(receiver port, 1 = blue and red swapped, 1 = P and N swapped) of the second HDMI connector an image can offer to a source, or None"""
    rel = 'hw/boards/%s.conf' % board
    c = conf.read(os.path.join(root, rel), 'board', rel)
    parts = {'[inputs] hdmi 2': c.get('inputs', 'hdmi 2') is not None, '[hdmi 2]': 'hdmi 2' in c.sections, '[pins] ' + HPD_SECOND: c.get('pins', HPD_SECOND) is not None}
    if not any(parts.values()):
        return None
    if not all(parts.values()):
        raise SpecError('%s: a second HDMI connector needs %s; not there: %s' % (rel, ', '.join(parts), ', '.join(k for k, v in parts.items() if not v)))
    if c.get('hdmi 2', 'ddc channel') != DDC_SECOND:
        raise SpecError('%s: [hdmi 2] ddc channel = %s: an image serves the list of timings of the second connector on channel %s of the chip' % (
            rel, c.get('hdmi 2', 'ddc channel') or 'not there', DDC_SECOND))
    port, br, pn = (c.get('hdmi 2', k) for k in ('receiver port', 'swap blue-red', 'swap polarity'))
    if not port.isdigit() or port == c.get('hdmi', 'receiver port'):
        raise SpecError('%s: [hdmi 2] receiver port = %s: the second connector needs a port of its own' % (rel, port))
    return int(port), int(br == 'yes'), int(pn == 'yes')


def _lanes(root, board, chip_names):
    """[(macro, value name or names)] of the lanes to the panel: the values that the register table of the chip has a name for"""
    rel = 'hw/boards/%s.conf' % board
    c = conf.read(os.path.join(root, rel), 'board', rel)
    order, turned = c.get('panel port', 'lane order').split(), c.get('panel port', 'lane polarity')
    if len(order) != len(LANE_FIELDS) or not all(x.isdigit() for x in order):
        raise SpecError('%s: lane order = %s: the link code of the chips runs four lanes' % (rel, ' '.join(order)))
    if turned not in PNSWAP:
        raise SpecError('%s: lane polarity = %s: an image needs it' % (rel, turned))
    out = {'PNSWAP': [('lane polarity = ' + turned, PNSWAP[turned])]}
    for lane, (reg, field) in reversed(list(enumerate(LANE_FIELDS))):
        out.setdefault(reg, []).append(('lane order: lane %s of the chip behind lane %d of the panel' % (order[lane], lane),
                                        'EDPTX_%s_%s_LANE%s' % (reg, field, order[lane])))
    for line, name in (x for y in out.values() for x in y):
        if name not in chip_names:
            raise SpecError('%s: %s: the register table of the chip has no value %s yet' % (rel, line, name))
    return [('BOARD_EDP_' + reg, ' | '.join(name for _, name in names)) for reg, names in out.items()]


def _macro(name, why, writes):
    """a macro of the writes, one expression"""
    out = ['', '/* %s */' % why]
    if not writes:
        return out + ['#define %s() ((void)0)' % name]
    return out + ['#define %s() %s' % (name, '(%s)' % ', '.join(writes))]


def _write(step):
    _, what, p = step
    n = 'BOARD_PIN_%s' % p.role.upper()
    if what == 'fn':
        return 'reg_wr(%s_FN_REG, %s_FN)' % (n, n)
    return ('%s_BIT = %s_SAFE' if p.level[0] == 'sfr' else 'reg_wr(%s_REG, %s_SAFE)') % (n, n)


def render(pins, setup, board, chip_names):
    codes, levels, regs = chip_names
    out = ['/* SPDX-License-Identifier: GPL-2.0-or-later */',
           '/* Copyright (C) 2026 The Silma authors */',
           '/*',
           ' * Generated by tools/gen_board.py from hw/boards/%s.conf:' % board,
           ' * do not edit. The pins the firmware sets, by their role: function register and code, and of a',
           ' * port pin the level register (or the port bit of the SFR space) with its mask and the levels for on, off and safe;',
           ' * and the writes of the safe set-up. A user includes chip_fields.h (chip_sfr.h for a port bit) and hal/reg.h',
           ' * first. The LEDs as the menu sees them and the HDMI wiring: board_wiring.h.',
           ' */',
           '#ifndef BOARD_GEN_H',
           '#define BOARD_GEN_H']
    for p in pins:
        if p.kind not in DRIVEN:
            continue
        n = 'BOARD_PIN_%s' % p.role.upper()
        out += ['', '/* pin %s */' % p.pin]
        fn = regs[p.fn_reg]
        out += ['#define %s_FN_REG %s_REG' % (n, fn), '#define %s_FN %s_FN_%s' % (n, fn, codes[p.fn_reg][p.fn])]
        # what else the code writes there: an input again, the PWM of a dimmed LED
        more = ['INPUT'] if p.use and p.kind != 'in' else []
        more += [x for x in codes[p.fn_reg].values() if p.use in LEDS and re.fullmatch(r'PWM\d', x)]
        out += ['#define %s_FN_%s %s_FN_%s' % (n, x, fn, x) for x in more if x in codes[p.fn_reg].values()]
        if p.kind == 'alt' or p.level is None:
            continue
        if p.level[0] == 'reg':
            field = levels[p.level[1]]
            out += ['#define %s_REG %s_REG' % (n, regs[p.level[1]]), '#define %s_MASK %s_MASK' % (n, field)]
            names = [field + x for x in ('_LOW', '_HIGH')]
        else:
            out.append('#define %s_BIT P%d_%d' % (n, (p.level[1] - 0x80) >> 4, p.level[2]))
            if p.level[1] in PORT_READS:         # the XDATA register that gives the levels of the whole port
                out += ['#define %s_PORT_REG %s_REG' % (n, regs[PORT_READS[p.level[1]]]), '#define %s_PORT_MASK 0x%02Xu' % (n, 1 << p.level[2])]
            names = ['0', '1']
        if p.active in (0, 1):
            out += ['#define %s_ON %s' % (n, names[p.active]), '#define %s_OFF %s' % (n, names[1 - p.active])]
        if p.safe is not None:
            out.append('#define %s_SAFE %s' % (n, names[p.safe]))
    steps = safe_writes(pins)
    if setup.order == 'levels first':
        lead = [s for s in steps[:1] if s[2].use in setup.first]
        rest = steps[len(lead):]
        out += _macro('BOARD_PINS_LEVEL_FIRST', 'safe set-up: the level that comes before anything else', [_write(s) for s in lead])
        out += _macro('BOARD_PINS_LEVELS', 'safe set-up: the other levels', [_write(s) for s in rest if s[1] == 'level'])
        out += _macro('BOARD_PINS_FUNCTIONS', 'safe set-up: the functions, after the levels', [_write(s) for s in rest if s[1] == 'fn'])
    else:
        out += _macro('BOARD_PINS_SAFE', 'safe set-up: pin by pin, the level before the function', [_write(s) for s in steps])
    # what the status block reads and what a power group writes again: one name each, also on a board without such a pin
    has = {p.role: p for p in pins if p.kind in DRIVEN and p.kind != 'alt' and p.level is not None}
    out += ['', '/* the level at a pin, 0 = low; a pin the board does not have reads as low */']
    for role in READ_BACK:
        n = 'BOARD_PIN_%s' % role.upper()
        sfr = role in has and has[role].level[0] == 'sfr'
        how = '0u' if role not in has or (sfr and has[role].level[1] not in PORT_READS) else \
            '(reg_rd(%s_PORT_REG) & %s_PORT_MASK)' % (n, n) if sfr else 'reg_ftest(%s)' % n
        if sfr:                                 # apart, or the formatter lines all of them up with the long one
            out.append('')
        out.append('#define BOARD_LEVEL_%s() %s' % (role.upper(), how))
    held = [(0, 'level', p) for p in pins if p.use and p.use.startswith('hold ') and p.safe is not None]
    out += _macro('BOARD_PINS_HELD', 'the pins the board only holds: their level once more', [_write(s) for s in held])
    out += ['', '#endif /* BOARD_GEN_H */', '']
    return '\n'.join(out)


def _int_lines(root, board):
    """the macro BOARD_EXT_INT_LINES; a first image leaves the lines on whatever the file says"""
    c, rel = _conf(root, board)
    how = c.get('board', 'interrupt lines')
    out = ['', '/*', ' * the external lines INT0 and INT1 of the chip: 1 = left on, 0 = off, because something on the board',
           ' * holds them low, and with a line on its handler never lets the main loop run. A first image has them',
           ' * on and looks for itself (loader/first_int1.c)', ' */']
    if how == 'quiet':
        return out + ['#define BOARD_EXT_INT_LINES 1u']
    if how == 'held low':
        rest = ['#define BOARD_EXT_INT_LINES 0u']
    elif how in conf.UNKNOWN and c.get('board', 'status') != 'works':
        rest = ['#error "interrupt lines of the board file: an image needs quiet or held low"']
    else:
        raise SpecError('%s: interrupt lines = %s: an image needs one of %s' % (rel, how or 'not there', ', '.join(INT_LINES)))
    return out + ['#ifdef SILMA_FIRST', '#define BOARD_EXT_INT_LINES 1u', '#else'] + rest + ['#endif']


def render_wiring(root, pins, board):
    wiring, lanes = _wiring(root, board), _lanes(root, board, link_names(root, target.chip_of(root, board)))
    second = second_hdmi(root, board)
    out = ['/* SPDX-License-Identifier: GPL-2.0-or-later */',
           '/* Copyright (C) 2026 The Silma authors */',
           '/*',
           ' * Generated by tools/gen_board.py from hw/boards/%s.conf:' % board,
           ' * do not edit. What the services and the receiver know of the board without',
           ' * its pins (board_gen.h): the LEDs, the wiring of the HDMI connector and of the lanes to the panel,',
           ' * the interrupt inputs. board.h includes it.',
           ' */',
           '#ifndef BOARD_WIRING_H',
           '#define BOARD_WIRING_H']
    leds = {p.role: p.words for p in pins if p.role in ('led1', 'led2')}
    out += ['', '/* LEDs of the board; which LED a colour choice (svc/svc.h enum led_colour) lights */', '#define BOARD_LEDS %du' % len(leds)]
    for role in ('led1', 'led2'):
        colour = [w.upper() for w in leds.get(role, ()) if w in LED_COLOURS]
        if len(leds) == 2 and len(colour) == 1:
            rule = '((c) == LED_COL_%s || (c) == LED_COL_BOTH)' % colour[0]
        else:                                   # the only LED shows every choice but Off
            rule = '((c) != LED_COL_OFF)' if role in leds else '((void)(c), false)'
        out.append('#define BOARD_%s_FOR(c) %s' % (role.upper(), rule))
    out += ['', '/* the HDMI connector: port of the receiver; 1 = blue and red swapped, P and N swapped */',
            '#define BOARD_HDMI_PORT %du' % wiring[0], '#define BOARD_HDMI_SWAP_BR %du' % wiring[1],
            '#define BOARD_HDMI_SWAP_PN %du' % wiring[2],
            '', '/* 1 = the board has a second HDMI connector: list of timings on DDC3 (ip/ddc/ddc_second.c), own hot plug */',
            '#define BOARD_HDMI2 %d' % (second is not None)]
    if second:
        out += ['#define BOARD_HDMI2_PORT %du' % second[0], '#define BOARD_HDMI2_SWAP_BR %du' % second[1], '#define BOARD_HDMI2_SWAP_PN %du' % second[2]]
    out += ['', '/* the lanes to the panel: P and N swapped or not, the lane of the chip behind each of them */']
    out += ['#define %s %s' % (name, '(%s)' % value if '|' in value else value) for name, value in lanes]
    out += _int_lines(root, board) + ['', '#endif /* BOARD_WIRING_H */', '']
    return '\n'.join(out)


def vga_port(root, board):
    """True: the file of the board describes an analog input that the driver (ip/vga/) can use"""
    rel = 'hw/boards/%s.conf' % board
    c = conf.read(os.path.join(root, rel), 'board', rel)
    if c.get('inputs', 'vga') is None and 'vga' not in c.sections:
        return False
    for key, only, why in VGA_LINES:
        got = c.get('vga', key)
        if c.get('inputs', 'vga') is None or got != only:
            raise SpecError('%s: [inputs] vga and [vga] %s = %s: %s' % (rel, key, got or 'not there', why))
    return True


def render_vga(board):
    return '\n'.join([
        '/* SPDX-License-Identifier: GPL-2.0-or-later */',
        '/* Copyright (C) 2026 The Silma authors */',
        '/*',
        ' * Generated by tools/gen_board.py from hw/boards/%s.conf:' % board,
        ' * do not edit. The analog (VGA) input of the board, for an image with VGA=1.',
        ' */',
        '#ifndef BOARD_VGA_CFG_H',
        '#define BOARD_VGA_CFG_H',
        '',
        '/* 1 = the board has an analog input: red, green and blue in this order, H and V sync apart */',
        '#define BOARD_VGA_PORT 1',
        '',
        '#endif /* BOARD_VGA_CFG_H */', ''])


ASM_HEAD = ['; SPDX-License-Identifier: GPL-2.0-or-later', '; Copyright (C) 2026 The Silma authors', ';']
LED_COLOURS = ('red', 'green')           # the colours a choice of the menu can name (enum led_colour)
NO_SNAP = (0xD76A, 0xD76B, 0xD76C)       # the record of kernel/crt0.s itself: named where a board has no pin to keep


def early(pins, setup):
    """[(what, pin)] of the reset entry: (level of the first instruction, its function), (levels, then functions of the rest)"""
    by = {p.use: p for p in pins if p.use}
    first = [('level', by[u]) for u in setup.first if u in by] + [('fn', by[u]) for u in setup.first if u in by]
    late = [by[u] for u in setup.restart if u in by]
    return first, [('level', p) for p in late] + [('fn', p) for p in late]


def _asm_write(what, p):
    """one write of the reset entry: (lines of assembler, its bytes)"""
    v = p.fn if what == 'fn' else p.safe
    if what == 'level' and p.level[0] == 'sfr':
        bit = p.level[1] + p.level[2]
        return ['\t%s\t0x%02X' % ('setb' if v else 'clr', bit)], bytes((0xD2 if v else 0xC2, bit))
    reg = p.fn_reg if what == 'fn' else p.level[1]
    load = ('\tmov\ta,#0x%02X' % v, bytes((0x74, v))) if v else ('\tclr\ta', b'\xE4')
    return ['\tmov\tdptr,#0x%04X' % reg, load[0], '\tmovx\t@dptr,a'], bytes((0x90, reg >> 8, reg & 0xFF)) + load[1] + b'\xF0'


def crt0_bytes(pins, setup):
    """the bytes of board_pins_first and of board_pins_mapped"""
    first, _ = early(pins, setup)
    return tuple(b''.join(_asm_write(w, p)[1] for w, p in first if w == what) for what in ('level', 'fn'))


def render_asm(pins, setup, board):
    first, late = early(pins, setup)
    by = {p.use: p for p in pins if p.use}

    def block(name, why, writes):
        out = ['', '; ' + why, '\t.macro\t' + name]
        for what, p in writes:
            state = 'its level %d' % p.safe if what == 'level' else 'its function 0x%02X' % p.fn
            out += ['\t; %s, pin %s: %s' % (p.use, p.pin, state)] + _asm_write(what, p)[0]
        return out + ['\t.endm']

    out = ASM_HEAD + [
           '; Generated by tools/gen_board.py from hw/boards/%s.conf: do not edit.' % board,
           '; The pins of the reset entry; kernel/crt0.s and loader/ldr_crt0.s include this file by its',
           '; plain name.',
           '; Every level is the safe one, and a level comes before its function: a restart by the',
           '; programmer keeps the pins of a running image.',
           '; A macro uses A and DPTR only. A board without a pin for a macro has an empty one.']
    out += block('board_pins_first', 'the first instruction after a reset', [w for w in first if w[0] == 'level'])
    out += block('board_pins_mapped', 'as soon as the scaler pages are mapped', [w for w in first if w[0] == 'fn'])
    out += block('board_pins_safe', 'the pins with a load behind them', late)
    snap = NO_SNAP
    if SUPPLY in setup.restart and LIGHT in setup.restart and SUPPLY in by and LIGHT in by and by[SUPPLY].level[0] == 'reg':
        snap = (by[SUPPLY].level[1], by[SUPPLY].fn_reg, by[LIGHT].fn_reg)
    out += ['', '; what kernel/crt0.s keeps of the pins as the reset left them: level and function of the',
            '; panel supply, function of the backlight enable. BOARD_SNAP = 0: nothing, and nothing reads',
            '; the three addresses',
            '\tBOARD_SNAP\t= 0x%02X' % (snap != NO_SNAP)]
    out += ['\tBOARD_SNAP_%s\t= 0x%04X' % x for x in zip('ABC', snap)]
    return '\n'.join(out) + '\n'


def render_bl(pins, board):
    p = next((p for p in pins if p.use == LIGHT), None)
    if p is None or p.level[0] != 'reg' or p.active is None:
        raise SpecError('hw/boards/%s.conf: the backlight needs a "%s" line, on a pin with a level register' % (board, LIGHT))
    return '\n'.join(ASM_HEAD + [
        '; Generated by tools/gen_board.py from hw/boards/%s.conf: do not edit.' % board,
        '; The backlight enable (pin %s) for the software PWM in the Timer1 handler' % p.pin,
        '; (kernel/isr_timer1.s): its level register and the levels for on and off.', '\tBOARD_BL_PIN\t= 0x%04X' % p.level[1], '\tBOARD_BL_ON\t= 0x%02X' % p.active,
        '\tBOARD_BL_OFF\t= 0x%02X' % (1 - p.active)]) + '\n'


def render_first(pins, setup, chip, board):
    """the rows of tools/gates/gate_first.py for the pins of the board: those of the reset entry (kernel/crt0.s), and the hot plug, which
    a first image drives itself when the safe set-up of the chip leaves it alone (gpio_hotplug_show() of chip/<chip>/board_pins.h)"""
    first, late = early(pins, setup)
    hpd = [p for p in pins if p.use == 'hdmi hot plug' and p.fn_step is None]
    out = []
    for why, writes in (('reset entry', [(w, p, p.safe) for w, p in first + late]),
                        ('the source sees a display', [(w, p, p.active) for p in hpd for w in ('level', 'fn')])):
        for what, p, level in writes:
            if what == 'fn':
                target_, value = 'P10:0x%04X' % p.fn_reg, '%02X' % p.fn
            elif p.level[0] == 'sfr':
                target_, value = 'SFR:0x%02X' % (p.level[1] + p.level[2]), 'setb' if level else 'clr'
            else:
                target_, value = 'MCU:0x%04X' % p.level[1], '%02X' % level
            out.append('\t'.join((chip, target_, value, '%s, pin %s: its %s, %s' % (p.use, p.pin, 'function' if what == 'fn' else 'level', why))))
    return '\n'.join(['# Generated by tools/gen_board.py from hw/boards/%s.conf: do not edit.' % board,
                      '# The pins a first image of this board writes, on top of spec/first/writes.tsv (tools/gates/gate_first.py has the columns)',
                      'chip\ttarget\tvalues\treason'] + out) + '\n'


PWM_PERIOD = 4096                        # hal/pwm.h: a 12-bit duty
PWM_DIV_MAX = 4096                       # hal/pwm.h PWM_DIV2_MAX + 1: the second divider divides by 1 to 4096


def _conf(root, board):
    rel = 'hw/boards/%s.conf' % board
    return conf.read(os.path.join(root, rel), 'board', rel), rel


def dimming(root, pins, board, codes):
    """(channel, reversed, divider, counts of the shortest pulse, pin, frequency text, pulse text) of the chip's dimming output; the
    reason as a text when the file does not say them all"""
    c, rel = _conf(root, board)
    if 'backlight dimming' not in c.sections:
        if 'backlight dimming' in c.sections['pins'] and c.get('board', 'status') == 'works':
            raise SpecError('%s: a board that dims by an output of the chip needs the part [backlight dimming]' % rel)
        return 'the file has no part [backlight dimming]'
    p = next((p for p in pins if p.role == 'bl_pwm'), None)
    if p is None:
        raise SpecError('%s: [backlight dimming] needs a pin with the chip\'s dimming output: a line "backlight dimming" in [pins]' % rel)
    m = re.match(r'PWM(\d)', codes[p.fn_reg][p.fn])
    freq, pulse = (c.get('backlight dimming', k) for k in ('frequency', 'shortest pulse'))
    if m is None:
        raise SpecError('%s: backlight dimming: the function of pin %s is no dimming output' % (rel, p.pin))
    if not (c.known('backlight dimming', 'frequency') and c.known('backlight dimming', 'shortest pulse')):
        return 'frequency or shortest pulse of [backlight dimming] is not known'
    xtal = conf.qty(c.get('board', 'crystal'), 'MHz') * 1e6
    div = int(xtal / (PWM_PERIOD * conf.qty(freq, 'Hz')) + 0.5)
    if not 1 <= div <= PWM_DIV_MAX:
        raise SpecError('%s: frequency = %s: the dimming output gives %.1f Hz to %.0f Hz from this crystal' % (
            rel, freq, xtal / PWM_PERIOD / PWM_DIV_MAX, xtal / PWM_PERIOD))
    real = xtal / (PWM_PERIOD * div)
    if abs(real - conf.qty(freq, 'Hz')) > real / 100:
        raise SpecError('%s: frequency = %s: the nearest one the output makes is %.0f Hz; write that' % (rel, freq, real))
    counts = int(conf.qty(pulse, 'us') * 1e-6 * real * PWM_PERIOD + 0.5)
    if not 0 < counts < PWM_PERIOD:
        raise SpecError('%s: shortest pulse = %s: longer than a period of %.0f Hz, or nothing' % (rel, pulse, real))
    return int(m.group(1)), 'reversed' in p.words, div, counts, p.pin, freq, pulse


def render_bl_pwm(root, pins, board, codes):
    d = dimming(root, pins, board, codes)
    if isinstance(d, str):                       # a first image includes the file and dims nothing
        body = ['/* %s */' % d, '#if defined(SILMA_BL_HW) && SILMA_BL_HW',
                '#error "an image that dims by an output of the chip needs [backlight dimming] in the file of the board"', '#endif']
    else:
        ch, turned, div, counts, pin, freq, pulse = d
        body = [
            '/* pwm %d on pin %s, and the two channels that share its registers (hal/pwm.h) */' % (ch, re.sub('^pin ', '', pin)),
            '#define BOARD_BL_PWM_CH PWM%d' % ch,
            '#define BOARD_BL_PWM_PAIR PWM%d%d' % (ch & ~1, ch | 1),
            '#define BOARD_BL_PWM_PLAIN() pwm%d_plain()' % ch,
            '/* the pin during the dark part of a period */',
            '#define BOARD_BL_PWM_DARK() pwm_level_%s(BOARD_BL_PWM_CH)' % ('high' if turned else 'low'),
            '/* frequency = %s: the crystal / %d / %d */' % (freq, div, PWM_PERIOD),
            '#define BOARD_BL_PWM_DIV2 %du' % (div - 1),
            '/* shortest pulse = %s: %d of %d counts */' % (pulse, counts, PWM_PERIOD),
            '#define BOARD_BL_PWM_ON_MIN %du' % counts]
    return '\n'.join([
        '/* SPDX-License-Identifier: GPL-2.0-or-later */',
        '/* Copyright (C) 2026 The Silma authors */',
        '/*',
        ' * Generated by tools/gen_board.py from hw/boards/%s.conf:' % board,
        ' * do not edit. The backlight on a dimming output of the chip, for hal/bl_hw.c;',
        ' * why the board has these numbers: spec/backlight.md "Hardware PWM".',
        ' */',
        '#ifndef BOARD_BL_PWM_CFG_H',
        '#define BOARD_BL_PWM_CFG_H',
        ''] + body + ['', '#endif /* BOARD_BL_PWM_CFG_H */', ''])


def render_board_h(board):
    """no line of it is one board's: the names of the files a board folder has"""
    return '\n'.join([
        '/* SPDX-License-Identifier: GPL-2.0-or-later */',
        '/* Copyright (C) 2026 The Silma authors */',
        '/*',
        ' * Generated by tools/gen_board.py from hw/boards/%s.conf:' % board,
        ' * do not edit. What the sources include of a board: its wiring, the lists of',
        ' * timings made for it and its panel, and the hot plug (chip/<chip>/hdmi.c).',
        ' */',
        '#ifndef BOARD_H',
        '#define BOARD_H',
        '',
        '#include "port/compiler.h"',
        '#include "lib/edid_feat.h"',
        '#include "lib/edid_gen.h"',
        '#include "lib/records.h" /* bool */',
        '#include "board_wiring.h"',
        '',
        '/*',
        ' * tools/gen_edid.py: the description (host test of lib/edid_gen.c), the table the image serves,',
        ' * and what the settings Audio and HDR add to it (design:hdr). tools/first_edid.py makes the',
        ' * table of a first image',
        ' */',
        'extern const struct edid_cfg CODE board_edid_cfg;',
        'extern const uint8_t CODE board_edid[EDID_SIZE];',
        'extern const struct edid_feat CODE board_edid_feat[EDID_FEATS];',
        '',
        'void board_hdmi_hpd(bool asserted);',
        'bool board_hdmi_hpd_up(void);',
        '',
        '#endif /* BOARD_H */', ''])


def render_cec(pins, setup, board):
    p = next((p for p in pins if p.role == 'cec'), None)
    if p is None:
        body = ['/*',
                ' * The board has no known wire to the CEC contact of its connector, and an unidentified pin is never',
                ' * driven (rule PIN.UNUSED): the line is a RAM byte (ip/cec/cec_soft.c), nothing leaves the chip. It',
                ' * behaves like an open drain pin: 0 written = held low, 1 written = let go, a read gives the line;',
                ' * the emulator puts its bus model on it.',
                ' */',
                '#define BOARD_CEC_RAM 1',
                'extern volatile uint8_t XDATA cec_wire;',
                '',
                '#define BOARD_CEC_HIGH() (cec_wire != 0u)',
                '#define BOARD_CEC_PULL() ((void)(cec_wire = 0u))',
                '#define BOARD_CEC_FREE() ((void)(cec_wire = 1u))']
    else:
        if p.level[0] != 'reg' or setup.read != 'pins':
            raise SpecError('hw/boards/%s.conf: cec line: the driver has to read the level at the pin %s, and this chip gives it for '
                            'no such pin' % (board, p.pin))
        body = ['#include "board_gen.h"',
                '#include "chip_fields.h"',
                '#include "hal/reg.h"',
                '',
                '/* pin %s, open drain (board_gen.h): held low or let go, never driven high */' % p.pin,
                '#define BOARD_CEC_HIGH() reg_ftest(BOARD_PIN_CEC)',
                '#define BOARD_CEC_PULL() reg_wr(BOARD_PIN_CEC_REG, BOARD_PIN_CEC_ON)',
                '#define BOARD_CEC_FREE() reg_wr(BOARD_PIN_CEC_REG, BOARD_PIN_CEC_OFF)']
    return '\n'.join([
        '/* SPDX-License-Identifier: GPL-2.0-or-later */',
        '/* Copyright (C) 2026 The Silma authors */',
        '/*',
        ' * Generated by tools/gen_board.py from hw/boards/%s.conf:' % board,
        ' * do not edit. The HDMI CEC line (spec/cec/README.md "The line").',
        ' */',
        '#ifndef SILMA_BOARD_CEC_PIN_H',
        '#define SILMA_BOARD_CEC_PIN_H',
        '',
        '#include "port/compiler.h"',
        ''] + body + ['', '#endif /* SILMA_BOARD_CEC_PIN_H */', ''])


def generate(root):
    """{path: text} of the files of every board"""
    heads, out = {}, {}
    for b in target.boards(root):
        chip = target.chip_of(root, b)
        pins, setup, at = load(root, b), setup_of(root, chip), target.made_dir(b) + '/'
        heads[at + 'board_gen.h'] = render(pins, setup, b, chip_values(root, chip))
        heads[at + 'board_wiring.h'] = render_wiring(root, pins, b)
        heads[at + 'board.h'] = render_board_h(b)
        heads[at + 'cec_pin.h'] = render_cec(pins, setup, b)
        out[at + 'crt0_pins.s'] = render_asm(pins, setup, b)
        out[at + 'bl_pin.s'] = render_bl(pins, b)
        out[at + 'first_writes.tsv'] = render_first(pins, setup, chip, b)
        heads[at + 'bl_pwm_cfg.h'] = render_bl_pwm(root, pins, b, chip_values(root, chip)[0])
        if vga_port(root, b):
            heads[at + 'vga_cfg.h'] = render_vga(b)
    return dict(out, **heads)


def main():
    cli = argparse.ArgumentParser(prog='gen_board.py', epilog=__doc__.split('\n')[0])
    cli.add_argument('--check', action='store_true')
    cli.add_argument('--crt0', metavar='BOARD')
    cli.add_argument('--root', default=ROOT)
    a = cli.parse_args()
    try:
        if a.crt0:
            print(*(x.hex() or '-' for x in crt0_bytes(load(a.root, a.crt0), setup_of(a.root, target.chip_of(a.root, a.crt0)))))
            return
        files = generate(a.root)
    except SpecError as e:
        sys.exit('gen_board: %s' % e)
    board_files.put('gen_board', a.root, files, a.check)


if __name__ == '__main__':
    main()
