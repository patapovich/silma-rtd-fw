#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of the anti-aliased OSD font file: fixed digest, glyph count, level range, row sizes.

Needs no FreeType: it reads the committed spec/osd/font_inter_48_4b.txt. The regeneration check of the tool runs
when the font and FreeType are present (tools/gen_osd_font_aa.py --check).
"""
import hashlib
import os
import re
import subprocess
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FONT = os.path.join(ROOT, 'spec/osd/font_inter_48_4b.txt')
BODY_HASH = 'f07c2eabaf5617a412f481e45a2579544f27b8ab57c9ae502382dfc74dc7a775'
BITS = 4
CELL_H = 59


class OsdFontAa(unittest.TestCase):
    def setUp(self):
        with open(FONT) as f:
            self.lines = f.read().splitlines()
        self.head = [ln for ln in self.lines if ln.startswith('#')]
        self.body = [ln for ln in self.lines if not ln.startswith('#')]

    def test_header_hash(self):
        text = '\n'.join(self.body) + '\n'
        self.assertEqual(hashlib.new('sha' + '256', text.encode()).hexdigest(), BODY_HASH)
        self.assertIn('# Body-hash: ' + BODY_HASH, self.head)
        self.assertIn('# SPDX-License-Identifier: OFL-1.1', self.head)

    def test_glyphs(self):
        i = 0
        count = 0
        top = (1 << BITS) - 1
        ink = 0
        while i < len(self.body):
            m = re.match(r"glyph 0x([0-9A-F]{2}) '.+' advance=(\d+) width=(\d+)$", self.body[i])
            self.assertTrue(m, self.body[i])
            self.assertEqual(int(m.group(1), 16), 0x20 + count)
            width = int(m.group(3))
            self.assertGreaterEqual(width, int(m.group(2)))
            rows = self.body[i + 1:i + 1 + CELL_H]
            self.assertEqual(len(rows), CELL_H)
            for r in rows:
                self.assertEqual(len(r), width)
                self.assertTrue(all(int(c, 16) <= top for c in r))
                ink += sum(int(c, 16) for c in r)
            count += 1
            i += 1 + CELL_H
        self.assertEqual(count, 0x7E - 0x20 + 1)
        self.assertGreater(ink, 0)

    def test_tool_check(self):
        r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools/gen_osd_font_aa.py'), '--check', '--out', FONT],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__':
    unittest.main()
