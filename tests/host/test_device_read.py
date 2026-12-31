#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/device_read.py: reads recorded on both boards, a slave that notes every write, and reads that are wrong."""
import copy
import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
READS = os.path.join(ROOT, 'tests', 'host', 'device_reads')
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import device_read as D  # noqa: E402

fails = 0


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print('FAIL: ' + what)


def refused(call):
    try:
        call()
    except (ValueError, KeyError) as e:
        return str(e)
    return None


def load(name):
    with open(os.path.join(READS, name + '.json'), encoding='utf-8') as fh:
        return json.load(fh)


def table(read, part='regs'):
    return {int(k, 16): int(v, 16) for k, v in read[part].items()}


class Slave:
    """the programming slave over recorded registers; FE60 / FE61 choose pins or latches as on the chip"""

    def __init__(self, read, busy=0):
        self.regs, self.latches = table(read), table(read, 'latches')
        self.source = [self.regs.get(0xFE60, 0xFF), self.regs.get(0xFE61, 0xFF)]
        self.regs.update({0xFF9F: 0x3A, 0xFFF3: busy})
        self.addr, self.page, self.writes, self.missing = 0x77, 0x3A, [], set()

    def rd(self, sub):
        if sub == 0xF4:
            return self.addr
        if sub != 0xF5:
            return self.at(0xFF00 | sub)
        return self.page if self.addr == 0x9F else self.at(self.page << 8 | self.addr)

    def at(self, reg):
        if reg in (0xFE60, 0xFE61):
            return self.source[reg - 0xFE60]
        if self.source == [0, 0] and reg in self.latches:
            return self.latches[reg]
        if reg not in self.regs:
            self.missing.add(reg)
        return self.regs.get(reg, 0)

    def wr(self, sub, v):
        self.writes.append((sub, v))
        if sub == 0xF4:
            self.addr = v
        elif sub == 0xF5 and self.addr == 0x9F:
            self.page = v
        elif sub == 0xF5 and self.page == 0xFE and self.addr in (0x60, 0x61):
            self.source[self.addr - 0x60] = v
        else:
            check(False, 'a write to page %02X register %02X (slave %02X)' % (self.page, self.addr, sub))


plans = D.plans(ROOT)
check(sorted(plans['chips']) == ['rl6432', 'rl6492'] and plans == json.loads(json.dumps(plans)), 'the plan is plain data')
page = lambda board: plans['boards'][board]['pins']  # noqa: E731
pic, off = load('pcb800869_picture'), load('pcb800869_off')
tpic = load('rtd2556t_97_picture')
own, own_off = load('rtd2556t_97_own_dark_picture'), load('rtd2556t_97_own_panel_off')   # Silma, an image that keeps the light off

# the reader: gives back what the chip holds, writes nothing but the port and the pin source, puts both back
later = D._regs(plans['chips']['rl6492'], ('input',))       # rows the recorded reads are older than: zeros here
for name, want in (('picture', pic), ('off', off)):
    s = Slave(want)
    s.regs.update({r: 0 for r in later})
    got = D.Reader(s.rd, s.wr).device(plans)
    check(all((r in table(got)) == (want is pic) for r in later), name + ': the input is read with a picture only')
    got = dict(got, regs={k: v for k, v in got['regs'].items() if int(k, 16) not in later})
    check(got == want, name + ': the read gives the recorded one')
    check(not s.missing, '%s: registers nobody recorded: %s' % (name, sorted(map(hex, s.missing))[:4]))
    check((s.addr, s.page, s.source) == (0x77, 0x3A, [0xFF, 0xFF]), name + ': the port and the pin source are put back')
check(not any(int(r, 16) >> 8 in (0x38, 0x55, 0x9C) for r in off['regs']), 'no link register is read while its clock is off')


class Broken(Slave):
    def rd(self, sub):
        if sub == 0xF5 and self.source == [0, 0] and self.page == 0xFE and self.addr == 0x21:
            raise OSError('no answer')
        return Slave.rd(self, sub)


s = Broken(pic)
try:
    D.Reader(s.rd, s.wr).device(plans)
    check(False, 'an error on the bus is not hidden')
except OSError:
    check((s.addr, s.page, s.source) == (0x77, 0x3A, [0xFF, 0xFF]), 'put back after an error on the bus')
s = Slave(pic, busy=0x08)
try:
    D.Reader(s.rd, s.wr).device(plans)
    check(False, 'a port in use is refused')
except D.Busy:
    check(not s.writes, 'nothing is written to a port in use')
s = Slave(dict(pic, regs=dict(pic['regs'], **{'0x000F': '05'})))
got = D.Reader(s.rd, s.wr).device(plans)
check(got['chip'] is None and got['link'] is None and len(got['regs']) == 2, 'a chip without a plan: its identity and no more')
check(D.report(plans, got) == (['chip: none this tool knows'], None), 'the report of an unknown chip')

