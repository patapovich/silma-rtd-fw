# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""values.py: the numbers the firmware takes from a panel file and a board file (hw/README.md).

A person writes `use lane speed = 2.7 Gb/s`; the code wants the link rate code 10. The tables here are the only place
that turns one into the other: a name, the line of the file it comes from, and the rule. The formulas behind the
numbers are not here (spec/edp/panel_profile.tsv, tools/gen_panel.py), nor what a value means for the panel or where
it was found (spec/panel/<panel>.md).

panel(conf), board(conf), limits(conf) -> {name: Number(value, part, line, raw, home)}
fill(lines, have) puts them into a table of spec/: a row whose value is the word `panel` or `board` gets its number.
"""
import collections
import fractions
import math
import os

from . import conf as C

# home = the line a table names for the number: another one than its own only for a limit that a file leaves out
Number = collections.namedtuple('Number', 'value part line raw home', defaults=(None,))
RATE = 0.27                             # Gb/s per step of the link rate code


def ms(key):
    return ('power', key, lambda raw: C.qty(raw, 'ms'))


def number(part, key):
    return (part, key, int)


def summed(part, a, b):
    return (part, a, int, b)


# numbers of a panel file; a line of four adds the value of a second line (a start = sync + back porch)
PANEL = {
    't_vcc_settle': ms('supply on to link start'), 't_hpd_timeout': ms('wait for panel ready'),
    't_lt_after_hpd': ms('panel ready to link training'), 't_bl_after_video': ms('picture to backlight'),
    't_video_after_bl_off': ms('backlight off to picture off'), 't_vcc_after_idle': ms('picture off to supply off'),
    't_vcc_off_min': ms('supply off to supply on'),
    'h_total': number('timing', 'h total'), 'h_sync': number('timing', 'h sync'),
    'h_start': summed('timing', 'h sync', 'h back porch'),
    'v_total': number('timing', 'v total'), 'v_sync': number('timing', 'v sync'),
    'v_start': summed('timing', 'v sync', 'v back porch'),
    'h_active': ('panel', 'resolution', lambda raw: C.pair(raw)[0]),
    'v_active': ('panel', 'resolution', lambda raw: C.pair(raw)[1]),
    'active_h_um': ('panel', 'active area', lambda raw: C.pair(raw, 'mm')[0] * 1000),
    'active_v_um': ('panel', 'active area', lambda raw: C.pair(raw, 'mm')[1] * 1000),
    'frame_rate_hz': ('timing', 'refresh', lambda raw: C.qty(raw, 'Hz')),
    'bpc': ('panel', 'colour depth', lambda raw: C.qty(raw, 'bit')),
    'link_rate': ('connection', 'use lane speed', lambda raw: C.qty(raw, 'Gb/s') / RATE),
    'lanes': number('connection', 'lanes'),
    'msa_timing_par_ignore': ('connection', 'stream timing ignored', lambda raw: int(raw == 'yes')),
    'ssc': ('connection', 'spread', lambda raw: int(raw == 'on')),
}
# numbers of a board file that the panel's profile needs
BOARD = {
    'xtal_khz': ('board', 'crystal', lambda raw: C.qty(raw, 'MHz') * 1000),
    'swing_level': ('panel port', 'drive', lambda raw: C.DRIVES.index(C.qty(raw, 'mV'))),
    'preemph_level': ('panel port', 'pre-emphasis', lambda raw: C.PREEMPH.index(C.qty(raw, 'dB'))),
}
IDS = 4                                 # ids a panel file may have: id_1 .. id_4 of spec/video/panel_limits.tsv
LO, HI = 0, 1
CLOCK_MAX = (2 ** 32 - 1) // 16000      # kHz: lib/mode_policy.c counts a clock times 16000 in 32 bits
# what the firmware allows with every panel of the file
LIMITS = {
    'dh_min': ('limits', 'h total', '', LO, 1), 'dv_min_full': ('limits', 'v total', '', LO, 1),
    'dv_min_win': ('limits', 'v total in a window', '', LO, 1), 'fp_min': ('limits', 'v front porch', '', LO, 1),
}
# the limits of each confidence tier, and the parts of the file they are taken from: the first one that has the line. A
# file without the optional parts has one set of limits, [limits], for every tier
TIER_LINES = {
    '_dclk_min': ('pixel clock', 'MHz', LO, 1000), '_dclk_max': ('pixel clock', 'MHz', HI, 1000),
    '_vblank_max': ('vertical blank', 'us', HI, 1), '_f_min': ('refresh', 'Hz', LO, 1000), '_dh_max': ('h total', '', HI, 1),
}
FOLLOW = 'variable refresh blank'
TIERS = {
    'verified': ('seen working', 'limits preferred', 'limits'),
    'nominal': ('limits',),
    'experimental': ('limits experimental', 'limits'),
}


def whole(conf, part, key, x, up=0.0):
    """x as a whole number: every value of these lines is one in its small unit, so another one is a mistake"""
    n = round(x)
    if abs(x - n) > 1e-6 + up:
        raise C.ConfError(conf.path, conf.line(part, key), '"%s = %s" is finer than the firmware can set' % (
            key, conf.get(part, key)))
    return n


WINDOW_MORE = 8                         # lines: a window under full height keeps so many above the smallest v total (spec/panel/lp097qx1.md)


def stand_in(conf, part, key):
    """what an image takes for a line that says "not known", and why: ('from 806', 'the typical v total of the panel'), or None. Only for
    the lines that no data sheet names, and only values the data sheet itself vouches for, or a question to the panel"""
    if conf.kind != 'panel' or conf.get(part, key) not in C.UNKNOWN:
        return None
    if (part, key) == ('connection', 'stream timing ignored'):
        return 'yes', 'Silma asks the panel at every start and uses it only when the panel says it can'
    if (part, key) not in (('limits', 'v total in a window'), ('limits', 'vertical blank')) or not conf.known('limits', 'v total'):
        return None
    typical, (lo, hi) = int(conf.get('timing', 'v total')), C.rng(conf.get('limits', 'v total'), '')
    if key == 'v total in a window':
        if lo is None:
            return None
        return ('from %d' % max(typical, lo + WINDOW_MORE), 'the typical v total' if typical >= lo + WINDOW_MORE else
                'the smallest v total and %d lines' % WINDOW_MORE)
    lines, longest = C.pair(conf.get('panel', 'resolution'))[1], max(typical, hi or 0)
    line_us = int(conf.get('timing', 'h total')) / C.qty(conf.get('timing', 'pixel clock'), 'MHz')
    return 'up to %d us' % math.ceil((longest - lines) * line_us), 'the lines without picture of the %s v total' % (
        'largest' if hi and hi >= typical else 'typical')


def text_of(conf, part, key):
    """the value of a line as an image takes it"""
    other = stand_in(conf, part, key)
    return other[0] if other else conf.get(part, key)


def said(conf, part, key):
    """the same for a person who reads where a number comes from"""
    other = stand_in(conf, part, key)
    return '%s, taken as %s' % (conf.get(part, key), other[0]) if other else conf.get(part, key)


def take(conf, table):
    out = {}
    for name, how in table.items():
        part, key, rule = how[:3]
        raw = text_of(conf, part, key)
        if raw is None or raw in C.UNKNOWN:
            raise C.ConfError(conf.path, conf.line(part, key), 'an image needs a value for "%s" in [%s]' % (key, part))
        x, text = rule(raw), said(conf, part, key)
        if len(how) == 4:
            more = conf.get(part, how[3])
            x, key, text = x + rule(more), '%s + %s' % (key, how[3]), '%s + %s' % (raw, more)
        # a panel names its refresh as 59.934 Hz; the free run is set in whole Hz
        up = 0.5 if name in ('frame_rate_hz', 'active_h_um', 'active_v_um') else 0.01 if name == 'link_rate' else 0.0
        out[name] = Number(whole(conf, how[0], how[1], x, up), part, key, text)
    return out


def panel(conf):
    return take(conf, PANEL)


def board(conf):
    return take(conf, BOARD)


def bound(conf, part, key, unit, end, scale):
    """one end of a range line as a Number; None when the file does not have the line"""
    raw = text_of(conf, part, key)
    if raw is None or raw in C.UNKNOWN:
        return None
    x = C.rng(raw, unit)[end]
    if x is None:
        raise C.ConfError(conf.path, conf.line(part, key), '"%s" in [%s] needs %s' % (
            key, part, 'a lowest value: "from A" or "A .. B"' if end == LO else 'a highest value: "up to B" or "A .. B"'))
    return Number(whole(conf, part, key, x * scale), part, key, said(conf, part, key))


def measured_light(conf):
    """(white, black) in cd/m2 as a light meter read them, None for a panel nobody has measured"""
    raw = [conf.get('measured light', k) for k in ('white', 'black')]
    if None in raw:
        return None
    white, black = (C.qty(r, 'cd/m2') for r in raw)
    if black >= white:
        raise C.ConfError(conf.path, conf.line('measured light', 'black'), 'black gives more light than white')
    return white, black


def id_number(text):
    """"APP C116" as the four bytes of the panel's own data (EDID bytes 8 to 11, the first one highest): three letters of five
    bits, then the product code, low byte first"""
    value, (letters, code) = 0, text.split()
    for ch in letters:
        value = value << 5 | ord(ch) - ord('A') + 1
    return value << 16 | int(code[2:] + code[:2], 16)


def known_ids(conf):
    """the ids of a panel file as they are written, [] when nobody has read one yet"""
    raw = conf.get('reports', 'ids')
    return [] if raw is None or raw in C.UNKNOWN else C.items(raw)


def ids(conf):
    """{id_1: Number} .. id_4; 0 = the file has no such id"""
    raw, have = conf.get('reports', 'ids'), known_ids(conf)
    if len(have) > IDS:
        raise C.ConfError(conf.path, conf.line('reports', 'ids'), 'an image takes at most %d ids' % IDS)
    out = {}
    for i in range(IDS):
        out['id_%d' % (i + 1)] = Number(id_number(have[i]) if i < len(have) else 0, 'reports', 'ids', raw or 'not known')
    return out


def accept(conf, text):
    """an id beside those of the panel's file (the line "accept panel id" of silma.conf) -> what it does: 'new' = the image gets it,
    'known' = the file has it, 'no ids' = the file has none, so the device compares the size alone, 'full' = no place is left"""
    have = known_ids(conf)
    return 'no ids' if not have else 'known' if text in have else 'full' if len(have) >= IDS else 'new'


def limits(conf):
    """the limits of the mode policy and the ids (spec/video/panel_limits.tsv)"""
    out = ids(conf)

    def need(name, parts, key, unit, end, scale):
        for part in parts:
            n = bound(conf, part, key, unit, end, scale)
            if n is not None:
                out[name] = n._replace(home='[%s] %s' % (parts[0], key))
                return
        raise C.ConfError(conf.path, 0, 'an image needs a value for "%s" in [%s]' % (key, parts[-1]))
    for name, (part, key, unit, end, scale) in LIMITS.items():
        need(name, (part,), key, unit, end, scale)
    for tier, parts in TIERS.items():
        for name, (key, unit, end, scale) in TIER_LINES.items():
            need(tier + name, parts, key, unit, end, scale)
    # the line rate: only a part that was watched or chosen for this has it; else what the clock and the shortest line give
    home = '[%s] line rate' % TIERS['verified'][0]
    for part in TIERS['verified'][:-1]:
        n = bound(conf, part, 'line rate', 'kHz', HI, 1000)
        if n is not None:
            out['verified_lr_cap'] = n._replace(home=home)
            break
    else:
        top = out['verified_dclk_max']
        out['verified_lr_cap'] = Number(top.value * 1000 // out['dh_min'].value, top.part, 'pixel clock / h total',
                                        '%s / %d' % (top.raw, out['dh_min'].value), home)
    # one frame of a source with variable refresh: a file without the line has the limit of every other frame
    n = bound(conf, 'limits', FOLLOW, 'us', HI, 1) or out['nominal_vblank_max']
    out['follow_vblank_max'] = n._replace(home='[limits] ' + FOLLOW)
    for tier in TIERS:
        n = out[tier + '_dclk_max']
        if n.value > CLOCK_MAX:
            raise C.ConfError(conf.path, conf.line(n.part, n.line), '"%s = %s" is more than the firmware can count with: at most %d MHz' % (
                n.line, n.raw, CLOCK_MAX // 1000))
    raw = conf.get('timing', 'pixel clock')
    out['dclk_typ'] = Number(whole(conf, 'timing', 'pixel clock', C.qty(raw, 'MHz') * 1000), 'timing', 'pixel clock', raw)
    lanes = take(conf, {'lanes': PANEL['lanes']})['lanes']
    out['dh_mult'] = lanes              # the display H total is a multiple of the lane count
    return out


def fill(table, rows, have):
    """the lines of a spec table (without comments) with the numbers of `have` {word: {name: Number}} in the rows whose value is
    that word; the source of such a row says HW:[part] line and gets the text of that line. ValueError when the table and the
    rules here do not fit together"""
    head = rows[0].split('\t')
    out, seen = rows[:1], set()
    for text in rows[1:]:
        cell = dict(zip(head, text.split('\t')))
        name, word = cell.get('path') or cell.get('name'), cell['value']
        if word in have:
            if name not in have[word]:
                raise ValueError('%s: %s is no number of a %s file (tools/silmalib/values.py)' % (table, name, word))
            n = have[word][name]
            home = 'HW:' + (n.home or '[%s] %s' % (n.part, n.line))
            if cell.get('source', home) != home:         # the published tables have no column of sources
                raise ValueError('%s: %s is %s of the %s file, not %s' % (table, name, home, word, cell['source']))
            seen.add((word, name))
            cell.update({'value': str(n.value)}, **({'source': 'HW:[%s] %s = %s' % (n.part, n.line, n.raw)} if 'source' in cell else {}))
        out.append('\t'.join(cell[c] for c in head))
    return out, seen


# ---- the buttons of a board ([button readings])
KEY_STEP = 8                            # the converter has 5 bits, at the top of the byte
KEY_PARTS = 5                           # the resistors behind the buttons may be this many per cent off, the usual loose class of small parts
READINGS = 'button readings'


def key_reach(nominal):
    """(lowest, highest) reading a button can give whose nominal reading is `nominal`, on copies of the board with the resistors KEY_PARTS
    per cent off, the two of the divider in opposite ways. A reading stands for the 8 levels from it on; level = 256 * R / (R + pull-up),
    both ends on the converter's reference"""
    def level(v, up, down):
        return fractions.Fraction(256 * v * up, v * up + (256 - v) * down)
    more, less = 100 + KEY_PARTS, 100 - KEY_PARTS
    return (level(nominal, less, more) // KEY_STEP * KEY_STEP,
            (math.ceil(level(nominal + KEY_STEP, more, less) / KEY_STEP) - 1) * KEY_STEP)


