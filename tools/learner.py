#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""learner.py - the host's side of the learner image (spec/learn/README.md)

Two reads of the working device (tools/device_read.py, with a picture and without one) become the table of its pins;
the learner on the same device then holds the pins as read without a picture and moves one at a time, and the search
finds out which pin does what. Nothing here opens a device: the caller gives send(bytes) and read(n), a write to and a
read from the debug slave 0x35, and sleep(seconds). Every move goes to log(text) before it is made.
"""
import collections
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import device_read as D  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FN_BASE = 0x1000                # spec/flash/device_read.tsv: the function register of pin 0
BURST = 0xBB                    # spec/debug_slave.md
BURST_MAX = 13
REPLY_S = 0.003                 # spec/debug_slave.md: at least 1 ms from a command to its reply
POLL_S = 0.02
NONE16 = 0xFFFF
KEY_FN = 0x03                   # code of a pin that is on the key converter
KEY_PINS = {'rl6492': (0x103A, 0x103B, 0x103C, 0x103D)}     # spec/chip/rl6492/boot.tsv pins_buttons: the pins of its lines 0 to 3
KEY_RESULT = 0xFF09             # spec/chip/rl6492/regs.tsv: result of line 0, the others follow
KEY_STEP = 8                    # the converter has 5 bits, at the top of the byte
XTAL_KHZ = 14318                # the crystal the learner's clock setting is made for
FIRST_BLOCK = 0xD840            # spec/first.md "Status": the block of a first image, and the learner is one
ST_PASSES = 0xD808              # main loop passes, high byte first: the learner's loop makes one a millisecond (lib/records.h)

Found = collections.namedtuple('Found', 'pin off on')           # function register, state bytes of the table


class Refused(Exception):
    """the learner did not do what it was asked"""


class Silent(Exception):
    """no answer, or a broken one"""


def protocol(root=ROOT):
    """the numbers of loader/learn_prot.h, the one source of both sides"""
    out = {}
    with open(os.path.join(root, 'loader', 'learn_prot.h'), encoding='utf-8') as fh:
        for m in re.finditer(r'^#define ((?:LN|LO|LE|LB|LS|LP|LR|LT|LD|LK)_\w+)\s+(0x[0-9A-Fa-f]+|\d+)u?\b', fh.read(), re.M):
            out[m.group(1)] = int(m.group(2), 0)
    return out


P = protocol()
ERRORS = {v: k for k, v in P.items() if k.startswith('LE_')}


def state(pin):
    """one read pin as a byte of the table; None = the read does not tell it"""
    if pin.fn == D.INPUT:
        return 0
    if pin.fn not in (D.PUSH_PULL, D.OPEN_DRAIN) or D.held(pin) is None:
        return None
    return pin.fn | (P['LT_HIGH'] if D.held(pin) else 0)


def table(picture, off, more=()):
    """two results of device_read.pins() -> (pins of the table, function registers left out because a read is unclear).
    In the table: every pin that is an output in one of the reads. An input stays what it is: nothing drives it.
    MORE: further reads with a picture. A light may stand with a picture as it does without one, by chance; a pin that
    is the same in the first two reads counts as in the first of these that shows it in another state"""
    out, unclear = [], []
    for reg in sorted(picture):
        p, q = picture[reg], off.get(reg)
        outs = (D.PUSH_PULL, D.OPEN_DRAIN)
        if q is None or (p.fn not in outs and q.fn not in outs):
            continue
        a, b = state(q), state(p)
        for r in more:
            c = state(r[reg]) if a == b and reg in r else None
            b = b if c is None else c
        if a is None or b is None:
            unclear.append(reg)
        else:
            out.append(Found(reg, a, b))
    return out, unclear


def moving(pins):
    return [i for i, p in enumerate(pins) if p.off != p.on]


def still(pins):
    return [i for i, p in enumerate(pins) if p.off == p.on]


def table_bytes(pins):
    return b''.join(bytes((p.pin - FN_BASE, p.off, p.on)) for p in pins)


def table_sum(data, n):
    """loader/learn_pins.c table_sum()"""
    a = b = n
    for x in data:
        a = (a + x) & 0xFF
        b = (b + a) & 0xFF
    return b << 8 | a


class Learner:
    def __init__(self, send, read, sleep, log=lambda text: None):
        self.send, self.recv, self.sleep, self.log = send, read, sleep, log
        self.pins = []

    def peek(self, addr, n):
        out = b''
        while len(out) < n:
            a, k = addr + len(out), min(BURST_MAX, n - len(out))
            head = [a >> 8, a & 0xFF, k, 1]
            self.send(bytes([BURST] + head + [sum(head) & 0xFF]))
            self.sleep(REPLY_S)
            r = bytes(self.recv(k + 3))
            if len(r) != k + 3 or r[0] != BURST or r[1] != k or sum(r[2:-1]) & 0xFF != r[-1]:
                raise Silent('read of %04X: %s' % (a, r.hex(' ')))
            out += r[2:-1]
        return out

    def block(self):
        b = self.peek(P['LB_BASE'], P['LB_EFUSE'] + 2)
        if (b[0], b[1]) != (P['LB_MAGIC0_V'], P['LB_MAGIC1_V']):
            raise Silent('no learner there: %s' % b[:4].hex(' '))
        if b[P['LB_VERSION']] != P['LB_VERSION_V']:
            raise Silent('learner of version %d, this tool knows %d' % (b[P['LB_VERSION']], P['LB_VERSION_V']))
        return b

    def ask(self, op, args=(), wait=3.0, during=None):
        """one request to its end -> the block; during() is called once while it is under way"""
        seq = self.block()[P['LB_SEQ']]
        body = [P[op]] + list(args)
        self.send(bytes([P['LN_CMD']] + body + [sum(body) & 0xFF]))
        self.sleep(REPLY_S)
        seen = during() if during else None
        left = wait
        while True:
            try:
                b = self.block()
            except (Silent, OSError) as e:              # a pin that is let go may be one the cable's bus needs
                b, why = None, e
            if b and b[P['LB_SEQ']] != seq:
                break
            if left <= 0:
                raise Silent('%s: no end%s' % (op, '' if b else ' (%s)' % why))
            self.sleep(POLL_S)
            left -= POLL_S
        if b[P['LB_SEQ']] != (seq + 1) & 0xFF or b[P['LB_OP']] != P[op]:
            raise Silent('%s: another request ended' % op)
        if b[P['LB_ERR']] != P['LE_OK']:
            raise Refused('%s: %s, pin %d' % (op, ERRORS.get(b[P['LB_ERR']], b[P['LB_ERR']]), b[P['LB_PIN']]))
        return (b, seen) if during else b

    def name(self, i):
        p = self.pins[i]
        return 'pin register %04X' % p.pin

    def load(self, pins):
        """the table over the cable, checked there; no pin moves"""
        data = table_bytes(pins)
        room = P['LN_ARGS_MAX'] - 4
        for at in range(0, len(data), room):
            self.ask('LO_PUT', [at] + list(data[at:at + room]))
        s = table_sum(data, len(pins))
        self.ask('LO_TAKE', [len(pins), s >> 8, s & 0xFF])
        if self.peek(P['LT_BASE'] + P['LT_PINS'], len(data)) != data:
            raise Silent('the table reads back wrong')
        self.pins = list(pins)

    def hold(self):
        self.log('hold: %d pins as read without a picture' % len(self.pins))
        return self.ask('LO_HOLD')

    def let(self, i, ms, during=None):
        self.log('let go: %s for %d ms, then %02X again' % (self.name(i), ms, self.pins[i].off))
        return self.ask('LO_LET', [i, ms // P['LN_TIME_MS']], during=during)

    def show(self, i, ms, during=None):
        self.log('show: %s = %02X for %d ms, then %02X again' % (self.name(i), self.pins[i].on, ms, self.pins[i].off))
        return self.ask('LO_SHOW', [i, ms // P['LN_TIME_MS']], during=during)

    def on(self, i):
        self.log('on: %s = %02X' % (self.name(i), self.pins[i].on))
        return self.ask('LO_ON', [i])

    def off(self, i):
        self.log('off: %s = %02X' % (self.name(i), self.pins[i].off))
        return self.ask('LO_OFF', [i])

    def free(self):
        self.log('free: every pin let go')
        return self.ask('LO_FREE')

    def panel(self, i=None):
        """who is the panel, with pin I as read with a picture meanwhile -> dict, None = it does not answer"""
        self.log('ask the panel' + ('' if i is None else ', %s = %02X meanwhile, then %02X again' % (
            self.name(i), self.pins[i].on, self.pins[i].off)))
        try:
            b = self.ask('LO_ASK', [P['LN_NO_PIN'] if i is None else i])
        except Refused as e:
            if 'LE_SILENT' in str(e):
                return None
            raise
        r = self.peek(P['LR_BASE'], P['LR_LEN'])
        ms = [b[P[k]] << 8 | b[P[k] + 1] for k in ('LB_RISE', 'LB_ANSWER')]
        return {'caps': r[P['LR_CAPS']:P['LR_STATUS']], 'status': r[P['LR_STATUS']:P['LR_EDID']],
                'edid': r[P['LR_EDID']:P['LR_EDID'] + 16 * b[P['LB_EDID_N']]],
                'hot_plug_ms': None if ms[0] == NONE16 else ms[0], 'answer_ms': ms[1],
                'hot_plug_before': bool(b[P['LB_HPD']] & 1)}


    def link_state(self):
        """what LINK, COLOUR and DARK leave in the block and the answer -> dict"""
        b = self.peek(P['LB_BASE'] + P['LB_LINK'], P['LB_LINKPIN'] - P['LB_LINK'] + 1)
        r = self.peek(P['LR_BASE'] + P['LR_SINK'], P['LR_LEVELS'] + 4 - P['LR_SINK'])
        at = lambda k, n: r[P[k] - P['LR_SINK']:P[k] - P['LR_SINK'] + n]        # noqa: E731
        out = {k[3:].lower(): b[P[k] - P['LB_LINK']] for k in ('LB_LINK', 'LB_TRAIN', 'LB_TRIES', 'LB_CMU', 'LB_PHY', 'LB_FIFO',
                                                              'LB_PATTERN', 'LB_FRAMES')}
        return dict(out, sink=at('LR_SINK', 8), errors=at('LR_ERRORS', 8), crc=at('LR_CRC', 6), levels=at('LR_LEVELS', 4))

    def setup(self, data):
        """the panel's data over the cable, checked there; nothing moves"""
        room = P['LN_ARGS_MAX'] - 4
        for at in range(0, len(data), room):
            self.ask('LO_DATA', [at] + list(data[at:at + room]))
        s = table_sum(data, len(data))
        self.ask('LO_SETUP', [len(data), s >> 8, s & 0xFF])
        if self.peek(P['LD_BASE'], len(data)) != data:
            raise Silent('the panel\'s data reads back wrong')

    def link(self, i=None):
        """the link trained, with pin I as read with a picture from now on, and a black picture on it"""
        self.log('link' + ('' if i is None else ': %s = %02X until dark' % (self.name(i), self.pins[i].on)))
        self.ask('LO_LINK', [P['LN_NO_PIN'] if i is None else i], wait=8.0)
        return self.link_state()

    def colour(self, rgb):
        self.ask('LO_COLOUR', list(rgb))
        return self.link_state()

    def dark(self):
        """picture and link off, every kept pin back"""
        self.log('dark: link off, every kept pin as read without a picture')
        return self.ask('LO_DARK')


    def keys(self, lines):
        """the pins of these lines of the key converter on it; it runs from now on"""
        self.log('keys: lines %s on the converter' % ' '.join(map(str, lines)))
        return self.ask('LO_KEYS', [sum(1 << n for n in set(lines))])

    def key_values(self):
        """the last result of the converter's four lines"""
        return self.peek(KEY_RESULT, P['LN_LINES'])

    def ddc_channel(self):
        """the chip's DDC channel behind the cable: the learner's debug slave goes round them and stays where a host talks to it"""
        b = self.peek(FIRST_BLOCK, 4)
        return b[3] - 1 if b[:2] == b'F1' and 1 <= b[3] <= 4 else None

    def crystal_khz(self, clock, seconds=5.0):
        """the frequency of the board's crystal: the learner's milliseconds against CLOCK() of the host"""
        def at():
            for _ in range(5):                              # the counter must not carry inside the look
                t0, a, t1, b = clock(), self.peek(ST_PASSES, 4), clock(), self.peek(ST_PASSES, 4)
                if a[:3] == b[:3]:
                    return (t0 + t1) / 2, int.from_bytes(a, 'big')
            raise Silent('the counter of the main loop does not hold still')
        t0, n0 = at()
        self.sleep(seconds)
        t1, n1 = at()
        return XTAL_KHZ * (n1 - n0) / ((t1 - t0) * 1000)


