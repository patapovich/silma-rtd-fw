#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""tools/target.py and the generators that take their board, chip and panel from it: in a copy of the tree the first
board, its chip and its panel get other names (files, folders and every text outside tools/; the names keep their
length, so the formatter breaks the same lines). There is no file of the old names left, so a generator that still
names one of them itself fails: it finds no file, or its output differs from the renamed committed one. Every
generator must find the renamed files fresh with SILMA_BOARD set. Without SILMA_BOARD, with an unknown board or a bad
name target.py refuses. --pages adds the OSD page streams (a minute or more)."""
import concurrent.futures
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import target  # noqa: E402

T = target.load(ROOT)
NEW = {T.board: 'tstbrd009', T.chip: 'tc0009', T.panel: 'tpanel09'}
DIRS = ('board', 'chip', 'hal', 'ip', 'kernel', 'lib', 'panel', 'port', 'spec', 'svc', 'tools', 'variant')
FILES = ('.clang-format', 'budget.toml', 'toolchain.lock', 'tests/host/key_sets.h', 'tests/host/menu_pages.h')
SKIP = shutil.ignore_patterns('__pycache__', 'third_party', '*.pyc')
GENS = ('board', 'consts', 'coef', 'dpcd', 'edid', 'hdcp_cfg', 'keys', 'osd', 'panel', 'pd_cfg', 'rxphy', 'seq', 'settings')
fails = 0


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail).strip()[-600:]))
    fails += 0 if ok else 1


def renamed(text):
    for old, new in NEW.items():
        text = text.replace(old, new).replace(old.upper(), new.upper())
    return text


def make_tree(d):
    for x in DIRS:
        shutil.copytree(os.path.join(ROOT, x), os.path.join(d, x), ignore=SKIP)
    for x in FILES:
        os.makedirs(os.path.dirname(os.path.join(d, x)), exist_ok=True)
        shutil.copy(os.path.join(ROOT, x), os.path.join(d, x))
    for top, dirs, files in os.walk(d, topdown=False):
        in_tools = os.path.relpath(top, d).split(os.sep)[0] == 'tools'
        for f in files:
            p = os.path.join(top, f)
            if not in_tools:
                with open(p, encoding='utf-8', errors='surrogateescape', newline='') as fh:
                    text = fh.read()
                with open(p, 'w', encoding='utf-8', errors='surrogateescape', newline='') as fh:
                    fh.write(renamed(text))
        for n in ([] if in_tools else files + dirs):
            if renamed(n) != n:
                os.rename(os.path.join(top, n), os.path.join(top, renamed(n)))


def run(d, args, board=NEW[T.board]):
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1')
    env.pop('SILMA_BOARD', None)
    if board is not None:
        env['SILMA_BOARD'] = board
    p = subprocess.run([sys.executable] + args, cwd=d, env=env, capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


check('names keep their length', all(len(a) == len(b) for a, b in NEW.items()), NEW)
jobs = [['tools/gen_%s.py' % g, '--check'] for g in GENS] + [['tools/gen_regs.py', '--check', '--chip', NEW[T.chip]]]
if '--pages' in sys.argv:
    jobs.append(['tools/gen_osd_page.py', '--tiles', '--check'])
with tempfile.TemporaryDirectory() as d:
    make_tree(d)
    check('no file of the old names left', not os.path.exists(os.path.join(d, 'board', T.board)))
    with concurrent.futures.ThreadPoolExecutor(4) as ex:
        for j, (rc, out) in zip(jobs, ex.map(lambda j: run(d, j), jobs)):
            check('%s on the renamed board' % ' '.join(j), rc == 0, out)
    show = ['-c', 'import sys; sys.path.insert(0, "tools"); import target; print(*target.load())']
    rc, out = run(d, show)
    check('board.mk names the chip and the panel', (rc, out.split()) == (0, list(NEW.values())), out)
    for what, board in (('no SILMA_BOARD: the first board', None), ('an unknown board', 'nosuch')):
        rc, out = run(d, show, board)
        check('%s, which the tree does not have: refused' % what, rc != 0 and 'target: no board' in out, out)
    rc, out = run(d, show, '../x')
    check('a name with a path: refused', rc != 0 and 'no board name' in out, out)
    mk = os.path.join(d, 'board', NEW[T.board], 'board.mk')
    with open(mk) as f:
        text = f.read()
    with open(mk, 'w') as f:
        f.write(text.replace('PANEL :=', '# PANEL :='))
    rc, out = run(d, show)
    check('a board.mk without PANEL: refused', rc != 0 and 'does not set PANEL' in out, out)
print('test_target: %d failures' % fails)
sys.exit(1 if fails else 0)
