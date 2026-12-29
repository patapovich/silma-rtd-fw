#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/learn_files.py: the files made from what the PCB800869 told (tests/host/device_reads, the factory firmware's
pins and link, the panel's own data) against the tables of that board and panel that were made by hand. What a person sees is given
here as the board page has it."""
import contextlib
import io
import json
import os
import re
import shutil
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.join(ROOT, 'tools', 'gates')]
import board_spec  # noqa: E402
import device_read as D  # noqa: E402
import gate_hwfiles  # noqa: E402
import gen_board as B  # noqa: E402
import learn_files as F  # noqa: E402
import learner as L  # noqa: E402
import target  # noqa: E402
from silmalib import values as V  # noqa: E402
from silmalib import front  # noqa: E402
from silmalib.fit import Hw  # noqa: E402

BOARD, CHIP = 'pcb800869', 'rl6492'
# role of the board's pin table -> use in the file, and the word of its level
USES = {'panel_vcc': ('panel supply', 'on'), 'bl_en': ('backlight enable', 'on'), 'flash_protect': ('flash write protect', 'protect'),
        'led1': ('led 1', 'on'), 'led2': ('led 2', 'on')}
fails = 0


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print('FAIL: ' + what)


def load(name):
    with open(os.path.join(ROOT, 'tests', 'host', 'device_reads', '%s_%s.json' % (BOARD, name)), encoding='utf-8') as fh:
        return json.load(fh)


def values(text):
    """{part: {key: value}} of a file, notes left out"""
    out, part = {}, None
    for ln in text.splitlines():
        ln = re.split(r'(?:^|\s)#', ln)[0].strip()
        if ln.startswith('['):
            part = out.setdefault(ln[1:-1], {})
        elif ln:
            k, v = (x.strip() for x in ln.split('=', 1))
            check(k not in part and v, 'a line once and with a value: ' + ln)
            part[k] = v
    return out


class Eyes:
    """a learner whose pins a person watches: what each does is from the board page"""

    def __init__(self, pins, sees):
        self.pins, self.sees, self.shown = pins, sees, []

    def show(self, i, ms):
        self.shown.append(self.pins[i].pin)

    def look(self, show):
        n = len(self.shown)
        show()
        return self.sees.get(self.shown[n])


def main():
    plans = D.plans(ROOT)
    plan = plans['chips'][CHIP]
    pic, off = (D.pins(plan, load(n)) for n in ('picture2', 'off'))
    pins, unclear = L.table(pic, off)
    at = {p.pin: p for p in pins}
    page = {r['role']: r for r in plans['boards'][BOARD]['pins'] if r['role'] != '-'}
    reg = {role: int(r['fn_reg'], 16) for role, r in page.items()}
    check(not unclear and {pins[i].pin for i in L.moving(pins)} == {reg[r] for r in ('panel_vcc', 'bl_en', 'led1', 'led2')}, 'what moves')
    # one read in which the lights stand as without a picture: the other read tells them
    first = D.pins(plan, load('picture'))
    check(L.table(first, off, (pic,))[0] == pins and L.table(first, off)[0] != pins, 'a light that stands still by chance, found by a second read')

    # the person: the red light is lit without a picture, the green one with it
    eyes = Eyes(pins, {reg['bl_en']: 'screen', reg['led1']: ('red', False), reg['led2']: ('green', True)})
    none = {'hdmi hot plug': None, 'panel supply': None}
    roles, lamps, left = L.by_eye(eyes, none, eyes.look)
    check(roles == {'hdmi hot plug': None, 'panel supply': reg['panel_vcc'], 'backlight enable': reg['bl_en']} and not left, 'by eye: %r %r' % (roles, left))
    check(L.by_eye(eyes, dict(none, **{'panel supply': reg['panel_vcc']}), eyes.look)[2] == [], 'by eye: a supply the device named')
    blind = Eyes(pins, {reg['bl_en']: 'screen'})
    r2, _, left2 = L.by_eye(blind, none, blind.look)
    check(r2['panel supply'] is None and sorted(left2) == sorted(reg[r] for r in ('panel_vcc', 'led1', 'led2')), 'by eye: of three left none is named')
    # the light goes on with no pin that moves, or nobody saw it: only the second time the pin left over is the supply
    fixed = Eyes([p._replace(on=p.off) if p.pin == reg['bl_en'] else p for p in pins], {reg['led1']: ('red', False), reg['led2']: ('green', True)})
    for lit, supply in ((False, None), (True, reg['panel_vcc'])):
        r3, _, left3 = L.by_eye(fixed, none, fixed.look, lit=lit)
        check(r3['panel supply'] == supply and left3 == ([] if lit else [reg['panel_vcc']]), 'by eye: one pin left, lit %s: %r' % (lit, r3))
    twice = Eyes(pins, {reg['bl_en']: 'screen', reg['led1']: 'screen'})
    try:
        L.by_eye(twice, none, twice.look)
        check(False, 'by eye: two lights of the screen are taken')
    except L.Refused:
        pass

    told = load('panel')
    f = {'name': 'Board', 'printed': 'text', 'day': '2026-12-27', 'chip': CHIP, 'names': F.pin_names(plans, CHIP), 'jobs': F.pin_jobs(ROOT, CHIP), 'ddc_channel': 1, 'pins': pins, 'picture': pic,
         'roles': roles, 'lamps': lamps, 'left': left, 'write_protect': reg['flash_protect'], 'link': D.link(plan, load('picture2')),
         'receiver': {'port': 1, 'swap_br': False, 'swap_pn': False}, 'buttons': {'press': (1, 8, 24), 'up': (1, 32, 48), 'down': (1, 56, 72), 'idle': (1, 248, 248)}, 'keyset': 'rocker3',
         'flash': (1, (0x5E, 0x60, 0x14)), 'crystal_khz': 14290.0, 'efuse': told['efuse'], 'caps': bytes.fromhex(told['caps']), 'edid': bytes.fromhex(told['edid'])}
    text, nameless = F.board_text(f)
    v = values(text)
    lines = v['pins']

    # every output of the hand-made table: the same line, or held as its table calls safe
    kinds = {'out': 'push-pull', 'od': 'open drain'}
    by_pin = {ln.split(',')[0]: (use, ln) for use, ln in lines.items()}
    check(len(by_pin) == len(lines), 'a pin has one line')
    rows = {p.role: p for p in B.load(ROOT, BOARD) if p.kind in kinds}
    for role, r in rows.items():
        use, ln = by_pin.get('pin ' + r.pin, (None, ''))
        word = lambda n: 'high' if n else 'low'      # noqa: E731
        if role in USES:
            want = 'pin %s, %s, %s %s' % (r.pin, kinds[r.kind], USES[role][1], word(r.active))
            check(use == USES[role][0] and ln.startswith(want), '%s: %r, by hand %r' % (role, ln, want))
        else:
            level = r.active if role == 'hdmi_hpd' else r.safe      # the hot plug was not found: held as the computer sees a monitor
            held = 'released' if (r.kind, level) == ('od', 1) else word(level)
            check(use and use.startswith('hold ') and ln == 'pin %s, %s, %s' % (r.pin, kinds[r.kind], held), '%s: %r, by hand held %s' % (role, ln, held))
    check(lines['led 1'].endswith('red') and lines['led 2'].endswith('green'), 'the colours of the lights')
    check(lines['buttons'] == 'pin %s, analog' % page['keys']['pin'], 'the button line')
    check(v['button readings'] == {'press': 'buttons, 8 .. 24', 'up': 'buttons, 32 .. 48', 'down': 'buttons, 56 .. 72', 'idle': 'buttons, 248'}, 'the readings: %r' % v['button readings'])
    uses = list(lines)
    check(uses.index('backlight enable') < uses.index('panel supply'), 'the backlight is made safe before the supply')
    fixed = re.findall(r'(?m)^# Pin (\d+) has a fixed job in the chip \((\w+)\)', text)
    check(not {'pin ' + n for n, _ in fixed} & set(by_pin), 'a pin with a fixed job has no line: %r' % fixed)
    check(by_pin.get('pin 80', ('',))[0].startswith('hold '), 'pin 80 is the board\'s to use, and held as the factory firmware has it: %r' % (by_pin.get('pin 80'),))
    held = F.board_text(dict(f, jobs={**f['jobs'], 0x1032: 'some_job'}))[0]
    check('# Pin 80 has a fixed job in the chip (some_job)' in held and '= pin 80,' not in held, 'a held pin with a fixed job is told, and has no line')
    check(len(lines) + len(nameless) + len(fixed) == len(pins) + 1 and nameless == [0x1005, 0x1011], 'every pin of the table has a line, a job or no pin of its own')

    m = board_spec.flash_map(ROOT, BOARD)
    check(v['board']['flash'] == '%d MB, id %s' % (m['size'] >> 20, ' '.join(re.findall('..', m['jedec']))), 'flash')
    check(v['board']['chip'] == 'RTD2556VD' and v['board']['crystal'] == '14.318 MHz' and v['board']['status'] == 'new', 'board: %r' % v['board'])
    with open(os.path.join(ROOT, 'board', BOARD, 'board_wiring.h'), encoding='utf-8') as fh:
        wired = dict(re.findall(r'^#define BOARD_HDMI_(\w+) +(\d)u', fh.read(), re.M))
    yes = {'0': 'no', '1': 'yes'}
    check(v['hdmi'] == {'receiver port': wired['PORT'], 'ddc channel': '1', 'swap blue-red': yes[wired['SWAP_BR']], 'swap polarity': yes[wired['SWAP_PN']]}, 'HDMI: %r' % v['hdmi'])
    hand = {k: int(r['value'], 0) for k, r in L.first_panel(ROOT).items() if re.fullmatch(r'0x[0-9A-Fa-f]+|\d+', r['value'])}
    port = v['panel port']
    check((port['lanes'], port['lane speed'], port['lane order']) == (str(hand['lanes']), '%g Gb/s' % (hand['link_rate'] * 0.27), '0 1 2 3'), 'link: %r' % port)
    check(F.LEVEL_MV.index(int(port['drive'].split()[0])) == hand['swing_level'] and F.LEVEL_DB.index(port['pre-emphasis'].split()[0]) == hand['preemph_level'],
          'drive: %r' % port)
    check(F.drive_level(dict(f['link'], drive='A0'), f['efuse']) == (None, '0') and F.drive_level(f['link'], (3, 0)) == (None, '0'), 'a drive nobody knows has no name')

    # what is not known is not made up
    bare, _ = F.board_text(dict(f, receiver=None, ddc_channel=None, crystal_khz=None, buttons={}, write_protect=None, roles=none, lamps=[], left=[reg['panel_vcc'], reg['bl_en']]))
    b = values(bare)
    check(b['hdmi']['receiver port'] == b['hdmi']['ddc channel'] == b['hdmi']['swap polarity'] == b['board']['crystal'] == 'not known', 'not known: %r' % b['hdmi'])
    check(b['pins']['with picture 1'] == 'pin 78, push-pull, on high' and b['pins']['with picture 2'] == 'pin 79, open drain, on low'
          and 'buttons' not in b['pins'] and 'flash write protect' not in b['pins'], 'pins without a job: %r' % b['pins'])
    check(values(F.board_text(dict(f, crystal_khz=27000.0))[0])['board']['crystal'] == '27.000 MHz', 'another crystal is told as measured')

    # the panel: equal where it can tell, its own timing inside what was watched on it
    p = values(F.panel_text(f))
    t = p['timing']
    n = lambda key: int(t[key])                 # noqa: E731
    check(p['panel']['resolution'] == '%d x %d' % (hand['h_active'], hand['v_active']) and p['panel']['colour depth'] == '%d bit' % hand['bpc']
          and p['panel']['size'] == '9.7 in', 'panel: %r' % p['panel'])
    c = p['connection']
    check((c['lanes'], c['use lane speed'], c['stream timing ignored'], c['spread']) == (str(hand['lanes']), '2.7 Gb/s', 'yes', 'off')
          and c['lane speeds'] == '1.62 Gb/s, 2.7 Gb/s', 'connection: %r' % c)
    limits = V.limits(V.read(ROOT, 'panel', target.own_panel(ROOT, BOARD)))
    check(n('h total') >= limits['dh_min'].value and n('v total') >= limits['dv_min_full'].value
          and n('v total') - hand['v_active'] - n('v sync') - n('v back porch') >= limits['fp_min'].value, 'the timing is inside the limits: %r' % t)
    check([int(x.split()[0]) for x in p['power'].values()] == [hand[row] for _, row in F.WAITS], 'the waits')
    check(p['reports']['ids'] == 'APP C104' and p['limits']['h total'] == '%s .. %s' % (t['h total'], t['h total']), 'id and limits')
    # both files are files ./silma takes, the one with nothing known too, and tools/gen_board.py makes the pins of the learnt one
    with tempfile.TemporaryDirectory() as d:
        shutil.copytree(os.path.join(ROOT, 'hw'), os.path.join(d, 'hw'))
        for x in ('spec', 'board', 'chip', 'ip', 'tools'):
            os.symlink(os.path.join(ROOT, x), os.path.join(d, x))
        for rel, said in (('boards/learnt', text), ('boards/bare', bare), ('panels/learnt', F.panel_text(f))):
            with open(os.path.join(d, 'hw', rel + '.conf'), 'w', encoding='utf-8') as fh:
                fh.write(said)
                check(not front.NOT_SHARED.search(said.replace('\n', ' ')) and max(map(len, said.split('\n'))) <= front.SHARE_LINE, './silma share takes ' + rel)
        hw = Hw(os.path.join(d, 'hw'))
        check(not hw.bad and 'learnt' in hw.boards and 'bare' in hw.boards and 'learnt' in hw.panels, 'files with mistakes: %s' % [str(e) for e in hw.bad])
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = gate_hwfiles.main(d)
        check(code == 0, 'with the learnt files in hw/ the images of the other boards are still made: ' + out.getvalue())
        try:
            limits = V.limits(hw.panels['learnt'])
            check(limits['follow_vblank_max'].value == limits['nominal_vblank_max'].value, 'a frame of a changing refresh has the blank of every other')
        except ValueError as e:
            check(False, 'the limits of the learnt panel: %s' % e)
    try:
        F.panel_text(dict(f, edid=bytes(128)))
        check(False, 'a panel without a timing gets a file')
    except ValueError:
        pass


if __name__ == '__main__':
    main()
    print('%s: test_learn_files (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)