def colours(dev):
    """every colour of COLOURS on a trained link -> {name: link_state()}"""
    return collections.OrderedDict((name, dev.colour(rgb)) for name, rgb in COLOURS.items())


def search(dev, seen, leave=()):
    """which pin is the panel's supply, and which one shows the hot plug to the computer -> (roles, panel or None)

    seen(): does the computer see a monitor now? LEAVE: function registers that are not let go (a switch of a voltage
    that a cable could carry out of the board). A pin whose job is not found stays held as it was read."""
    roles = collections.OrderedDict((('hdmi hot plug', None), ('panel supply', None)))
    if seen():
        for i in still(dev.pins):
            if dev.pins[i].pin in leave:
                continue
            if not dev.let(i, 1000, during=lambda: _gone(dev, seen))[1]:
                continue
            roles['hdmi hot plug'] = dev.pins[i].pin
            break
    else:
        for i in moving(dev.pins):
            if dev.show(i, 1000, during=lambda: _came(dev, seen))[1]:
                roles['hdmi hot plug'] = dev.pins[i].pin
                break
    panel = dev.panel()
    if panel is None:
        for i in moving(dev.pins):
            panel = dev.panel(i)
            if panel is not None:
                roles['panel supply'] = dev.pins[i].pin
                break
    return roles, panel


