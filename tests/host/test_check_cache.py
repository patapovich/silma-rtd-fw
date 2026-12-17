#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""The check result cache (tools/build_cache/check_cache.py) in scratch trees: a hit only when every real input is
the same (an input changed, a header that appears where the include search looks first, an imported module changed
= a run), a failing check is never kept, a traced Python run that reads, tests, lists, writes or starts anything its
key does not cover fails, force mode finds a wrong entry, off mode writes nothing, outputs follow the tree."""
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.path.join(ROOT, 'tools', 'build_cache', 'check_cache.py')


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
        os.makedirs(self.tree)
        os.makedirs(self.bin)

    def cc(self, opts, cmd, mode='on', cwd=None):
        """(exit status, stdout, stderr, status word) of one check_cache.py run"""
        st = os.path.join(self.base, 'status')
        if os.path.exists(st):
            os.unlink(st)
        env = dict(os.environ, SILMA_CACHE_MODE=mode, SILMA_CACHE_DIR=self.store,
                   PATH=self.bin + os.pathsep + os.environ.get('PATH', ''))
        p = subprocess.run([sys.executable, CC, '--status', st] + opts + ['--'] + cmd, cwd=cwd or self.tree,
                           capture_output=True, text=True, env=env)
        word = open(st).read().strip() if os.path.exists(st) else ''
        return p.returncode, p.stdout, p.stderr, word

    def entries(self):
        out = []
        for d, _, names in os.walk(os.path.join(self.store, 'checks')):
            out += [os.path.join(d, n) for n in names if n.endswith('.json') and not n.startswith('modules-')]
        return out


SCRIPT = '''import os, sys
import helper
from pkg import part
print('a=' + open('in/a.txt').read().strip(), helper.WORD, os.getcwd())
for extra in sys.argv[1:]:
    if extra == 'read-b':
        print(open('in/b.txt').read())
    elif extra == 'test-opt':
        print('opt' if os.path.exists('opt.txt') else 'no opt')
    elif extra == 'list':
        print(sorted(os.listdir('spec')))
    elif extra == 'write':
        open('out.txt', 'w').write('x')
    elif extra == 'start':
        import subprocess
        subprocess.run(['true'])
    elif extra == 'fail':
        sys.exit(3)
    elif extra == 'slow':
        import time
        time.sleep(3)
'''


def python_tree(s):
    write(os.path.join(s.tree, 'tools', 'chk.py'), SCRIPT)
    write(os.path.join(s.tree, 'tools', 'helper.py'), "WORD = 'one'\n")
    write(os.path.join(s.tree, 'tools', 'pkg', '__init__.py'), '')  # a package: the import system lists its directory
    write(os.path.join(s.tree, 'tools', 'pkg', 'part.py'), 'X = 1\n')
    write(os.path.join(s.tree, 'in', 'a.txt'), 'A1\n')
    write(os.path.join(s.tree, 'in', 'b.txt'), 'B1\n')
    write(os.path.join(s.tree, 'spec', 'x.tsv'), 'x\n')
    write(os.path.join(s.tree, 'unrelated.txt'), 'u\n')


PY = [sys.executable, 'tools/chk.py']
IN_A = ['--python', '--name', 't', '--input', 'in/a.txt']


def test_python_hits_and_misses():
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        python_tree(s)
        rc, out, _, w = s.cc(IN_A, PY)
        assert (rc, w) == (0, 'run') and out.startswith('a=A1 one ' + s.tree), (rc, w, out)
        rc, out2, _, w = s.cc(IN_A, PY)
        assert (rc, w, out2) == (0, 'hit', out), (rc, w, out2)
        write(os.path.join(s.tree, 'unrelated.txt'), 'changed\n')
        assert s.cc(IN_A, PY)[3] == 'hit'
        write(os.path.join(s.tree, 'in', 'a.txt'), 'A2\n')                 # a declared input
        rc, out, _, w = s.cc(IN_A, PY)
        assert w == 'run' and out.startswith('a=A2'), (w, out)
        write(os.path.join(s.tree, 'tools', 'helper.py'), "WORD = 'second'\n")  # an imported module of the script
        rc, out, _, w = s.cc(IN_A, PY)
        assert w == 'run' and ' second ' in out, (w, out)
        assert s.cc(IN_A, PY)[3] == 'hit'
        assert s.cc(IN_A, PY + ['x'])[3] == 'run'                            # another command
        # a copy of the tree elsewhere: a hit whose output names the copy
        other = os.path.join(b, 'copy')
        shutil.copytree(s.tree, other)
        rc, out, _, w = s.cc(IN_A, PY, cwd=other)
        assert w == 'hit' and out.startswith('a=A2 second ' + other + '\n'), (w, out)


def test_python_trace_problems():
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        python_tree(s)
        for extra, word in (('read-b', 'reads in/b.txt'), ('test-opt', 'tests opt.txt'), ('list', 'lists spec/'),
                            ('write', 'writes out.txt'), ('start', 'starts true')):
            rc, out, _, _ = s.cc(IN_A, PY + [extra])
            assert rc == 1 and 'CHECK-CACHE t: the run %s,' % word in out, (extra, rc, out)
        assert not s.entries()
        # declared, the same runs pass and are kept
        assert s.cc(IN_A + ['--input', 'in/b.txt'], PY + ['read-b'])[0] == 0
        opt = IN_A + ['--exists', 'opt.txt']
        rc, out, _, w = s.cc(opt, PY + ['test-opt'])
        assert (rc, w) == (0, 'run') and 'no opt' in out, (rc, w, out)
        assert s.cc(opt, PY + ['test-opt'])[3] == 'hit'
        write(os.path.join(s.tree, 'opt.txt'), '')                         # the tested file appears: a run
        rc, out, _, w = s.cc(opt, PY + ['test-opt'])
        assert w == 'run' and '\nopt\n' in out, (w, out)
        lst = IN_A + ['--input', 'spec']
        assert s.cc(lst, PY + ['list'])[0] == 0 and s.cc(lst, PY + ['list'])[3] == 'hit'
        write(os.path.join(s.tree, 'spec', 'y.tsv'), 'y\n')                # a new file in a listed input directory
        rc, out, _, w = s.cc(lst, PY + ['list'])
        assert w == 'run' and "'y.tsv'" in out, (w, out)
        assert s.cc(IN_A + ['--allow-exec', 'true'], PY + ['start'])[0] == 0


def test_side_by_side():
    # two runs of the same check at once (the variants of one quick): one runs, the other waits and takes its pass
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        python_tree(s)
        env = dict(os.environ, SILMA_CACHE_MODE='on', SILMA_CACHE_DIR=s.store)
        procs = [subprocess.Popen([sys.executable, CC, '--status', os.path.join(b, 'st%d' % k)] + IN_A +
                                  ['--'] + PY + ['slow'], cwd=s.tree, env=env, stdout=subprocess.PIPE, text=True)
                 for k in range(2)]
        outs = [p.communicate()[0] for p in procs]
        words = sorted(open(os.path.join(b, 'st%d' % k)).read().strip() for k in range(2))
        assert [p.returncode for p in procs] == [0, 0] and words == ['hit', 'run'], words
        assert outs[0] == outs[1], outs


def test_fail_never_kept():
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        python_tree(s)
        for _ in range(2):
            rc, _, _, w = s.cc(IN_A, PY + ['fail'])
            assert (rc, w) == (3, 'run'), (rc, w)
        assert not s.entries()


def test_force_and_damage():
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        python_tree(s)
        assert s.cc(IN_A, PY, mode='force')[:1] == (0,)                    # force with no entry: run, keep
        rc, _, _, w = s.cc(IN_A, PY, mode='force')
        assert (rc, w) == (0, 'run'), (rc, w)                                # force never takes the entry
        [e] = s.entries()
        d = json.load(open(e))
        d['stdout'] = 'a=WRONG\n'
        json.dump(d, open(e, 'w'))
        rc, out, _, w = s.cc(IN_A, PY)
        assert (rc, w, out) == (0, 'hit', 'a=WRONG\n'), (rc, w, out)       # 'on' trusts the entry ...
        rc, out, _, _ = s.cc(IN_A, PY, mode='force')
        assert rc == 1 and 'CHECK-CACHE t: a fresh run differs from cache entry' in out, (rc, out)  # ... force not
        assert s.cc(IN_A, PY)[1].startswith('a=A1')                          # and replaced it
        write(e, '{not json')                                                # a damaged entry is a miss
        assert s.cc(IN_A, PY)[3] == 'run'
        rc, _, _, w = s.cc(IN_A, PY, mode='off')
        assert (rc, w) == (0, 'off')
        shutil.rmtree(s.store)
        s.cc(IN_A, PY, mode='off')
        assert not os.path.exists(s.store)                                   # off writes nothing


FAKE_CPPCHECK = '''#!/bin/sh
# stands in for cppcheck: prints its arguments and one finding-free line
echo "fake cppcheck $*"
'''


def c_tree(s):
    p = os.path.join(s.bin, 'cppcheck')
    write(p, FAKE_CPPCHECK)
    os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR)
    write(os.path.join(s.tree, 'lib', 'a.c'), '#include "a.h"\n#include <b.h>\nint a;\n')
    write(os.path.join(s.tree, 'lib', 'a.h'), '#include "deep/c.h"\n')
    write(os.path.join(s.tree, 'inc', 'b.h'), '/* b */\n')
    write(os.path.join(s.tree, 'inc', 'deep', 'c.h'), '/* c */\n')
    write(os.path.join(s.tree, 'inc', 'other.h'), '/* not included */\n')
    write(os.path.join(s.tree, 'my.cfg'), '<def/>\n')


CPP = ['cppcheck', '--library=my.cfg', '-I', 'inc', '-Iinc', 'lib/a.c']


def test_cppcheck_closure():
    with tempfile.TemporaryDirectory() as b:
        s = Scratch(b)
        c_tree(s)
        o = ['--cppcheck', '--name', 'c']
        assert s.cc(o, CPP)[3] == 'run' and s.cc(o, CPP)[3] == 'hit'
        write(os.path.join(s.tree, 'inc', 'other.h'), '/* changed */\n')     # not in the closure
        assert s.cc(o, CPP)[3] == 'hit'
        for f in ('inc/deep/c.h', 'inc/b.h', 'lib/a.h', 'my.cfg'):          # in the closure, at any depth
            with open(os.path.join(s.tree, f), 'a') as fh:
                fh.write('/* changed */\n')
            assert s.cc(o, CPP)[3] == 'run', f
            assert s.cc(o, CPP)[3] == 'hit', f
        # a header that appears where the search looks first (next to the including file) changes the key
        write(os.path.join(s.tree, 'lib', 'deep', 'c.h'), '/* shadow */\n')
        assert s.cc(o, CPP)[3] == 'run'
        # a computed include takes every header below the -I directories
        write(os.path.join(s.tree, 'lib', 'a.c'), '#define H "b.h"\n#include H\n')
        assert s.cc(o, CPP)[3] == 'run'
        write(os.path.join(s.tree, 'inc', 'other.h'), '/* changed again */\n')
        assert s.cc(o, CPP)[3] == 'run'
        # with -I. a computed include takes the tree's headers, but not those of build/ (other variants' generated
        # headers); an -I inside build/ takes its own
        dot = ['cppcheck', '--library=my.cfg', '-I.', 'lib/a.c']
        write(os.path.join(s.tree, 'build', 'v1', 'gen', 'g.h'), '/* g */\n')
        assert s.cc(o, dot)[3] == 'run' and s.cc(o, dot)[3] == 'hit'
        write(os.path.join(s.tree, 'build', 'v1', 'gen', 'g.h'), '/* g changed */\n')
        write(os.path.join(s.tree, 'build', 'v2', 'gen', 'g.h'), '/* another variant appears */\n')
        assert s.cc(o, dot)[3] == 'hit'
        write(os.path.join(s.tree, 'inc', 'other.h'), '/* changed a third time */\n')
        assert s.cc(o, dot)[3] == 'run'
        gen = ['cppcheck', '--library=my.cfg', '-I.', '-Ibuild/v1/gen', 'lib/a.c']
        assert s.cc(o, gen)[3] == 'run' and s.cc(o, gen)[3] == 'hit'
        write(os.path.join(s.tree, 'build', 'v1', 'gen', 'g.h'), '/* g changed again */\n')
        assert s.cc(o, gen)[3] == 'run'
        # another cppcheck executable is another key
        p = os.path.join(s.bin, 'cppcheck')
        write(p, FAKE_CPPCHECK + '# another build\n')
        assert s.cc(o, CPP)[3] == 'run'


def main():
    for name, fn in sorted(globals().items()):
        if name.startswith('test_') and callable(fn):
            fn()
    print('test_check_cache: ok')


if __name__ == '__main__':
    main()
