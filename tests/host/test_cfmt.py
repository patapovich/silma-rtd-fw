#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/style/cfmt.py: a computer without the pinned clang-format can make an image.

./silma build runs there, so the --check of every generator that emits C has to pass on the committed files without a
formatter, and still has to see a changed number. With a formatter the compare of cfmt.fresh stays byte for byte.
"""
import concurrent.futures
import glob
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from style import cfmt  # noqa: E402

# its --check wants the tile files of a build (Makefile, osd_page rules); it compares with cfmt.squash as the others do
NOT_ALONE = ('gen_osd_page.py',)
BOARD_OF = {'gen_rxrows.py': 'rtd2556t_97'}           # tables that only this board's chip has
AS_MADE = '#define A(x) \\\n\tf(x, 12)\n/*\n * two words\n */\nconst int a[] = { 1, 2 };\n'
LAID_OUT = '#define A(x) f(x, 12)\n/*\n * two\n * words\n */\nconst int a[] = {\n\t1,\n\t2\n};\n'
fails = 0


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail).strip()[-1500:]))
    fails += 0 if ok else 1


def compare():
    where = cfmt.where
    cfmt.where = lambda: None
    check('no formatter: another layout is the same file', cfmt.fresh(LAID_OUT, AS_MADE))
    for old, new in (('12', '13'), ('a[]', 'b[]'), ('words', 'word'), ('{\n\t1', '{\n\t-1')):
        check('no formatter: %r for %r is seen' % (new, old), not cfmt.fresh(LAID_OUT.replace(old, new), AS_MADE))
    cfmt.where = lambda: 'a formatter'
    check('with a formatter: another layout is another file', not cfmt.fresh(LAID_OUT, AS_MADE) and cfmt.fresh(AS_MADE, AS_MADE))
    cfmt.where = where


def generators():
    env = {k: v for k, v in os.environ.items() if k not in ('SILMA_CLANG_FORMAT', 'SILMA_FORMAT_HOST', 'SILMA_PANEL')}
    env['PATH'] = '/nonexistent'            # no clang-format, and no git that could name one

    def run(path):
        board = BOARD_OF.get(os.path.basename(path), 'pcb800869')
        return subprocess.run([sys.executable, path, '--check'], cwd=ROOT, env=dict(env, SILMA_BOARD=board), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    names = []
    for path in sorted(glob.glob(os.path.join(ROOT, 'tools', 'gen_*.py'))):
        with open(path, encoding='utf-8') as f:
            if re.search(r'\bcfmt\.|\bboard_files\.put\b', f.read()) and os.path.basename(path) not in NOT_ALONE:
                names.append(path)
    check('generators that use the formatter are found', len(names) > 10, names)
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for path, r in zip(names, pool.map(run, names)):
            check('no formatter: %s --check' % os.path.basename(path), r.returncode == 0, r.stdout)


if __name__ == '__main__':
    compare()
    generators()
    print('test_cfmt: %s' % ('%d FAILED' % fails if fails else 'all passed'))
    sys.exit(1 if fails else 0)