# ---- what only a person can tell (spec/learn/README.md "The person")
LIGHT, SUPPLY = 'backlight enable', 'panel supply'
Lamp = collections.namedtuple('Lamp', 'pin colour lit')         # function register, colour, the state byte it is lit in


def by_eye(dev, roles, look, times=5, lit=False):
    """the jobs of the pins that move with the picture and whose job no search found -> (roles, lamps, left)

    look(show): the person watches while show() puts the pin for a second as with a picture, as often as they like up to
    TIMES; it returns None (nothing to see), 'screen' (the screen gets light) or (colour, lit): a lamp, and whether it is lit
    during the second. The panel's supply shows nothing: when the device did not name it, the one pin that is left over
    is it, or a pin that must go with it. More than one left: none is named, all are switched with the picture. Nothing is
    named either while the light of the screen is not found: the pin may be that one. LIT: the screen is lit with no pin moved,
    so no pin has that job."""
    roles, lamps, left = dict(roles), [], []
    for i in moving(dev.pins):
        p = dev.pins[i]
        if p.pin in roles.values():
            continue
        shown = [0]

        def show():
            if shown[0] < times:
                shown[0] += 1
                dev.show(i, 1000)
        seen = look(show)
        if seen == 'screen':
            if roles.get(LIGHT):
                raise Refused('two pins make the screen light: %04X and %04X' % (roles[LIGHT], p.pin))
            roles[LIGHT] = p.pin
        elif seen is not None:
            lamps.append(Lamp(p.pin, seen[0], p.on if seen[1] else p.off))
        else:
            left.append(p.pin)
    if not roles.get(SUPPLY) and len(left) == 1 and (lit or roles.get(LIGHT)):
        roles[SUPPLY] = left.pop()
    return roles, lamps, left


