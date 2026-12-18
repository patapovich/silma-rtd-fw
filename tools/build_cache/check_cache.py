#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""check_cache.py --name NAME [--input PATH]... [--exists PATH]... [--tool EXE]... [--env VAR]... [--status FILE]
                  [--cppcheck | --python [--allow-exec NAME]...] -- COMMAND...

Result cache of a slow check that only reads files (tools/build_cache/README.md, "Check results"): runs COMMAND in
the current directory, or replays the output of an earlier passing run whose real inputs were the same. Only a pass
(exit 0) is kept: a failing check runs every time. Options taking a value accept several values in one word list.
A hit prints '# check cache: NAME from the cache (KEY)' on stderr; with --status FILE nothing is printed and FILE
gets one word instead: hit, run (a miss or force) or off.

Key = SHA-256 over: NAME; COMMAND (the current directory written as '.'); the SHA-256 of every --input file (a
directory = every file below it, __pycache__ left out; a path that does not exist is recorded as absent); for every
--exists path only whether it is a file, a directory or absent; the SHA-256 of every --tool executable as found on
PATH; the values of every --env variable, of PYTHONPATH and of the locale variables; and with
  --cppcheck  (COMMAND is a cppcheck run) the cppcheck executable, the --library files, the C files named and the
              closure of their #include lines: each name looked up next to the including file and in every -I
              directory, every place that exists added, every place that does not recorded as absent (a header
              that appears later changes the key). #if is not followed, so the closure holds what any configuration
              reads. A computed #include (a macro name) adds every .h below the -I directories (below the tree's
              build/ only for an -I directory inside build/: other variants' generated headers are not inputs).
  --python    (COMMAND is PYTHON SCRIPT ARGS) the Python executable and version and the script's own modules (those
              not part of Python), as its last traced run found them. Every run of the script is traced (Python's
              audit hooks and os.stat): each file it opens or tests for, each directory it lists (but the import
              system's listings of sys.path; a new module that would shadow a loaded one is not seen) must be covered by
              an --input (or be one of its modules), an --exists path for a test, and each program it starts must
              be named by --allow-exec; a run that writes a file in the tree or reads anything else prints
              CHECK-CACHE and exits 1. So the declared inputs are proven complete by every run, not only when
              they are written.
Modes (SILMA_CACHE_MODE, store SILMA_CACHE_DIR: the switches of the object cache; the Makefile sets both):
  on     a hit replays the stored stdout and stderr and exits 0; a miss runs and keeps a pass. Runs of the same
         check on the same inputs (the variants of one quick build side by side) take turns (a lock per check
         and inputs in checks/locks/): the second finds the first one's pass instead of running again
  force  (make FORCE_FULL=1) runs every time; a pass whose output differs from the entry of its key prints
         CHECK-CACHE and exits 1 (the entry is replaced)
  off    (or no store) plain run of COMMAND; nothing traced, read or written
A --cppcheck miss in mode on runs cppcheck with --cppcheck-build-dir: a directory per check name and option words
(the -D set of a variant, the cppcheck executable), checks/cppcheck-bd/NAME-HASH, so only the translation units
whose preprocessed text changed are analysed again; the whole-program (CTU) checks still see every file, and the
output is the plain run's (seeded cases in tests/host/test_check_cache.py). A build directory in use by another run
(flock) or SILMA_CPPCHECK_BD=0 means a plain run; force mode always runs plain (the proof against the entry).
Store: SILMA_CACHE_DIR/checks/KK/KEY.json (output and key description) and checks/modules-*.json (the module list
of each --python script); 'make cache-clean' empties it.
"""
import fcntl
import hashlib
import json
import os
import shutil
import re
import subprocess
import sys
import sysconfig
import tempfile

FORMAT = 'silma-check-cache-1'
ENV_ALWAYS = ('LANG', 'LC_ALL', 'LC_COLLATE', 'LC_CTYPE', 'LC_MESSAGES', 'LC_NUMERIC', 'PYTHONPATH')
INCLUDE_RE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*(?:(["<])([^">\n]+)[">]|([A-Za-z_]\w*))', re.M)
SKIP_DIRS = ('__pycache__', '.git')
TRACE_ENV = 'SILMA_CHECK_TRACE'
CWD_MARK = '\0CWD\0'
BD_ENV = 'SILMA_CPPCHECK_BD'


class CacheError(Exception):
    pass


def sha_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as fh:
        for blk in iter(lambda: fh.read(1 << 20), b''):
            h.update(blk)
    return h.hexdigest()


def rel(path, cwd):
    """the path as the key writes it: relative to cwd when below it, else absolute"""
    a = os.path.abspath(os.path.join(cwd, path))
    return os.path.relpath(a, cwd) if a == cwd or a.startswith(cwd + os.sep) else a


def files_below(path):
    out = []
    for d, dirs, names in os.walk(path):
        dirs[:] = sorted(x for x in dirs if x not in SKIP_DIRS)
        out += [os.path.join(d, n) for n in sorted(names) if not n.endswith('.pyc')]
    return out


def kind(path):
    return 'dir' if os.path.isdir(path) else 'file' if os.path.isfile(path) else 'absent'


def add_input(inputs, path, cwd):
    """inputs[relative path] = SHA-256 of the file, or None for a path that does not exist"""
    p = os.path.join(cwd, path)
    if os.path.isdir(p):
        for f in files_below(p):
            inputs[rel(f, cwd)] = sha_file(f)
    elif os.path.isfile(p):
        inputs[rel(p, cwd)] = sha_file(p)
    else:
        inputs[rel(p, cwd)] = None


def which(exe):
    p = shutil.which(exe)
    if not p:
        raise CacheError('%s not found on PATH' % exe)
    return os.path.realpath(p)


def cppcheck_inputs(cmd, cwd, inputs):
    """add the files a cppcheck command can read: --library files, the C files named, their #include closure"""
    incdirs, srcs = [], []
    k = 1
    while k < len(cmd):
        a = cmd[k]
        if a == '-I' and k + 1 < len(cmd):
            incdirs.append(cmd[k + 1])
            k += 1
        elif a.startswith('-I'):
            incdirs.append(a[2:])
        elif a.startswith('--library=') and os.path.exists(os.path.join(cwd, a[len('--library='):])):
            add_input(inputs, a[len('--library='):], cwd)
        elif not a.startswith('-'):
            srcs.append(a)
        k += 1
    seen, todo = set(), [os.path.normpath(s) for s in srcs]
    while todo:
        f = todo.pop()
        if f in seen:
            continue
        seen.add(f)
        add_input(inputs, f, cwd)
        if not os.path.isfile(os.path.join(cwd, f)):
            continue
        text = open(os.path.join(cwd, f), encoding='utf-8', errors='surrogateescape').read()
        for m in INCLUDE_RE.finditer(text):
            if m.group(3):  # computed include: every header below the include directories
                for d in incdirs:
                    # the tree's build/ (other variants' generated headers, written while this check runs) only
                    # when the include directory itself lies in it: a header there is reachable only through an -I
                    # of build/ (2026-12-17: '-I.' put every variant's gen/ into the host run's key, a miss per
                    # variant of a 5 min cppcheck)
                    inb = os.path.normpath(d).split(os.sep)[0] == 'build'
                    for h in files_below(os.path.join(cwd, d)):
                        r = os.path.normpath(os.path.relpath(h, cwd))
                        if r.endswith('.h') and (inb or r.split(os.sep)[0] != 'build'):
                            todo.append(r)
                continue
            name = m.group(2)
            places = ([os.path.join(os.path.dirname(f), name)] if m.group(1) == '"' else []) + \
                [os.path.join(d, name) for d in incdirs]
            for p in places:
                p = os.path.normpath(p)
                if os.path.isfile(os.path.join(cwd, p)):
                    todo.append(p)
                else:
                    inputs[rel(p, cwd)] = None


def python_dirs():
    """directories of Python itself (the standard library, site-packages): never inputs of a key"""
    paths = sysconfig.get_paths()
    return sorted({os.path.realpath(p) for p in (paths.get('stdlib'), paths.get('platstdlib'), paths.get('purelib'),
                                                 paths.get('platlib'), sys.base_prefix, sys.prefix) if p})


def under(path, dirs):
    return any(path == d or path.startswith(d + os.sep) for d in dirs)


# ---- traced Python run: the child side
def trace_child(argv):
    """python check_cache.py --trace-child SCRIPT ARGS: run SCRIPT as __main__; what it opens, tests, lists and
    starts goes to the JSON file named by SILMA_CHECK_TRACE"""
    import runpy
    out = os.environ.pop(TRACE_ENV)
    seen = {'open': set(), 'stat': set(), 'list': set(), 'exec': set()}

    def name(a):
        return os.path.abspath(os.fsdecode(a)) if isinstance(a, (str, bytes, os.PathLike)) else None

    def hook(event, args):
        if event == 'open' and args and name(args[0]):
            mode = args[1] if len(args) > 1 and isinstance(args[1], str) else ''
            flags = args[2] if len(args) > 2 and isinstance(args[2], int) else 0
            writes = any(c in mode for c in 'wax+') or bool(flags & (os.O_WRONLY | os.O_RDWR | os.O_CREAT))
            seen['open'].add((name(args[0]), writes))
        elif event in ('os.listdir', 'os.scandir') and args and name(args[0]):
            seen['list'].add(name(args[0]))
        elif event == 'glob.glob' and args and name(args[0]):
            seen['list'].add(os.path.dirname(name(args[0])))
        elif event == 'subprocess.Popen' and args and name(args[0]):
            seen['exec'].add(os.path.basename(name(args[0])))
        elif event in ('os.system', 'os.exec', 'os.posix_spawn', 'os.spawn', 'os.fork'):
            seen['exec'].add(event)

    real_stat, real_lstat = os.stat, os.lstat

    def stat(p, *a, **k):
        if name(p):
            seen['stat'].add(name(p))
        return real_stat(p, *a, **k)

    def lstat(p, *a, **k):
        if name(p):
            seen['stat'].add(name(p))
        return real_lstat(p, *a, **k)

    script = argv[0]
    sys.argv = argv[:]
    sys.path[0] = os.path.dirname(os.path.abspath(script))
    os.stat, os.lstat = stat, lstat
    sys.addaudithook(hook)
    rc = 0
    try:
        runpy.run_path(script, run_name='__main__')
    except SystemExit as e:
        rc = e.code if isinstance(e.code, int) else (0 if e.code is None else 1)
    finally:
        os.stat, os.lstat = real_stat, real_lstat
        mods = sorted({os.path.abspath(m.__file__) for m in list(sys.modules.values())
                       if isinstance(getattr(m, '__file__', None), str)})
        sys.stdout.flush()
        sys.stderr.flush()
        with open(out, 'w') as fh:
            # where the import system looks: sys.path and the directories of every loaded package
            look = [p for p in sys.path if isinstance(p, str)]
            for m in list(sys.modules.values()):
                look += [p for p in (getattr(m, '__path__', None) or []) if isinstance(p, str)]
            json.dump({k: sorted(v) for k, v in seen.items()} | {'modules': mods, 'path': sorted(
                {os.path.abspath(p or '.') for p in look})}, fh)
    return rc


def trace_problems(trace, cwd, inputs, given, exists, allow_exec):
    """what the traced run did that its key does not cover"""
    me = os.path.abspath(__file__)
    skip = python_dirs() + [os.path.realpath(tempfile.gettempdir()), '/dev', '/proc', '/sys']
    files = {os.path.join(cwd, p) for p in inputs}
    dirs = [os.path.join(cwd, p) for p in given if os.path.isdir(os.path.join(cwd, p))]
    tested = {os.path.join(cwd, p) for p in exists}

    def ignored(p):
        # outside the tree: Python itself, the temporary directory (the script's scratch files), devices; a tree
        # may itself lie in the temporary directory (the gate self-test's cases)
        r = os.path.realpath(p)
        if '__pycache__' in p.split(os.sep) or p.endswith('.pyc') or p == me:
            return True
        return not under(p, [cwd]) and not under(r, [os.path.realpath(cwd)]) and under(r, skip)

    def covered(p):
        return p in files or under(p, dirs)

    bad = []
    for p, writes in trace['open']:
        if ignored(p):
            continue
        if writes:
            bad.append('writes %s' % rel(p, cwd))
        elif not covered(p):
            bad.append('reads %s' % rel(p, cwd))
    bad += ['tests %s' % rel(p, cwd) for p in trace['stat']
            if not ignored(p) and not covered(p) and p not in tested and p != cwd]
    # the import system lists sys.path and the package directories: not inputs (the modules it found are)
    imp = set(trace.get('path', []))
    bad += ['lists %s/' % rel(p, cwd) for p in trace['list'] if not ignored(p) and not under(p, dirs) and p not in imp]
    bad += ['starts %s' % x for x in trace['exec'] if x not in allow_exec]
    return sorted(set(bad))


def own_modules(cwd, mods):
    """the script's modules that are not part of Python, nor this file"""
    me, std = os.path.abspath(__file__), python_dirs()
    return sorted(rel(m, cwd) for m in mods if m != me and not under(os.path.realpath(m), std))


# ---- the store
def entry_path(store, key):
    return os.path.join(store, 'checks', key[:2], key + '.json')


def read_entry(store, key):
    try:
        e = json.load(open(entry_path(store, key)))
    except (OSError, ValueError):
        return None
    if e.get('format') != FORMAT or e.get('key') != key or not isinstance(e.get('stdout'), str) \
            or not isinstance(e.get('stderr'), str):
        return None
    return e


def write_json(path, obj):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path), prefix='.tmp-')
    with os.fdopen(fd, 'w') as fh:
        json.dump(obj, fh, indent=1, sort_keys=True)
    os.replace(tmp, path)


