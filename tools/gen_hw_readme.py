#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_hw_readme.py [--check] [ROOT]: the names of parts and lines in hw/README.md come from hw/schema.conf

The tables of "A panel file" and "A board file" have one row per part: the part and its lines are written by this program, the text
in the last column by a person. The list of pin uses stands between two marks. --check writes nothing and says what differs."""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from silmalib import conf as C  # noqa: E402

README = os.path.join('hw', 'README.md')
TABLES = {'## A panel file': 'panel', '## A board file': 'board'}
USES = ('<!-- the uses of a pin: from schema.conf -->', '<!-- end -->')
WIDTH = 132


def lines_text(part):
    """the names of the lines of a part; the ones that may be left out say so, unless all of them may"""
    names = [('a name of your own' if k == '*' else '`%s`' % k, line.optional) for k, line in part.lines.items()]
    if all(o for _, o in names):
        return ', '.join(n for n, _ in names)
    return ', '.join(n + (' (may be left out)' if o else '') for n, o in names)


def row(kind, name, part, text):
    shown = '[%s]' % name.replace('*', 'NAME')
    lines = 'one line per use, below' if (kind, name) == ('board', 'pins') else lines_text(part)
    return '| `%s`%s | %s | %s |' % (shown, ', may be left out' if part.optional else '', lines, text)


def wrapped(words):
    out = ['']
    for w in words:
        if len(out[-1]) + len(w) + 1 > WIDTH and out[-1]:
            out.append('')
        out[-1] += (' ' if out[-1] else '') + w
    return out


def table(kind, rows):
    """the rows of one table made new: the texts of a person stay with their part. ValueError when a part has no text"""
    texts = {}
    for r in rows:
        cells = r.strip().strip('|').split(' | ')
        m = re.match(r'\s*`\[([^]]+)\]`', cells[0])
        if not m or len(cells) != 3:
            raise ValueError('%s: this row has not the form "| `[part]` | lines | text |": %s' % (README, r[:80]))
        texts[m.group(1).replace('NAME', '*')] = cells[2].strip()
    parts = C.schema(kind)
    for name in texts:
        if name not in parts:
            raise ValueError('%s: hw/schema.conf has no part [%s] in a %s file' % (README, name, kind))
    for name in parts:
        if name not in texts:
            raise ValueError('%s: the table of a %s file has no row for [%s]: write "| `[%s]` | - | what it is |"' % (README, kind, name, name))
    return [row(kind, name, part, texts[name]) for name, part in parts.items()]


def made(text):
    out, kind, rows = [], None, None
    lines, i = text.split('\n'), 0
    while i < len(lines):
        s = lines[i]
        if s.startswith('## ') or s.startswith('### '):
            kind = TABLES.get(s)
        if kind and s.startswith('|---'):
            rows = []
            while lines[i + 1].startswith('|'):
                i += 1
                rows.append(lines[i])
            out += [s] + table(kind, rows)
            kind = None
        elif s == USES[0]:
            uses = ['`%s`' % u for u in C.schema('board')['pins'].lines]
            out += [s] + wrapped(['The uses:'] + [u + ',' for u in uses[:-1]] + [uses[-1] + '.']) + [USES[1]]
            while lines[i] != USES[1]:
                i += 1
        else:
            out.append(s)
        i += 1
    if rows is None or USES[0] not in text:
        raise ValueError('%s: the tables or the marks of the pin uses are not there' % README)
    return '\n'.join(out)


def main(argv):
    root = next((a for a in argv if not a.startswith('--')), os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
    path = os.path.join(root, README)
    with open(path, encoding='utf-8') as f:
        old = f.read()
    try:
        new = made(old)
    except (ValueError, C.ConfError) as e:
        print('gen_hw_readme: %s' % e)
        return 1
    if new == old:
        return 0
    if '--check' in argv:
        n = next(i for i, (a, b) in enumerate(zip(old.split('\n') + [''], new.split('\n') + ['']), 1) if a != b)
        print('gen_hw_readme: %s line %d is not what hw/schema.conf says: run make boardgen' % (README, n))
        return 1
    with open(path, 'w', encoding='utf-8') as f:
        f.write(new)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
