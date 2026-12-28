#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""target.py: the board, chip and panel a tool works for.

The board comes from the environment variable SILMA_BOARD, which the Makefile sets from BOARD=; a tool started by
hand without it works for FIRST_BOARD. The board names its chip (CHIP of board/<board>/board.mk). Board and panel are
a pair: the panel is SILMA_PANEL (make PANEL=, a name of hw/panels/), and without it that of the board's first line in
hw/tested.conf. No other file names the panel of a board. What the panel is stands in its file hw/panels/<panel>.conf,
and an image is made from that file (tools/silmalib/values.py): any panel for which the menu and the list of timings exist,
which are those of the size of a panel in spec/panel/panels.tsv. That table gives a panel its number; a file that is not
in it is somebody's own and has the number OWN_FILE.

The files made for a pair (panel_profile.c, panel_policy.h, the EDID) are committed in board/<board>/ for the board's own
pair. Those of another pair are made in the build folder (tools/gen_pair.py) and never lie in the tree.
So no generator or gate holds one of the names itself (docs/porting-guide.md, section 6). tests/host/test_target.py
runs the generators on a tree whose board, chip and panel have other names, and with a second panel.

board()         -> name of the board
load(root)      -> Target(board, chip, panel); load(root, b) -> that of board b with its own panel
load(root, b, p) -> the same for the panel p
panels(root)    -> {panel: number} of the table
number(root, p) -> the number of a panel, OWN_FILE without a row
pair_dir(root, t) -> the folder of the files made for the pair t

  target.py pair BOARD [PANEL]    the Makefile's question: prints PANEL and own (the board's own pair) or other
"""
import collections
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from silmalib import conf, values  # noqa: E402

FIRST_BOARD = 'pcb800869'      # make's default (Makefile BOARD)
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NAME = re.compile(r'[a-z0-9_]+')
PAIRS = os.path.join('hw', 'tested.conf')
PANELS = os.path.join('spec', 'panel', 'panels.tsv')
PANEL_COLS = ['panel', 'number', 'why']
OWN_FILE = 15                  # the last number of the image header's 4 bits (spec/update/package.md): a panel without a row

Target = collections.namedtuple('Target', 'board chip panel')


def stop(text):
    raise SystemExit('target: ' + text)


def read(root, path):
    with open(os.path.join(root, path), encoding='utf-8') as f:
        return f.read()


def board():
    b = os.environ.get('SILMA_BOARD') or FIRST_BOARD
    if not NAME.fullmatch(b):
        stop('SILMA_BOARD %r is no board name (small letters, digits, _)' % b)
    return b


def panels(root=ROOT):
    rows = [ln.split('\t') for ln in read(root, PANELS).splitlines() if ln and not ln.startswith('#')]
    if not rows or rows[0] != PANEL_COLS:
        stop('%s does not have the columns %s' % (PANELS, ', '.join(PANEL_COLS)))
    out = {}
    for r in rows[1:]:
        if len(r) != len(PANEL_COLS) or not NAME.fullmatch(r[0]) or not r[1].isdigit():
            stop('%s: a broken row: %s' % (PANELS, ' '.join(r)))
        if r[0] in out or int(r[1]) >= OWN_FILE or int(r[1]) in out.values():
            stop('%s: %s: a name or number twice, or a number above %d' % (PANELS, r[0], OWN_FILE - 1))
        out[r[0]] = int(r[1])
    return out


def number(root, p):
    return panels(root).get(p, OWN_FILE)


def fits(root, p):
    """'' when an image can be made for the panel p, else why not"""
    try:
        new = values.read(root, 'panel', p)
        values.panel(new), values.limits(new)
        if p in panels(root):
            return ''
        known = [values.read(root, 'panel', k) for k in panels(root)]
    except conf.ConfError as e:
        return str(e)
    if any(values.same_size(new, k) for k in known):
        return ''
    return 'no menu and no list of timings for a panel of %s, %s yet (there are for: %s)' % (
        new.get('panel', 'resolution'), new.get('panel', 'size'),
        '; '.join(sorted({'%s, %s' % (k.get('panel', 'resolution'), k.get('panel', 'size')) for k in known})))


def own_panel(root, b):
    """the panel of the first line of hw/tested.conf that names the board, '' without one"""
    for ln in read(root, PAIRS).splitlines():
        m = re.match(r'[ \t]*([a-z0-9_]+)[ \t]*\+[ \t]*([a-z0-9_]+)[ \t]*=', ln)
        if m and m.group(1) == b:
            return m.group(2)
    return ''


def chip_of(root, b):
    """the chip of a board: a fact of the board alone, no pair is asked for"""
    path = os.path.join('board', b, 'board.mk')
    try:
        text = read(root, path)
    except FileNotFoundError:
        stop('no board %s (%s)' % (b, path))
    if re.search(r'^[ \t]*(override[ \t]+)?PANEL[ \t]*[:?+]?=', text, re.M):
        stop('%s names a panel: the pairs are in %s' % (path, PAIRS))
    m = re.search(r'^CHIP[ \t]*:=[ \t]*(\S+)[ \t]*$', text, re.M)
    if not m or not NAME.fullmatch(m.group(1)):
        stop('%s does not set CHIP' % path)
    return m.group(1)


def load(root=ROOT, b=None, p=None):
    if b is None:
        b, p = board(), p or os.environ.get('SILMA_PANEL')
    chip = chip_of(root, b)
    p = p or own_panel(root, b) or stop('%s has no pair of the board %s: name the panel (make PANEL=)' % (PAIRS, b))
    why = fits(root, p) if NAME.fullmatch(p) else 'no name of a panel file'
    if why:
        stop('no image for a panel %s: %s' % (p, why))
    return Target(b, chip, p)


def pair_dir(root, t):
    """where the files made for the pair lie, relative to the tree: with the board for its own pair. For another one the
    caller says it (SILMA_PAIR_DIR, a folder of the build), so they never replace those of the own pair"""
    if t.panel == own_panel(root, t.board):
        return os.path.join('board', t.board)
    return os.environ.get('SILMA_PAIR_DIR') or stop('%s + %s is not the pair of hw/tested.conf: its files are made by '
                                                    'make BOARD= PANEL= in the build folder (SILMA_PAIR_DIR)' % (t.board, t.panel))


def main(argv):
    if len(argv) not in (3, 4) or argv[1] != 'pair':
        print(__doc__)
        return 2
    t = load(ROOT, argv[2], argv[3] if len(argv) == 4 else None)
    print(t.panel, 'own' if t.panel == own_panel(ROOT, t.board) else 'other')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
