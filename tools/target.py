#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""target.py: the board, chip and panel a tool works for.

The board comes from the environment variable SILMA_BOARD, which the Makefile sets from BOARD=; a tool started by
hand without it works for the first board of hw/tested.conf, as make does without BOARD=. What else is asked about a board
(chip, sound, way of dimming, first image only) is read from its file hw/boards/<board>.conf. Board and panel are
a pair: the panel is SILMA_PANEL (make PANEL=, a name of hw/panels/), and without it that of the board's first line in
hw/tested.conf. No other file names the panel of a board. What the panel is stands in its file hw/panels/<panel>.conf,
and an image is made from that file (tools/silmalib/values.py), whatever the panel's size: for one the menu's pages were
not drawn for, tools/gen_pair.py makes them. spec/panel/panels.tsv gives a panel its number; a file that is not in it is
somebody's own and has the number OWN_FILE.

The C files made for a board and its own panel lie in build/board/<board>/ (tools/board_files.py). Those made for another pair
(panel_profile.c, panel_policy.h, the EDID) have a folder of their own in build/pair/ (tools/gen_pair.py).
So no generator or gate holds one of the names itself (docs/porting-guide.md, section 6). tests/host/test_target.py
runs the generators on a tree whose board, chip and panel have other names, and with a second panel.

board()         -> name of the board
facts(root, b)  -> Facts(chip, sound, dimming, first_only, memory) of the board's file
has(root, b)    -> what the board has beside that, as words of PARTS: its inputs and the frame memory. An image holds the parts its board has
                   (DEC-083), so a new board says it in its file and nowhere else
