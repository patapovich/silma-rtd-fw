#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/learn_walk.py: the whole walk on a made-up board that has the recorded pins and link of the PCB800869 and the
panel's own answers. The person sees only what the pins of that board would show: a light needs its pin, a picture needs the link,
the light and the supply. No answer is given by the number of its question."""
import io
import json
import os
import re
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.join(ROOT, 'tests', 'host')]
import device_read as D  # noqa: E402
import learner as L  # noqa: E402
import learn_walk as W  # noqa: E402
import test_learner as T  # noqa: E402

P = L.P
CHIP, BOARD = 'rl6492', 'pcb800869'
with open(os.path.join(ROOT, 'board', BOARD, 'board.mk'), encoding='utf-8') as mk:
    PANEL = re.search(r'^PANEL\s*[:?]?=\s*(\S+)', mk.read(), re.M).group(1)      # the person types it as its label has it, in capitals
fails = 0


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print('FAIL: ' + what)


def recorded(name):
    with open(os.path.join(ROOT, 'tests', 'host', 'device_reads', '%s_%s.json' % (BOARD, name)), encoding='utf-8') as fh:
        return json.load(fh)


PAGE = {r['role']: int(r['fn_reg'], 16) for r in D.plans(ROOT)['boards'][BOARD]['pins'] if r['role'] != '-'}
SUPPLY, LIGHT, RED, GREEN = (PAGE[r] for r in ('panel_vcc', 'bl_en', 'led1', 'led2'))
ON = {SUPPLY: 0x11, LIGHT: 0x02, RED: 0x01, GREEN: 0x01}        # the state in which each does its job


class Board(T.Fake):
    """the learner on a board: what test_learner.Fake has, and the link, the light, the lamps and the buttons"""
    ladder = {'press': 0x10, 'up': 0x28, 'down': 0x40}

    def __init__(self, answers_with=None, picture_needs=SUPPLY, always_lit=False, dead_light=False, trains_with=None):
        T.Fake.__init__(self, supply=answers_with)
        self.needs, self.always_lit, self.dead_light, self.trains_with = picture_needs, always_lit, dead_light, trains_with
        self.link_on, self.link_pin, self.colour, self.kept, self.told = False, None, None, [], recorded('panel')
        self.before = self.during = None
        self.pressed, self.press_at, self.heard, self.lost = None, 0.0, 0.0, 0

    # ---- what a person can see
    def view(self):
        on = lambda reg: self.pins.get(reg) == ON[reg]          # noqa: E731
        lit = self.always_lit or on(LIGHT) and not self.dead_light
        powered = self.needs is None or on(self.needs)
        return {'lit': lit and self.link_on and powered and any(self.colour), 'colour': self.colour if self.link_on and powered else None,
                'red': on(RED), 'green': on(GREEN)}

    def send(self, b):
        n = int(self.now * 1000) + 0x1F0
        self.ram.update({L.ST_PASSES + i: n >> 8 * (3 - i) & 0xFF for i in range(4)})
        for i in range(4):
            self.ram[L.KEY_RESULT + i] = 0xF8
        if self.pressed and 0.3 < self.now - self.press_at < 1.3:
            self.ram[L.KEY_RESULT + 1] = self.ladder[self.pressed]
        if b[0] == P['LN_CMD']:
            if (self.kept or self.link_on) and self.now - self.heard > 30:
                self.lost += 1
            self.heard = self.now
        T.Fake.send(self, b)

    def request(self, op, a):
        reg = lambda i: 0x1000 + self.put[3 * i]                # noqa: E731
        put = lambda base, data: self.ram.update({base + i: v for i, v in enumerate(data)})      # noqa: E731
        name = [k for k, v in P.items() if k.startswith('LO_') and v == op][0]
        self.before = self.view()
        blk = P['LB_BASE']
        if name in ('LO_LET', 'LO_SHOW') and reg(a[0]) in self.kept:
            return P['LE_STATE']
        r = T.Fake.request(self, op, a)
        if name == 'LO_HOLD':
            self.ram[blk + P['LB_STATE']] = P['LS_HELD']
        elif name == 'LO_FREE':
            self.pins, self.ram[blk + P['LB_STATE']] = {}, P['LS_EMPTY']
        elif name == 'LO_ON':
            self.pins[reg(a[0])] = self.put[3 * a[0] + 2]
            self.kept.append(reg(a[0]))
        elif name == 'LO_ASK' and r == P['LE_OK']:
            put(P['LR_BASE'], bytes.fromhex(self.told['caps']))
            put(P['LR_BASE'] + P['LR_EDID'], bytes.fromhex(self.told['edid']))
            put(blk + P['LB_EFUSE'], self.told['efuse'])
        elif name == 'LO_DATA':
            put(P['LD_BASE'] + a[0], a[1:])
        elif name == 'LO_LINK':
            pin = None if a[0] == P['LN_NO_PIN'] else reg(a[0])
            if self.link_on:
                return P['LE_STATE']
            if self.trains_with is not None and pin != self.trains_with:
                return P['LE_TRAIN']
            self.link_on, self.link_pin, self.colour = True, pin, (0, 0, 0)
            if pin:
                self.pins[pin] = self.put[3 * a[0] + 2]
                self.kept.append(pin)
        elif name == 'LO_COLOUR':
            if not self.link_on:
                return P['LE_STATE']
            self.colour = tuple(a)
        elif name == 'LO_DARK':
            off = {reg(i): self.put[3 * i + 1] for i in range(self.n)}
            for k in self.kept:
                self.pins[k] = off[k]
            self.link_on, self.kept = False, []
        if name in ('LO_LINK', 'LO_COLOUR'):
            crc = sum(c for c, v in zip((0x0F, 0x33, 0x55), self.colour) if v) if sum(map(bool, self.colour)) < 2 else 0x0F ^ 0x33 ^ 0x55
            put(P['LR_BASE'] + P['LR_SINK'], bytes.fromhex('0100777701010000') + bytes.fromhex('0080008000800080') + crc.to_bytes(6, 'big'))
            put(blk + P['LB_FIFO'], (0, 0x42))
        self.during = self.view()
        return r


class Hands(W.Hands):
    way_back = 'the copy'

    def __init__(self, board, reads=('picture', 'picture2', 'picture2', 'off'), write_fails=False):
        self.b, self.reads, self.did, self.write_fails = board, list(reads), [], write_fails
        self.sleep, self.clock, self.send = board.sleep, lambda: board.now, board.send
        self.leave = (0x100F,)

    def recv(self, n):
        return self.b.reply

    def read(self):
        self.did.append('read')
        return recorded(self.reads.pop(0))

    def flash(self):
        return 1, bytes.fromhex('5E6014')

    def copy_flash(self, say):
        self.did.append('copy')

    def write_learner(self, chip, say):
        self.did.append('write')
        if self.write_fails:
            raise OSError('cable')
        return PAGE['flash_protect']

    def monitor(self):
        return self.b.seen()


class Person:
    """answers from what the board shows"""

    def __init__(self, board, write='write', quits_at=None, eyes=True):
        self.b, self.text, self.write, self.quits_at, self.eyes, self.lamp, self.asked = board, [], write, quits_at, eyes, None, []

    def say(self, text='', indent=0):
        self.text.append(text)
        m = re.match(r'Press  ([\w ]+)  now', text)
        if m:
            self.b.pressed, self.b.press_at = {'the MIDDLE': 'press'}.get(m.group(1), m.group(1).lower()), self.b.now

    def line(self, prompt, idle=None):
        self.asked.append(prompt)
        self.think(idle)
        if self.quits_at and self.quits_at in prompt:
            raise W.Ended()
        for text, answer in (('Type  write', self.write), ('The text printed', 'PCB800869'), ('The model', PANEL.upper())):
            if text in prompt:
                return answer
        return ''

    def think(self, idle, seconds=45):
        if idle:                                    # a slow person: longer than the learner waits for its host
            for _ in range(int(seconds / W.IDLE_S)):
                self.b.sleep(W.IDLE_S)
                idle()

    def choose(self, question, options, idle=None):
        self.asked.append(question)
        if self.quits_at and self.quits_at in question:
            raise W.Ended()
        b, find = self.b, lambda text: [i for i, o in enumerate(options) if text in o][0]
        before, during = b.before, b.during         # the last move, before anybody is spoken to
        if 'four plain pictures' in question:
            seen = []
            for _ in range(8):
                seen.append(b.view()['colour'] if b.view()['lit'] else None)
                b.sleep(W.IDLE_S)
                idle()
            want = [L.COLOURS[c] for c in ('red', 'green', 'blue', 'white')]
            return 0 if seen == want * 2 else find('a dark screen') if not any(seen) else 1
        self.think(idle)
        if 'Is the screen lit' in question:
            return int(b.view()['lit'])
        if 'What changed' in question:
            if during['lit'] and not before['lit'] and self.eyes:
                return find('the screen got light')
            for self.lamp in ('red', 'green'):
                if during[self.lamp] != before[self.lamp]:
                    return find('went on' if during[self.lamp] else 'went off')
            return find('nothing')
        if 'Which colour' in question:
            return options.index(self.lamp)
        if 'What buttons' in question:
            return find('3-way rocker')
        raise AssertionError(question)


def walk(board, person=None, hands=None, folder=None, known=False):
    """-> (exit code, text, folder, person, hands)"""
    person, hands = person or Person(board), hands or Hands(board)
    folder = folder or tempfile.mkdtemp(prefix='learn-walk-', dir=TMP)
    w = W.Walk(hands, person, folder, ROOT, '2026-12-27')
    whole = D.boards
    if not known:
        D.boards = lambda *a: []                    # as on a board Silma has no page of
    try:
        code = w.run()
    finally:
        D.boards = whole
    return code, '\n'.join(person.text), folder, person, hands


def files(folder):
    out = {}
    for kind in ('boards', 'panels'):
        d = os.path.join(folder, kind)
        for n in sorted(os.listdir(d)) if os.path.isdir(d) else ():
            with open(os.path.join(d, n), encoding='utf-8') as fh:
                out[kind + '/' + n] = fh.read()
    return out


def rests(b):
    """nothing of the panel is on, every pin as read without a picture"""
    return not b.link_on and not b.kept and all(b.pins[0x1000 + b.put[3 * i]] == b.put[3 * i + 1] for i in range(b.n))


def main():
    want = {'panel supply': 'pin 78, push-pull, on high', 'backlight enable': 'pin 79, open drain, on low', 'led 1': 'on low, red',
            'led 2': 'on low, green', 'flash write protect': 'pin 29, push-pull, protect low', 'buttons ': 'pin 87, analog'}

    def right(folder, what, **other):
        f = files(folder)
        check(sorted(f) == ['boards/pcb800869.conf', 'panels/%s.conf' % PANEL], '%s: files %s' % (what, sorted(f)))
        text = f.get('boards/pcb800869.conf', '')
        for use, ln in dict(want, **other).items():
            hit = [x for x in text.splitlines() if x.startswith(use) and ln in x]
            check(bool(hit) == (ln != ''), '%s: %s is not "%s"' % (what, use, ln))
        return text

    # the real board: the panel answers with any pin, and what it needs for a picture is one of them
    b = Board()
    code, text, folder, person, hands = walk(b)
    check(code == 0 and rests(b), 'the walk goes through: %s' % text[-300:])
    board = right(folder, 'the panel answers always')
    check(hands.did == ['read'] * 4 + ['copy', 'write'], 'reads, then the copy, then the write: %s' % hands.did)
    check('buttons = rocker3' in board and re.search(r'press +8 \.\. 24', board), 'the buttons are in the file')
    check(b.lost == 0, 'the learner is spoken to while the person thinks')
    with open(os.path.join(folder, 'moves.log'), encoding='utf-8') as fh:
        moves = fh.read()
    check(moves.count(' show: ') == sum('What changed' in q for q in person.asked), 'every look is in the log')
    check('100F' not in moves and all(op != P['LO_LET'] or reg != 0x100F for op, reg in b.moves), 'a pin of LEAVE is not let go')
    n = len(person.asked)

    # the same folder again: no read, no write, new files beside the old
    code, text, _, _, hands = walk(b, folder=folder)
    check(code == 0 and hands.did == [] and sorted(files(folder)) == ['boards/pcb800869.conf', 'boards/pcb800869_2.conf',
          'panels/%s.conf' % PANEL, 'panels/%s_2.conf' % PANEL], 'again from the folder: %s, %s' % (hands.did, sorted(files(folder))))

    # a panel that has a picture without its supply pin, one that answers only with it, one whose link needs it
    for what, b in (('a picture with any pin', Board(picture_needs=None)), ('an answer only with the supply', Board(answers_with=SUPPLY)),
                    ('a link only with the supply', Board(trains_with=SUPPLY))):
        code, text, folder, person, _ = walk(b)
        check(code == 0 and rests(b), '%s: %s' % (what, text[-300:]))
        right(folder, what)
        check(len(person.asked) <= n, '%s: no more questions than the hard case' % what)
    check('answered only with it' in right(walk(Board(answers_with=SUPPLY))[2], 'named by the panel'), 'the note of a supply the panel named')
    b = Board(picture_needs=None, always_lit=True)
    code, text, folder, _, _ = walk(b)
    check(code == 0 and 'with picture' in files(folder)['boards/pcb800869.conf'], 'a screen that is always lit: two pins without a job: %s' % text[-200:])

    # every end without files leaves the panel off and says what is in the device
    def ends(what, says, board=None, person=None, hands=None, left='learner now', known=False):
        board = board or Board()
        code, text, folder, _, h = walk(board, person and person(board), hands and hands(board), known=known)
        check(code == 1 and says in text and left in text and files(folder) == {} and (not board.pins or rests(board)), '%s: %s' % (what, text[-400:]))
        return folder, h
    same = 'the firmware it had'
    ends('a known board', 'knows this board already: ' + BOARD, left=same, known=True)
    ends('no picture', 'shows no picture now', hands=lambda b: Hands(b, ('off',)), left=same)
    ends('another word', 'did not type write', person=lambda b: Person(b, write='yes'), left=same)
    ends('a panel that never sleeps', 'never went to sleep', hands=lambda b: Hands(b, ('picture',) * 6), left=same)
    _, h = ends('no answer before the write', 'walk ends here', person=lambda b: Person(b, quits_at='Switch this'), left=same)
    check('write' not in h.did, 'no answer: nothing written')
    ends('a panel that never answers', 'does not answer the learner', board=Board(answers_with=0x1099))
    ends('a light nobody saw', 'no pin made the screen light', person=lambda b: Person(b, eyes=False))
    ends('a light that is broken', 'no pin made the screen light', board=Board(dead_light=True))
    ends('a link that never trains', 'no pin made the screen light', board=Board(trains_with=0x1099))
    for at in ('Is the screen lit', 'What changed', 'four plain', 'What buttons', 'The text printed'):
        ends('no answer at "%s"' % at, 'walk ends here', person=lambda b, at=at: Person(b, quits_at=at))

    # a write that breaks off: said so, and the same folder goes on with the write
    b = Board()
    folder, _ = ends('a write that breaks off', 'only in part', board=b, hands=lambda b: Hands(b, write_fails=True), left='does not start')
    code, _, _, _, h = walk(b, folder=folder)
    check(code == 0 and h.did == ['copy', 'write'], 'after a broken write: %s' % h.did)


def terminal():
    """the real questions on a pipe: a wrong answer is asked again, the device is spoken to meanwhile, the end of the input is told"""
    r, w = os.pipe()
    out, idles = io.StringIO(), []

    def idle():
        idles.append(1)
        os.write(w, b'7\nred\n 2 \n')
    W.IDLE_S = 0.01
    with os.fdopen(r, encoding='utf-8') as inp:
        ui = W.Terminal(out, inp)
        check(ui.choose('Which?', ('one', 'two'), idle) == 1 and idles and out.getvalue().count('from 1 to 2') == 2, 'terminal: %r' % out.getvalue())
        os.close(w)
        try:
            while True:
                ui.line('More? ')
        except W.Ended:
            pass


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='test-learn-walk-') as TMP:
        main()
        terminal()
    print('%s: test_learn_walk (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)
