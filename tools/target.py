# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""target.py: the board, chip and panel a tool works for.

The board comes from the environment variable SILMA_BOARD, which the Makefile sets from BOARD=; a tool started by
hand without it works for FIRST_BOARD. The board names its chip and its panel (CHIP, PANEL of
board/<board>/board.mk), so no generator or gate holds one of the three names itself (docs/porting-guide.md,
section 6). tests/host/test_target.py runs the generators on a tree whose board, chip and panel have other names.

board()      -> name of the board
load(root)   -> Target(board, chip, panel); load(root, b) -> that of board b
"""
import collections
import os
import re

FIRST_BOARD = 'pcb800869'      # make's default (Makefile BOARD)
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NAME = re.compile(r'[a-z0-9_]+')

Target = collections.namedtuple('Target', 'board chip panel')


def board():
    b = os.environ.get('SILMA_BOARD') or FIRST_BOARD
    if not NAME.fullmatch(b):
        raise SystemExit('target: SILMA_BOARD %r is no board name (small letters, digits, _)' % b)
    return b


def load(root=ROOT, b=None):
    b = b or board()
    path = os.path.join('board', b, 'board.mk')
    try:
        with open(os.path.join(root, path)) as f:
            text = f.read()
    except FileNotFoundError:
        raise SystemExit('target: no board %s (%s)' % (b, path)) from None
    out = [b]
    for key in ('CHIP', 'PANEL'):
        m = re.search(r'^%s[ \t]*:=[ \t]*(\S+)[ \t]*$' % key, text, re.M)
        if not m or not NAME.fullmatch(m.group(1)):
            raise SystemExit('target: %s does not set %s' % (path, key))
        out.append(m.group(1))
    return Target(*out)
