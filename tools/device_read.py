#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""device_read.py: read a running device and say what it is: chip, pins, link to the panel, which board.

The device keeps the firmware it has. A tool halts its MCU with the programming slave, gives Reader two functions (read and
write one byte of that slave), and lets the MCU go on afterwards; halting is the tool's job. Reader writes the address and page
bytes of the slave's register port and the two registers that choose what a pin register shows, and puts all of them back.

    plans(root)                      -> what to read of each chip and the pins of each board, as plain data for a tool without
                                        the tree (spec/flash/device_read.tsv, target.tsv, spec/board/<board>_pins.tsv)
    Reader(rd, wr).device(plans)     -> one read: {'format', 'chip', 'link': 'read' / 'off',
                                        'regs': {'0x1031': '01', ...}, 'latches': {'0xFE21': '01', ...}}
    pins(plan, read)                 -> {function register: Pin(fn, level, latch)}
    sort_pins(picture, off)          -> which pins move with the picture and which stay
    link(plan, read)                 -> lanes, their order, speed, drive and the picture's timing, or None
    receiver(plan, read)             -> which receiver port the HDMI connector is on and how its pairs are swapped, or None
    boards(plans, chip, picture, off) -> [(board, what does not fit)], best first; a board whose list is empty is recognised

A board is known by how a firmware holds its pins, not by a name somebody typed.

    device_read.py plan                          the plan as JSON
    device_read.py show PICTURE.json [OFF.json]  exit 0 = the board is recognised, 3 = it is not"""
import argparse
import collections
import glob
import json
import os
import sys

import target_id

FORMAT = 1
TABLE = os.path.join('spec', 'flash', 'device_read.tsv')
COLS = ('chip', 'part', 'name', 'first', 'last', 'level')
PIN_COLS = ('fn_reg', 'pin', 'role', 'kind', 'fn', 'active')
PARTS = ('pins', 'source', 'pwm', 'gate', 'link', 'timing', 'input')
GATED = ('link', 'timing', 'input')
RX_PORT = {'rl6492': {3: 1}}                    # code of the picture source -> receiver port of the HDMI connector
INPUT, PUSH_PULL, OPEN_DRAIN = 0, 1, 2          # codes of a pin function register, the same on both chips
PAGE_SELECT = 0x9F
PORT_STATE, PORT_INDEX, PORT_DATA = 0xF3, 0xF4, 0xF5
PORT_BUSY = 0x18                                # a burst write of the firmware is under way
LINK_REF_KHZ = 2 * 14318                        # the link clock code counts in twice the crystal; both chips run on 14.318 MHz
LINK_KBPS = (1620000, 2160000, 2430000, 2700000, 3240000, 4320000, 5400000)
MIN_PINS = 3                                    # fewer known pins than this recognise nothing

Pin = collections.namedtuple('Pin', 'fn level latch', defaults=(None,))


class Busy(Exception):
    """the firmware was in the middle of a burst write: let it go on and try again"""


def _rows(path, cols):
    head = None
    with open(path, encoding='utf-8') as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip('\n')
            if not line or line[0] == '#':
                continue
            cells = line.split('\t')
            if head is None:
                head = cells
                if any(c not in head for c in cols):
                    raise ValueError('%s: the columns %s are needed' % (path, ', '.join(cols)))
                continue
            if len(cells) != len(head):
                raise ValueError('%s:%d: %d cells, the header has %d' % (path, n, len(cells), len(head)))
            yield n, dict(zip(head, cells))


def plans(root):
    """{'format': 1, 'chips': {chip: {'id': [[reg, value], ...], 'rows': [[part, name, first, last, level], ...]}},
    'boards': {board: {'chip': chip, 'pins': [{'fn_reg', 'pin', 'role', 'kind', 'fn', 'active'}, ...]}}}"""
    ids, chips = target_id.table(root), {}
    for n, r in _rows(os.path.join(root, TABLE), COLS):
        first, last = int(r['first'], 16), int(r['last'], 16)
        if r['part'] not in PARTS or not 0 <= first <= last <= 0xFFFF or first >> 8 != last >> 8:
            raise ValueError('%s:%d: a bad row' % (TABLE, n))
        chips.setdefault(r['chip'], []).append([r['part'], r['name'], first, last, r['level']])
    out = {}
    for chip, rows in chips.items():
        if ('chip', chip) not in ids or sum(x[0] == 'gate' for x in rows) != 1:
            raise ValueError('%s: chip %s needs its identity in target.tsv and one gate' % (TABLE, chip))
        out[chip] = {'id': [[reg, value] for reg, value, _ in ids['chip', chip]], 'rows': rows}
    pages = sorted(glob.glob(os.path.join(root, 'spec', 'board', '*_pins.tsv')))
    names = [os.path.basename(p)[:-len('_pins.tsv')] for p in pages]
    return {'format': FORMAT, 'chips': out,
            'boards': {n: {'chip': _chip_of(root, n), 'pins': [{c: r[c] for c in PIN_COLS} for _, r in _rows(p, PIN_COLS)]}
                       for n, p in zip(names, pages)}}


def _chip_of(root, board):
    with open(os.path.join(root, 'board', board, 'board.mk'), encoding='utf-8') as f:
        for line in f:
            name, _, value = line.partition('=')
            if name.rstrip(' :?') == 'CHIP':
                return value.split('#')[0].strip()
    raise ValueError('board/%s/board.mk names no chip' % board)


def _regs(plan, parts):
    regs = []
    for part, _, first, last, level in plan['rows']:
        if part not in parts:
            continue
        regs += range(first, last + 1)
        if part == 'pins':
            regs += _level_regs(first, last, level)
    return sorted(set(regs))


def _level_regs(first, last, level):
    reg, _, bit = level.partition('.')
    return [int(reg, 16)] if bit else range(int(reg, 16), int(reg, 16) + last - first + 1)


def _all_levels(plan):
    return sorted({reg for part, _, first, last, level in plan['rows'] if part == 'pins' for reg in _level_regs(first, last, level)})


class Reader:
    """rd(sub) -> byte, wr(sub, byte): one byte of the programming slave while the MCU is halted"""

    def __init__(self, rd, wr):
        self.rd, self._wr = rd, wr
        self.page = None

    def _write(self, sub, v):
        if sub not in (PORT_INDEX, PORT_DATA):
            raise ValueError('a read writes nothing but the register port')
        self._wr(sub, v)

    def _show(self, regs, values):
        """choose what the pin registers show: only for registers of the plan's source rows"""
        for reg, v in zip(regs, values):
            self._select(reg >> 8)
            self._write(PORT_INDEX, reg & 0xFF)
            self._write(PORT_DATA, v)

    def _latches(self, plan, regs):
        source = _regs(plan, ('source',))
        try:
            self._show(source, [0x00] * len(source))
            return {reg: self.get(reg) for reg in _all_levels(plan)}
        finally:
            self._show(source, [regs[reg] for reg in source])

    def _select(self, page):
        if page != self.page:
            self._write(PORT_INDEX, PAGE_SELECT)
            self._write(PORT_DATA, page)
            self.page = page

    def get(self, reg):
        if reg >> 8 == 0xFF:                    # the MCU's own registers answer without the port
            return self.rd(reg & 0xFF)
        self._select(reg >> 8)
        self._write(PORT_INDEX, reg & 0xFF)
        return self.rd(PORT_DATA)

    def __enter__(self):
        if self.rd(PORT_STATE) & PORT_BUSY:
            raise Busy('the register port is in use')
        self.addr_found = self.rd(PORT_INDEX)
        self._write(PORT_INDEX, PAGE_SELECT)
        self.page_found = self.page = self.rd(PORT_DATA)
        return self

    def __exit__(self, *exc):
        self._select(self.page_found)
        self._write(PORT_INDEX, self.addr_found)

    def device(self, plan_set):
        """the whole read; chip None = the identity registers name no chip of the plan"""
        with self:
            regs, latches, chip = {}, {}, None
            for name, plan in sorted(plan_set['chips'].items()):
                for reg, _ in plan['id']:
                    regs.setdefault(reg, self.get(reg))
                if all(regs[reg] == value for reg, value in plan['id']):
                    chip = name
            state = None
            if chip:
                plan = plan_set['chips'][chip]
                for reg in _regs(plan, [p for p in PARTS if p not in GATED]):
                    regs[reg] = self.get(reg)
                latches = self._latches(plan, regs)
                state = 'read' if _gate_open(plan, regs) else 'off'
                if state == 'read':
                    for reg in _regs(plan, GATED):
                        regs[reg] = self.get(reg)
        return {'format': FORMAT, 'chip': chip, 'link': state, 'regs': _hex(regs), 'latches': _hex(latches)}