def readings(conf, keys, started=False):
    """[button readings] of a board file against the names of its key set -> (idle, {key: (pin line, lowest, highest)}), idle the same
    three. ConfError when a button of the set has no line, a line is no button, or two readings cannot be told apart. started: a board in
    work, what has no value yet is left out (idle: None) and a range may still be too narrow"""
    part, pins = conf.sections.get(READINGS, {}), conf.sections.get('pins', {})

    def stop(key, text):
        raise C.ConfError(conf.path, conf.line(READINGS, key), '%s: %s' % (key, text))
    for key in () if started else ('idle', *keys):
        if not conf.known(READINGS, key):
            raise C.ConfError(conf.path, conf.line(READINGS, key), '[%s] needs a value for "%s": what the chip reads %s' % (
                READINGS, key, 'with no button pressed' if key == 'idle' else 'while that button is held'))
    for key in part:
        if key not in ('idle', *keys):
            stop(key, 'no button of the key set %s; its buttons: %s' % (conf.get('board', 'buttons'), ', '.join(keys)))
    got = {key: C.reading(v.raw) for key, v in part.items() if v.raw not in C.UNKNOWN}
    for key, (line, _lo, _hi) in got.items():
        if line not in pins:
            stop(key, 'read on "%s", and [pins] has no such line' % line)
    idle = got.pop('idle', None)
    if not started and (idle[0] != 'buttons' or not any(line == 'buttons' for line, _lo, _hi in got.values())):
        stop('idle', 'the reading with no button and at least one button stand on "buttons", the pin that is read first')
    if idle and any(line != 'buttons' for line, _lo, _hi in got.values()) and (idle[1] % KEY_STEP or idle[2] != 255):
        stop('idle', 'with buttons on two pins it is a range from a multiple of %d up to 255, like "buttons, 232 .. 255"' % KEY_STEP)
    for key, (line, lo, hi) in got.items():
        low, high = key_reach((lo + hi) // 2 // KEY_STEP * KEY_STEP)
        if not started and (lo > low or hi < high):
            stop(key, 'with resistors %d %% off this button reads %d to %d, more than its range' % (KEY_PARTS, low, high))
        for other, (line2, lo2, hi2) in got.items():
            if other != key and line == line2 and lo <= hi2 and lo2 <= hi:
                stop(key, 'the chip cannot tell it from "%s": the two ranges meet' % other)
        if idle and lo <= idle[2] and idle[1] <= hi:
            stop(key, 'the range meets the reading with no button')
    return idle, got


def lines(conf):
    """[(part, line)] of a panel file that an image depends on, in the order of the file: each of them needs a word in
    spec/panel/<panel>.md about where its value comes from (gate hwfiles)"""
    used = {(h[0], k) for h in PANEL.values() for k in h[1:] if isinstance(k, str)}
    used |= {('panel', 'size'), ('timing', 'pixel clock'), ('reports', 'ids')}
    whole_parts = {p for parts in TIERS.values() for p in parts}
    return [(part, key) for part, keys in conf.sections.items() for key in keys if part in whole_parts or (part, key) in used]


def read(root, kind, name):
    """the file of a board or panel, without a mistake in it; ConfError otherwise"""
    rel = 'hw/%ss/%s.conf' % (kind, name)
    conf = C.read(os.path.join(root, rel), kind, rel)
    for line, text in C.problems(conf):
        raise C.ConfError(rel, line, text)
    return conf


def same_size(a, b):
    """two panels for which one menu and one list of timings do: the resolution and (within 2 %) the diagonal"""
    da, db = (C.qty(p.get('panel', 'size'), 'in') for p in (a, b))
    return C.pair(a.get('panel', 'resolution')) == C.pair(b.get('panel', 'resolution')) and abs(da - db) <= 0.02 * db
