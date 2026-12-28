#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_hwfiles.py ROOT

The files a person picks a board and a panel from (hw/, hw/README.md). The images take the panel, the crystal and the drive level
from them (tools/silmalib/values.py), and the pins, the LEDs and the HDMI wiring (tools/gen_board.py, gate board). The rest of a
board stands in the tables and the code too, and this gate keeps the two equal until that is made from hw/ as well.
  HW-FILE    a file of hw/ has a mistake (tools/silmalib/conf.py, fit.py), or a board or panel of the firmware has no file. The file
             of a board or panel that is in no pair of hw/tested.conf is somebody's work in progress: only told
  HW-BOARD   chip, flash, keys, sound, the way of dimming or lanes differ from the tables of the board
  HW-FLASH   a protected place differs from spec/board/<board>_flash.tsv
  HW-SOURCE  spec/panel/<panel>.md does not say where a line of a panel with a number (spec/panel/panels.tsv) comes from, or it
             speaks of a line that is not there
  HW-PAIR    hw/tested.conf names a board or panel that has no file, or a panel no image can be made for
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import board_spec  # noqa: E402
import gen_board  # noqa: E402
import target  # noqa: E402
from silmalib import conf as C  # noqa: E402
from silmalib import fit as F  # noqa: E402
from silmalib import values  # noqa: E402

PLACES = {'hdcp_key': 'keys of the board', 'settings': 'settings', 'calib': 'calibration', 'factory_other': 'factory data'}
LANES = {'rl6492': 'ip/edp/edp_lt.c', 'rl6432': 'ip/edp/edp_tx_rl6432.c'}
ROOT = target.ROOT                      # main() takes another one
bad = []


def fail(code, text):
    bad.append('%-9s  %s' % (code, text))


def read(rel):
    with open(os.path.join(ROOT, rel), encoding='utf-8') as f:
        return f.read()


def same(code, conf, sec, key, got, want, where):
    if got != want:
        fail(code, '%s: %s = %s gives %s, %s has %s' % (conf.where(sec, key), key, conf.get(sec, key), got, where, want))


# ---- the board -----------------------------------------------------------------------------------------------

def make_value(board, name):
    m = re.search(r'^%s[ \t]*:=[ \t]*(\S+)' % name, read('board/%s/board.mk' % board), re.M)
    return m.group(1) if m else None


def lane_order(chip):
    """the chip's lane behind lane 0, 1, 2, 3 of the panel, as the link code selects them"""
    text = read(LANES[chip])
    out = [re.search(r'EDPTX_LANESEL%s_LANE(\d)' % s, text) for s in ('10_SEL_L0', '10_SEL', '32_SEL_L2', '32_SEL')]
    return ' '.join(m.group(1) if m else '?' for m in out)


def check_board(hw, b, t):
    code = 'HW-BOARD'
    chip = hw.chip_of(b)
    same(code, b, 'board', 'chip', chip.get('chip', 'family'), t.chip, 'board/%s/board.mk' % b.name)
    same(code, b, 'board', 'audio', b.get('board', 'audio'), make_value(b.name, 'AUDIO'), 'board/%s/board.mk' % b.name)
    keys = {r['board']: r for r in gen_board.rows_of(read('spec/keys/boards.tsv').splitlines(), exact=False)}[b.name]
    same(code, b, 'board', 'buttons', b.get('board', 'buttons'), keys['keyset'], 'spec/keys/boards.tsv')
    turn = b.get('option button-direction', 'default')
    if turn:
        same(code, b, 'option button-direction', 'default', turn, 'mirrored' if keys['mirror'] == 'yes' else 'normal',
             'spec/keys/boards.tsv')
    elif keys['mirror'] == 'yes':
        fail(code, '%s: spec/keys/boards.tsv mirrors the keys, and there is no [option button-direction]' % b.path)
    dims, how = 'backlight dimming' in b.sections['pins'], make_value(b.name, 'BACKLIGHT')
    if dims != (how == 'hw-pwm'):
        fail(code, '%s: [pins] has %s line "backlight dimming", and board/%s/board.mk has BACKLIGHT = %s' % (
            b.path, 'a' if dims else 'no', b.name, how))
    same(code, b, 'panel port', 'lane order', b.get('panel port', 'lane order'), lane_order(t.chip), LANES[t.chip])