def _hex(regs):
    return {'0x%04X' % r: '%02X' % v for r, v in sorted(regs.items())}


def _gate_open(plan, regs):
    reg, mask = [(x[2], int(x[4], 16)) for x in plan['rows'] if x[0] == 'gate'][0]
    return regs[reg] & mask == mask


def _values(read):
    if read.get('format') != FORMAT:
        raise ValueError('read format %r: this tool knows %d' % (read.get('format'), FORMAT))
    return {int(k, 16): int(v, 16) for k, v in read['regs'].items()}


def pins(plan, read):
    """level: what the pin reads, None when the registers showed latches; latch: what the firmware wrote, None when not read"""
    regs, out = _values(read), {}
    written = {int(k, 16): int(v, 16) for k, v in read.get('latches', {}).items()}
    shows_pins = all(regs[r] == 0xFF for r in _regs(plan, ('source',)))
    for part, _, first, last, level in plan['rows']:
        if part != 'pins':
            continue
        reg, _, bit = level.partition('.')
        for i in range(last - first + 1):
            at, shift = (int(reg, 16), int(bit) + i) if bit else (int(reg, 16) + i, 0)
            out[first + i] = Pin(regs[first + i], regs[at] >> shift & 1 if shows_pins else None,
                                 written[at] >> shift & 1 if at in written else None)
    return out


