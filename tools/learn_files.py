#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""learn_files.py: what a device told the learner, as the text of a board file and a panel file (spec/learn/README.md "The two files")

A value is written only when this very device told it (its factory firmware's registers, its panel, the learner's own link) or
a person saw it; the note of the line says which. What nobody can tell stands there as "not known". Nothing here talks to a
device.

    board_text(facts)  -> (text, function registers of held pins that have no pin of their own and so no line)
    panel_text(facts)  -> text

FACTS is a dict: name, printed, day, chip, names {function register: 'pin 78'}, jobs {function register: its fixed job in the chip}, pins (the table, learner.Found), picture
(device_read.pins), roles, lamps and left (learner.by_eye), write_protect (the register of the pin that the writer had to raise
to get the learner into the flash), link (device_read.link), receiver (device_read.receiver), buttons (learner.buttons), flash
(size in MB, three ID bytes), keyset (a name of spec/keys/keysets.tsv or None), crystal_khz, ddc_channel (or None), efuse (state and byte of the block), caps, edid, keys (what the copy of its flash tells
about the keys of the board, silmalib/keymove.py told(), or None), and panel_name, panel_label."""
import math
import os

import device_read as D
import learner as L

CHIP_NAME = {'rl6492': 'RTD2556VD'}
UNKNOWN = 'not known'
EFUSE_REF, EFUSE_LO, EFUSE_HI = 98, 78, 118                 # spec/edp/edp_phy.md "Drive current from the efuse"
LEVEL_MV, LEVEL_DB = (400, 600, 800, 1200), ('0', '3.5', '6', '9.5')     # the standard levels 0 to 3
SPEEDS = ((0x06, 1.62), (0x0A, 2.7), (0x14, 5.4))           # DPCD 001, Gb/s
CAP_RATE, CAP_LANES, CAP_DOWN = 1, 2, 7                     # places in DPCD 000-00F
DTD_NAME, DTD_TEXT = 0xFC, 0xFE                             # descriptor tags
WAITS = (('supply on to link start', 't_vcc_settle'), ('wait for panel ready', 't_hpd_timeout'),
         ('panel ready to link training', 't_lt_after_hpd'), ('picture to backlight', 't_bl_after_video'),
         ('backlight off to picture off', 't_video_after_bl_off'), ('picture off to supply off', 't_vcc_after_idle'),
         ('supply off to supply on', 't_vcc_off_min'))
XTAL_NEAR = 0.01                                            # the host's clock and the bus are this good over five seconds


def _high(state):
    return bool(state & L.P['LT_HIGH'])


def _kind(state):
    return 'open drain' if state & 3 == D.OPEN_DRAIN else 'push-pull'


def _word(high):
    return 'high' if high else 'low'


def _held(state):
    return 'released' if _kind(state) == 'open drain' and _high(state) else _word(_high(state))


def pin_lines(f):
    """[(use, value, note)] of [pins], the held pins with a fixed job in the chip [(name, job, state)], and the registers of the held pins
    that have no name"""
    at, names = {p.pin: p for p in f['pins']}, f['names']
    out, used, fixed, nameless = [], set(), [], []

    def put(use, reg, state, words, note):
        if reg not in names:
            raise ValueError('%s: register %04X has no pin' % (use, reg))
        used.add(reg)
        out.append((use, '%s, %s, %s' % (names[reg], _kind(state), words), note))

    wp, roles = f.get('write_protect'), f['roles']
    if wp is not None:
        put('flash write protect', wp, at[wp].on, 'protect ' + _word(_high(at[wp].on)), 'the flash took a write only with it raised')
    if roles.get('hdmi hot plug'):
        p = at[roles['hdmi hot plug']]
        put('hdmi hot plug', p.pin, p.on, 'show ' + _word(_high(p.on)), 'the computer saw a monitor only with it')
    # the light before the supply: this is the order in which the pins are made safe
    for use, note in ((L.LIGHT, 'you saw the screen light up'),
                      (L.SUPPLY, 'the panel answered only with it' if f.get('supply_answers') else
                       'the one pin left over that goes with the picture; it is switched first and last')):
        if roles.get(use):
            p = at[roles[use]]
            put(use, p.pin, p.on, 'on ' + _word(_high(p.on)), note)
    for n, lamp in enumerate(f['lamps'], 1):
        put('led %d' % n, lamp.pin, lamp.lit, 'on %s, %s' % (_word(_high(lamp.lit)), lamp.colour), 'you saw the lamp')
    lines = sorted({w[0] for w in f['buttons'].values()})
    for n, line in enumerate(lines):
        reg = L.KEY_PINS[f['chip']][line]
        out.append(('buttons' + (' %d' % (n + 1) if n else ''), names[reg] + ', analog', 'it changed when you pressed a button'))
    for n, reg in enumerate(f['left'], 1):
        put('with picture %d' % n, reg, at[reg].on, 'on ' + _word(_high(at[reg].on)), 'goes with the picture, nobody knows what it does')
    n = 0
    for p in f['pins']:
        if p.pin in used:
            continue
        if p.pin not in names:
            nameless.append(p.pin)
            continue
        if p.pin in f['jobs']:                  # the firmware's part for that job owns the pin (tools/gen_board.py refuses a line)
            fixed.append((names[p.pin], f['jobs'][p.pin], '%s, %s' % (_kind(p.off), _held(p.off))))
            continue
        n += 1
        note = 'steady in the factory firmware; kept the same' if p.on == p.off else 'its job was not seen; kept as without a picture'
        out.append(('hold %d' % n, '%s, %s, %s' % (names[p.pin], _kind(p.off), _held(p.off)), note))
    return out, fixed, nameless


def drive_level(link, efuse, root=L.ROOT):
    """(mV, dB) of the standard levels that the read drive codes are, None each when they are none this project has run"""
    rows = L.first_panel(root)
    num = lambda k: int(rows[k]['value'], 0)                # noqa: E731
    want, (state, e) = num('drive'), efuse
    if state == 0 and EFUSE_LO <= e <= EFUSE_HI:
        want = min(0xFF, want * e // EFUSE_REF)
    mv = LEVEL_MV[num('swing_level')] if int(link['drive'], 16) == want else None
    db = LEVEL_DB[num('preemph_level')] if {int(x, 16) for x in link['preemphasis']} == {num('preemph')} else None
    return mv, db


def _table(rows):
    """key = value  # note, in columns"""
    kw, vw = max(len(r[0]) for r in rows), max(len(r[1]) for r in rows)
    return '\n'.join(('%-*s = %-*s  # %s' % (kw, k, vw, v, note)) if note else '%-*s = %s' % (kw, k, v) for k, v, note in rows)