def run(cmd, env=None):
    p = subprocess.run(cmd, capture_output=True, text=True, errors='surrogateescape', env=env)
    return p.returncode, p.stdout, p.stderr


def parse(argv):
    o = {'name': None, 'input': [], 'exists': [], 'tool': [], 'env': [], 'cppcheck': False, 'python': False,
         'allow_exec': [], 'status': None}
    k = 0
    while k < len(argv) and argv[k] != '--':
        a = argv[k]
        if a in ('--cppcheck', '--python'):
            o[a[2:]] = True
        elif a in ('--name', '--input', '--exists', '--tool', '--env', '--allow-exec', '--status') \
                and k + 1 < len(argv):
            if a in ('--name', '--status'):
                o[a[2:]] = argv[k + 1]
            else:
                o[a[2:].replace('-', '_')] += argv[k + 1].split()
            k += 1
        else:
            raise CacheError('unknown option %s' % a)
        k += 1
    o['cmd'] = argv[k + 1:]
    if not o['name'] or not o['cmd']:
        raise CacheError('--name and a command after -- are needed')
    if o['cppcheck'] and o['python']:
        raise CacheError('--cppcheck and --python exclude each other')
    if o['python'] and len(o['cmd']) < 2:
        raise CacheError('--python needs PYTHON SCRIPT')
    return o


