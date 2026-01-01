#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gates/gate_docs.py (gate `docs`) and tools/gen_regbook.py on a small made-up tree: the clean tree
passes; one planted fault per check fails with that check's word (dead link, dead heading, missing path, unknown make
target in the text and in a code fence, unknown function in a guide, top-level directory without a word in the
architecture page, stale, missing and extra page of the register book); a fault in a dated record, a placeholder, a
build/ path and prose with the word make pass; a tree without the architecture page passes. The register book: every
row of a table is on one page, a name outside the prefix table is refused, the book of another chip needs --out. The
table of the tree itself: every register of every chip makes a page line."""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GATE = os.path.join(ROOT, 'tools', 'gates', 'gate_docs.py')
BOOK = os.path.join(ROOT, 'tools', 'gen_regbook.py')
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_regbook  # noqa: E402

COLS = ('key', 'page', 'addr', 'port', 'name', 'field', 'bits', 'access', 'reset', 'values', 'write_value', 'apply',
        'side_effect', 'meaning', 'rules')
REGS = (('SFR.SP', 'SFR', '0x81', '', '', 'SP', '7:0', 'RW', '0x07', '', '', '', '', 'stack pointer', ''),
        ('P38.D5', '38', '0x38D5', '', 'EDPTX_CTRL', '', '', '-', '0x00', '', '', '', '', 'transmitter control', 'X.1'),
        ('P38.D5.en', '38', '0x38D5', '', 'EDPTX_CTRL', 'en', '7', 'RW', '0', 'OFF=0;ON=1', '', '', '', 'enable', ''),
        ('P00.10.x', '00', '0x0010', '', '', 'x', '1:0', 'RO', 'x', '', '', '', '', 'not known | yet', ''))
FILES = {
    'README.md': 'See [the guide](docs/developer-guide.md#build) and `svc/a.c`. The checks make sure of it.\n',
    'Makefile': '.PHONY: all \\\n\tregs\nall: x\nhost-test format: x\nOUT := y\n',
    'docs/architecture.md': '# A\n\n`svc/`, `docs/`, `spec/`, `tools/`\n',
    'docs/developer-guide.md': '# G\n\n## Build\n\n```\nmake DEBUG=1 host-test   text\n```\n\nCall `run_a()`; '
                               '`make format`, `svc/a`, `svc/<block>/b.c`, `build/x/y`.\n',
    'docs/DECISIONS.md': 'Then `svc/gone.c`, [x](gone.md), `make gone`.\n',
    'spec/chip/README.md': '| `EDPTX_` | transmitter |\n',
    'spec/chip/rl6492/regs.tsv': '\n'.join('\t'.join(r) for r in (COLS,) + REGS) + '\n',
    'svc/a.c': 'void run_a(void)\n{\n}\n',
    'tools/x.py': '',
    'tools/gen_regbook.py': '',
}
fails = 0


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print('FAIL: ' + what)


def tree(d):
    """the clean tree with a fresh book"""
    for p, t in FILES.items():
        os.makedirs(os.path.dirname(os.path.join(d, p)) or d, exist_ok=True)
        with open(os.path.join(d, p), 'w', encoding='utf-8') as f:
            f.write(t)
    r = subprocess.run([sys.executable, BOOK, '--root', d], capture_output=True, text=True)
    check(r.returncode == 0, 'book of the made-up tree: ' + r.stderr)


def gate(d):
    r = subprocess.run([sys.executable, GATE, d], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def plant(what, path, old, new, word):
    """one changed file in a clean tree: the gate fails with one finding that holds word (None: passes)"""
    with tempfile.TemporaryDirectory() as d:
        tree(d)
        p = os.path.join(d, path)
        text = ''
        if os.path.exists(p):
            with open(p, encoding='utf-8') as f:
                text = f.read()
        check(old in text, '%s: nothing to change in %s' % (what, path))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'w', encoding='utf-8') as f:
            f.write(text.replace(old, new, 1) if old else text + new)
        rc, out = gate(d)
        if word is None:
            check(rc == 0, '%s: should pass\n%s' % (what, out))
        else:
            check(rc == 1 and word in out and ' 1 findings' in out, '%s: wanted one %s\n%s' % (what, word, out))


def test_gate():
    plant('clean tree', 'README.md', '', '', None)
    plant('dead link', 'README.md', 'developer-guide.md#build', 'gone.md', 'DOC-LINK')
    plant('dead heading', 'README.md', '#build', '#gone', 'DOC-LINK')
    plant('web link', 'README.md', 'docs/developer-guide.md#build', 'https://example.org/x', None)
    plant('missing path', 'README.md', '`svc/a.c`', '`svc/gone.c`', 'DOC-PATH')
    plant('tool of another kind', 'README.md', '`svc/a.c`', '`tools/x.sh`', 'DOC-PATH')
    plant('function of a tool', 'README.md', '`svc/a.c`', '`tools/x.main`', None)
    plant('make target in the text', 'README.md', '`svc/a.c`', '`make DEBUG=1 gone`', 'DOC-MAKE')
    plant('make target in a fence', 'docs/developer-guide.md', 'host-test ', 'gone ', 'DOC-MAKE')
    plant('variable is no target', 'README.md', '`svc/a.c`', '`make out`', 'DOC-MAKE')
    plant('unknown function', 'docs/developer-guide.md', 'run_a()', 'run_b()', 'DOC-FUNC')
    plant('function outside a guide', 'README.md', '`svc/a.c`', '`run_b()`', None)
    plant('directory nobody names', 'ui/b.c', '', 'x', 'DOC-DIR')
    plant('stale book', 'spec/chip/rl6492/regs.tsv', 'stack pointer', 'the stack pointer', 'DOC-BOOK')
    plant('extra page', 'docs/regbook/rl6492/old.md', '', 'x', 'DOC-BOOK')
    with tempfile.TemporaryDirectory() as d:
        tree(d)
        os.remove(os.path.join(d, 'docs/regbook/rl6492/sfr.md'))
        rc, out = gate(d)
        check(rc == 1 and 'sfr.md: missing' in out, 'missing page\n' + out)
        os.remove(os.path.join(d, 'docs/architecture.md'))
        rc, out = gate(d)
        check(rc == 0 and 'nothing to check' in out, 'tree without the documentation\n' + out)


def test_book():
    with tempfile.TemporaryDirectory() as d:
        tree(d)
        files = gen_regbook.generate(d)
        check(sorted(files) == ['README.md', 'edptx.md', 'sfr.md', 'unnamed.md'], 'pages: %s' % sorted(files))
        check('| P38.D5 | EDPTX_CTRL | 7 | en | RW | 0 | enable; values: EN_OFF = 0, EN_ON = 1 |' in files['edptx.md'],
              'field line\n' + files['edptx.md'])
        check('**never-write rule: X.1**' in files['edptx.md'], 'never-write rule on the register line')
        check('not known \\| yet' in files['unnamed.md'], 'a bar in a cell is escaped')
        p = os.path.join(d, 'spec/chip/rl6492/regs.tsv')
        with open(p, encoding='utf-8') as f:
            text = f.read()
        with open(p, 'w', encoding='utf-8') as f:
            f.write(text.replace('EDPTX_CTRL', 'WRONG_CTRL'))
        r = subprocess.run([sys.executable, BOOK, '--root', d], capture_output=True, text=True)
        check(r.returncode != 0 and 'WRONG_' in r.stderr, 'prefix outside the table')
    r = subprocess.run([sys.executable, BOOK, '--chip', 'rl6432'], capture_output=True, text=True)
    check(r.returncode == 2 and '--out' in r.stderr, 'another chip needs --out')


def test_tree():
    for chip in sorted(os.listdir(os.path.join(ROOT, 'spec', 'chip'))):
        if not os.path.isfile(os.path.join(ROOT, 'spec', 'chip', chip, 'regs.tsv')):
            continue
        rows = gen_regbook.load(ROOT, chip)
        files = gen_regbook.generate(ROOT, chip)
        lines = sum(ln.startswith('| ') and not ln.startswith('| address ') for n, t in files.items()
                    if n != 'README.md' for ln in t.splitlines())
        check(lines == len(rows), '%s: %d rows, %d lines in the book' % (chip, len(rows), lines))


test_gate()
test_book()
test_tree()
print('test_gate_docs: %s' % ('FAIL (%d)' % fails if fails else 'PASS'))
sys.exit(1 if fails else 0)