changed(root, b, text) -> (sound, parts) of an image of the board with other parts than its file names: make PARTS=-usb-c,+vga
boards(root)    -> the boards of the firmware: those with a file and a line in hw/tested.conf
made_dir(b)     -> the folder of the files made for a board
load(root)      -> Target(board, chip, panel); load(root, b) -> that of board b with its own panel
load(root, b, p) -> the same for the panel p
first(root)     -> (board, chip) of the first line of hw/tested.conf: the tables of another board and chip stand over theirs
panels(root)    -> {panel: number} of the table
number(root, p) -> the number of a panel, OWN_FILE without a row
pair_dir(root, t) -> the folder of the files made for the pair t

  target.py make BOARD [PANEL [PARTS]]
                                  the Makefile's question, each one may be empty. Prints ten words: board, chip, sound (dac, dout, linein, none),
                                  dimming (hw-pwm, soft-pwm), first or all (the images there are), panel, own (the board's own pair) or
                                  other, first board and its chip, own (the board's own sound) or other; then the words of has(), both as
                                  changed() has them
  target.py accept PANEL XMP0133  the same for make ACCEPT_ID=: prints the id as the number the firmware compares
"""
import collections
import functools
import glob
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from silmalib import conf, values  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NAME = re.compile(r'[a-z0-9_]+')
PAIRS = os.path.join('hw', 'tested.conf')
MADE = 'build/board'           # the files made for the boards (tools/board_files.py)
PANELS = os.path.join('spec', 'panel', 'panels.tsv')
PANEL_COLS = ['panel', 'number', 'why']
OWN_FILE = 15                  # the last number of the image header's 4 bits (spec/update/package.md): a panel without a row

Target = collections.namedtuple('Target', 'board chip panel')
# chip: the family of the chip (chip/<family>/). dimming: hw-pwm = an output of the chip dims, soft-pwm = the enable pin by Timer1.
# first_only: no image but a first one and trial images (docs/porting-guide.md). memory: the images use the frame memory in the chip's
# package, only where the board's file says so: no register tells a chip that has one from its twin without (spec/board/rtd2556t_97.md)
Facts = collections.namedtuple('Facts', 'chip sound dimming first_only memory')
SOUND = ('dac', 'dout', 'none')
# word of has() -> the line of [inputs] that says it; and the frame memory in the chip's package, a line of [board]
INPUTS = {'hdmi': 'hdmi', 'hdmi2': 'hdmi 2', 'usb-c': 'usb-c', 'vga': 'vga', 'displayport': 'displayport'}
MEMORY = 'framemem'
REMOTE, CEC = 'infrared', 'cec'      # the lines infrared = fitted of [board] and cec line of [pins]
PARTS = tuple(INPUTS) + (MEMORY, REMOTE, CEC)
# The parts that one image can have or lack against the file of its board, for a comparison or the emulator: words of PARTS, and the way
# the sound goes: linein = a line-in beside the DAC. What is compiled for a part the board lacks is a test description or a stand-in
CHANGES = ('usb-c', 'vga', 'infrared', 'cec', 'dac', 'dout', 'linein')
KINDS = {(): 'none', ('dac',): 'dac', ('dout',): 'dout', ('dac', 'linein'): 'linein'}


def stop(text):
    raise SystemExit('target: ' + text)


def read(root, path):
    with open(os.path.join(root, path), encoding='utf-8') as f:
        return f.read()


def board():
    b = os.environ.get('SILMA_BOARD') or first_board()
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
    """'' when the panel's file has every number an image is made from, else why not. Whether its menu and its timings can be made
    is for the generators to say (tools/gen_pair.py why)"""
    panels(root)                        # a table with a mistake stops every tool
    try:
        new = values.read(root, 'panel', p)
        values.panel(new), values.limits(new)
    except conf.ConfError as e:
        return str(e)
    return ''


@functools.lru_cache(maxsize=None)
def why_not(root, b, p):
    """'' when an image can be made for the board b with the panel p, else the reason; None when there is no firmware for the board.
    The generators of the build are asked (tools/gen_pair.py why), except for the board's own panel, whose files are there"""
    if b not in boards(root):
        return None
    why = fits(root, p)
    if why or p == own_panel(root, b):
        return why
    with tempfile.TemporaryDirectory() as d:
        r = subprocess.run([sys.executable, os.path.join(root, 'tools', 'gen_pair.py'), 'why'], cwd=root, text=True,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           env=dict(os.environ, SILMA_BOARD=b, SILMA_PANEL=p, SILMA_PAIR_DIR=os.path.relpath(d, root)))
    return re.sub(r'^(gen_\w+: )+', '', (r.stdout.strip() or 'no reason given').splitlines()[-1]) if r.returncode else ''


def pairs(root):
    """[(board, panel)] of hw/tested.conf in its order"""
    found = (re.match(r'[ \t]*([a-z0-9_]+)[ \t]*\+[ \t]*([a-z0-9_]+)[ \t]*=', ln) for ln in read(root, PAIRS).splitlines())
    return [m.groups() for m in found if m]


def own_panel(root, b):
    """the panel of the first line of hw/tested.conf that names the board, '' without one"""
    return next((p for x, p in pairs(root) if x == b), '')


def first_board(root=ROOT):
    return pairs(root)[0][0] if pairs(root) else stop('%s has no pair: name the board (make BOARD=)' % PAIRS)


def boards(root):
    """the boards of the firmware; a file without a line in hw/tested.conf is somebody's work in progress"""
    names = [os.path.basename(p)[:-len('.conf')] for p in sorted(glob.glob(os.path.join(root, 'hw', 'boards', '*.conf')))]
    return [n for n in names if own_panel(root, n)]


def made_dir(b):
    """where the files made for a board lie, relative to the tree. tools/board_files.py makes them in a new folder first (SILMA_MADE_DIR)"""
    return '%s/%s' % (os.environ.get('SILMA_MADE_DIR') or MADE, b)


def chip_file(root, name):
    """the chip file with the name that a board's file gives its chip, None for a name no file of hw/chips/ has"""
    for path in sorted(glob.glob(os.path.join(root, 'hw', 'chips', '*.conf'))):
        chip = conf.read(path, 'chip', os.path.relpath(path, root))
        if chip.get('chip', 'name') == name:
            return chip
    return None


def family(root, name):
    """the chip family (chip/<family>/) of a chip by the name a board's file gives it, '' for a name no file of hw/chips/ has"""
    chip = chip_file(root, name)
    return chip.get('chip', 'family') if chip else ''


def facts(root, b):
    """what the build asks about a board alone; no pair is asked for"""
    rel = 'hw/boards/%s.conf' % b
    if not os.path.exists(os.path.join(root, rel)):
        stop('no board %s (%s)' % (b, rel))
    try:
        c = values.read(root, 'board', b)
        chip = chip_file(root, c.get('board', 'chip'))
    except conf.ConfError as e:
        stop(str(e))
    if not chip:
        stop('%s: chip = %s: no file of hw/chips/ has this name' % (rel, c.get('board', 'chip')))
    sound = c.get('board', 'audio')
    if sound not in SOUND:
        stop('%s: audio = %s: an image needs one of %s' % (rel, sound, ', '.join(SOUND)))
    memory = c.get('board', 'frame memory') == 'used'
    if memory and not chip.get('chip', 'frame memory'):
        stop('%s: frame memory = used: the chip %s has none (%s)' % (rel, c.get('board', 'chip'), chip.path))
    dims = c.get('pins', 'backlight dimming')
    own = dims and 'with option ' not in dims       # a pin that only some copies use does not dim the board as delivered
    return Facts(chip.get('chip', 'family'), sound, 'hw-pwm' if own else 'soft-pwm', c.get('board', 'status') != 'works', memory)


def has(root, b):
    """the parts of the board b that its images have code for, in the order of PARTS"""
    try:
        c = values.read(root, 'board', b)
    except conf.ConfError as e:
        stop(str(e))
    there = {w: c.get('inputs', ln) is not None for w, ln in INPUTS.items()}
    there.update({MEMORY: facts(root, b).memory, REMOTE: c.get('board', 'infrared') == 'fitted', CEC: c.get('pins', 'cec line') is not None})
    return tuple(w for w in PARTS if there[w])


def changed(root, b, text):
    """(sound, parts) of the image that make PARTS=text asks for: facts().sound and has(), +part or -part with commas or spaces between"""
    sound, parts = facts(root, b).sound, set(has(root, b))
    parts |= {w for k, v in KINDS.items() if v == sound for w in k}
    words = text.replace(',', ' ').split()
    for w in words:
        sign, part = w[0], w[1:]
        if sign not in '+-' or part not in CHANGES:
            stop('PARTS=%s: %s is not + or - and one of: %s%s' % (text, w, ', '.join(CHANGES), (
                '. The line of it in hw/boards/%s.conf alone says it' % b) if part in PARTS else ''))
        if '-+'[sign == '-'] + part in words:
            stop('PARTS=%s: %s with and without' % (text, part))
        if w == '+usb-c' and part not in parts:
            stop('PARTS=%s: the file of the board %s names no USB-C input, so there is no image with one' % (text, b))
        (parts.add if sign == '+' else parts.discard)(part)
    kind = KINDS.get(tuple(w for w in CHANGES if w in parts and w not in PARTS))
    if not kind:
        stop('PARTS=%s: the sound goes by dac, by dout, by dac and linein, or not at all' % text)
    return kind, tuple(w for w in PARTS if w in parts)


def chip_of(root, b):
    return facts(root, b).chip


def first(root=ROOT):
    """the first board and its chip"""
    b = first_board(root)
    return b, chip_of(root, b)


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
        return made_dir(t.board)
    return os.environ.get('SILMA_PAIR_DIR') or stop('%s + %s is not the pair of hw/tested.conf: its files are made by '
                                                    'make BOARD= PANEL= in the build folder (SILMA_PAIR_DIR)' % (t.board, t.panel))


def accepted(root, p, word):
    """the number of the id `word`, which the image for the panel p takes beside those of the panel's file"""
    if not re.fullmatch(r'[A-Z]{3}[0-9A-F]{4}', word):
        stop('ACCEPT_ID=%s: three capital letters and four hex digits, like XMP0133' % word)
    text, conf = word[:3] + ' ' + word[3:], values.read(root, 'panel', p)
    why = {'no ids': 'has no id, so an image for it compares the size of the picture alone', 'known': 'has this id already',
           'full': 'has %d ids, and an image takes no more' % values.IDS}.get(values.accept(conf, text))
    if why:
        stop('ACCEPT_ID=%s: %s %s' % (word, conf.path, why))
    return values.id_number(text)


def main(argv):
    if len(argv) == 4 and argv[1] == 'accept':
        print('0x%08XUL' % accepted(ROOT, argv[2], argv[3]))
        return 0
    if len(argv) not in (3, 4, 5) or argv[1] != 'make':
        print(__doc__)
        return 2
    b = argv[2] or first_board()
    if not NAME.fullmatch(b):
        stop('BOARD=%s is no board name (small letters, digits, _)' % b)
    t, f = load(ROOT, b, ''.join(argv[3:4]) or None), facts(ROOT, b)
    sound, parts = changed(ROOT, b, ''.join(argv[4:]))
    print(*t[:2], sound, f.dimming, 'first' if f.first_only else 'all', t.panel, 'own' if t.panel == own_panel(ROOT, b) else 'other', *first(),
          'own' if sound == f.sound else 'other', *parts)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