class Check:
    def __init__(self, o, cwd, store):
        self.o, self.cwd, self.store, self.cmd = o, cwd, store, o['cmd']
        self.inputs = {}
        for p in o['input']:
            add_input(self.inputs, p, cwd)
        self.tools = {t: sha_file(which(t)) for t in o['tool']}
        self.env = {v: os.environ.get(v) for v in sorted(set(o['env']) | set(ENV_ALWAYS))}
        self.exists = {rel(p, cwd): kind(os.path.join(cwd, p)) for p in o['exists']}
        self.mods_path = None
        if o['cppcheck']:
            self.tools['cppcheck'] = sha_file(which(self.cmd[0]))
            cppcheck_inputs(self.cmd, cwd, self.inputs)
        if o['python']:
            py = which(self.cmd[0])
            self.tools['python'] = sha_file(py)
            self.env['python-version'] = run([py, '-c', 'import sys; print(sys.version)'])[1].strip()
            add_input(self.inputs, self.cmd[1], cwd)
            self.mods_path = os.path.join(store, 'checks', 'modules-%s.json' % hashlib.sha256(
                json.dumps([o['name'], rel(self.cmd[1], cwd)]).encode()).hexdigest()[:16])

    def key(self, mods=None):
        """(key, description); with --python the script's modules (given, else those of its last traced run)"""
        inputs = dict(self.inputs)
        if self.mods_path:
            if mods is None:
                try:
                    mods = json.load(open(self.mods_path))
                except (OSError, ValueError):
                    return None, None
            for m in mods:
                add_input(inputs, m, self.cwd)
        desc = {'format': FORMAT, 'name': self.o['name'], 'cmd': [c.replace(self.cwd, '.') for c in self.cmd],
                'inputs': inputs, 'exists': self.exists, 'tools': self.tools, 'env': self.env, 'modules': mods}
        return hashlib.sha256(json.dumps(desc, sort_keys=True, separators=(',', ':')).encode()).hexdigest(), desc

    def lock(self):
        """an exclusive lock per check and declared inputs (held until the process ends or the file closes)"""
        desc = [self.o['name'], [c.replace(self.cwd, '.') for c in self.cmd], self.inputs, self.exists, self.tools,
                self.env]
        h = hashlib.sha256(json.dumps(desc, sort_keys=True, separators=(',', ':')).encode()).hexdigest()
        p = os.path.join(self.store, 'checks', 'locks', h[:24] + '.lock')
        os.makedirs(os.path.dirname(p), exist_ok=True)
        fh = open(p, 'a')
        fcntl.flock(fh, fcntl.LOCK_EX)
        return fh

    def build_dir(self):
        """(argument, held lock) of this cppcheck check's build directory; (None, None) when another run holds it"""
        fam = [self.o['name'], [c.replace(self.cwd, '.') for c in self.cmd[1:] if c.startswith('-')],
               self.tools['cppcheck']]
        h = hashlib.sha256(json.dumps(fam, separators=(',', ':')).encode()).hexdigest()[:16]
        d = os.path.join(self.store, 'checks', 'cppcheck-bd', '%s-%s' % (re.sub(r'[^\w.-]', '_', self.o['name']), h))
        os.makedirs(d, exist_ok=True)
        fh = open(d + '.lock', 'a')
        try:
            fcntl.flock(fh, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            fh.close()
            return None, None
        return '--cppcheck-build-dir=' + d, fh

    def run_traced(self):
        """(exit status, stdout, stderr, problems, modules) of a traced run of the Python script"""
        fd, tf = tempfile.mkstemp(prefix='silma-trace-')
        os.close(fd)
        try:
            rc, out, err = run([self.cmd[0], os.path.abspath(__file__), '--trace-child'] + self.cmd[1:],
                               env=dict(os.environ, **{TRACE_ENV: tf}))
            try:
                trace = json.load(open(tf))
            except ValueError:
                trace = None
        finally:
            os.unlink(tf)
        if trace is None:
            return rc, out, err, ['left no trace (exit %d)' % rc], None
        mods = own_modules(self.cwd, trace['modules'])
        inputs = dict(self.inputs)
        for m in mods:
            add_input(inputs, m, self.cwd)
        return rc, out, err, trace_problems(trace, self.cwd, inputs, self.o['input'], self.o['exists'],
                                            set(self.o['allow_exec'])), mods


def status(o, word):
    if o['status']:
        with open(o['status'], 'w') as fh:
            fh.write(word + '\n')


def main(argv):
    if argv[:1] == ['--trace-child']:
        return trace_child(argv[1:])
    if not argv or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 2
    try:
        o = parse(argv)
    except CacheError as e:
        print('check_cache: %s' % e, file=sys.stderr)
        return 2
    cwd = os.getcwd()
    mode = os.environ.get('SILMA_CACHE_MODE', 'off')
    store = os.environ.get('SILMA_CACHE_DIR', '')
    if mode not in ('on', 'force') or not store:
        mode = 'off'
    chk = None
    if mode != 'off':
        try:
            chk = Check(o, cwd, os.path.abspath(store))
        except (CacheError, OSError) as e:
            print('check_cache %s: no key (%s); runs without the cache' % (o['name'], e), file=sys.stderr)
    status(o, 'off' if chk is None else 'run')
    if chk is None:
        rc, out, err = run(o['cmd'])
        sys.stdout.write(out)
        sys.stderr.write(err)
        return rc
    if mode == 'on':
        for wait in (False, True):
            if wait:
                held = chk.lock()  # noqa: F841 (kept open: the lock lasts until this process ends)
            key, _ = chk.key()
            e = read_entry(store, key) if key else None
            if e is not None:
                sys.stdout.write(e['stdout'].replace(CWD_MARK, cwd))
                sys.stderr.write(e['stderr'].replace(CWD_MARK, cwd))
                status(o, 'hit')
                if not o['status']:
                    print('# check cache: %s from the cache (%s)' % (o['name'], key[:12]), file=sys.stderr)
                return 0
    problems, mods = [], None
    if o['python']:
        rc, out, err, problems, mods = chk.run_traced()
    elif o['cppcheck'] and mode == 'on' and os.environ.get(BD_ENV, '1') != '0':
        bd, held_bd = chk.build_dir()  # noqa: F841 (kept open while cppcheck runs)
        rc, out, err = run(o['cmd'][:1] + [bd] + o['cmd'][1:] if bd else o['cmd'])
    else:
        rc, out, err = run(o['cmd'])
    sys.stdout.write(out)
    sys.stderr.write(err)
    for p in problems[:20]:
        print('CHECK-CACHE %s: the run %s, which its key does not cover (check_cache.py --input / --exists / '
              '--allow-exec where it is called)' % (o['name'], p))
    if problems:
        return 1
    if rc != 0:
        return rc
    if mods is not None:
        write_json(chk.mods_path, mods)
    key, desc = chk.key(mods)
    so, se = out.replace(cwd, CWD_MARK), err.replace(cwd, CWD_MARK)
    old = read_entry(store, key)
    if old is not None and (old['stdout'], old['stderr']) == (so, se):
        return 0
    write_json(entry_path(store, key), {'format': FORMAT, 'key': key, 'desc': desc, 'stdout': so, 'stderr': se})
    if mode == 'force' and old is not None:
        print('CHECK-CACHE %s: a fresh run differs from cache entry %s; entry replaced' % (o['name'], key[:12]))
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
