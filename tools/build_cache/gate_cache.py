#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_cache.py --name NAME --root ROOT --tree-id ID [--tool EXE]... [--env VAR]... [--env-file VAR]...
                 [--python [--allow-exec NAME]...] -- COMMAND...
gate_cache.py tree-id ROOT

Source gate results once per tree (tools/build_cache/README.md, "Source gates"): a gate whose command and code read
only the source tree (never a build output: no AST, object, listing, linker output or generated table of a variant)
gives the same report in every variant of the tree. tools/gates/run_gates.sh runs such a gate through this wrapper:
it runs COMMAND (stdout and stderr in one stream, as run_gates.sh writes a report) or replays the report and exit
status of an earlier passing run of the same key. Only a pass (exit 0) is kept: a failing gate runs every time.

Key = SHA-256 over: NAME; COMMAND (ROOT written as '.'); the source tree id (common.git_tree_id: every file of the
tree but build/ and .git/, so the gate's own sources, its modules and tools/third_party/ are in it) and whether the
tree is a git work tree; the SHA-256 and version line of every --tool executable as found on PATH and, with --python,
of the interpreter COMMAND starts; the value of every --env variable; for every --env-file variable its value and the
SHA-256 of the file (or of every file below the directory) it names; the locale variables and PYTHONPATH.
ID is the tree id run_gates.sh computed when it started ('gate_cache.py tree-id ROOT'); a run is kept only when the
tree still has that id afterwards (a file edited during the run would otherwise be keyed by the old tree).

--python  COMMAND is PYTHON SCRIPT ARGS: the script runs traced (Python's audit hooks and os.stat, as
          tools/build_cache/check_cache.py traces a check, and the SILMA_* variables it reads): a run that opens, tests
          or lists anything outside the tree (Python itself, the temporary directory and the --env-file paths aside)
          or anything below build/ or .git/, writes a file outside the temporary directory, loads a module from
          outside the tree, starts a program not named by --allow-exec or reads a SILMA_* variable that is not an
          --env / --env-file variable prints GATE-CACHE and exits 1. That proves, at every run, that the tree id
          covers what the gate read. (PyPy raises no audit event for directory listings; its opens and tests are
          traced.) Programs the script starts run untraced.
Modes (SILMA_GATE_CACHE_MODE, store SILMA_CACHE_DIR; the Makefile sets both):
  on     a hit writes the stored report and exits 0; a miss runs and keeps a pass. Runs of the same key (the variants
         of one quick build side by side) take turns (a lock per key in gates/locks/): the second replays the
         first one's pass instead of running the gate again
  force  (make FORCE_GATES=1, FORCE_FULL=1, the nightly) runs every time; a pass whose report differs from the entry
         of its key prints GATE-CACHE and exits 1 (the entry is replaced)
  off    (SILMA_CACHE=0, or no store) plain run of COMMAND; nothing traced, read or written
Store: SILMA_CACHE_DIR/gates/KK/KEY.json (the report, the key's description); 'make cache-clean' empties it.
"""
import fcntl
import hashlib
import json
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_cache as CC  # noqa: E402
import common as C  # noqa: E402

FORMAT = 'silma-gate-cache-1'
ENV_ALWAYS = ('LANG', 'LC_ALL', 'LC_COLLATE', 'LC_CTYPE', 'LC_MESSAGES', 'LC_NUMERIC', 'PYTHONPATH')
ROOT_MARK = b'\0ROOT\0'
TRACE_ENV = 'SILMA_GATE_TRACE'
ENV_ENV = 'SILMA_GATE_ENV_OK'
# variables of the build that only choose how the gates are run, never what they find
ENV_NEUTRAL = ('SILMA_JOBS', 'SILMA_CACHE_MODE', 'SILMA_CACHE_DIR', 'SILMA_GATE_CACHE_MODE', TRACE_ENV, ENV_ENV,
               CC.TRACE_ENV)


class GateCacheError(Exception):
    pass


def parse(argv):
    o = {'name': None, 'root': None, 'tree_id': None, 'tool': [], 'env': [], 'env_file': [], 'python': False,
         'allow_exec': []}
    k = 0
    while k < len(argv) and argv[k] != '--':
        a = argv[k]
        if a == '--python':
            o['python'] = True
        elif a in ('--name', '--root', '--tree-id') and k + 1 < len(argv):
            o[a[2:].replace('-', '_')] = argv[k + 1]
            k += 1
        elif a in ('--tool', '--env', '--env-file', '--allow-exec') and k + 1 < len(argv):
            o[a[2:].replace('-', '_')] += argv[k + 1].split()
            k += 1
        else:
            raise GateCacheError('unknown option %s' % a)
        k += 1
    o['cmd'] = argv[k + 1:]
    if not o['name'] or not o['root'] or not o['tree_id'] or not o['cmd']:
        raise GateCacheError('--name, --root, --tree-id and a command after -- are needed')
    if o['python'] and len(o['cmd']) < 2:
        raise GateCacheError('--python needs PYTHON SCRIPT')
    return o


def tool_id(exe):
    """[SHA-256 of the executable as found on PATH, its first version line]"""
    p = CC.which(exe)
    try:
        r = subprocess.run([p, '--version'], capture_output=True, text=True, errors='replace', timeout=60)
        ver = (r.stdout or r.stderr).strip().splitlines()[:1]
    except (OSError, subprocess.SubprocessError):
        ver = []
    return [CC.sha_file(p), ver[0] if ver else '']


def env_file_id(var):
    v = os.environ.get(var)
    if not v:
        return None
    if os.path.isdir(v):
        return [v, {os.path.relpath(f, v): CC.sha_file(f) for f in CC.files_below(v)}]
    return [v, CC.sha_file(v) if os.path.isfile(v) else None]


def describe(o):
    root = o['root']
    tools = {t: tool_id(t) for t in o['tool']}
    if o['python']:
        tools['python'] = tool_id(o['cmd'][0])
    env = {v: os.environ.get(v) for v in sorted(set(o['env']) | set(ENV_ALWAYS))}
    env.update({v: env_file_id(v) for v in o['env_file']})
    return {'format': FORMAT, 'name': o['name'], 'cmd': [c.replace(root, '.') for c in o['cmd']],
            'tree': o['tree_id'], 'git': C.git_mode(root), 'tools': tools, 'env': env}


def key_of(desc):
    return hashlib.sha256(C.canon(desc)).hexdigest()


def entry_path(store, key):
    return os.path.join(store, 'gates', key[:2], key + '.json')


def read_entry(store, key):
    try:
        e = json.load(open(entry_path(store, key)))
    except (OSError, ValueError):
        return None
    if e.get('format') != FORMAT or e.get('key') != key or not isinstance(e.get('report'), str):
        return None
    return e


def write_entry(store, key, desc, report):
    p = entry_path(store, key)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(p), prefix='.tmp-')
    with os.fdopen(fd, 'w') as fh:
        json.dump({'format': FORMAT, 'key': key, 'desc': desc, 'report': report.decode('latin-1')}, fh, indent=1,
                  sort_keys=True)
    os.replace(tmp, p)


def lock(store, key):
    p = os.path.join(store, 'gates', 'locks', key[:24] + '.lock')
    os.makedirs(os.path.dirname(p), exist_ok=True)
    fh = open(p, 'a')
    fcntl.flock(fh, fcntl.LOCK_EX)
    return fh


# ---- traced run: the child side
def trace_child(argv):
    """python gate_cache.py --trace-child SCRIPT ARGS: check_cache's traced run of SCRIPT, plus the SILMA_* variables
    it reads and this interpreter's own directories, added to the trace file"""
    out = os.environ[TRACE_ENV]
    os.environ[CC.TRACE_ENV] = out
    del os.environ[TRACE_ENV]
    read = set()
    cls = type(os.environ)
    get_item, contains = cls.__getitem__, cls.__contains__

    def getitem(self, k):
        if isinstance(k, str) and k.startswith('SILMA_'):
            read.add(k)
        return get_item(self, k)

    def has(self, k):
        if isinstance(k, str) and k.startswith('SILMA_'):
            read.add(k)
        return contains(self, k)

    cls.__getitem__, cls.__contains__ = getitem, has
    try:
        rc = CC.trace_child(argv)
    finally:
        cls.__getitem__, cls.__contains__ = get_item, contains
    with open(out) as fh:
        trace = json.load(fh)
    trace['env'] = sorted(read)
    trace['pydirs'] = CC.python_dirs()
    with open(out, 'w') as fh:
        json.dump(trace, fh)
    return rc


def trace_problems(trace, o):
    """what the traced run did that the key does not cover"""
    root = os.path.abspath(o['root'])
    rroot = os.path.realpath(root)
    skip = trace.get('pydirs', []) + CC.python_dirs() + [os.path.realpath(tempfile.gettempdir()), '/dev', '/proc',
                                                        '/sys']
    files = [os.path.abspath(os.environ[v]) for v in o['env_file'] if os.environ.get(v)]
    excluded = [os.path.join(root, 'build'), os.path.join(root, '.git'), os.path.join(rroot, 'build'),
                os.path.join(rroot, '.git')]
    me = {os.path.abspath(__file__), os.path.abspath(CC.__file__), os.path.abspath(C.__file__)}

    def in_tree(p):
        r = os.path.realpath(p)
        return (CC.under(p, [root]) or CC.under(r, [rroot])) and not CC.under(p, excluded) and \
            not CC.under(r, excluded)

    def ignored(p):
        # Python itself by its path or its target: Debian's /usr/lib/python3.X/sitecustomize.py is a link into /etc
        if '__pycache__' in p.split(os.sep) or p.endswith('.pyc') or p in me:
            return True
        return not in_tree(p) and (CC.under(os.path.realpath(p), skip) or CC.under(os.path.abspath(p), skip))

    def covered(p):
        return in_tree(p) or CC.under(p, files)

    def show(p):
        return os.path.relpath(p, root) if CC.under(p, [root]) else p

    bad = []
    for p, writes in trace['open']:
        if ignored(p):
            continue
        if writes:
            bad.append('writes %s' % show(p))
        elif not covered(p):
            bad.append('reads %s' % show(p))
    bad += ['tests %s' % show(p) for p in trace['stat'] if not ignored(p) and not covered(p)]
    imp = set(trace.get('path', []))
    bad += ['lists %s/' % show(p) for p in trace['list'] if not ignored(p) and not covered(p) and p not in imp]
    bad += ['loads %s' % show(m) for m in trace['modules'] if not ignored(m) and not covered(m)]
    bad += ['starts %s' % x for x in trace['exec'] if x not in o['allow_exec']]
    ok_env = set(o['env']) | set(o['env_file']) | set(ENV_NEUTRAL)
    bad += ['reads the variable %s' % v for v in trace.get('env', []) if v not in ok_env]
    return sorted(set(bad))


def run_gate(o):
    """(exit status, report bytes, problems) of one run of the gate (traced with --python)"""
    if not o['python']:
        p = subprocess.run(o['cmd'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        return p.returncode, p.stdout, []
    fd, tf = tempfile.mkstemp(prefix='silma-gate-trace-')
    os.close(fd)
    try:
        p = subprocess.run([o['cmd'][0], os.path.abspath(__file__), '--trace-child'] + o['cmd'][1:],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=dict(os.environ, **{TRACE_ENV: tf}))
        try:
            trace = json.load(open(tf))
        except ValueError:
            trace = None
    finally:
        os.unlink(tf)
    if trace is None:
        return p.returncode, p.stdout, ['left no trace (exit %d)' % p.returncode]
    return p.returncode, p.stdout, trace_problems(trace, o)


def emit(report):
    sys.stdout.flush()
    sys.stdout.buffer.write(report)
    sys.stdout.buffer.flush()


def main(argv):
    if argv[:1] == ['--trace-child']:
        return trace_child(argv[1:])
    if argv[:1] == ['tree-id'] and len(argv) == 2:
        print(C.git_tree_id(os.path.abspath(argv[1])))
        return 0
    if not argv or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 2
    try:
        o = parse(argv)
    except GateCacheError as e:
        print('gate_cache: %s' % e, file=sys.stderr)
        return 2
    o['root'] = os.path.abspath(o['root'])
    mode = os.environ.get('SILMA_GATE_CACHE_MODE', 'off')
    store = os.environ.get('SILMA_CACHE_DIR', '')
    if mode not in ('on', 'force') or not store:
        p = subprocess.run(o['cmd'])
        return p.returncode
    store = os.path.abspath(store)
    root_b = o['root'].encode()
    try:
        desc = describe(o)
    except (CC.CacheError, OSError) as e:
        print('gate_cache %s: no key (%s); runs without the cache' % (o['name'], e))
        return subprocess.run(o['cmd']).returncode
    key = key_of(desc)
    held = None
    if mode == 'on':
        e = read_entry(store, key)
        if e is None:
            held = lock(store, key)  # noqa: F841 (kept open: the lock lasts until this process ends)
            e = read_entry(store, key)
        if e is not None:
            emit(e['report'].encode('latin-1').replace(ROOT_MARK, root_b))
            return 0
    rc, report, problems = run_gate(o)
    emit(report)
    for p in problems[:20]:
        print('GATE-CACHE %s: the run %s, which the source tree id does not cover (gate_cache.py --env / --env-file '
              '/ --allow-exec in tools/gates/run_gates.sh, or not a source gate)' % (o['name'], p))
    if problems or rc != 0:
        return 1 if problems else rc
    if C.git_tree_id(o['root']) != o['tree_id']:
        return 0  # the tree changed during the run: nothing kept
    stored = report.replace(root_b, ROOT_MARK)
    old = read_entry(store, key)
    if old is not None and old['report'].encode('latin-1') == stored:
        return 0
    write_entry(store, key, desc, stored)
    if mode == 'force' and old is not None:
        print('GATE-CACHE %s: a fresh run differs from cache entry %s; entry replaced' % (o['name'], key[:12]))
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
