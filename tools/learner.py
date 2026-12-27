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

Found = collections.namedtuple('Found', 'pin off on')           # function register, state bytes of the table


class Refused(Exception):
    """the learner did not do what it was asked"""


class Silent(Exception):
    """no answer, or a broken one"""


def protocol(root=ROOT):
    """the numbers of loader/learn_prot.h, the one source of both sides"""
    out = {}
    with open(os.path.join(root, 'loader', 'learn_prot.h'), encoding='utf-8') as fh:
        for m in re.finditer(r'^#define ((?:LN|LO|LE|LB|LS|LP|LR|LT)_\w+)\s+(0x[0-9A-Fa-f]+|\d+)u?\b', fh.read(), re.M):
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


def table(picture, off):
    """two results of device_read.pins() -> (pins of the table, function registers left out because a read is unclear).
    In the table: every pin that is an output in one of the reads. An input stays what it is: nothing drives it"""
    out, unclear = [], []
    for reg in sorted(picture):
        p, q = picture[reg], off.get(reg)
        outs = (D.PUSH_PULL, D.OPEN_DRAIN)
        if q is None or (p.fn not in outs and q.fn not in outs):
            continue
        a, b = state(q), state(p)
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
            b = self.block()
            if b[P['LB_SEQ']] != seq:
                break
            if left <= 0:
                raise Silent('%s: no end' % op)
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
