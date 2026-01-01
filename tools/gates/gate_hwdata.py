#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_hwdata.py ROOT

A board or a panel is described by its file in hw/ and by nothing else: no code is written for it (hw/README.md).
  HD-FORM   a file under hw/ that is none of the files hw/README.md names, so nothing checks what is in it. What stands in the
            others is checked against hw/schema.conf by the gate hwfiles
  HD-HAND   a source of the tree in a folder board/ or in one with the name of a board or a panel. The files an image needs of a
            board are made in the build folder (tools/board_files.py) and nobody writes one. Only the menu's page stream of a
            board (variant/<board>/ip/osd/) stands in the tree, made by tools/gen_osd_page.py
  HD-COND   a preprocessor condition of the shared sources on a BOARD_ name that no header made for a board (build/board/) defines
  HD-TABLE  a table of spec/ named after a board or a panel, but for the list of what was seen on each pin (_pins.tsv) and the
            rules of what is never written (_never_write.tsv)
  HD-ROW    a row of another table of spec/ that starts with the name of a board or a panel, but for NUMBERS: the lists of the
            numbers this project gives to a board or a panel, which cannot be read from the hardware
  HD-NAME   a line of code of the shared sources, the tools or the Makefile with such a name. Comments and the rules of the
            host tests are not looked at: a test may name a real board
