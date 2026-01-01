#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of hw/schema.conf and its reader (tools/silmalib/conf.py): a mistake in the schema is named, every kind of value is used and
refuses a wrong one, an open end of a range that an image needs is said, and hw/README.md has the names of the schema."""
import contextlib
import io
import os
import re
import shutil
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_hw_readme as R  # noqa: E402
from silmalib import conf as C  # noqa: E402
from silmalib import fit as F  # noqa: E402

fails = 0


def check(what, ok, got=''):
    global fails
    print('%s  %s' % ('PASS' if ok else 'FAIL', what))
    if not ok:
        fails += 1
        print('      %s' % (got,))


def read(*rel):
    with open(os.path.join(ROOT, *rel), encoding='utf-8') as f:
        return f.read()


def with_schema(text, call):
    """call() with another schema file"""
    old = C.SCHEMA_FILE
    with tempfile.TemporaryDirectory() as d:
        C.SCHEMA_FILE = os.path.join(d, 'schema.conf')
        with open(C.SCHEMA_FILE, 'w', encoding='utf-8') as f:
            f.write(text)
        C._schema.clear()
        try:
            return call()
        except C.ConfError as e:
            return str(e)
        finally:
            C.SCHEMA_FILE = old
            C._schema.clear()


SCHEMA = read('hw', 'schema.conf')
for what, old, new, want in (
        ('a kind nobody knows', 'crystal         = number MHz', 'crystal = numbr MHz', '"numbr MHz" is no kind of value'),
        ('a word nobody knows', 'printed         = text; may be not known', 'printed = text; may be nothing', '"may be nothing" is not understood'),
        ('a list nobody knows', 'chip            = name of a chip', 'chip = name of a ship', 'no list of names "ship"'),
        ('an end on a line that is no range', 'printed         = text', 'printed = text; needs both ends', '"needs both ends" is not understood'),
        ('a line twice', 'printed         = text; may be not known', 'printed = text\nprinted = text', 'is set twice')):
    assert SCHEMA.count(old) == 1, old
    got = with_schema(SCHEMA.replace(old, new), lambda: C.schema('board'))
    check('refused in the schema: ' + what, 'hw/schema.conf line ' in str(got) and want in str(got), got)

# every kind of value: used by a line of the schema, takes one text and refuses another
GOOD = {
    'short name': ('rl6492', 'RL 6492'), 'whole number': ('12', '1.5'), 'yes or no': ('yes', 'maybe'), 'number of lanes': ('4', '3'),
    'order of lanes': ('1 0', '1 1'), 'lane speeds': ('1.62 Gb/s, 2.7 Gb/s', '3 Gb/s'), 'panel id': ('ABC 12EF', 'abc 12EF'),
    'panel ids': ('ABC 12EF, ABD 0001', 'ABC 12EF ABD 0001'), 'flash size and id': ('1 MB, id 5E 60 14', '1 MB'),
    'flash status': ('FC 18', 'FC'), 'flash place': ('0x5F000, 4 KB', '5F000, 4 KB'), 'flash place or none': ('none', 'nothing'),
    'reading of a buttons pin': ('buttons, 8 .. 28', 'buttons, 0 .. 0x108'), 'supply for a panel': ('by jumper: 3.3 V, 5 V', 'by jumper: 3.3 V'),
    'output for a backlight': ('supply 12 V', 'supply'), 'range': ('1 .. 2', '2 .. 1'), 'two numbers': ('4 x 3', '4, 3'), 'number': ('5', '5 apples'),
    'one of': (None, 'none of them'),
    'pin of a switch': ('pin 78, push-pull, on high', 'pin 78, push-pull'), 'pin that shows': ('P8.3, open drain, show low', 'P8.3, open drain, on low'),
    'pin that protects': ('P7.1, push-pull, protect low', 'P7.1, input'), 'pin that mutes': ('pin 5, push-pull, mute high', 'reg_wr(0xFE21, 1)'),
    'pin of a led': ('pin 45, push-pull, on low, red', '0xFE21, push-pull, on low'), 'pin that is read': ('pin 33, input', 'pin 33, analog'),
    'pin of buttons': ('P3.4, analog', 'P3.4, input'), 'pin that dims': ('P6.5, push-pull, pwm 5', 'P6.5, pwm 5'),
    'pin of a shared wire': ('pin 38, open drain', 'pin 38, push-pull'), 'pin that is held': ('pin 38, open drain, released', 'pin 38, push-pull, released')}
kinds = {}
for kind in ('user', 'panel', 'board', 'chip', 'tested', 'connectors'):
    for part, p in C.schema(kind).items():
        for name, line in p.lines.items():
            kinds.setdefault(line.word, line)
free, known = {'text', 'name of'}, set(C.PLAIN) | set(C.PINS) | {'number', 'one of', 'name of'}
check('every kind of the reader is used by the schema', set(kinds) == known, set(kinds) ^ known)
check('every kind has its two examples here', set(kinds) - free == set(GOOD), (set(kinds) - free) ^ set(GOOD))
for word, (good, bad) in sorted(GOOD.items()):
    line = kinds[word]
    good = good or line.arg[0]
    unit = ' ' + line.arg if word in ('range', 'two numbers', 'number') and line.arg else ''
    said = []
    for raw in (good + unit, bad + unit):
        try:
            C._check_value(line, raw)
            said.append('')
        except ValueError as e:
            said.append(str(e))
    check('%s: "%s" is taken, "%s" is not' % (word, good + unit, bad + unit), not said[0] and said[1], said)


# the ends of a range that an image needs
def panel(status, name, value):
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, 'x.conf')
        text = re.sub(r'(?m)^status .*$', 'status = ' + status, read('hw', 'panels', 'lp097qx1.conf'))
        head, tail = text.split('[limits]\n', 1)
        with open(path, 'w', encoding='utf-8') as f:
            f.write(head + '[limits]\n' + re.sub(r'(?m)^%s +=.*$' % name, '%s = %s' % (name, value), tail, count=1))
        c = C.read(path, 'panel', 'x.conf')
        return [m for _, m in C.problems(c)], [m for _, m in F.todo(c)]


for name, value, want in (('pixel clock', 'up to 275 MHz', 'a lowest value too: "A .. B"'), ('pixel clock', 'from 83 MHz', 'a highest value too: "A .. B"'),
                          ('vertical blank', 'from 100 us', 'a highest value too: "up to B" or "A .. B"'), ('refresh', 'up to 60 Hz', 'a lowest value too: "from A" or "A .. B"')):
    bad, _ = panel('works', name, value)
    check('%s = %s: refused in a finished file' % (name, value), len(bad) == 1 and want in bad[0], bad)
    bad, todo = panel('new', name, value)
    check('%s = %s: still to do in a new file' % (name, value), not bad and any(want in t for t in todo), (bad, todo))
check('a range with the ends an image needs', panel('works', 'refresh', 'from 23 Hz')[0] == [])

# names of lists
with tempfile.TemporaryDirectory() as d:
    shutil.copytree(os.path.join(ROOT, 'hw'), os.path.join(d, 'hw'))
    path = os.path.join(d, 'hw', 'boards', 'pcb800869.conf')
    text = read('hw', 'boards', 'pcb800869.conf')
    for key, value, want in (('buttons', 'rocker4', 'no key set of this name. Did you mean "rocker'), ('chip', 'RTD2556X', 'no such chip')):
        with open(path, 'w', encoding='utf-8') as f:
            f.write(re.sub(r'(?m)^%s +=.*$' % key, '%s = %s' % (key, value), text, count=1))
        got = [str(e) for e in F.Hw(os.path.join(d, 'hw')).bad]
        check('%s = %s: not in the list' % (key, value), len(got) == 1 and want in got[0], got)


# hw/README.md
def readme(text, *args):
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(os.path.join(d, 'hw'))
        path = os.path.join(d, 'hw', 'README.md')
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            rc = R.main([*args, d])
        with open(path, encoding='utf-8') as f:
            return rc, out.getvalue(), f.read()


README = read('hw', 'README.md')
check('hw/README.md has the names of the schema', readme(README, '--check')[0] == 0, readme(README, '--check'))
broken = README.replace('`h sync`, ', '', 1)
check('a name that is missing is found', readme(broken, '--check')[0] == 1 and 'make boardgen' in readme(broken, '--check')[1], readme(broken, '--check')[:2])
check('and is written again', readme(broken)[2] == README)
rc, out, _ = readme(re.sub(r'(?m)^\| `\[power\]`.*\n', '', README), '--check')
check('a part without a row is found', rc == 1 and 'no row for [power]' in out, out)

print('RESULT %s (%d failed)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
