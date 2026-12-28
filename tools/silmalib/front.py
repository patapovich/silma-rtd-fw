# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""silma: say which board and panel you have, and make the image for them.

  ./silma setup            answer a few questions about your hardware; writes the file silma.conf
                           (setup --all asks the rare choices of the board too)
  ./silma list             the boards and panels Silma knows
  ./silma show             your choice           (show board NAME, show panel NAME: all its facts)
  ./silma check            does your pair work?  (check BOARD PANEL: any two; check FILE: one file)
  ./silma build            make the image

A board and a panel are one file of values each, in hw/ (hw/README.md). Writing the image to a
device is not part of this command yet.
"""
# conf.py reads the files, fit.py judges a pair; here are the commands and what they say. A new command: a function
# cmd_NAME(args) in COMMANDS, its options in TAKES, a line in the text above, its screens in tests/host/test_silma.py.
import collections
import difflib
import json
import os
import re
import subprocess
import sys
import textwrap

import target

from . import conf as C
from . import fit as F

ROOT = target.ROOT
CONF = 'silma.conf'
LOG = os.path.join('build', 'silma-build.log')
WIDTH = 100
USER_LINES = ('board', 'panel', 'rotation', 'usb-c', 'untested')

FIND_BOARD = '''How to find out which board you have
  1. Look for white text printed on the circuit board itself, often near an edge.
     For most boards that text is the name in the list.
     A board whose printed text nobody has recorded yet is listed by its chip and size.
  2. The largest chip carries its own text, for example RTD2556VD.
     The list shows the chip of every board.
  The text on your board is in no line of the list? Then Silma does not know the board yet.
  Type 0 at the question.'''
FIND_PANEL = '''How to find out which panel you have
  Look at the sticker on the metal back of the panel.
  The model is the longest text, such as 097L1JY12A.
  Letters in brackets after it, like (SP)(A1), are a version of the same panel.
  The model is in no line of the list? Then Silma does not know the panel yet.
  Type 0 at the question.'''


def say(text='', indent=0, hang=0):
    for para in text.split('\n'):
        if not para.strip():
            print()
            continue
        lead = len(para) - len(para.lstrip())
        print(textwrap.fill(para.strip(), WIDTH, initial_indent=' ' * (indent + lead),
                            subsequent_indent=' ' * (indent + lead + hang), break_long_words=False,
                            break_on_hyphens=False))


def ask(prompt, default=None):
    """one line from the person; echoed when the input is not a keyboard, so that a transcript reads right"""
    try:
        line = input(prompt)
    except EOFError:
        print()
        say('No answer. Nothing was written.')
        raise SystemExit(1)
    if not sys.stdin.isatty():
        print(line)
    line = line.strip()
    return default if line == '' and default is not None else line


def ask_word(question, word, indent=0):
    """the person types one word to go on; capitals do not matter"""
    say(question, indent, 2)
    return ask(' ' * indent + 'Type  %s  to go on (anything else stops here): ' % word).lower() == word


def ask_yes_no(prompt, default, indent=3):
    while True:
        a = ask(' ' * indent + '%s [%s]: ' % (prompt, default), default).lower()
        if a in ('yes', 'y', 'no', 'n'):
            return 'yes' if a[0] == 'y' else 'no'
        say('Type yes or no.', indent)


def block(text, indent=0):
    """a text that is laid out by hand: printed line by line, never wrapped again"""
    for line in text.split('\n'):
        print((' ' * indent + line).rstrip())


def stop(text):
    say(text)
    raise SystemExit(1)


def print_errs(errs):
    for e in sorted(errs, key=lambda e: e.line):
        say('line %d: %s' % (e.line, e.msg) if e.line else e.msg, 2, 2)


def load_hw():
    return F.Hw(os.path.join(ROOT, 'hw'))


def left_out_note(hw):
    if hw.left_out:
        say('\nLeft out, because the file has mistakes:')
        for shown in hw.left_out:
            say('%s   (./silma check %s)' % (shown, shown), 2)


def bname(b):
    return b.get('board', 'name')


def pname(p):
    return p.get('panel', 'name')


def made_for(hw, b):
    """the panels an image of this board can be made for (tools/target.py fits); none when there is no firmware for the board"""
    if not os.path.exists(os.path.join(ROOT, 'board', b.name, 'board.mk')):
        return ()
    return tuple(p for p in hw.panels if not target.fits(ROOT, p))


def judge(hw, b, p, u=None):
    return F.check_pair(hw, b, p, u, made_for(hw, b))


def pick(hw, kind, typed, line):
    c = hw.find(kind, typed)
    if c:
        return c
    shown = hw.left_out_file(kind, typed)
    if shown:
        say('silma.conf line %d names the %s "%s", and its file %s has mistakes. Correct them first:' % (
            line, kind, typed, shown))
        print_errs(hw.broken(shown))
        raise SystemExit(1)
    close = hw.close(kind, typed)
    stop('silma.conf line %d: there is no %s called "%s".%s\nAll names: ./silma list' % (
        line, kind, typed, ' Did you mean %s?' % close if close else ''))


def load_user(need=True):
    if not os.path.exists(os.path.join(ROOT, CONF)):
        if need:
            stop('There is no silma.conf yet. Start with: ./silma setup')
        return None
    try:
        u = C.read(os.path.join(ROOT, CONF), 'user', CONF)
    except C.ConfError as e:
        stop(str(e))
    # a person's file: capitals in line names and in yes / no do not matter, quotes around a value are dropped
    tidy_lines = collections.OrderedDict()
    for key, v in u.sections.get('', {}).items():
        raw = v.raw.strip('"\'')
        raw = raw if key.lower() in ('board', 'panel') else raw.lower()
        if key.lower() in tidy_lines:
            stop('silma.conf line %d: "%s" is set twice' % (v.line, key.lower()))
        tidy_lines[key.lower()] = C.Value(raw or v.raw, v.note, v.line)
    if '' in u.sections:
        u.sections[''] = tidy_lines
    return u


def user_problems(u, board):
    """silma.conf against its schema; the board's own options are legal lines. Without a board (its line is
    missing) only the lines that look like a misspelt known line are reported."""
    out = []
    opts = {s[7:]: k for s, k in board.sections.items() if s.startswith('option ')} if board else {}
    for line, msg in C.problems(u):
        if line:                    # the missing lines get their own message below
            out.append((line, 'silma.conf line %d: %s' % (line, msg)))
    for key, v in u.sections.get('', {}).items():
        if key in opts:
            choices = C.items(opts[key]['choices'].raw)
            if v.raw not in choices:
                out.append((v.line, 'silma.conf line %d: %s = %s: write one of: %s' % (v.line, key, v.raw, ', '.join(choices))))
        elif key not in USER_LINES:
            close = difflib.get_close_matches(key, list(USER_LINES) + list(opts), 1)
            if board or close:
                out.append((v.line, 'silma.conf line %d: "%s" is not a line Silma knows.%s The lines are: %s' % (
                    v.line, key, ' Did you mean "%s"?' % close[0] if close else '',
                    ', '.join(list(USER_LINES) + list(opts)))))
    out = [m for _, m in sorted(out)]
    for key in ('board', 'panel'):
        if not u.get('', key):
            out.append('silma.conf has no line "%s = ...". Add it, or run ./silma setup' % key)
    return out


def choice():
    """silma.conf -> (hw, user, board, panel), or stop with a message"""
    u = load_user()
    hw = load_hw()
    b = pick(hw, 'board', u.get('', 'board'), u.line('', 'board')) if u.get('', 'board') else None
    probs = user_problems(u, b)
    if probs:
        stop('\n'.join(probs))
    p = pick(hw, 'panel', u.get('', 'panel'), u.line('', 'panel'))
    return hw, u, b, p


def print_items(items):
    for i in items:
        tag = {'ok': 'ok', 'note': 'note', 'gap': 'note', 'untested': 'ASK', 'stop': 'STOP'}[i.level]
        say('%-5s %-15s %s' % (tag, i.label, i.text), 2, 22)
        if i.why:
            say('Why: ' + i.why, 24, 5)
        if i.do:
            say('Do:  ' + i.do, 24, 5)


def res_text(p):
    w, h = C.pair(p.get('panel', 'resolution'))
    return '%d x %d' % (w, h)


def head(hw, b, p):
    chip = hw.chip_of(b)
    say('Board  %s, chip %s   %s' % (bname(b), chip.get('chip', 'name'), b.path))
    say('Panel  %s, %s, %s   %s' % (pname(p), p.get('panel', 'size'), res_text(p), p.path))


def cmd_check(args):
    if len(args) == 1 and os.path.basename(args[0]) != CONF:
        hw = load_hw()
        for kind in ('board', 'panel'):
            c = hw.find(kind, args[0]) if '/' not in args[0] and not args[0].endswith('.conf') else None
            if c:
                stop('%s is a %s. To check a pair, name both: ./silma check BOARD PANEL\nTo check its file alone: '
                     './silma check %s' % (args[0], kind, c.path))
        return check_file(args[0])
    if len(args) == 2:
        hw, u = load_hw(), None
        if hw.find('panel', args[0]) and hw.find('board', args[1]):
            args = [args[1], args[0]]           # the two names in the other order
        found = [hw.find(kind, name) for kind, name in zip(('board', 'panel'), args)]
        for c, kind, name in zip(found, ('board', 'panel'), args):
            if c is None:
                shown = hw.left_out_file(kind, name)
                if shown:
                    say('%s has mistakes. Correct them first:' % shown)
                    print_errs(hw.broken(shown))
                    return 1
                close = hw.close(kind, name)
                stop('There is no %s called "%s".%s\nThe command reads: ./silma check BOARD PANEL   All names: ./silma list' % (
                    kind, name, ' Did you mean %s?' % close if close else ''))
        b, p = found
    else:
        hw, u, b, p = choice()
    head(hw, b, p)
    print()
    items = judge(hw, b, p, u)
    print_items(items)
    print()
    res = F.result(items)
    if res == 'ok':
        say('Result: this pair can be built.   Next: ./silma build' if u else
            'Result: these two work together. To choose them: ./silma setup')
    elif res == 'untested':
        say('Result: not built yet. Read the ASK line above.' if u else
            'Result: these two fit on paper, and nobody has run them. To choose them: ./silma setup')
    elif b.get('board', 'status') != 'works':
        say('Result: no image can be made for this board yet.')
    else:
        say('Result: this pair cannot be built. Read each STOP line above.' + (
            ' To choose again: ./silma setup' if u else ''))
    return 0 if res == 'ok' else 1


def check_file(path):
    kind = 'board' if '/boards/' in '/' + path else 'panel' if '/panels/' in '/' + path else None
    if kind is None:
        stop('%s: a hardware file lies in hw/boards/ or hw/panels/. The command reads: ./silma check hw/panels/NAME.conf' % path)
    hw = load_hw()
    shown = os.path.join('hw', kind + 's', os.path.basename(path))
    if not os.path.exists(os.path.join(ROOT, shown)):
        stop('%s: there is no such file. The files: ./silma list' % shown)
    errs = hw.broken(shown)
    if errs:
        say('%s: %d %s' % (shown, len(errs), 'mistake' if len(errs) == 1 else 'mistakes'))
        print_errs(errs)
        say('Until the file has no mistakes, ./silma setup and ./silma list leave it out.')
        return 1
    c = (hw.boards if kind == 'board' else hw.panels)[os.path.basename(path)[:-5]]
    say('%s: no mistakes found. Every line is a value Silma understands.' % shown)
    todo = F.todo(c)
    if todo:
        say('\nStill to do before this %s can be used in a new pair:' % kind)
        for line, text in todo:
            say('line %d: %s' % (line, text), 2, 2)
    else:
        say('Nothing is left to fill in. Next: ./silma setup')
    return 0


def sorted_boards(hw):
    order = {'works': 0, 'test images only': 1, 'new': 2}
    return sorted(hw.boards.values(), key=lambda b: (order.get(b.get('board', 'status'), 9), b.name))


def board_cols(hw, b):
    chip = hw.chip_of(b)
    ins = ' + '.join({'hdmi': 'HDMI', 'usb-c': 'USB-C'}[k] for k in b.sections.get('inputs', {}))
    return [bname(b), ins, 'chip ' + chip.get('chip', 'name'), b.get('board', 'status')]


def panel_cols(p):
    return [pname(p), p.get('panel', 'size'), res_text(p), 'eDP' if p.get('connection', 'kind') == 'edp' else 'LVDS']


def table(rows):
    """rows of cells -> lines with every column as wide as its longest cell"""
    if not rows:
        return []
    width = [max(len(r[i]) for r in rows) for i in range(len(rows[0]))]
    return ['  '.join(c.ljust(w) for c, w in zip(r, width)).rstrip() for r in rows]


def cmd_list(args):
    hw = load_hw()
    say('Boards   (first column: the name to write in silma.conf)')
    for ln in table([[b.name] + board_cols(hw, b) for b in sorted_boards(hw)]):
        say(ln, 2)
    say('\nPanels')
    for ln in table([[p.name] + panel_cols(p) + [p.get('panel', 'status')] for p in sorted(hw.panels.values(), key=lambda p: p.name)]):
        say(ln, 2)
    say('\nPairs somebody has run')
    for (bn, pn), (res, note) in hw.tested.items():
        b, p = hw.boards.get(bn), hw.panels.get(pn)
        say('%s + %s: %s%s' % (bname(b) if b else bn, pname(p) if p else pn, res, '   (%s)' % note if note else ''), 2, 4)
    say('\nWhat the words in the last column mean: works = shows a picture as a monitor; test images only = on the '
        'project\'s bench, no picture as a monitor yet; new = a file somebody has started.')
    say('Every fact of one of them: ./silma show board NAME   or   ./silma show panel NAME')
    say('Do two of them work together? ./silma check BOARD PANEL')
    left_out_note(hw)
    return 0


def show_conf(c, title):
    say('%s   (%s)' % (title, c.path))
    for sec, keys in c.sections.items():
        say('[%s]' % sec, 2)
        for k, v in keys.items():
            say('%-30s %s' % (k, v.raw), 4, 31)


def cmd_show(args):
    if len(args) == 2 and args[0] in ('board', 'panel'):
        hw = load_hw()
        c = hw.find(args[0], args[1])
        shown = hw.left_out_file(args[0], args[1])
        if c is None and shown:
            say('The file of that %s has mistakes, so Silma leaves it out until they are corrected: %s' % (args[0], shown))
            print_errs(hw.broken(shown))
            return 1
        if c is None:
            close = hw.close(args[0], args[1])
            stop('There is no %s called "%s".%s All names: ./silma list' % (
                args[0], args[1], ' Did you mean %s?' % close if close else ''))
        show_conf(c, c.get(args[0], 'name'))
        return 0
    if args:
        stop('The command reads: ./silma show   or   ./silma show board NAME   or   ./silma show panel NAME')
    hw, u, b, p = choice()
    chip = hw.chip_of(b)
    say('Your choice (silma.conf)')
    say('board     %s = %s' % (b.name, bname(b)), 2)
    say('chip      %s   (follows from the board; it is the text on the largest chip)' % chip.get('chip', 'name'), 2)
    say('panel     %s = %s' % (p.name, pname(p)), 2)
    say('rotation  %s' % u.get('', 'rotation', '0'), 2)
    if 'usb-c' in b.sections.get('inputs', {}):
        say('usb-c     %s' % u.get('', 'usb-c', 'no'), 2)
    if u.get('', 'untested'):
        say('untested  %s   (nobody has run this pair before; you chose to try it)' % u.get('', 'untested'), 2)
    for name, (val, text) in F.options(b, u).items():
        say('%s = %s   (%s)' % (name, val, text), 2, 4)
    say('\nThe files behind it: ./silma show board %s   ./silma show panel %s' % (b.name, p.name))
    say('Do the two work together? ./silma check')
    return 0


def menu(title, hint, rows, default, helptext, zero=None, find=None):
    """rows: list of (key, text, selectable). `find` turns a typed name into a key. Returns the key."""
    say(title)
    say(hint, 3)
    print()
    keys, closed = [], []
    for key, text, sel in rows:
        if key is None:
            say(text, 3)
        elif sel:
            keys.append(key)
            say('%2d  %s' % (len(keys), text), 3, 4)
        else:
            closed.append(key)
            say(' -  %s' % text, 3, 4)
    if zero:
        say(' 0  ' + zero, 3)
    say(' ?  help me find out', 3)
    dnum = keys.index(default) + 1 if default in keys else None
    while True:
        a = ask('   Your answer%s: ' % (' [%d]' % dnum if dnum else ''), str(dnum) if dnum else None)
        if a == '?':
            print()
            block(helptext, 3)
            print()
            continue
        if a == '0' and zero:
            return None
        if a.isdigit() and 1 <= int(a) <= len(keys):
            return keys[int(a) - 1]
        named = find(a) if find and a else None
        if named in keys:
            return named
        if named in closed:
            say('That one cannot be chosen here; the list says why.', 3)
            continue
        say('Type a number from the list%s, or ? for help.' % (', 0' if zero else ''), 3)


def write_conf(lines):
    path = os.path.join(ROOT, CONF)
    with open(path + '.tmp', 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines) + '\n')
    os.replace(path + '.tmp', path)
    print()
    say('Written: silma.conf')
    for ln in lines[1:]:
        say(ln, 3)
    print()


def cmd_setup(args):
    everything = '--all' in args
    hw = load_hw()
    old = load_user(need=False)
    oldv = (lambda k, d=None: old.get('', k, d)) if old else (lambda k, d=None: d)

    def old_name(kind):
        c = hw.find(kind, oldv(kind)) if oldv(kind) else None
        return c.name if c else None

    say('Silma setup. A few questions about your hardware; the answers go into the file silma.conf.')
    say('Nothing is sent to any device.')
    if old:
        say('There is a silma.conf already. Press Enter at a question to keep its answer.')
        for kind in ('board', 'panel'):
            shown = hw.left_out_file(kind, oldv(kind)) if oldv(kind) and not old_name(kind) else None
            if shown:
                say('Its %s, "%s", is not in the list below: the file %s has mistakes. To see and correct them: '
                    './silma check %s' % (kind, oldv(kind), shown, shown))
    print()
    rows, closed = [], []
    for b, ln in zip(sorted_boards(hw), table([board_cols(hw, b) for b in sorted_boards(hw)])):
        works = b.get('board', 'status') == 'works'
        (rows if works else closed).append((b.name, ln, works))
    if closed:
        rows += [(None, 'No image for these yet:', False)] + closed
    find_b = lambda a: getattr(hw.find('board', a), 'name', None)  # noqa: E731
    find_p = lambda a: getattr(hw.find('panel', a), 'name', None)  # noqa: E731
    bkey = menu('1. Which board do you have?', 'Look for the text printed on the circuit board.', rows,
                old_name('board'), FIND_BOARD, 'mine is not in the list', find_b)
    if bkey is None:
        say('\nSilma does not know your board yet. Nothing was written.')
        say('How a board is described: hw/README.md, "A board file".')
        left_out_note(hw)
        return 1
    b = hw.boards[bkey]
    chip = hw.chip_of(b)
    say('\nThis board has the chip %s. You do not choose the chip: it follows from the board.' % chip.get('chip', 'name'), 3)
    print()
    panels = sorted(hw.panels.values(), key=lambda p: p.name)
    lines = dict(zip([p.name for p in panels], table([panel_cols(p) for p in panels])))
    good, paper, bad = [], [], []
    for p in panels:
        items = judge(hw, b, p)
        res = F.result(items)
        if hw.tested.get((b.name, p.name), ('',))[0] == 'works' and res == 'ok':
            good.append((p.name, lines[p.name], True))
        elif res == 'untested':
            paper.append((p.name, lines[p.name], True))
        else:
            reason, more = F.short_reason(items)
            if more:
                reason += '\n       (and %d more %s: ./silma check %s %s)' % (more, 'reason' if more == 1 else 'reasons', b.name, p.name)
            bad.append((p.name, '%s\n       %s' % (lines[p.name], reason), False))
    rows = []
    if good:
        rows += [(None, 'Known to work with this board:', False)] + good
    if paper:
        rows += [(None, 'Fit on paper, but nobody has run them with this board:', False)] + paper
    if bad:
        rows += [(None, 'Cannot be used with this board:', False)] + bad
    pkey = menu('2. Which panel is connected to it?', 'Look at the sticker on the back of the panel.', rows,
                old_name('panel'), FIND_PANEL, 'mine is not in the list', find_p)
    if pkey is None:
        say('\nSilma does not know your panel yet. Nothing was written.')
        say('How a panel is described: hw/README.md, "A panel file".')
        left_out_note(hw)
        return 1
    p = hw.panels[pkey]
    width = max(len(b.name), len(p.name), 14)
    lines = ['# Silma: what is this image for?   Written by ./silma setup; you may edit it by hand.',
             'board    = %-*s # %s' % (width, b.name, bname(b)),
             'panel    = %-*s # %s' % (width, p.name, pname(p))]
    untested = False
    if pkey in [r[0] for r in paper]:
        print()
        if not ask_word('Nobody has run %s with %s yet. On paper they fit. Paper is not proof: wiring that is in no '
                        'file (a cable, a jumper) can still be wrong. Do you want to be the first to try it?' % (
                            bname(b), pname(p)), 'try', 3):
            say('\nNothing was written. To choose again: ./silma setup')
            return 1
        untested = True
    print()
    say('3. Which way is the panel mounted?')
    say('0 = landscape, 180 = landscape upside down, 90 and 270 = the two portrait ways. This turns Silma\'s own '
        'menu so that it reads upright. The picture itself is turned by the display settings of your computer. '
        'Not sure? Take 0.', 3)
    while True:
        rot = ask('   Your answer [%s]: ' % oldv('rotation', '0'), oldv('rotation', '0'))
        if rot in ('0', '90', '180', '270'):
            break
        say('Type 0, 90, 180 or 270.', 3)
    usbc = None
    n = 4
    if 'usb-c' in b.sections.get('inputs', {}):
        print()
        st = b.get('inputs', 'usb-c')
        say('%d. Do you want the USB-C input as well as HDMI?%s' % (n, '' if st == 'works' else ' On this board it is still in test.'))
        n += 1
        usbc = ask_yes_no('yes or no', oldv('usb-c', 'no'))
    opts = {}
    for sec, keys in b.sections.items():
        if not sec.startswith('option '):
            continue
        name = sec[7:]
        choices = C.items(keys['choices'].raw)
        cur = oldv(name, keys['default'].raw)
        if everything:
            print()
            say('%d. %s' % (n, keys['question'].raw))
            n += 1
            for ch in choices:
                say('%-9s %s' % (ch, keys[ch].raw), 3, 10)
            say('Not sure? Press Enter: "%s" is the usual answer.' % keys['default'].raw, 3)
            while True:
                a = ask('   Your answer [%s]: ' % cur, cur).lower()
                hits = [ch for ch in choices if a and ch.startswith(a)]
                if len(hits) == 1:
                    cur = hits[0]
                    break
                say('Type one of: %s. Enter alone keeps "%s".' % (', '.join(choices), cur), 3)
        if cur != keys['default'].raw:
            opts[name] = cur
    lines.append('rotation = %s' % rot)
    if usbc is not None:
        lines.append('usb-c    = %s' % usbc)
    if untested:
        lines.append('untested = %-*s # nobody has run this pair before' % (width, 'yes'))
    for k, v in opts.items():
        lines.append('%s = %s' % (k, v))
    write_conf(lines)
    items = judge(hw, b, p, load_user())
    res = F.result(items)
    if res == 'ok':
        tested = hw.tested.get((b.name, p.name), ('',))[0] == 'works'
        say('%s with %s: %s' % (bname(b), pname(p),
                               'known to work together.' if tested else 'fits on paper; you are the first to try it.'))
        notes = [i for i in items if i.level == 'note' and i.id != 'UNTESTED']
        if notes:
            say('Good to know:')
            for i in notes:
                say('- ' + i.text[0].upper() + i.text[1:], 2, 2)
        say('Every check with its numbers: ./silma check')
    else:
        print_items([i for i in items if i.level in ('stop', 'untested')])
    print()
    extra = ['%s = %s' % (k, v[0]) for k, v in F.options(b, load_user()).items()]
    if extra and not everything:
        say('This board has %d more %s, with the usual answers unless you changed them (%s). To see '
            'or change them: ./silma setup --all' % (len(extra), 'choice' if len(extra) == 1 else 'choices', ', '.join(extra)))
    left_out_note(hw)
    if res != 'ok':
        say('This choice cannot be built. Read each STOP line above, then run ./silma setup again.')
        return 1
    say('Next: ./silma build')
    return 0


def cmd_build(args):
    hw, u, b, p = choice()
    items = judge(hw, b, p, u)
    head(hw, b, p)
    if F.result(items) != 'ok':
        print()
        print_items([i for i in items if i.level in ('stop', 'untested')])
        print()
        say('Nothing was built. The whole list: ./silma check')
        return 1
    say('Pair   ' + ('known to work together' if hw.tested.get((b.name, p.name), ('',))[0] == 'works' else
                     'nobody has run it yet; you chose to try it (untested = yes)'))
    usbc = u.get('', 'usb-c') == 'yes'
    goal = ['make', 'BOARD=' + b.name, 'PANEL=' + p.name] + (['DP=1'] if usbc else [])
    # the folder of the build: a pair that is not the board's own one has the panel in its name (VARIANT in the Makefile)
    variant = b.name + ('-dp' if usbc else '') + ('' if p.name == target.own_panel(ROOT, b.name) else '-' + p.name)
    out = 'build/%s/out/' % variant
    image = 'silma-%s-1mb.bin' % variant
    print()
    say('Making the image: %s' % ' '.join(goal))
    say('The first time this takes some minutes. What it says goes into %s' % LOG)
    os.makedirs(os.path.join(ROOT, 'build'), exist_ok=True)
    # the make that may have started this command (a test) has no say in the build, and neither have a board and a panel from outside
    env = {k: v for k, v in os.environ.items() if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL', 'SILMA_BOARD', 'SILMA_PANEL')}
    log = os.path.join(ROOT, LOG)
    with open(log, 'w', encoding='utf-8') as f:
        try:
            rc = subprocess.run(goal, cwd=ROOT, env=env, stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.STDOUT).returncode
        except FileNotFoundError:
            stop('The program "make" is not on this computer. Install it, then run ./silma build again.')
    print()
    if rc:
        say('The build stopped, so there is no new image. The last lines of %s:' % LOG)
        with open(log, encoding='utf-8', errors='replace') as f:
            block(''.join(f.readlines()[-15:]).rstrip('\n'), 3)
        return 1
    if not os.path.exists(os.path.join(ROOT, out, image)):
        say('make reported no mistake, but %s%s is not there. What it said: %s' % (out, image, LOG))
        return 1
    with open(os.path.join(ROOT, out, 'manifest.json'), encoding='utf-8') as f:
        man = json.load(f)
    if (man['flash']['board'], man['panel']) != (b.name, p.name):
        say('%s says that the image is for %s with %s, so do not use it. What make said: %s' % (
            out + 'manifest.json', man['flash']['board'], man['panel'], LOG))
        return 1
    say('Built: %s' % out)
    say('%s is the image for %s with %s, and only for them.' % (image, bname(b), pname(p)), 3)
    say_menu(b, u)
    return 0


def say_menu(b, u):
    """the choices an image does not carry yet: the menu of the running firmware has a row for each"""
    rows = []
    if u.get('', 'rotation', '0') != '0':
        rows.append('Rotation: %s degrees' % u.get('', 'rotation'))
    opts = F.options(b, u)
    if 'button-direction' in opts and opts['button-direction'][0] != b.get('option button-direction', 'default'):
        rows.append('Rocker direction: Reversed')
    if rows:
        print()
        say('Every image starts with the usual settings. Set these once in the menu of the device:')
        for r in rows:
            say(r, 3)


COMMANDS = {'setup': cmd_setup, 'list': cmd_list, 'show': cmd_show, 'check': cmd_check, 'build': cmd_build}
# command: (its options, most words after it, how the command reads)
TAKES = {
    'setup': (('--all',), 0, './silma setup   or   ./silma setup --all'),
    'list': ((), 0, './silma list'),
    'show': ((), 2, './silma show   or   ./silma show board NAME   or   ./silma show panel NAME'),
    'check': ((), 2, './silma check   or   ./silma check BOARD PANEL   or   ./silma check hw/panels/NAME.conf'),
    'build': ((), 0, './silma build'),
}


def sort_args(name, argv):
    """the words after a command, checked against TAKES: a misspelt option is never passed over in silence"""
    flags, most, reads = TAKES[name]
    reads = 'The command reads: ' + reads
    words = 0
    for i, a in enumerate(argv):
        if a in ('-h', '--help'):
            about = [ln.strip() for ln in __doc__.split('\n') if ln.strip().startswith('./silma %s ' % name)]
            print('\n'.join(about + [reads, 'All commands: ./silma help']))
            raise SystemExit(0)
        if a.startswith('-'):
            if a not in flags:
                close = difflib.get_close_matches(a, flags, 1)
                stop('./silma %s has no option "%s".%s\n%s' % (name, a, ' Did you mean %s?' % close[0] if close else '', reads))
            if a in argv[:i]:
                stop('"%s" is given twice.\n%s' % (a, reads))
        else:
            words += 1
            if words > most:
                stop('./silma %s does not take "%s".\n%s' % (name, a, reads))
    return argv


def main(argv):
    sys.stdout.reconfigure(line_buffering=True)     # a pipe shows the lines in the order they were written
    if len(argv) < 2 or argv[1] in ('help', '-h', '--help'):
        print(__doc__.strip())
        return 0
    name = argv[1].lower()
    cmd = COMMANDS.get(name)
    if not cmd:
        close = difflib.get_close_matches(name, list(COMMANDS), 1)
        say('There is no command "%s".%s\nAll commands: ./silma help' % (argv[1], ' Did you mean "%s"?' % close[0] if close else ''))
        return 2
    try:
        return cmd(sort_args(name, argv[2:]))
    except C.ConfError as e:
        say(str(e))
        return 1
    except KeyboardInterrupt:
        print('\nStopped.')
        return 130
    except BrokenPipeError:             # the reader of a pipe (head, less) went away
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
        return 0
