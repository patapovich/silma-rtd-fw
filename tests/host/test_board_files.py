#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/board_files.py, in a copy of the tree: the generators read no file that its hash leaves out (each one runs with a
hook on open and listdir), a changed input or output makes the files anew, nothing else writes them, and a mistake stops with its reason."""
import concurrent.futures
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_files as B  # noqa: E402
import target  # noqa: E402

HOOK = '''import os, runpy, sys
root, log, tool = sys.argv[1:4]
seen = open(log, 'a')
def hook(name, args):
    if name in ('open', 'os.listdir', 'os.scandir') and isinstance(args[0], (str, bytes, os.PathLike)):
        seen.write('%s\\t%s\\n' % (name, os.path.relpath(os.fsdecode(args[0]), root)))
    elif name in ('subprocess.Popen', 'os.system', 'socket.connect'):
        seen.write('%s\\t%s\\n' % (name, args[0]))
sys.addaudithook(hook)
sys.argv = [tool] + sys.argv[4:]
sys.path.insert(0, os.path.dirname(tool))
runpy.run_path(tool, run_name='__main__')
'''
fails = 0


def check(what, ok, got=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', what, '' if ok else '\n      ' + str(got).strip()[-900:]))
    fails += 0 if ok else 1


def run(d, *args, **more):
    env = {k: v for k, v in os.environ.items() if k not in ('SILMA_BOARD', 'SILMA_PANEL', 'SILMA_PAIR_DIR', 'SILMA_MADE_DIR')}
    r = subprocess.run([sys.executable, *args], cwd=d, env=dict(env, PYTHONDONTWRITEBYTECODE='1', **more), text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return r.returncode, r.stdout


def change(d, rel, old, new):
    with open(os.path.join(d, rel), encoding='utf-8') as f:
        text = f.read()
    assert old in text, (rel, old)
    with open(os.path.join(d, rel), 'w', encoding='utf-8') as f:
        f.write(text.replace(old, new, 1))
    return text


def put(d, rel, text):
    with open(os.path.join(d, rel), 'w', encoding='utf-8') as f:
        f.write(text)


def times(d):
    at = os.path.join(d, target.MADE)
    return {rel: os.stat(os.path.join(at, rel)).st_mtime_ns for rel in B.found(at)}


def test_reads(d, tmp):
    known = set(B.reads(d))
    folders = {os.path.dirname(r) for r in known} | {'.', 'hw', 'spec', 'tools'}
    script = os.path.join(tmp, 'hook.py')
    put(tmp, 'hook.py', HOOK)

    def one(n, job):
        out, log = os.path.join(tmp, 'made%d' % n), os.path.join(tmp, 'log%d' % n)
        os.makedirs(out)
        rc, text = run(d, script, d, log, os.path.join(d, 'tools', job[1]), *job[2:], SILMA_BOARD=job[0], SILMA_MADE_DIR=os.path.relpath(out, d))
        with open(log, encoding='utf-8') as f:
            got = [ln.split('\t', 1) for ln in f.read().splitlines()]
        inside = os.path.relpath(out, d)
        bad = set()
        for what, path in got:
            if what.startswith('os.'):
                if not path.startswith(('..', '/')) and path not in folders and os.path.isdir(os.path.join(d, path)) and '__pycache__' not in path:
                    bad.add('%s %s' % (what, path))
            elif what != 'open':
                bad.add('%s %s' % (what, path))
            elif not path.startswith('../') and not path.startswith(inside) and '__pycache__' not in path and path not in known and \
                    os.path.isfile(os.path.join(d, path)):
                bad.add(path)
        return job, rc, text, bad, sum(1 for w, p in got if w == 'open' and p in known)

    with concurrent.futures.ThreadPoolExecutor(4) as ex:
        for job, rc, text, bad, n in ex.map(lambda a: one(*a), enumerate(B.generators(d))):
            check('%s for %s reads only what the hash covers (%d files)' % (' '.join(job[1:]), job[0], n), rc == 0 and not bad and n > 3, text + repr(sorted(bad)))


def main():
    with tempfile.TemporaryDirectory() as tmp:
        tmp = os.path.realpath(tmp)
        d = os.path.join(tmp, 'tree')
        os.makedirs(d)
        for x in B.READS:
            at = os.path.join(ROOT, x)
            if os.path.isdir(at):
                shutil.copytree(at, os.path.join(d, x), ignore=shutil.ignore_patterns('__pycache__', 'third_party'))
            else:
                shutil.copy(at, os.path.join(d, x))
        tool, names = os.path.join(d, 'tools', 'board_files.py'), ' '.join(target.boards(ROOT)) + '\n'
        at, one = os.path.join(d, target.MADE), target.first_board(ROOT)
        with concurrent.futures.ThreadPoolExecutor(2) as ex:        # two builds of one tree start at once
            got = list(ex.map(lambda _: run(d, tool), range(2)))
        check('two calls at once: both name the boards', got == [(0, names)] * 2, got)
        here = os.path.join(ROOT, target.MADE)
        check('the files are those of this tree', B.found(at) == B.found(here) and all(
            B.sha(os.path.join(at, r)) == B.sha(os.path.join(here, r)) for r in B.found(at)), set(B.found(at)) ^ set(B.found(here)))
        check('nothing else is left', sorted(os.listdir(at)) == sorted(['.lock', B.STATE] + names.split()), os.listdir(at))
        first = times(d)
        check('a second call writes nothing', run(d, tool) == (0, names) and times(d) == first)

        # an edited file, a deleted one and one that nobody makes
        head, wiring = '%s/%s/board_gen.h' % (target.MADE, one), '%s/%s/board_wiring.h' % (target.MADE, one)
        put(d, head, 'int x;\n')
        os.remove(os.path.join(d, wiring))
        put(d, '%s/%s/vga_cfg.h' % (target.MADE, one), 'int y;\n')
        rc, out = run(d, tool)
        now = times(d)
        touched = {r for r in now if now[r] != first.get(r)}
        check('an edited, a missing and a foreign file: put right, the others not written', (rc, out) == (0, names) and set(now) == set(first) and touched ==
              {os.path.relpath(x, target.MADE) for x in (head, wiring)}, (out, touched, set(now) ^ set(first)))

        # a changed line of the board reaches its files, a note does not
        conf = 'hw/boards/%s.conf' % one
        text = change(d, conf, 'pin 78, push-pull, on high', 'pin 78, push-pull, on high   # a note')
        before = times(d)
        check('a note in the file of a board: no file is written', run(d, tool) == (0, names) and times(d) == before)
        change(d, conf, 'push-pull, on low, red', 'open drain, on low, red')
        rc, out = run(d, tool)
        now = times(d)
        check('a changed pin: board_gen.h is new, the panel profile is not', rc == 0 and now[one + '/board_gen.h'] != before[one + '/board_gen.h'] and
              now[one + '/panel_profile.c'] == before[one + '/panel_profile.c'], out)
        change(d, conf, '= pin 78,', '= pin 77,')
        before = times(d)
        rc, out = run(d, tool)
        check('a mistake stops with its reason, and nothing is changed', rc != 0 and 'panel supply: the chip has no pin 77' in out and 'Traceback' not in out and
              times(d) == before and sorted(os.listdir(at)) == sorted(['.lock', B.STATE] + names.split()), out)
        change(d, conf, 'chip    = ', 'chop    = ')
        rc, out = run(d, tool)
        check('a line nobody knows: the same', rc != 0 and conf + ' line ' in out and 'Traceback' not in out, out)
        put(d, conf, text)
        check('and mended', run(d, tool) == (0, names))
        test_reads(d, tmp)
    print('test_board_files: %d failures' % fails)
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
