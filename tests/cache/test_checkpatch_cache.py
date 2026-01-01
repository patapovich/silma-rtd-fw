#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_checkpatch_cache.py   (make cache-test)

The checkpatch result cache of the style gate (tools/style/run_checkpatch.py) against the real checkpatch, in a
scratch tree with its own store:
  1  no cache (SILMA_CACHE_MODE unset): the findings of two files, no store written
  2  mode on, empty store: the same findings, both files run; again: the same findings, both from the cache
  3  one file edited: that file runs, the other comes from the cache, the new finding is reported
  4  a rule added to checkpatch.filter: the finding is dropped without a run (the filter is applied after the cache)
  5  .checkpatch.conf changed: every file runs again
  6  mode force: every file runs, the entries are equal, no finding of the cache
  7  mode force with an entry whose stored findings were changed: CHECKPATCH-CACHE, exit 1, entry replaced
  8  a file's findings do not depend on the other files named: a CamelCase name used in two files is reported in
     both, in one run and in two runs
Exit 1 on any failure."""
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..'))
SPDX = '// SPDX-License-Identifier: GPL-2.0-or-later\n'
CLEAN = SPDX + 'int silma_selftest_a;\n'
CAMEL = SPDX + 'int silmaSelftest;\n'
fails = []


def ok(cond, what):
    print('%s  %s' % ('ok  ' if cond else 'FAIL', what))
    if not cond:
        fails.append(what)


def make_tree(tmp):
    root = os.path.join(tmp, 'tree')
    os.makedirs(os.path.join(root, 'tools', 'style'))
    os.makedirs(os.path.join(root, 'svc'))
    shutil.copytree(os.path.join(REPO, 'tools', 'third_party'), os.path.join(root, 'tools', 'third_party'))
    for name in ('run_checkpatch.py', 'checkpatch.filter'):
        shutil.copy(os.path.join(REPO, 'tools', 'style', name), os.path.join(root, 'tools', 'style', name))
    for p in [os.path.join(REPO, '.checkpatch.conf')] + glob.glob(os.path.join(REPO, '.checkpatch-camelcase.*')):
        shutil.copy(p, root)
    return root


def write(root, rel, text):
    with open(os.path.join(root, rel), 'w') as fh:
        fh.write(text)


def run(root, files, mode=None, store=None):
    """(exit status, finding lines, (from the cache, run) or None)"""
    env = {k: v for k, v in os.environ.items() if k not in ('SILMA_CACHE_MODE', 'SILMA_CACHE_DIR')}
    if mode:
        env.update(SILMA_CACHE_MODE=mode, SILMA_CACHE_DIR=store)
    r = subprocess.run([sys.executable, os.path.join(root, 'tools', 'style', 'run_checkpatch.py'), root] + files,
                       capture_output=True, text=True, env=env)
    lines = r.stdout.split('\n')
    counts = None
    for ln in lines:
        if ln.startswith('# checkpatch cache:'):
            w = ln.replace(',', '').split()
            counts = (int(w[5]), int(w[9]))
    return r.returncode, [ln for ln in lines if ln and not ln.startswith('# ')], counts


def entries(store):
    return sorted(glob.glob(os.path.join(store, 'checkpatch', '*', '*.json')))


def main():
    tmp = tempfile.mkdtemp(prefix='silma-cpcache-')
    try:
        root = make_tree(tmp)
        store = os.path.join(tmp, 'store')
        two = ['svc/a.c', 'svc/b.c']
        write(root, 'svc/a.c', CLEAN)
        write(root, 'svc/b.c', CAMEL)
        rc0, base, c = run(root, two)
        ok(rc0 == 1 and len(base) == 1 and 'svc/b.c:2: CHECK:CAMELCASE' in base[0] and c is None
           and not os.path.exists(store), '1 no cache: one finding, no store')
        rc, out, c = run(root, two, 'on', store)
        ok((rc, out, c) == (rc0, base, (0, 2)) and len(entries(store)) == 2, '2 empty store: same findings, 2 run')
        rc, out, c = run(root, two, 'on', store)
        ok((rc, out, c) == (rc0, base, (2, 0)), '2 again: same findings, 2 from the cache')
        write(root, 'svc/a.c', CLEAN + 'int silma_selftest_c;  \n')
        rc, out, c = run(root, two, 'on', store)
        ok(rc == 1 and c == (1, 1) and len(out) == 2 and any('svc/a.c:3: ERROR:TRAILING_WHITESPACE' in ln for ln in out)
           and base[0] in out, '3 one file edited: 1 run, 1 from the cache, the new finding reported')
        with open(os.path.join(root, 'tools', 'style', 'checkpatch.filter'), 'a') as fh:
            fh.write('CAMELCASE\tsilmaSelftest\tsilmaSelftest\tcache test\n')
        rc, out, c = run(root, two, 'on', store)
        ok(rc == 1 and c == (2, 0) and len(out) == 1 and 'TRAILING_WHITESPACE' in out[0],
           '4 filter rule added: finding dropped, nothing run')
        with open(os.path.join(root, '.checkpatch.conf'), 'a') as fh:
            fh.write('--ignore TRAILING_WHITESPACE\n')
        rc, out, c = run(root, two, 'on', store)
        ok(rc == 0 and c == (0, 2) and not out, '5 .checkpatch.conf changed: 2 run, the ignored type is gone')
        rc, out, c = run(root, two, 'force', store)
        ok(rc == 0 and c == (0, 2) and not out, '6 force: 2 run, entries equal')
        hit = [p for p in entries(store) if json.load(open(p))['lines'] and json.load(open(p))['file'] == 'svc/b.c']
        newest = max(hit, key=os.path.getmtime)
        e = json.load(open(newest))
        e['lines'] = []
        json.dump(e, open(newest, 'w'))
        rc, out, c = run(root, two, 'force', store)
        ok(rc == 1 and any(ln.startswith('CHECKPATCH-CACHE svc/b.c') for ln in out)
           and json.load(open(newest))['lines'], '7 force with a changed entry: CHECKPATCH-CACHE, entry replaced')
        rc, out, c = run(root, two, 'on', store)
        ok(rc == 0 and c == (2, 0) and not out, '7 then mode on: clean again from the replaced entry')
        root2 = make_tree(os.path.join(tmp, 'second'))
        write(root2, 'svc/a.c', CAMEL)
        write(root2, 'svc/b.c', CAMEL)
        _, both, _ = run(root2, two)
        _, one_a, _ = run(root2, ['svc/a.c'])
        _, one_b, _ = run(root2, ['svc/b.c'])
        ok(len(both) == 2 and both == one_a + one_b, '8 a name used in two files is reported in both')
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print('test_checkpatch_cache: %s' % ('%d FAILED' % len(fails) if fails else 'all passed'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