# both boards are recognised, and only as themselves
six, four = plans['chips']['rl6492'], plans['chips']['rl6432']
p, q, t = D.pins(six, pic), D.pins(six, off), D.pins(four, tpic)
check(D.boards(plans, 'rl6492', p, q) == [('pcb800869', [])] and D.boards(plans, 'rl6492', p) == [('pcb800869', [])], 'pcb800869')
check(D.boards(plans, 'rl6432', t) == [('rtd2556t_97', [])], 'rtd2556t_97')
# under Silma its write protection is an input but for a flash write; the light of this image never comes on, and that is named
dark, held_off = D.pins(four, own), D.pins(four, own_off)
wp, light = 0x1029, 0x1024
check(dark[wp].fn == held_off[wp].fn == D.INPUT and t[wp].fn == D.PUSH_PULL, 'the protect pin of the reads')
check([x[:2] for x in D.boards(plans, 'rl6432', dark, held_off)[0][1]] == [('bl_en', 'P6.4')], 'rtd2556t_97 under Silma, kept dark')
lit = {**dark, light: dark[light]._replace(latch=0)}
check(D.boards(plans, 'rl6432', lit, held_off) == [('rtd2556t_97', [])], 'rtd2556t_97 under Silma, the light on')
check([x[0] for x in D.boards(plans, 'rl6432', {**lit, wp: lit[wp]._replace(fn=D.OPEN_DRAIN)}, held_off)[0][1]] == ['flash_protect'],
      'a protect pin with another function')
# the LEDs: this image does not know them (inputs); a later one has them open drain, and push-pull is another board
leds = (0x1034, 0x1035)
check(all(dark[a].fn == held_off[a].fn == D.INPUT and t[a].fn == D.OPEN_DRAIN for a in leds), 'the LED pins of the reads')
for fn, bad in ((D.OPEN_DRAIN, []), (D.PUSH_PULL, ['led1', 'led2'])):
    state = {**lit, **{a: lit[a]._replace(fn=fn) for a in leds}}
    check([x[0] for x in D.boards(plans, 'rl6432', state)[0][1]] == bad, 'LED pins with function %02X' % fn)
# the hot plug of the second connector: an input under this image, open drain where an EDID is served there
hot2 = 0x1001
check(dark[hot2].fn == held_off[hot2].fn == D.INPUT and t[hot2].fn == D.OPEN_DRAIN, 'the second hot plug of the reads')
for fn, bad in ((D.OPEN_DRAIN, []), (D.PUSH_PULL, ['hdmi_hpd2'])):
    check([x[0] for x in D.boards(plans, 'rl6432', {**lit, hot2: lit[hot2]._replace(fn=fn)})[0][1]] == bad, 'the second hot plug with function %02X' % fn)
for reg in (0x1022, 0x1030, 0x1033):
    check(len(D.boards(plans, 'rl6432', {**lit, reg: lit[reg]._replace(fn=D.INPUT)}, held_off)[0][1]) == 1, 'an input at 0x%04X' % reg)
for board, state in (('pcb800869', t), ('rtd2556t_97', p), ('pcb800869', lit)):
    check(D.misfits(page(board), state), board + ' is not the other board')
check(D.misfits(page('pcb800869'), q, p), 'the two reads the wrong way round do not fit')

# the read equals the board page: every pin has the function its factory column gives, but the two that read 00 after a write of 80
# and the two of the USB-C AUX pair, whose cell is the value at the start and which change later
for board, state, col, other in (('pcb800869', p, 'factory', [0x1000, 0x1001, 0x100B, 0x100D]), ('rtd2556t_97', t, 'factory_fn', [])):
    want = {}
    for _, r in D._rows(os.path.join(ROOT, 'spec', 'board', board + '_pins.tsv'), ('fn_reg', col)):
        if r[col].startswith('0x'):
            want[int(r['fn_reg'], 16)] = int(r[col][:4], 16)
    wrong = [hex(reg) for reg, fn in sorted(want.items()) if reg in state and state[reg].fn != fn]
    check(len(want) >= 60 and wrong == [hex(x) for x in other], '%s: %d pins against the board page: %s' % (board, len(want), wrong))

# one thing wrong at a time: the board is no longer recognised, and the misfit names the role
role = {r['role']: int(r['fn_reg'], 16) for r in page('pcb800869')}
for name, when, change in (('panel_vcc', 0, dict(latch=0)), ('panel_vcc', 1, dict(latch=1)), ('bl_en', 0, dict(latch=1)), ('bl_en', 1, dict(latch=0)),
                           ('hdmi_hpd', 0, dict(fn=0)), ('vbus_sw', 0, dict(latch=1)), ('flash_protect', 1, dict(latch=1))):
    two = [dict(p), dict(q)]
    two[when][role[name]] = two[when][role[name]]._replace(**change)
    bad = D.boards(plans, 'rl6492', *two)[0][1]
    check([x[0] for x in bad] == [name], '%s %r is noticed: %r' % (name, change, bad))
few = [r for r in page('pcb800869') if r['kind'] in ('out', 'od')][:D.MIN_PINS - 1]
check(D.misfits(few, p) is None, 'a page with too few pins recognises nothing')