def held(p):
    """the value an output is held at, None = the read does not tell: an open drain output that reads 0 may be let go"""
    if p.latch is not None:
        return p.latch
    return None if p.fn == OPEN_DRAIN and p.level == 0 else p.level


def sort_pins(picture, off):
    """outputs that move with the picture, outputs that stay, pins on a function of the chip"""
    out = {'moving': [], 'still': [], 'function': []}
    for reg, p in sorted(picture.items()):
        if p.fn in (PUSH_PULL, OPEN_DRAIN):
            q = off.get(reg)
            out['still' if q and (q.fn, held(q)) == (p.fn, held(p)) else 'moving'].append(reg)
        elif p.fn != INPUT:
            out['function'].append(reg)
    return out


def _named(plan, part, regs):
    return {x[1]: [regs[r] for r in range(x[2], x[3] + 1)] for x in plan['rows'] if x[0] == part}


def link(plan, read):
    if read['link'] != 'read':
        return None
    regs = _values(read)
    v, t = _named(plan, 'link', regs), _named(plan, 'timing', regs)
    enables = v['lane enables'][0] & 0x0F
    hi, lo = v['lane source']
    code = (((v['link clock code'][0] & 0x1F) << 4 | v['link clock code'][1] >> 4) + 4) + (
        (v['link clock code'][1] & 0x0F) << 8 | v['link clock code'][2]) / 4096
    kbps = LINK_REF_KHZ * code
    near = min(LINK_KBPS, key=lambda x: abs(x - kbps))
    pre = v['pre-emphasis']
    out = {'edp': v['output type'][0] & 7 == 4, 'lanes': bin(enables).count('1'), 'lane_count_code': v['lane count'][0] & 3,
           'lane_source': [lo & 3, lo >> 4 & 3, hi & 3, hi >> 4 & 3], 'lane_order': '%02X' % v['lane order'][0],
           'swapped': [n for n in range(4) if v['lane polarity'][0] >> n & 1],
           'kbps': near if abs(near - kbps) < near * 0.006 else None, 'kbps_counted': int(round(kbps)),
           'spread': bool(v['spread'][0] & 0x20), 'drive': '%02X' % v['drive'][0],
           'preemphasis': ['%02X' % pre[i] for i in (2, 3, 0, 1)], 'lane_current': ['%02X' % x for x in v['lane current']]}
    for name, b in t.items():
        if name != 'colour':
            out[name] = (b[0] << 8 | b[1]) & (0x7FFF if name.endswith('sync') else 0xFFFF)
    out['bpc'] = {0: 6, 1: 8, 2: 10, 3: 12}.get(t['colour'][0] >> 5)
    return out