def key_lines(picture, chip):
    """the lines of the key converter whose pins the factory firmware had on it"""
    return [n for n, reg in enumerate(KEY_PINS[chip]) if reg in picture and picture[reg].fn == KEY_FN]


def buttons(dev, lines, names, tell, wait_s=20.0):
    """each button of NAMES pressed once, tell(name) asks for it -> {name: (line, lowest, highest value that means it)},
    and last 'idle': the same for no button, on the first line that has one

    A button counts when one line has left its value at rest and holds still for a quarter of a second. Its window is one step
    of the converter wider on each side than the value seen; two buttons whose windows meet are refused."""
    dev.keys(lines)
    dev.sleep(0.2)
    rest = _steady(dev, lines, None, wait_s)
    if rest is None:
        raise Refused('the button lines do not hold still while no button is pressed')
    out = collections.OrderedDict()
    for name in names:
        tell(name)
        v = _steady(dev, lines, lambda x: [n for n in lines if abs(x[n] - rest[n]) > KEY_STEP], wait_s)
        if v is None:
            raise Refused('no line changed for the button "%s"' % name)
        moved = [n for n in lines if abs(v[n] - rest[n]) > KEY_STEP]
        if len(moved) != 1:
            raise Refused('the button "%s" moves the lines %s' % (name, ' '.join(map(str, moved))))
        n = moved[0]
        lo, hi = max(0, v[n] - KEY_STEP), min(0xFF, v[n] + KEY_STEP)
        for other, (line, a, b) in out.items():
            if line == n and lo <= b and a <= hi:
                raise Refused('"%s" and "%s" read alike' % (other, name))
        out[name] = (n, lo, hi)
        if _steady(dev, lines, lambda x: all(abs(x[n] - rest[n]) <= KEY_STEP for n in lines), wait_s) is None:
            raise Refused('the button "%s" does not come back' % name)
    used = sorted({w[0] for w in out.values()})
    if len(used) > 1:                           # with two lines one range holds for both: up to 255, from two steps under the rest or above every button
        lo = max(min(rest[n] for n in used) - 2 * KEY_STEP, max(w[2] for w in out.values()) // KEY_STEP * KEY_STEP + KEY_STEP)
        if lo > min(rest[n] for n in used):
            raise Refused('a button reads almost as no button does')
        out['idle'] = (used[0], lo, 0xFF)
    elif used:
        out['idle'] = (used[0], rest[used[0]], rest[used[0]])
    return out


def _steady(dev, lines, want, wait_s, n=12):
    """the values of the lines once N looks in a row were alike and WANT holds for them; None = not within WAIT_S"""
    last, same = None, 0
    for _ in range(int(wait_s / POLL_S)):
        v = dev.key_values()
        same = same + 1 if last is not None and all(abs(v[k] - last[k]) <= KEY_STEP for k in lines) else 0
        last = v if same == 0 else last
        if same >= n and (want is None or want(v)):
            return v
        dev.sleep(POLL_S)
    return None


# ---- the panel's data (spec/learn/README.md "Link and colours")
KBPS_CODE = {1620000: 0x06, 2700000: 0x0A}      # DPCD 0x100
EDID_DTD = 54                                   # the first detailed timing of block 0


def edid_timing(edid):
    """the first detailed timing of an EDID -> dict in the names of struct panel_profile, clock in kHz; None = there is none"""
    if len(edid) < 128 or sum(edid[:128]) & 0xFF or not any(edid[EDID_DTD:EDID_DTD + 2]):
        return None
    d = edid[EDID_DTD:EDID_DTD + 18]
    khz = (d[0] | d[1] << 8) * 10
    ha, hb = d[2] | (d[4] & 0xF0) << 4, d[3] | (d[4] & 0x0F) << 8
    va, vb = d[5] | (d[7] & 0xF0) << 4, d[6] | (d[7] & 0x0F) << 8
    hf, hs = d[8] | (d[11] & 0xC0) << 2, d[9] | (d[11] & 0x30) << 4
    vf, vs = d[10] >> 4 | (d[11] & 0x0C) << 2, d[10] & 0x0F | (d[11] & 0x03) << 4
    return {'dclk_freerun_khz': khz, 'h_total': ha + hb, 'h_active': ha, 'h_start': hb - hf, 'h_sync': hs,
            'v_total': va + vb, 'v_active': va, 'v_start': vb - vf, 'v_sync': vs}


def factory_timing(link, hz=60):
    """the timing the factory firmware told the panel, from device_read.link(); it names no clock: at HZ frames a second"""
    t = {k: link[k.replace('_', ' ')] for k in ('h_total', 'h_active', 'h_start', 'h_sync', 'v_total', 'v_active', 'v_start', 'v_sync')}
    t['dclk_freerun_khz'] = t['h_total'] * t['v_total'] * hz // 1000
    return t


def panel_values(edid, link):
    """the rows of a panel table that the device told: timing by the panel, link by the factory firmware's (it ran)"""
    t = edid_timing(edid)
    if t is None or (t['h_active'], t['v_active']) != (link['h active'], link['v active']):
        t = factory_timing(link)
    if link['lanes'] != 4 or link['kbps'] not in KBPS_CODE or len(set(link['preemphasis'])) != 1:
        raise Refused('a link this learner cannot train: %d lanes, %s kb/s, pre-emphasis %s' % (
            link['lanes'], link['kbps'], ' '.join(link['preemphasis'])))
    return dict(t, link_rate=KBPS_CODE[link['kbps']], lanes=4, bpc=link['bpc'], ssc=int(link['spread']),
                drive=int(link['drive'], 16), preemph=int(link['preemphasis'][0], 16))


def first_panel(root=ROOT):
    """the rows of the first board and its panel: what no device tells (the waits) is taken from them"""
    import gen_panel as G
    import target
    return G.profile(root, target.load(root, target.first_board(root)))[0]


def panel_data(values, link, chip='rl6492', root=ROOT):
    """VALUES in place of the rows of the first panel, everything else by its formulas -> the bytes of LD_BASE"""
    import gen_panel as G
    rows = first_panel(root)
    for k, v in values.items():
        rows[k] = dict(rows[k], value=str(v))
    header = G.read(os.path.join(root, G.HEADER))
    fmac = G.macros(G.read(os.path.join(root, 'chip', chip, 'fields.h')))
    fit = G.read(os.path.join(root, 'chip', chip, 'chip_dpll_fit.h'))
    fmac.update({m.group(1): int(m.group(2)) for m in G.CHIPDEFINE.finditer(fit)})
    hmac = G.macros(header)
    g, out = G.Gen(rows, hmac, fmac), b''
    for member, typ, n in G.layout(header, hmac):
        width = 2 if typ == 'uint16_t' else 1               # sdcc for this MCU: low byte first, no gaps
        paths = [member] if n is None else [p for p in rows if p.startswith(member + '.')]
        if n is not None and not paths[0].rsplit('.', 1)[1].isdigit():      # named slots
            paths.sort(key=lambda p: hmac[p.rsplit('.', 1)[1]])
        for p in paths:
            g.define(p, G.LIMIT[typ])
            out += g.vals[p].to_bytes(width, 'little')
    if len(out) != P['LD_PORT']:
        raise ValueError('struct panel_profile has %d bytes, LD_PORT says %d' % (len(out), P['LD_PORT']))
    src = link['lane_source']
    return out + bytes((sum(1 << n for n in link['swapped']), src[3] << 4 | src[2], src[1] << 4 | src[0], int(link['lane_order'], 16)))


COLOURS = collections.OrderedDict((('black', (0, 0, 0)), ('red', (255, 0, 0)), ('green', (0, 255, 0)), ('blue', (0, 0, 255)),
                                   ('white', (255, 255, 255))))
LANES_GOOD = (0x77, 0x77)                       # DPCD 202, 203: clock, equalisation and symbols of four lanes


def colour_faults(seen):
    """what is wrong with the looks of COLOURS -> [text]; the display CRC is linear: black is 0, white = red ^ green ^ blue"""
    out = []
    for name, c in seen.items():
        s, e = c['sink'], c['errors']
        if tuple(s[2:4]) != LANES_GOOD or not s[4] & 1 or not s[5] & 1:
            out.append('%s: link or picture not in step, DPCD 202-205 %s' % (name, s[2:6].hex(' ')))
        if any((e[i] | (e[i + 1] & 0x7F) << 8) and e[i + 1] & 0x80 for i in range(0, 8, 2)):
            out.append('%s: symbol errors, DPCD 210-217 %s' % (name, e.hex(' ')))
        if c['fifo'] & 0x80 or c['pattern'] & 0xF0 != 0x40:
            out.append('%s: transmitter, FIFO %02X, pattern %02X' % (name, c['fifo'], c['pattern']))
    crc = {n: int.from_bytes(c['crc'], 'big') for n, c in seen.items()}
    if crc['black'] or crc['red'] ^ crc['green'] ^ crc['blue'] != crc['white'] or len({crc[n] for n in COLOURS}) != 5:
        out.append('display CRC: %s' % ' '.join('%s %012X' % x for x in crc.items()))
    return out


def _within(dev, test):
    for _ in range(35):                         # 0.7 s of the second a pin is moved for
        if test():
            return True
        dev.sleep(POLL_S)
    return False


def _gone(dev, seen):
    return _within(dev, lambda: not seen())


def _came(dev, seen):
    return _within(dev, seen)