# what the picture moves
s = D.sort_pins(p, q)
check(role['panel_vcc'] in s['moving'] and role['bl_en'] in s['moving'] and role['hdmi_hpd'] in s['still'], 'supply and backlight move')
check(D.held(D.Pin(D.OPEN_DRAIN, 0)) is None and D.held(D.Pin(D.OPEN_DRAIN, 1)) == 1 and D.held(D.Pin(D.OPEN_DRAIN, 0, 1)) == 1,
      'an open drain output that reads 0 may be let go, its latch tells')
blind = dict(pic, regs=dict(pic['regs'], **{'0xFE60': '00'}))
check(all(x.level is None for x in D.pins(six, blind).values()), 'latches are not taken for pins')

# the link
lk = D.link(six, pic)
check((lk['lanes'], lk['kbps'], lk['lane_source'], lk['swapped']) == (4, 2700000, [0, 1, 2, 3], [0, 1, 2, 3]) and lk['edp'], 'the link: %r' % lk)
check([lk[k] for k in ('h active', 'v active', 'bpc')] == [2048, 1536, 8] and lk['h total'] > 2048 and lk['v total'] > 1536, 'the timing: %r' % lk)
check(D.link(six, off) is None, 'no link while the transmitter is off')
rbr = dict(pic, regs=dict(pic['regs'], **{'0x38DD': '03', '0x38DE': '49', '0x38DF': '27'}))
check(D.link(six, rbr)['kbps'] == 1620000, '1.62 Gb/s')
odd = dict(pic, regs=dict(pic['regs'], **{'0x38DD': '04'}))
check(D.link(six, odd)['kbps'] is None, 'a clock of no usual speed is not rounded to one')


# the HDMI input: a read from before these rows does not tell it
check(D.receiver(six, pic) is None and D.receiver(six, off) is None, 'no word about the input in an old read')
rx = dict(pic, regs=dict(pic['regs'], **{'0x3100': '30', '0x02A7': '8F'}))      # what the first board's firmware sets (its sequences)
check(D.receiver(six, rx) == {'port': 1, 'swap_br': False, 'swap_pn': False}, 'the input: port 1, nothing swapped')
rx['regs'].update({'0x3100': '50', '0x02A7': 'EF'})
check(D.receiver(six, rx) == {'port': None, 'swap_br': True, 'swap_pn': True}, 'the input: a source nobody knows, both swapped')

with tempfile.TemporaryDirectory() as d:
    # broken tables
    with open(os.path.join(ROOT, D.TABLE), encoding='utf-8') as fh:
        text = fh.read()
    os.makedirs(os.path.join(d, 'spec', 'flash'))
    with open(os.path.join(ROOT, 'spec', 'flash', 'target.tsv'), encoding='utf-8') as fh:
        ids = fh.read()
    for part in ('spec/board', 'spec/chip', 'hw'):
        os.symlink(os.path.join(ROOT, part), os.path.join(d, part))
    check(D.plans(ROOT) == plans, 'the plan again')
    row = next(ln for ln in text.splitlines() if '\tgate\t' in ln)
    for what, new in (('a lost tab', text.replace(row, row.replace('\t', ' ', 1))), ('no gate', text.replace(row + '\n', '')),
                      ('a part it does not know', text.replace('\tpwm\t', '\tpump\t', 1)), ('a chip without identity', text.replace('rl6432', 'rl6433')),
                      ('a range over two pages', text.replace('0x5550\t0x5553', '0x5550\t0x5653', 1)), ('a lost column', text.replace('\tlevel\t', '\tlvl\t', 1))):
        for path, body in ((D.TABLE, new), (os.path.join('spec', 'flash', 'target.tsv'), ids)):
            with open(os.path.join(d, path), 'w', encoding='utf-8') as fh:
                fh.write(body)
        check(new != text and refused(lambda: D.plans(d)), 'refused: ' + what)

    # the command
    def run(*reads):
        names = []
        for i, x in enumerate(reads):
            names.append(os.path.join(d, 'r%d.json' % i))
            with open(names[-1], 'w', encoding='utf-8') as fh:
                json.dump(x, fh)
        r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'device_read.py'), 'show'] + names, capture_output=True, text=True)
        return r.returncode, r.stdout
    rc, so = run(pic, off)
    check(rc == 0 and 'board: pcb800869' in so and 'moves with the picture: 0x1031 pin 78 panel_vcc: push-pull, high -> push-pull, low' in so
          and '4 lanes' in so, 'show: ' + so)
    x = copy.deepcopy(pic)
    x['regs']['0x1014'] = '00'
    rc, so = run(x)
    check(rc == 3 and 'board: none' in so and 'hdmi_hpd' in so, 'show: exit 3 and the reason: ' + so)
    check(refused(lambda: D.pins(six, dict(pic, format=2))), 'an unknown format is refused')
    check(refused(lambda: D.report(plans, pic, tpic)), 'reads of two chips are refused')

print('%s: test_device_read (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
