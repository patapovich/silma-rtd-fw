#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""run_checkpatch.py ROOT FILE...

Runs the kernel's checkpatch.pl (tools/third_party/checkpatch, options from ROOT/.checkpatch.conf) on the given C
files and drops the findings that come from SDCC syntax checkpatch does not know: every finding on a line of an
'__asm ... __endasm' block (inline assembler is not C) and the findings that match a rule of
tools/style/checkpatch.filter (type, message, source line, each rule with its reason). Prints the remaining findings
as 'file:line: LEVEL:TYPE: message' and a summary line '# checkpatch: ...'; exit 1 when any finding remains.

Every file is checked by its own checkpatch process (SILMA_JOBS at a time), so a file's findings depend on that
file alone and never on which other files were named. That makes them cacheable: with SILMA_CACHE_MODE=on and a
store in SILMA_CACHE_DIR (the Makefile sets both for the gates, as for the object cache) the unfiltered findings of
a file are kept under the SHA-256 of its path, its bytes and the checker (every file of tools/third_party/checkpatch,
.checkpatch.conf, the options, the perl version); the filter is applied after the cache, so a change of
checkpatch.filter needs no new run. SILMA_CACHE_MODE=force (make FORCE_FULL=1) runs every file, compares the result
with the entry and fails on a difference (CHECKPATCH-CACHE); off or unset: no store is read or written. A tree with
an include/ directory at its root is never cached (checkpatch would read names from it).
"""
import concurrent.futures
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile

LINE_RE = re.compile(r'^(?P<file>[^:]+):(?P<line>\d+): (?P<level>ERROR|WARNING|CHECK):(?P<type>[A-Z0-9_]+): (?P<msg>.*)$')
FIND_RE = re.compile(r'^find: .*/include.*')
CACHE_FORMAT = 'silma-checkpatch-cache-1'
OPTIONS = ['--file', '--terse', '--no-summary']


def load_filter(path):
    rules = []
    for ln in open(path):
        if ln.startswith('#') or not ln.strip():
            continue
        f = ln.rstrip('\n').split('\t')
        typ, msg, src = f[0], f[1], f[2]
        nxt = src.startswith('NEXT ')
        if nxt:
            src = src[5:]
        rules.append((typ, re.compile(msg), re.compile(src), nxt, f[3] if len(f) > 3 else ''))
    return rules


def asm_lines(text):
    """line numbers (1-based) inside __asm ... __endasm blocks, both ends included."""
    res = set()
    inside = False
    for k, ln in enumerate(text.split('\n'), 1):
        if re.search(r'\b__asm\b', ln):
            inside = True
        if inside:
            res.add(k)
        if re.search(r'\b__endasm\b', ln):
            inside = False
    return res


def checker_id(root, cp_dir):
    """what decides a file's findings besides the file: the checker's files, its options, the perl that runs it"""
    h = hashlib.sha256()
    h.update(CACHE_FORMAT.encode() + b'\0' + ' '.join(OPTIONS).encode() + b'\0')
    for name in sorted(os.listdir(cp_dir)):
        p = os.path.join(cp_dir, name)
        if os.path.isfile(p):
            h.update(name.encode() + b'\0' + open(p, 'rb').read() + b'\0')
    conf = os.path.join(root, '.checkpatch.conf')
    h.update(open(conf, 'rb').read() if os.path.isfile(conf) else b'')
    h.update(b'\0' + subprocess.run(['perl', '-e', 'print $]'], capture_output=True).stdout)
    return h.hexdigest()


def file_key(cid, root, f):
    h = hashlib.sha256()
    h.update(cid.encode() + b'\0' + f.encode() + b'\0')
    h.update(open(os.path.join(root, f), 'rb').read())
    return h.hexdigest()


def run_one(root, cp, f):
    """(exit status, output lines) of checkpatch on one file"""
    r = subprocess.run(['perl', cp, '--root=' + root] + OPTIONS + [f], cwd=root, capture_output=True, text=True)
    return r.returncode, [ln for ln in r.stdout.split('\n') + r.stderr.split('\n')
                          if ln.strip() and not FIND_RE.match(ln)]


def entry_path(store, key):
    return os.path.join(store, 'checkpatch', key[:2], key + '.json')


def read_entry(store, key, f):
    try:
        e = json.load(open(entry_path(store, key)))
    except (OSError, ValueError):
        return None
    if e.get('format') != CACHE_FORMAT or e.get('key') != key or e.get('file') != f \
            or not isinstance(e.get('lines'), list):
        return None
    return e['lines']


def write_entry(store, key, f, lines):
    p = entry_path(store, key)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(p), prefix='.tmp-')
    with os.fdopen(fd, 'w') as fh:
        json.dump({'format': CACHE_FORMAT, 'key': key, 'file': f, 'lines': lines}, fh, indent=1, sort_keys=True)
    os.replace(tmp, p)


def check(root, cp, f, mode, store, cid):
    """(output lines, bad exit status, 'hit' | 'run', cache message or None) for one file"""
    key = file_key(cid, root, f) if mode != 'off' else None
    if mode == 'on':
        lines = read_entry(store, key, f)
        if lines is not None:
            return lines, False, 'hit', None
    rc, lines = run_one(root, cp, f)
    bad = rc not in (0, 1)
    msg = None
    # only a complete result of this file alone is kept: every line a finding of this file
    if mode != 'off' and not bad and all(m and m.group('file') == f for m in map(LINE_RE.match, lines)):
        old = read_entry(store, key, f) if mode == 'force' else None
        if old is not None and old != lines:
            msg = ('CHECKPATCH-CACHE %s: a fresh run differs from cache entry %s (%d lines, the entry has %d); '
                   'entry replaced' % (f, key[:12], len(lines), len(old)))
        if old is None or old != lines:
            write_entry(store, key, f, lines)
    return lines, bad, 'run', msg


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    root = os.path.abspath(argv[1])
    files = argv[2:]
    cp_dir = os.path.join(root, 'tools', 'third_party', 'checkpatch')
    cp = os.path.join(cp_dir, 'checkpatch.pl')
    rules = load_filter(os.path.join(root, 'tools', 'style', 'checkpatch.filter'))
    mode = os.environ.get('SILMA_CACHE_MODE', 'off')
    store = os.environ.get('SILMA_CACHE_DIR', '')
    if mode not in ('on', 'force') or not store or os.path.isdir(os.path.join(root, 'include')):
        mode = 'off'
    cid = checker_id(root, cp_dir) if mode != 'off' else None
    try:
        jobs = max(1, int(os.environ.get('SILMA_JOBS', '') or os.cpu_count() or 1))
    except ValueError:
        jobs = 1
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        results = list(pool.map(lambda f: check(root, cp, f, mode, store, cid), files))
    src = {}
    kept, dropped, other = [], 0, []
    bad_rc = False
    hits = 0
    for lines, bad, how, msg in results:
        bad_rc = bad_rc or bad
        hits += how == 'hit'
        if msg:
            other.append(msg)
        for ln in lines:
            m = LINE_RE.match(ln)
            if not m:
                other.append(ln)
                continue
            f, n = m.group('file'), int(m.group('line'))
            if f not in src:
                text = open(os.path.join(root, f), errors='surrogateescape').read()
                src[f] = (text.split('\n'), asm_lines(text))
            lines_, asm = src[f]
            if n in asm:
                dropped += 1
                continue
            hit = False
            for typ, mre, sre, nxt, _ in rules:
                if typ != m.group('type') or not mre.search(m.group('msg')):
                    continue
                k = n if nxt else n - 1
                if 0 <= k < len(lines_) and sre.search(lines_[k]):
                    hit = True
                    break
            if hit:
                dropped += 1
            else:
                kept.append(ln)
    for ln in kept + other:
        print(ln)
    if mode != 'off':
        print('# checkpatch cache: mode %s, %d from the cache, %d run' % (mode, hits, len(files) - hits))
    print('# checkpatch: %d files, %d findings, %d dropped (inline assembler, tools/style/checkpatch.filter)%s' % (
        len(files), len(kept), dropped, ', %d other lines' % len(other) if other else ''))
    return 1 if kept or other or bad_rc else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