def receiver(plan, read):
    """{'port': N or None when the code is not known, 'swap_br', 'swap_pn'}; None when the read has none of it"""
    regs = _values(read)
    if read['link'] != 'read' or not all(r in regs for r in _regs(plan, ('input',))):
        return None                                 # no picture, or a read of a tool from before these rows
    v = {name: b[0] for name, b in _named(plan, 'input', regs).items()}
    if not v:
        return None
    return {'port': RX_PORT[read['chip']].get(v['picture source'] >> 4), 'swap_br': bool(v['pair swaps'] & 0x40),
            'swap_pn': bool(v['pair swaps'] & 0x20)}


# what an output does while a picture is shown and while there is none: on = the level in the column 'active'
WITH_PICTURE = {'panel_vcc': True, 'bl_en': True, 'hdmi_hpd': True, 'ga_supply': True, 'flash_protect': True, 'vbus_sw': False}
WITHOUT = {'panel_vcc': False, 'bl_en': False, 'flash_protect': True, 'vbus_sw': False}


# pins a firmware may leave as inputs: the write protection but for a flash write, LEDs it does not know (Silma on the
# RTD2556T board before BL-578)
LET_GO = ('flash_protect', 'led1', 'led2')


def misfits(rows, picture, off=None):
    """[(role, pin, what is wrong)] for the outputs of one board; None = too few known pins to say anything"""
    bad, seen = [], 0
    for r in rows:
        if r['kind'] not in ('out', 'od'):
            continue
        seen += 1
        reg, fn = int(r['fn_reg'], 16), int(r['fn'], 16)
        for when, state, rule in (('with a picture', picture, WITH_PICTURE), ('without a picture', off, WITHOUT)):
            if state is None:
                continue
            p = state.get(reg)
            if r['role'] in LET_GO and p is not None and p.fn == INPUT:
                continue                        # an input here tells nothing about the board
            if p is None or p.fn != fn:
                bad.append((r['role'], r['pin'], '%s: function %s, not %02X' % (when, 'not read' if p is None else '%02X' % p.fn, fn)))
            elif r['role'] in rule and held(p) is not None and (held(p) == int(r['active'])) != rule[r['role']]:
                bad.append((r['role'], r['pin'], '%s: held at %d' % (when, held(p))))
    return bad if seen >= MIN_PINS else None


def boards(plan_set, chip, picture, off=None):
    out = []
    for name, page in sorted(plan_set['boards'].items()):
        bad = misfits(page['pins'], picture, off) if page['chip'] == chip else None
        if bad is not None:
            out.append((name, bad))
    return sorted(out, key=lambda x: len(x[1]))


FN_WORD = {INPUT: 'input', PUSH_PULL: 'push-pull', OPEN_DRAIN: 'open drain'}


