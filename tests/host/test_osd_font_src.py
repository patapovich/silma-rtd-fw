#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""spec/osd/font_12x18.txt: one glyph per code point of the tool's range, cells of the tool's size, space is all
paper, 'H' has ink; --check passes on the committed file, fails on a changed copy, and the pinned-hash fallback (a
host without the font package) accepts the committed file and rejects the changed copy."""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_osd_font_src as gen  # noqa: E402

FONT_FILE = os.path.join(ROOT, gen.OUT)
TOOL = os.path.join(ROOT, 'tools/gen_osd_font_src.py')


def load(path):
    glyphs = {}
    cur = None
    with open(path) as f:
        for line in f.read().splitlines():
            if line.startswith('#'):
                continue
            if line.startswith('glyph '):
                cur = int(line.split()[1], 16)
                glyphs[cur] = []
            else:
                glyphs[cur].append(line)
    return glyphs


def check(path):
    return subprocess.run([sys.executable, TOOL, '--check', '--out', path], capture_output=True).returncode


def main():
    g = load(FONT_FILE)
    assert sorted(g) == list(range(gen.FIRST, gen.LAST + 1)), len(g)
    for cp, rows in g.items():
        assert len(rows) == gen.CELL_H, hex(cp)
        assert all(len(r) == gen.CELL_W and set(r) <= set('#.') for r in rows), hex(cp)
    assert all(set(r) == {'.'} for r in g[ord(' ')])
    assert any('#' in r for r in g[ord('H')])
    assert check(FONT_FILE) == 0
    with tempfile.TemporaryDirectory() as tmp:
        bad = os.path.join(tmp, 'font.txt')
        shutil.copy(FONT_FILE, bad)
        with open(bad) as f:
            text = f.read()
        i = text.index("glyph 0x48 'H'")
        j = text.index('.', i + len("glyph 0x48 'H'"))
        with open(bad, 'w') as f:
            f.write(text[:j] + '#' + text[j + 1:])
        assert check(bad) == 1
        gen.FONT = os.path.join(tmp, 'absent.psf.gz')
        assert gen.check_pinned(FONT_FILE) == 0
        assert gen.check_pinned(bad) == 1
    print('test_osd_font_src: ok')


main()