There is no list of exceptions: what a board needs is a line of its file, and hw/schema.conf says which lines there are.
The names are those of the files in hw/boards/ and hw/panels/. Exit 1 on any finding.
"""
import ast
import io
import os
import re
import sys
import tokenize

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import target  # noqa: E402

HW = re.compile(r'hw/(README\.md|(schema|connectors|tested)\.conf|(boards|panels|chips)/[a-z0-9_]+\.conf)')
SHARED = ('chip', 'hal', 'ip', 'kernel', 'lib', 'loader', 'port', 'svc', 'ui')
FACTS = ('_pins.tsv', '_never_write.tsv')
# the product code a computer knows a board by, the number a panel has in an image and a package, the same of a board
NUMBERS = ('spec/monitors.tsv', 'spec/panel/panels.tsv', 'spec/update/ids.tsv')
SWITCHES = {'BOARD_LIGHT_DARK'}         # make DARK=1: an image for the bench, the same for every board
COND = re.compile(r'\s*#\s*(?:if|ifdef|ifndef|elif)\b(.*)')
STREAM = re.compile(r'variant/\w+/ip/osd/\w+\.[ch]')
STREAM_TOOL = re.compile(r'Generated\s+by\s+tools/gen_osd_page\.py')


def files(root, *tops):
    """the files under these folders, from the root; no caches, no hidden ones"""
    out = []
    for top in tops:
        if os.path.isfile(os.path.join(root, top)):
            out.append(top)
        for dp, dirs, names in os.walk(os.path.join(root, top)):
            dirs[:] = sorted(d for d in dirs if d != '__pycache__' and not d.startswith('.'))
            out += [os.path.relpath(os.path.join(dp, n), root).replace(os.sep, '/') for n in sorted(names)
                    if not n.startswith('.') and not n.endswith('.pyc')]
    return out


def blank(m):
    return re.sub(r'[^\n]', ' ', m.group(0))


def python_code(text):
    """a program without comments and without the texts that explain it (docstrings); any other string is code"""
    lines = text.split('\n')
    for node in ast.walk(ast.parse(text)):
        if isinstance(node, (ast.Module, ast.FunctionDef, ast.ClassDef)) and ast.get_docstring(node, clean=False) is not None:
            for i in range(node.body[0].lineno - 1, node.body[0].end_lineno):
                lines[i] = ''
    for t in tokenize.generate_tokens(io.StringIO(text).readline):
        if t.type == tokenize.COMMENT and lines[t.start[0] - 1]:
            lines[t.start[0] - 1] = lines[t.start[0] - 1][:t.start[1]]
    return lines


def make_code(text):
    """a Makefile without comments and without the rules of the host tests"""
    out, test, goes_on = [], False, False
    for s in text.split('\n'):
        s = re.sub(r'(^|\s)#.*$', '', s)
        if s.strip() and not s[0].isspace() and not goes_on:
            test = s.startswith('$(HT)/')
        goes_on = s.endswith('\\')
        out.append('' if test else s)
    return out


def code(rel, text):
    """the lines of a file without its comments, line numbers kept"""
    if rel.endswith(('.c', '.h')):
        return re.sub(r'/\*.*?\*/|//[^\n]*', blank, text, flags=re.S).split('\n')
    if rel.endswith('.s'):
        return [s.split(';', 1)[0] for s in text.split('\n')]
    if rel.endswith('.py') or rel == 'silma':
        return python_code(text)
    if rel == 'Makefile':
        return make_code(text)
    return [re.sub(r'(^|\s)#.*$', '', s) for s in text.split('\n')]


class Tree:
    def __init__(self, root):
        self.root, self.bad = root, []
        self.names = sorted(os.path.basename(f)[:-len('.conf')] for f in files(root, 'hw/boards', 'hw/panels') if f.endswith('.conf'))
        self.named = re.compile(r'(?<![A-Za-z0-9])(?:%s)(?![A-Za-z0-9])' % '|'.join(map(re.escape, self.names)), re.I)

    def read(self, rel):
        with open(os.path.join(self.root, rel), encoding='utf-8', errors='replace') as f:
            return f.read()

    def fail(self, what, text):
        self.bad.append('%-8s  %s' % (what, text))

    def form(self):
        for f in files(self.root, 'hw'):
            if not HW.fullmatch(f):
                self.fail('HD-FORM', '%s: not a file of hw/README.md: nothing reads or checks it' % f)

    def by_hand(self):
        for f in files(self.root, 'board', 'variant', *SHARED):
            place = f.split('/')[:-1]
            if 'board' not in place and not set(place) & set(self.names):
                continue
            head = ' '.join(re.sub(r'^[\s/*;#]+', '', s) for s in self.read(f).split('\n')[:14])
            if not STREAM.fullmatch(f) or not STREAM_TOOL.search(head):
                self.fail('HD-HAND', '%s: no file of the tree is written for a board. What it needs is a line of hw/boards/ (hw/schema.conf)' % f)

    def made(self):
        """the BOARD_ names in the headers made for the boards"""
        return {name for f in files(self.root, target.MADE) if f.endswith('.h')
                for name in re.findall(r'(?m)^\s*#\s*define\s+(BOARD_\w+)', self.read(f))}

    def shared(self, made):
        for f in files(self.root, *SHARED, 'tools', 'mk', 'Makefile', 'silma'):
            if f.startswith('tools/third_party/') or not (f in ('Makefile', 'silma') or f.endswith(('.c', '.h', '.s', '.py', '.sh', '.mk'))):
                continue
            text = self.read(f)
            conds = f.endswith(('.c', '.h', '.s')) and 'BOARD_' in text
            if not conds and not self.named.search(text):
                continue
            for n, s in enumerate(code(f, text), 1):
                if self.named.search(s):
                    self.fail('HD-NAME', '%s:%d: %s: code for one board or panel' % (f, n, s.strip()[:120]))
                m = COND.match(s) if conds else None
                for name in re.findall(r'\bBOARD_\w+', m.group(1)) if m else ():
                    if name not in made and name not in SWITCHES and not name.endswith('_H'):
                        self.fail('HD-COND', '%s:%d: %s: no header made for a board defines %s' % (f, n, s.strip(), name))

    def tables(self):
        first = re.compile(r'(?:%s)(?:\t|$)' % '|'.join(map(re.escape, self.names)), re.I)
        for f in files(self.root, 'spec'):
            if not f.endswith('.tsv'):
                continue
            if self.named.search(os.path.basename(f)):
                if not f.endswith(FACTS):
                    self.fail('HD-TABLE', '%s: a table for one board or panel: its facts are lines of its file in hw/' % f)
                continue
            for n, s in enumerate(self.read(f).split('\n') if f not in NUMBERS else (), 1):
                if first.match(s):
                    self.fail('HD-ROW', '%s:%d: %s: a row for one board or panel' % (f, n, s.replace('\t', ' ')[:120]))


def main(argv):
    t = Tree(os.path.abspath(argv[0]))
    t.form()
    t.by_hand()
    t.shared(t.made())
    t.tables()
    for s in t.bad:
        print(s)
    print('# hwdata: %d boards and panels, %d findings' % (len(t.names), len(t.bad)))
    return 1 if t.bad else 0


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1:]))
