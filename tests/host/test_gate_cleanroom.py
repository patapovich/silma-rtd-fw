#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of the file lists of tools/gates/gate_cleanroom.py and gate_hdcpguard.py, with a made-up index: a tree of
its own work tree, a plain copy and a copy in an ignored folder of another repository are all read (the planted name
and word sequence are found in each); a tree without a readable file fails."""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GATES = os.path.join(ROOT, 'tools', 'gates')
sys.path[:0] = [GATES, os.path.join(ROOT, 'tools')]
import cleanroom_tok as T  # noqa: E402
import gate_hdcpguard  # noqa: E402

# split inside a word, and not the words of tests/gates/selftest.sh: this file must not match either made-up index
NAME = 'made_up_' + 'listed_name'
WORDS = 'golf hotel india ju' + 'liett kilo lima'
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def put(root, rel, text):
    p = os.path.join(root, rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'w') as f:
        f.write(text)


def git(root, *a):
    return subprocess.run(['git', '-C', root] + list(a), capture_output=True).returncode == 0


def gate(root, idx):
    r = subprocess.run([sys.executable, '-I', os.path.join(GATES, 'gate_cleanroom.py'), root], capture_output=True,
                       text=True, env=dict(os.environ, SILMA_CLEANROOM_INDEX=idx))
    return r.returncode, r.stdout + r.stderr


def tree(root, bad):
    put(root, 'svc/a.c', '/* SPDX-License-Identifier: GPL-2.0-or-later */\n/* %s */\n' % (NAME if bad else 'plain'))
    put(root, 'docs/a.md', (WORDS if bad else 'nothing here') + '\n')
    put(root, 'build/b.md', WORDS + '\n')


def judge(what, root, idx):
    """the clean tree passes with its two files, the same tree with the planted text fails on both"""
    tree(root, False)
    rc, out = gate(root, idx)
    check(rc == 0 and '# gate_cleanroom: 2 files,' in out, '%s: the clean tree passes with 2 files: %s' % (what, out))
    tree(root, True)
    rc, out = gate(root, idx)
    check(rc == 1 and 'svc/a.c: ' + NAME in out and 'docs/a.md: 1 six-token' in out, '%s: planted text: %s' % (what, out))
    check(gate_hdcpguard.tracked(root) == ['docs/a.md', 'svc/a.c'], '%s: file list of gate_hdcpguard' % what)


with tempfile.TemporaryDirectory() as d:
    index = os.path.join(d, 'idx')
    put(index, 'identifiers.txt', NAME + '\n')
    put(index, 'ngrams6.txt', '\n'.join(T.ngrams(WORDS)) + '\n')
    judge('plain copy', os.path.join(d, 'plain'), index)
    empty = os.path.join(d, 'empty')
    os.makedirs(empty)
    code, text = gate(empty, index)
    check(code == 1 and 'NOFILES' in text, 'a tree without a file fails: ' + text)
    errs = []
    gate_hdcpguard.k2_k3_repo(errs, empty, gate_hdcpguard.tracked(empty))
    check(any('NOFILES' in e for e in errs), 'gate_hdcpguard: a tree without a file fails')
    outer = os.path.join(d, 'outer')
    put(outer, '.gitignore', '/runs/*\n')
    if git(d, 'init', '-q', outer):
        judge('ignored folder of another repository', os.path.join(outer, 'runs', 'src'), index)
        own = os.path.join(d, 'own')
        git(d, 'init', '-q', own)
        judge('own work tree', own, index)
    else:
        print('test_gate_cleanroom: no git here, the two repository cases are left out')

print('test_gate_cleanroom: %s' % ('FAIL (%d)' % fails if fails else 'PASS'))
sys.exit(1 if fails else 0)