def board_text(f):
    link, rx = f['link'], f['receiver'] or {'port': None, 'swap_br': None, 'swap_pn': None}
    pins, fixed, nameless = pin_lines(f)
    mv, db = drive_level(link, f['efuse'])
    khz = f['crystal_khz']
    near = khz is not None and abs(khz / L.XTAL_KHZ - 1) < XTAL_NEAR
    swapped = {0: 'normal', link['lanes']: 'swapped'}.get(len(link['swapped']), UNKNOWN)
    yes = lambda v: UNKNOWN if v is None else 'yes' if v else 'no'          # noqa: E731
    seen, told = 'read from the factory firmware', 'the link trained with it without an error'
    ddc = f.get('ddc_channel')
    part = [
        '# Silma board file: %s. Learnt on %s from a device that showed a picture with its factory firmware.' % (f['name'], f['day']),
        '# Every pin below is held only in a state that firmware was seen to hold it in. The note of each line says who told it.',
        '\n[board]', _table([
            ('name', f['name'], ''), ('printed', f['printed'] or 'not read yet', 'typed from the circuit board' if f['printed'] else ''), ('chip', CHIP_NAME[f['chip']], 'read from the device'),
            ('status', 'new', ''), ('crystal', '%.3f MHz' % ((L.XTAL_KHZ if near else khz) / 1000) if khz else UNKNOWN, "the learner's clock against the computer's"),
            ('flash', '%d MB, id %s' % (f['flash'][0], ' '.join('%02X' % x for x in f['flash'][1])), 'read from the device'),
            ('flash status', UNKNOWN, 'the two status bytes of the flash; a flash program shows them as SR1 and SR2'),
            ('buttons', f.get('keyset') or UNKNOWN, 'you pressed them; their values stand in [button readings]' if f['buttons'] else ''), ('audio', 'none', 'not learnt: the sound stays off'),
            ('interrupt lines', UNKNOWN, "quiet, or held low when something on the board pulls the chip's two interrupt inputs low")]),
        '\n[inputs]', 'hdmi = in test',
        '\n[hdmi]', _table([(k, v, '' if v == UNKNOWN else note) for k, v, note in (
            ('receiver port', str(rx['port'] or UNKNOWN), seen), ('ddc channel', UNKNOWN if ddc is None else str(ddc), 'the learner answered there'),
            ('swap blue-red', yes(rx['swap_br']), seen), ('swap polarity', yes(rx['swap_pn']), seen))]),
        '\n[panel port]', _table([
            ('kind', 'edp', ''), ('connector', UNKNOWN, 'no device can tell; it fits, because this pair was running'),
            ('lanes', str(link['lanes']), told), ('lane speed', '%g Gb/s' % (link['kbps'] / 1e6), told),
            ('lane order', ' '.join(map(str, link['lane_source'])), told), ('lane polarity', swapped, told),
            ('drive', '%d mV' % mv if mv else UNKNOWN, seen + ', code ' + link['drive']),
            ('pre-emphasis', db + ' dB' if db else UNKNOWN, seen + ', code ' + link['preemphasis'][0]),
            ('supply', 'not measured', 'it suits the panel it was running'), ('backlight', UNKNOWN, 'as above')]),
        '\n[pins]', '# A pin that is not listed here is never written.', _table(pins)]
    part += ['# %s has a fixed job in the chip (%s), so it has no line. The factory firmware held it: %s' % (name[0].upper() + name[1:], job, state)
             for name, job, state in fixed]
    if f['buttons']:
        lines = sorted({w[0] for w in f['buttons'].values()})
        part += ['\n[button readings]', '# What the chip read (0 to 255) while a button was pressed; idle = none.', _table([
            (name, '%s, %s' % ('buttons 2' if lines.index(line) else 'buttons', lo if lo == hi else '%d .. %d' % (lo, hi)), '')
            for name, (line, lo, hi) in f['buttons'].items()])]
    part += ['\n[protected flash]', 'keys of the board = not known  # %s' % (f.get('keys') or 'not looked for: they are in your copy of the flash'), '']
    return '\n'.join(part), nameless