def _pin_text(p):
    v = held(p)
    if p.fn == OPEN_DRAIN:
        state = ', not known if held low' if v is None else ', let go' if v else ', held low'
    else:
        state = '' if v is None else ', high' if v else ', low'
    return FN_WORD.get(p.fn, 'function %02X' % p.fn) + state


def report(plan_set, picture_read, off_read=None):
    """(lines of text, name of the recognised board or None)"""
    chip = picture_read['chip']
    if chip is None:
        return ['chip: none this tool knows'], None
    if off_read is not None and off_read['chip'] != chip:
        raise ValueError('the two reads are of two chips')
    plan = plan_set['chips'][chip]
    pic, off = pins(plan, picture_read), pins(plan, off_read) if off_read else None
    out = ['chip: %s' % chip]
    found = boards(plan_set, chip, pic, off)
    hits = [name for name, bad in found if not bad]
    board = hits[0] if len(hits) == 1 else None
    names = {}
    if board:
        out.append('board: %s, known by its pins' % board)
        names = {int(r['fn_reg'], 16): (r['pin'], r['role']) for r in plan_set['boards'][board]['pins']}
    else:
        out.append('board: %s' % ('one of ' + ', '.join(hits) if hits else 'none this tool knows'))
        for name, bad in found[:1] if not hits else ():
            out += ['  nearest %s: %s (pin %s) %s' % (name, role, pin, why) for role, pin, why in bad]

    def pin(reg):
        name, role = names.get(reg, ('-', '-'))
        return '0x%04X' % reg + ('' if name == '-' else ' pin %s' % name) + ('' if role == '-' else ' ' + role)
    if off:
        s = sort_pins(pic, off)
        out += ['moves with the picture: %s: %s -> %s' % (pin(r), _pin_text(pic[r]), _pin_text(off[r])) for r in s['moving']]
        out += ['stays: %s: %s' % (pin(r), _pin_text(pic[r])) for r in s['still']]
    lk = link(plan, picture_read)
    if lk is None:
        out.append('link: the transmitter is off, nothing to read')
    else:
        out.append('link: %d lanes, source lanes %s, order %s, swapped %s' % (
            lk['lanes'], ' '.join(map(str, lk['lane_source'])), lk['lane_order'], ' '.join(map(str, lk['swapped'])) or 'none'))
        out.append('link: %s, spread %s, drive %s, pre-emphasis %s' % (
            '%g Gb/s' % (lk['kbps'] / 1e6) if lk['kbps'] else 'clock %d kb/s, no usual speed' % lk['kbps_counted'],
            'on' if lk['spread'] else 'off', lk['drive'], ' '.join(lk['preemphasis'])))
        out.append('picture to the panel: %d x %d in %d x %d, %s bits a colour' % (
            lk['h active'], lk['v active'], lk['h total'], lk['v total'], lk['bpc']))
    rx = receiver(plan, picture_read)
    if rx:
        out.append('HDMI input: %s, blue and red %s, P and N %s' % (
            'receiver port %d' % rx['port'] if rx['port'] else 'a receiver port this tool does not know',
            *('swapped' if rx[k] else 'as they come' for k in ('swap_br', 'swap_pn'))))
    return out, board


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('what', choices=('plan', 'show'))
    p.add_argument('read', nargs='*')
    p.add_argument('--root', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
    a = p.parse_args()
    if a.what == 'plan':
        print(json.dumps(plans(a.root)))
        return 0
    if not 1 <= len(a.read) <= 2:
        p.error('show: the read with a picture, and the one without if there is one')
    reads = []
    for path in a.read:
        with open(path, encoding='utf-8') as f:
            reads.append(json.load(f))
    lines, board = report(plans(a.root), *reads)
    print('\n'.join(lines))
    return 0 if board else 3


if __name__ == '__main__':
    sys.exit(main())
