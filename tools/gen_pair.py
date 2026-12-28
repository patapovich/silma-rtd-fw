#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_pair.py - the files made for a board with another panel than its own.

The files of the board's own pair (hw/tested.conf) are committed in board/<board>/ and a build only checks them. Another
pair has none in the tree: the Makefile calls this tool before it looks at its sources, with SILMA_BOARD, SILMA_PANEL and
SILMA_PAIR_DIR (a folder of the build). It runs the same generators: panel_profile.c, panel_policy.h and the EDID. A file
whose text did not change is not written again, so make compiles nothing twice."""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import target  # noqa: E402


def main():
    out = os.environ.get('SILMA_PAIR_DIR') or sys.exit('gen_pair: SILMA_PAIR_DIR names no folder')
    t = target.load(ROOT)
    edid = ['gen_edid.py'] if os.path.exists(os.path.join(ROOT, 'spec', 'board', t.board + '_edid.tsv')) else ['first_edid.py', '--full']
    os.makedirs(os.path.join(ROOT, out), exist_ok=True)
    fresh = tempfile.mkdtemp(prefix='new.', dir=os.path.join(ROOT, out))
    try:
        env = dict(os.environ, SILMA_PAIR_DIR=os.path.relpath(fresh, ROOT))
        for args in (['gen_panel.py'], ['gen_consts.py', '--pair'], edid):
            r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', args[0])] + args[1:], cwd=ROOT, env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if r.returncode:
                sys.exit('gen_pair: %s' % r.stdout.strip())
        for name in sorted(os.listdir(fresh)):
            new, old = os.path.join(fresh, name), os.path.join(ROOT, out, name)
            with open(new, 'rb') as f:
                text = f.read()
            if not os.path.exists(old) or open(old, 'rb').read() != text:
                os.replace(new, old)
    finally:
        shutil.rmtree(fresh)
    return 0


if __name__ == '__main__':
    sys.exit(main())
