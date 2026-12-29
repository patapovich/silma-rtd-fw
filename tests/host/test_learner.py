#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/learner.py: the table from reads recorded on both boards, and moves and search against a made-up learner
that keeps to the rules of spec/learn/README.md."""
import json
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_spec  # noqa: E402
import device_read as D  # noqa: E402
import learner as L  # noqa: E402

P = L.P
SUPPLY, HOT_PLUG = 0x1031, 0x1014       # spec/board/pcb800869_pins.tsv: panel_vcc, hdmi_hpd
fails = 0


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print('FAIL: ' + what)


class Fake:
    """the learner behind the debug slave: RAM, requests that end when the clock passes them, pins as state bytes"""

    def __init__(self, supply=SUPPLY, hot_plug=HOT_PLUG):
        self.ram = {P['LB_BASE'] + i: 0 for i in range(P['LB_LEN'])}
        self.ram.update({P['LB_BASE']: P['LB_MAGIC0_V'], P['LB_BASE'] + 1: P['LB_MAGIC1_V'], P['LB_BASE'] + 2: P['LB_VERSION_V']})
        self.ram.update(zip(range(L.FIRST_BLOCK, L.FIRST_BLOCK + 4), b'F1\x02\x02'))       # its slave is on DDC1
        self.put, self.pins, self.now, self.end, self.was = bytearray(P['LT_LEN']), {}, 0.0, None, None
        self.supply, self.hot_plug, self.sent, self.reply, self.moves = supply, hot_plug, [], b'', []

    def seen(self):
        self.tick()
        return self.pins.get(self.hot_plug, 0) == 1         # pulled low

    def sleep(self, s):
        self.now += s
        self.tick()

    def tick(self):
        if self.end is not None and self.now >= self.end:
            if self.was:
                self.pins[self.was[0]] = self.was[1]
            self.end = None
            self.ram[P['LB_BASE'] + P['LB_SEQ']] = self.ram[P['LB_BASE'] + P['LB_SEQ']] + 1 & 0xFF

    def send(self, b):
        self.sent.append(bytes(b))
        self.tick()
        if b[0] == L.BURST:
            a, n = b[1] << 8 | b[2], b[3]
            d = bytes(self.ram.get(a + i, 0) for i in range(n))
            self.reply = bytes([L.BURST, n]) + d + bytes([sum(d) & 0xFF])
        elif b[0] == P['LN_CMD'] and self.end is None and sum(b[1:-1]) & 0xFF == b[-1]:
            err = self.request(b[1], b[2:-1])
            self.ram[P['LB_BASE'] + P['LB_OP']], self.ram[P['LB_BASE'] + P['LB_ERR']] = b[1], err

    def request(self, op, a):
        self.end, self.was = self.now, None
        row = lambda i: self.put[3 * i:3 * i + 3]           # noqa: E731
        if op == P['LO_PUT']:
            self.put[a[0]:a[0] + len(a) - 1] = a[1:]
            for i, v in enumerate(self.put):
                self.ram[P['LT_BASE'] + P['LT_PINS'] + i] = v
        elif op == P['LO_TAKE']:
            self.n = a[0]
            return P['LE_OK'] if L.table_sum(self.put[:3 * a[0]], a[0]) == a[1] << 8 | a[2] else P['LE_SUM']
        elif op == P['LO_HOLD']:
            self.pins = {0x1000 + row(i)[0]: row(i)[1] for i in range(self.n)}
        elif op in (P['LO_LET'], P['LO_SHOW']):
            pin, off, on = row(a[0])
            self.pins[0x1000 + pin] = on if op == P['LO_SHOW'] else 0
            self.moves.append((op, 0x1000 + pin))
            self.end, self.was = self.now + a[1] * P['LN_TIME_MS'] / 1000, (0x1000 + pin, off)
        elif op == P['LO_ASK']:
            hit = a[0] != P['LN_NO_PIN'] and 0x1000 + row(a[0])[0] == self.supply
            if not hit and self.supply is not None:
                return P['LE_SILENT']
            self.ram[P['LB_BASE'] + P['LB_EDID_N']] = 8
            for i in range(P['LR_LEN']):
                self.ram[P['LR_BASE'] + i] = i
        return P['LE_OK']


def pins_of(name, chip):
    plan = D.plans(ROOT)['chips'][chip]
    with open(os.path.join(ROOT, 'tests', 'host', 'device_reads', name + '.json'), encoding='utf-8') as fh:
        return D.pins(plan, json.load(fh))


def learner(fake, pins):
    log = []
    dev = L.Learner(fake.send, lambda n: fake.reply, fake.sleep, log.append)
    dev.load(pins)
    dev.hold()
    return dev, log


def silent(call):
    try:
        call()
    except L.Silent:
        return True
    return False


def edid_with(d):
    """an EDID whose only content is the detailed timing D"""
    e = bytearray(bytes.fromhex('00ffffffffffff00') + bytes(46) + d + bytes(55))
    return bytes(e + bytes([-sum(e) & 0xFF]))


def look(crc, **more):
    good = {'sink': bytes.fromhex('0100777701010000'), 'errors': bytes.fromhex('0080008000800080'), 'fifo': 0, 'pattern': 0x42}
    return dict(good, crc=crc.to_bytes(6, 'big'), **more)


def panel_tests(name):
    """the panel's data, from the factory firmware's link and an EDID"""
    plan = D.plans(ROOT)['chips']['rl6492']
    with open(os.path.join(ROOT, 'tests', 'host', 'device_reads', name + '.json'), encoding='utf-8') as fh:
        link = D.link(plan, json.load(fh))
    # 205.34 MHz, 2048 + 160 (112, 4) x 1536 + 14 (8, 2)
    edid = edid_with(bytes.fromhex('365000a080000e60700482000000000000') + b'\x18')
    t = L.edid_timing(edid)
    check(t == {'dclk_freerun_khz': 205340, 'h_total': 2208, 'h_active': 2048, 'h_start': 48, 'h_sync': 4, 'v_total': 1550,
                'v_active': 1536, 'v_start': 6, 'v_sync': 2}, 'EDID timing: %r' % t)
    check(L.edid_timing(edid[:-1] + b'\0') is None and L.edid_timing(b'') is None, 'an EDID with a wrong sum has no timing')
    v = L.panel_values(edid, link)
    check((v['link_rate'], v['lanes'], v['drive'], v['preemph'], v['bpc'], v['ssc']) == (0x0A, 4, 0xBE, 4, 8, 0), 'link: %r' % v)
    check(L.panel_values(b'', link)['v_total'] == 1552, 'without an EDID: the timing the factory firmware told the panel')
    data = L.panel_data(v, link)
    check(len(data) == P['LD_USED'] and data[P['LD_PORT']:] == bytes((0x0F, 0x32, 0x10, 0x1B)), 'data: how the lanes are wired')
    check(data[14:30] == b''.join(n.to_bytes(2, 'little') for n in (2208, 2048, 48, 4, 1550, 1536, 6, 2)), 'data: the timing')
    for odd in ({'lanes': 2}, {'kbps': None}, {'preemphasis': ['04', '04', '04', '05']}):
        try:
            L.panel_values(edid, dict(link, **odd))
            check(False, 'a link nobody tried is taken: %r' % odd)
        except L.Refused:
            pass

    seen = {n: look(c) for n, c in (('black', 0), ('red', 0x0F), ('green', 0x33), ('blue', 0x55), ('white', 0x0F ^ 0x33 ^ 0x55))}
    check(L.colour_faults(seen) == [], 'colours: good ones pass')
    for name, odd in (('red', look(0x0E)), ('green', look(0x33, sink=bytes.fromhex('0100777301010000'))),
                      ('blue', look(0x55, errors=bytes.fromhex('0180008000800080'))), ('white', look(0x69, fifo=0x80)),
                      ('black', look(0, pattern=0x02)), ('white', look(0x69, sink=bytes.fromhex('0100777701000000')))):
        check(len(L.colour_faults(dict(seen, **{name: odd}))) == 1, 'colours: a fault in %s is seen' % name)


class Keys:
    """the key converter: lines at rest, and a person who presses what they are told to"""
    rest = (0xF8, 0xF8, 0xF8, 0xF8)

    def __init__(self, ladder, stuck=False):
        self.ladder, self.now, self.down, self.stuck, self.lines, self.until = ladder, 0.0, None, stuck, None, 0.0

    def keys(self, lines):
        self.lines = lines

    def sleep(self, s):
        self.now += s

    def tell(self, name):
        self.down, self.until = name, self.now + 1.5

    def key_values(self):
        v = list(self.rest)
        if self.down and (self.stuck or self.now < self.until) and self.now > self.until - 1.0:
            for line, x in self.ladder[self.down]:
                v[line] = x if self.now > self.until - 0.9 else 0x80        # on its way there
        return bytes(v)


def key_tests(picture):
    lines = L.key_lines(picture, 'rl6492')
    check(lines == [0, 1, 3], 'keys: the lines of the factory firmware: %r' % lines)
    ladder = {'press': [(1, 0x10)], 'up': [(1, 0x28)], 'down': [(1, 0x40)]}
    k = Keys(ladder)
    got = L.buttons(k, lines, list(ladder), k.tell)
    check(k.lines == lines and got == {'press': (1, 0x08, 0x18), 'up': (1, 0x20, 0x30), 'down': (1, 0x38, 0x48), 'idle': (1, 0xF8, 0xF8)}, 'keys: %r' % got)
    k = Keys({'menu': [(0, 0x48)], 'power': [(1, 0xD0)]})
    got = L.buttons(k, lines, list(k.ladder), k.tell)
    check(got == {'menu': (0, 0x40, 0x50), 'power': (1, 0xC8, 0xD8), 'idle': (0, 0xE8, 0xFF)}, 'keys on two lines: %r' % got)
    boot = board_spec.boot(L.ROOT, 'rl6492')['pins_buttons'].split(';')
    with open(os.path.join(ROOT, 'spec', 'chip', 'rl6492', 'pins.tsv'), encoding='utf-8') as fh:
        pins = dict(re.findall(r'(?m)^(0x[0-9A-F]{4})\t[^\t]*\t(\d+)\t', fh.read()))
    check(['pin ' + pins.get('0x%04X' % reg, '?') for reg in L.KEY_PINS['rl6492']] == boot, 'keys: the pins of the lines: %r' % boot)
    for what, k in (('two buttons alike', Keys({'a': [(1, 0x10)], 'b': [(1, 0x18)]})), ('two lines at once', Keys({'a': [(1, 0x10), (3, 0x10)]})),
                    ('nothing pressed', Keys({'a': []})), ('a button that stays down', Keys({'a': [(1, 0x10)]}, stuck=True))):
        try:
            L.buttons(k, lines, list(k.ladder), k.tell, wait_s=4.0)
            check(False, 'keys: %s is taken' % what)
        except L.Refused:
            pass


def clock_tests():
    class Clock(Fake):
        rate = 1000.0

        def send(self, b):
            n = int(self.now * self.rate) + 0x1F0                      # a carry between two looks comes along
            self.ram.update({L.ST_PASSES + i: n >> 8 * (3 - i) & 0xFF for i in range(4)})
            Fake.send(self, b)
    for rate, khz in ((1000.0, 14318), (1000.0 * 27000 / 14318, 27000)):
        f = Clock()
        f.rate = rate
        dev = L.Learner(f.send, lambda n: f.reply, f.sleep)
        got = dev.crystal_khz(lambda: f.now)
        check(abs(got / khz - 1) < 0.003, 'crystal: %.0f kHz, not %d' % (got, khz))


def main(names):
    panel_tests(names[0])
    key_tests(pins_of(names[0], 'rl6492'))
    clock_tests()
    with open(os.path.join(ROOT, 'lib', 'records.h'), encoding='utf-8') as fh, open(os.path.join(ROOT, 'kernel', 'kshared.h'), encoding='utf-8') as fk:
        at = [int(m.group(1), 16) for m in (re.search(r'#define ST_PASSES +0x(\w+)u', fh.read()), re.search(r'#define X_STATUS +0x(\w+)u', fk.read()))]
    check(L.ST_PASSES == sum(at), 'the counter of the main loop')
    with open(os.path.join(ROOT, 'loader', 'learn_prot.h'), encoding='utf-8') as fh:
        defined = set(re.findall(r'^#define (L[A-Z]_\w+)', fh.read(), re.M))
    check(defined == set(L.P), 'numbers the host side does not see: %s' % sorted(defined ^ set(L.P)))
    pins, unclear = L.table(pins_of(names[0], 'rl6492'), pins_of(names[1], 'rl6492'))
    at = {p.pin: (p.off, p.on) for p in pins}
    check(not unclear and at[SUPPLY] == (0x01, 0x11) and at[HOT_PLUG] == (0x01, 0x01), 'table: supply and hot plug of the PCB800869')
    check(at[0x1033] == (0x12, 0x02), 'table: the backlight pin is let go without a picture, held low with one')
    check({pins[i].pin for i in L.moving(pins)} == {SUPPLY, 0x1033}, 'table: supply and backlight move')
    check(all(p.off & 3 in (0, 1, 2) and p.on & 3 in (0, 1, 2) for p in pins), 'table: plain outputs only')
    check(not {0x1000 + n for n in range(0x20, 0x2A)} & set(at), 'table: no pin of the eDP port')
    odd = {0x1010: D.Pin(D.OPEN_DRAIN, 0), 0x1011: D.Pin(D.INPUT, 1), 0x1012: D.Pin(3, 1), 0x1013: D.Pin(D.PUSH_PULL, 1, 1)}
    got, unclear = L.table(odd, odd)
    check([p.pin for p in got] == [0x1013] and unclear == [0x1010], 'table: an open drain that reads 0 without its latch is not guessed')

    f = Fake()
    dev, log = learner(f, pins)
    check(max(len(b) for b in f.sent) <= 1 + 15, 'a request fits the buffer of the slave')
    roles, panel = L.search(dev, f.seen, leave=(0x100F,))
    check(roles == {'hdmi hot plug': HOT_PLUG, 'panel supply': SUPPLY} and len(panel['edid']) == 128, 'search: %r' % roles)
    let = [pin for op, pin in f.moves if op == P['LO_LET']]
    check(0x100F not in let and let[-1] == HOT_PLUG and len(set(let)) == len(let), 'search: a pin of LEAVE is not let go')
    check(all(f.pins[p.pin] == p.off for p in pins), 'search: every pin is back at its end')
    check(len([t for t in log if t.startswith('let go')]) == len(let) and '1014 for 1000 ms, then 01 again' in '\n'.join(log), 'every move is in the log')

    roles, panel = L.search(learner(Fake(supply=None), pins)[0], lambda: False)
    check(roles == {'hdmi hot plug': None, 'panel supply': None} and panel, 'search: a panel that is on without any pin has no supply pin')
    dev, _ = learner(Fake(supply=0x1099), pins)
    roles, panel = L.search(dev, dev.send.__self__.seen, leave=(0x100F,))
    check(panel is None and roles['panel supply'] is None, 'search: a panel that never answers')

    f = Fake()
    dev, _ = learner(f, pins)
    f.ram[P['LB_BASE']] = 0
    check(silent(dev.block), 'another firmware is not taken for the learner')
    f.ram[P['LB_BASE']] = P['LB_MAGIC0_V']
    check(not silent(dev.block), 'the learner is')
    dev.recv = lambda n: b'\xff' * n
    check(silent(dev.block), 'a broken reply is no block')
    if len(names) > 2:
        t, _ = L.table(pins_of(names[2], 'rl6432'), pins_of(names[2], 'rl6432'))
        check(not L.moving(t) and len(t) >= D.MIN_PINS, 'table: the RTD2556T board, one read twice: nothing moves')


if __name__ == '__main__':
    main(sys.argv[1:] or ['pcb800869_picture', 'pcb800869_off', 'rtd2556t_97_picture'])
    print('%s: test_learner (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)