# ---- the panel
def edid_id(edid):
    """three letters and the product code, as the panel gives them"""
    v = edid[8] << 8 | edid[9]
    return ''.join(chr(64 + (v >> s & 31)) for s in (10, 5, 0)) + ' %04X' % (edid[10] | edid[11] << 8)


def edid_text(edid, tag):
    """the text of a descriptor, None when there is none"""
    for at in range(L.EDID_DTD, 126, 18):
        d = edid[at:at + 18]
        if d[:3] == b'\0\0\0' and d[3] == tag:
            return d[5:].split(b'\n')[0].decode('ascii', 'replace').strip() or None
    return None


def panel_name(edid):
    """what the panel calls itself"""
    return edid_text(edid, DTD_TEXT) or edid_text(edid, DTD_NAME) or edid_id(edid)


def edid_depth(edid):
    """bits a colour, None when the panel does not tell (VESA-EDID byte 20, from version 1.4 on)"""
    return None if (edid[18], edid[19]) < (1, 4) or not edid[20] & 0x80 else {1: 6, 2: 8, 3: 10, 4: 12}.get(edid[20] >> 4 & 7)


def panel_text(f):
    e, caps, link = f['edid'], f['caps'], f['link']
    t = L.edid_timing(e)
    if t is None:
        raise ValueError('the panel names no timing of its own: its file is written by hand')
    d = e[L.EDID_DTD:L.EDID_DTD + 18]
    mm = (d[12] | (d[14] & 0xF0) << 4, d[13] | (d[14] & 0x0F) << 8)
    khz, ht, vt = t['dclk_freerun_khz'], t['h_total'], t['v_total']
    hz = khz * 1000 / (ht * vt)
    ran = link['kbps'] / 1e6
    speeds = sorted({s for code, s in SPEEDS if code <= caps[CAP_RATE]} | {ran})
    own, usual = "the panel's own data", "Silma's usual value"
    name = f.get('panel_name') or panel_name(e)
    depth = edid_depth(e)
    rows = L.first_panel()
    blank_us = math.ceil((vt - t['v_active']) * ht * 1000 / khz / 10) * 10
    return '\n'.join([
        '# Silma panel file: %s. Learnt on %s from what the panel itself answered.' % (name, f['day']),
        '\n[panel]', _table([
            ('name', name, own), ('label', f.get('panel_label') or name, 'typed from the sticker' if f.get('panel_label') else own),
            ('status', 'new', ''), ('size', '%.1f in' % (math.hypot(*mm) / 25.4), own), ('active area', '%d x %d mm' % mm, own),
            ('resolution', '%d x %d' % (t['h_active'], t['v_active']), own),
            ('colour depth', '%d bit' % (depth or link['bpc']), own if depth else 'read from the factory firmware')]),
        '\n[connection]', _table([
            ('kind', 'edp', ''), ('connector', UNKNOWN, 'no device can tell; it fits, because this pair was running'),
            ('lanes', str(caps[CAP_LANES] & 0x1F), own),
            ('lane speeds', ', '.join('%g Gb/s' % s for s in speeds), own if ran * 100 <= caps[CAP_RATE] * 27 else own + ', and the one it ran at'),
            ('use lane speed', '%g Gb/s' % ran, 'the link trained at it without an error'),
            ('spread', 'on' if link['spread'] else 'off', 'as the factory firmware'),
            ('stream timing ignored', 'yes' if caps[CAP_DOWN] & 0x40 else 'no', own),
            ('supply', UNKNOWN, 'no device can tell; this board gave it the right one')]),
        '\n[backlight]', 'kind = not known',
        '\n[timing]', _table([
            ('pixel clock', '%g MHz' % (khz / 1000), own), ('refresh', '%.3f Hz' % hz, ''), ('h total', str(ht), own), ('h sync', str(t['h_sync']), own),
            ('h back porch', str(t['h_start'] - t['h_sync']), own), ('v total', str(vt), own), ('v sync', str(t['v_sync']), own),
            ('v back porch', str(t['v_start'] - t['v_sync']), own)]),
        '\n[power]', '# No device can tell these. They are the waits of the first panel Silma ran.',
        _table([(key, '%s ms' % rows[row]['value'], usual if key == WAITS[0][0] else '') for key, row in WAITS]),
        '\n[limits]', '# only the timing the panel itself names, the clock half a percent either way. There is no line for a variable refresh:',
        '# nobody has watched this panel with such a source, so each of its frames keeps the vertical blank below', _table([
            ('pixel clock', '%.2f .. %.2f MHz' % (khz * 0.995 / 1000, khz * 1.005 / 1000), ''), ('vertical blank', 'up to %d us' % blank_us, ''),
            ('refresh', 'from %d Hz' % int(hz - 0.5), ''), ('h total', '%d .. %d' % (ht, ht), ''), ('v total', 'from %d' % vt, ''),
            ('v total in a window', 'from %d' % vt, ''), ('v front porch', 'from %d' % (vt - t['v_active'] - t['v_start']), '')]),
        '\n[reports]', 'ids = %s  # what this panel answered' % edid_id(e), ''])


def pin_jobs(root, chip):
    """{function register: job} of the pins whose job is fixed in the chip (spec/chip/<chip>/pins.tsv)"""
    out, head = {}, None
    with open(os.path.join(root, 'spec', 'chip', chip, 'pins.tsv'), encoding='utf-8') as fh:
        for ln in fh:
            if ln.strip() and ln[0] != '#':
                cells = ln.rstrip('\n').split('\t')
                r = dict(zip(head, cells)) if head else None
                head = head or cells
                if r and r['job'] != '-':
                    out[int(r['fn_reg'], 16)] = r['job']
    return out


def pin_names(plan_set, chip):
    """{function register: name of its pin} from the pages of the boards with this chip"""
    out = {}
    for page in plan_set['boards'].values():
        for r in page['pins'] if page['chip'] == chip else ():
            if r['pin'] != '-':
                out[int(r['fn_reg'], 16)] = 'pin ' + r['pin'] if r['pin'].isdigit() else r['pin']
    return out
