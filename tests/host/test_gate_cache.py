#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""The source-gate result cache (tools/build_cache/gate_cache.py) in scratch trees: a replay only when the key is the
same (any file of the tree, the command, a --tool executable, an --env value or an --env-file content changed = a
run), a failing gate and a traced run that reads, tests, writes, starts or reads a SILMA_* variable outside its key are
never kept, force mode finds a wrong entry, off mode writes nothing, a replay names the tree it runs in, a tree edited
during the run keeps nothing. The gate under test prints a random token: the same token = replayed, a new one = run."""
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GC = os.path.join(ROOT, 'tools', 'build_cache', 'gate_cache.py')

GATE = '''import os, sys
root = sys.argv[1]
print('token', os.urandom(8).hex())
print('root', root)
print('a', open(os.path.join(root, 'spec', 'a.tsv')).read().strip())
for extra in sys.argv[2:]:
    if extra == 'fail':
        print('FAIL: finding')
        sys.exit(1)
    if extra == 'outside':
        print(open(os.environ['OUTSIDE']).read())
    if extra == 'write':
        open(os.path.join(root, 'out.txt'), 'w').write('x')
    if extra == 'start':
        __import__('subprocess').run(['true'])
    if extra == 'env':
        print('mode', os.environ.get('SILMA_GATE_KNOB', '-'))
    if extra == 'envfile':
        print('index', open(os.environ['SILMA_GATE_INDEX']).read().strip())
    if extra == 'edit':
        with open(os.path.join(root, 'spec', 'a.tsv'), 'a') as fh:
            fh.write('edited\\n')
'''


def write(path, text):
    os.makedirs(os.path.dirname(path) or '.', exist_ok=True)
    with open(path, 'w') as fh:
        fh.write(text)


class Scratch:
    def __init__(self, base):
        self.base = base
        self.tree = os.path.join(base, 'tree')
        self.store = os.path.join(base, 'store')
        self.bin = os.path.join(base, 'bin')
        os.makedirs(self.bin)
        write(os.path.join(self.tree, 'tools', 'gate.py'), GATE)
        write(os.path.join(self.tree, 'spec', 'a.tsv'), 'A1\n')
        write(os.path.join(self.tree, 'README.md'), 'r\n')

    def tree_id(self, root=None):
        return subprocess.run([sys.executable, GC, 'tree-id', root or self.tree], capture_output=True, text=True,
                              check=True).stdout.strip()

    def gc(self, extra=(), opts=(), mode='on', root=None, env=None):
        """(exit status, output) of one gate_cache.py run of tools/gate.py"""
        root = root or self.tree
        e = dict(os.environ, SILMA_GATE_CACHE_MODE=mode, SILMA_CACHE_DIR=self.store,
                 PATH=self.bin + os.pathsep + os.environ.get('PATH', ''))
        for k in ('SILMA_GATE_KNOB', 'SILMA_GATE_INDEX'):
            e.pop(k, None)
        e.update(env or {})
        cmd = [sys.executable, GC, '--name', 't', '--root', root, '--tree-id', self.tree_id(root)] + list(opts) + \
            ['--', sys.executable, os.path.join(root, 'tools', 'gate.py'), root] + list(extra)
        p = subprocess.run(cmd, cwd=root, capture_output=True, text=True, env=e)
        return p.returncode, p.stdout + p.stderr

    def entries(self):
        out = []
        for d, _, names in os.walk(os.path.join(self.store, 'gates')):
            out += [os.path.join(d, n) for n in names if n.endswith('.json')]
        return out


def token(out):
    return next(ln for ln in out.splitlines() if ln.startswith('token '))


PYOPT = ['--python']


def test_replay_and_key():
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        rc, o1 = s.gc(opts=PYOPT)
        assert rc == 0 and 'a A1' in o1, (rc, o1)
        rc, o2 = s.gc(opts=PYOPT)
        assert rc == 0 and o2 == o1, (rc, o1, o2)                       # replayed byte for byte
        write(os.path.join(s.tree, 'README.md'), 'changed\n')             # any file of the tree is in the key
        rc, o3 = s.gc(opts=PYOPT)
        assert rc == 0 and token(o3) != token(o1), o3
        assert token(s.gc(opts=PYOPT)[1]) == token(o3)
        write(os.path.join(s.tree, 'tools', 'gate.py'), GATE + '\n')     # the gate's own source
        assert token(s.gc(opts=PYOPT)[1]) != token(o3)
        o4 = s.gc(opts=PYOPT)[1]
        assert token(s.gc(extra=['x'], opts=PYOPT)[1]) != token(o4)       # another command
        # a copy of the tree elsewhere: replayed, and the report names the copy
        other = os.path.join(b, 'copy')
        shutil.copytree(s.tree, other)
        rc, o5 = s.gc(opts=PYOPT, root=other)
        assert rc == 0 and token(o5) == token(o4) and ('root ' + other + '\n') in o5, o5
        # build/ is not part of the tree
        write(os.path.join(s.tree, 'build', 'x.o'), 'o\n')
        assert token(s.gc(opts=PYOPT)[1]) == token(o4)


def test_tool_and_env_in_key():
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        tool = os.path.join(s.bin, 'fmt')
        write(tool, '#!/bin/sh\necho fmt 1.0\n')
        os.chmod(tool, 0o755)
        o1 = s.gc(opts=['--tool', 'fmt'])[1]
        assert token(s.gc(opts=['--tool', 'fmt'])[1]) == token(o1)
        write(tool, '#!/bin/sh\necho fmt 2.0\n')                          # another tool version
        o2 = s.gc(opts=['--tool', 'fmt'])[1]
        assert token(o2) != token(o1)
        k = ['--python', '--env', 'SILMA_GATE_KNOB']
        o3 = s.gc(extra=['env'], opts=k, env={'SILMA_GATE_KNOB': 'one'})[1]
        assert 'mode one' in o3 and token(s.gc(extra=['env'], opts=k, env={'SILMA_GATE_KNOB': 'one'})[1]) == token(o3)
        o4 = s.gc(extra=['env'], opts=k, env={'SILMA_GATE_KNOB': 'two'})[1]
        assert 'mode two' in o4 and token(o4) != token(o3)
        idx = os.path.join(b, 'index.txt')
        write(idx, 'I1\n')
        k = ['--python', '--env-file', 'SILMA_GATE_INDEX']
        o5 = s.gc(extra=['envfile'], opts=k, env={'SILMA_GATE_INDEX': idx})[1]
        assert 'index I1' in o5, o5
        assert token(s.gc(extra=['envfile'], opts=k, env={'SILMA_GATE_INDEX': idx})[1]) == token(o5)
        write(idx, 'I2\n')                                                # the file's content is in the key
        o6 = s.gc(extra=['envfile'], opts=k, env={'SILMA_GATE_INDEX': idx})[1]
        assert 'index I2' in o6 and token(o6) != token(o5), o6


def test_fail_never_kept():
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        rc, o1 = s.gc(extra=['fail'], opts=PYOPT)
        rc2, o2 = s.gc(extra=['fail'], opts=PYOPT)
        assert rc == 1 and rc2 == 1 and token(o1) != token(o2), (rc, rc2)
        assert not s.entries()


def test_trace_problems():
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        out_file = '/etc/debian_version'   # outside the tree and outside the temporary directory (never traced)
        for extra, word in (('outside', 'reads ' + out_file), ('write', 'writes out.txt'), ('start', 'starts true'),
                            ('env', 'reads the variable SILMA_GATE_KNOB')):
            rc, out = s.gc(extra=[extra], opts=PYOPT, env={'OUTSIDE': out_file, 'SILMA_GATE_KNOB': 'k'})
            assert rc == 1 and ('GATE-CACHE t: the run %s,' % word) in out, (extra, rc, out)
            if extra == 'write':
                os.unlink(os.path.join(s.tree, 'out.txt'))
        assert not s.entries()
        rc, out = s.gc(extra=['start'], opts=PYOPT + ['--allow-exec', 'true'])
        assert rc == 0, out


def test_force_off_and_edit():
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        assert s.gc(opts=PYOPT, mode='off')[0] == 0 and not os.path.isdir(s.store)
        o1 = s.gc(opts=PYOPT)[1]
        (e,) = s.entries()
        rc, o2 = s.gc(opts=PYOPT, mode='force')                           # force runs every time
        assert token(o2) != token(o1)
        # an entry whose report differs from a fresh pass: force finds it (exit 1) and replaces it
        rc, o3 = s.gc(opts=PYOPT, mode='force')
        assert rc == 1 and 'GATE-CACHE t: a fresh run differs' in o3, (rc, o3)
        assert token(s.gc(opts=PYOPT)[1]) == token(o3)
        # damaged entry: not used
        d = json.load(open(e))
        d['key'] = '0' * 64
        json.dump(d, open(e, 'w'))
        assert token(s.gc(opts=PYOPT)[1]) != token(o3)
        # the tree changes during the run: the pass is not kept
        with tempfile.TemporaryDirectory() as b2:
            s2 = Scratch(b2)
            rc, _ = s2.gc(extra=['edit'])                                # untraced: a traced write would fail
            assert rc == 0 and not s2.entries(), s2.entries()


def main():
    for name, fn in sorted(globals().items()):
        if name.startswith('test_') and callable(fn):
            fn()
    print('test_gate_cache: ok')


if __name__ == '__main__':
    main()