def check_flash(b, board):
    code, where = 'HW-FLASH', 'spec/board/%s_flash.tsv' % board
    m = board_spec.flash_map(ROOT, board)
    raw = '%d MB, id %s' % (m['size'] >> 20, ' '.join(re.findall('..', m['jedec'])))
    same(code, b, 'board', 'flash', b.get('board', 'flash'), raw, where)
    got = {}
    for key, v in b.sections['protected flash'].items():
        if v.raw != 'none':
            got[C.place(v.raw)] = re.sub(r' \d+$', '', key)
    want = {(p[0], p[1]): PLACES[p[2]] for p in m['protect']}
    for place in sorted(set(got) | set(want)):
        if got.get(place) != want.get(place):
            fail(code, '%s: 0x%05X, %d KB is %s, %s has %s' % (b.path, place[0], place[1] // 1024, got.get(place, 'not there'),
                                                              where, want.get(place, 'nothing there')))
    if (b.get('protected flash', 'keys of the board') == 'none') != m['nokey']:
        fail(code, '%s: "keys of the board = none" and the row nokey of %s go together' % (b.path, where))


# ---- the panel -----------------------------------------------------------------------------------------------

ROW = re.compile(r'^\| `\[([a-z ]+)\] ([a-z ]+)` \|(.*)$', re.M)


def check_panel(p):
    """the images are made from this file, so there is no second place to compare it with; what each value rests on is
    in spec/panel/<panel>.md: one row per line of the file"""
    where = 'spec/panel/%s.md' % p.name
    if not os.path.exists(os.path.join(ROOT, where)):
        fail('HW-SOURCE', '%s: no page %s says where its values come from' % (p.path, where))
        return
    found = ROW.findall(read(where))
    full = any(cell.strip() for _, _, cell in found)        # a published page has the lines without the column of sources
    rows = [(part, key) for part, key, cell in found if not full or re.fullmatch(r' *\S.*\|', cell)]
    for part, key in sorted(set(rows)):
        if rows.count((part, key)) > 1:
            fail('HW-SOURCE', '%s: two rows for `[%s] %s`' % (where, part, key))
    want = values.lines(p)
    for part, key in want:
        if (part, key) not in rows:
            fail('HW-SOURCE', '%s: %s has no row `[%s] %s`' % (p.where(part, key), where, part, key))
    for part, key in rows:
        if (part, key) not in want:
            fail('HW-SOURCE', '%s: the row `[%s] %s` is about no line of %s that an image uses' % (where, part, key, p.path))


def main(root):
    global ROOT
    ROOT = root
    bad.clear()
    try:
        hw = F.Hw(os.path.join(ROOT, 'hw'))
    except C.ConfError as e:
        print('HW-FILE    %s\n# hwfiles: the files cannot be compared' % e)
        return 1
    ours = {'hw/%ss/%s.conf' % (kind, pair[i]) for pair in hw.tested for i, kind in enumerate(('board', 'panel'))}
    for e in hw.bad:
        if e.path in ours or e.path.startswith('hw/chips/'):
            fail('HW-FILE', e)
        else:
            print('left out   %s' % e)
    made = sorted(d for d in os.listdir(os.path.join(ROOT, 'board')) if os.path.exists(os.path.join(ROOT, 'board', d, 'board.mk')))
    for name in made:
        if name not in hw.boards and 'hw/boards/%s.conf' % name not in hw.left_out:
            fail('HW-FILE', 'board/%s has no file hw/boards/%s.conf' % (name, name))
    known = target.panels(ROOT)
    for pn in sorted(known):
        if pn not in hw.panels and 'hw/panels/%s.conf' % pn not in hw.left_out:
            fail('HW-FILE', '%s: %s has no file hw/panels/%s.conf' % (target.PANELS, pn, pn))
        elif pn in hw.panels:
            check_panel(hw.panels[pn])
    pairs = 0
    for (bn, pn), _ in sorted(hw.tested.items()):
        b, p = hw.boards.get(bn), hw.panels.get(pn)
        if not b or not p or bn not in made:
            fail('HW-PAIR', 'hw/tested.conf: %s + %s: %s' % (bn, pn, 'the firmware has no such board' if b and p else
                                                            'no sound file for %s' % (pn if b else bn)))
            continue
        why = target.fits(ROOT, pn)
        if why:
            fail('HW-PAIR', 'hw/tested.conf: %s + %s: no image can be made: %s' % (bn, pn, why))
            continue
        check_board(hw, b, target.load(ROOT, bn, pn))
        check_flash(b, bn)
        pairs += 1
    for name in made:
        if name in hw.boards and not any(name == k[0] for k in hw.tested):
            fail('HW-PAIR', 'hw/tested.conf has no pair for the board %s of the firmware' % name)
    for line in bad:
        print(line)
    print('# hwfiles: %d boards, %d panels, %d pairs compared with the tables, %d findings' % (
        len(hw.boards), len(hw.panels), pairs, len(bad)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(os.path.abspath(sys.argv[1])) if len(sys.argv) == 2 else __doc__)
