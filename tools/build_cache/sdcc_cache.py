#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""sdcc_cache.py [--store DIR] [--mode on|force|off] [--toolchain-id ID] [--ast FILE] [--record FILE]
                 -- SDCC -c FLAGS... -o OUT.rel SOURCE.c

Content-addressed cache of one SDCC module compile (the Makefile's C rule; tools/build_cache/README.md).

Key = SHA-256 over
  - the toolchain id (tools/build_cache/toolchain.py: 'sdcc --version' and the SDCC files a compile reads);
  - the compile command exactly as given: every flag (defines included), the output name and the source path;
  - the preprocessed source ('SDCC FLAGS -E SOURCE', the same flags without -c/-o/--dump-ast);
  - the SHA-256 of every file the preprocessed source names in a line marker: the source, every header, the
    generated headers (build/<variant>/gen) and SDCC's own headers. SDCC copies source lines, comments included,
    into the .asm (--fverbose-asm), which the preprocessed text does not hold;
  - the environment variables that change SDCC's behaviour or output (common.ENV_KEYS).
Hit: the stored outputs (OUT's .rel .asm .lst .sym, the --dump-ast output for --ast) are copied into place
(SHA-256 checked first) and the stored stderr is replayed. The .rst listings are the linker's output and are made
by every link. Miss: SDCC compiles; the outputs are stored.

--mode on     look up, compile on a miss, store (default)
--mode force  never look up: compile, compare with a stored entry of the same key when there is one (byte for
              byte; the AST without its heap addresses, common.ast_norm), replace it. A difference is an error
              (exit 3): it means a cache entry or the compiler is not what the key claims. 'make FORCE_FULL=1'
--mode off    compile only (SILMA_CACHE=0)
--ast FILE    SDCC's stdout (the --dump-ast output) goes to FILE
--record FILE what happened (key, hit or miss, the command), for 'make cache-verify' (tools/build_cache/verify.py)
"""
import json, os, re, subprocess, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C

OBJ_EXTS = ('rel', 'asm', 'lst', 'sym')
MARKER = re.compile(rb'^#(?:line)?\s*\d+\s+"((?:[^"\\]|\\.)*)"', re.M)


def parse(cmd):
    """(source, out.rel) of an 'SDCC -c FLAGS -o OUT SOURCE' command"""
    if '-c' not in cmd or '-o' not in cmd:
        raise SystemExit('sdcc_cache: the command must hold -c and -o OUT: %s' % ' '.join(cmd))
    out = cmd[cmd.index('-o') + 1]
    src = cmd[-1]
    if not src.endswith('.c') or not out.endswith('.rel'):
        raise SystemExit('sdcc_cache: expected "... -o NAME.rel SOURCE.c": %s' % ' '.join(cmd))
    return src, out


def pp_command(cmd):
    res, skip = [], False
    for i, a in enumerate(cmd):
        if skip:
            skip = False
            continue
        if a == '-o':
            skip = True
            continue
        if a in ('-c', '--dump-ast'):
            continue
        res.append(a)
    src = res.pop()
    return res + ['-E', src]


def marker_files(pp):
    names = set()
    for m in MARKER.finditer(pp):
        n = m.group(1).replace(b'\\"', b'"').replace(b'\\\\', b'\\').decode('utf-8', 'surrogateescape')
        if not n.startswith('<'):
            names.add(n)
    res = []
    for n in sorted(names):
        try:
            res.append([n, C.sha256_file(n)])
        except OSError:
            res.append([n, None])
    return res


def outputs(out_rel, ast):
    stem = out_rel[:-len('.rel')]
    o = {e: stem + '.' + e for e in OBJ_EXTS}
    if ast:
        o['ast'] = ast
    return o


def stem_files(out_rel):
    d = os.path.dirname(out_rel) or '.'
    base = os.path.basename(out_rel)[:-len('rel')]
    res = {}
    try:
        for n in os.listdir(d):
            if n.startswith(base):
                st = os.stat(os.path.join(d, n))
                res[n] = (st.st_mtime_ns, st.st_size, st.st_ino)
    except OSError:
        pass
    return res


def cut_outputs(out_rel):
    """the text outputs that are empty or end inside a line: SDCC exits 0 also when the disk was full"""
    res = []
    for e in OBJ_EXTS:
        try:
            with open(out_rel[:-len('rel')] + e, 'rb') as fh:
                if not fh.read().endswith(b'\n'):
                    res.append(e)
        except OSError:
            pass                                 # a missing one: main() names it and stores nothing
    return res


def compile_(cmd, ast):
    """run SDCC; stdout to the AST file (through a temporary name), stderr captured. (rc, stderr bytes)"""
    if ast:
        os.makedirs(os.path.dirname(ast) or '.', exist_ok=True)
        tmp = ast + '.tmp%d' % os.getpid()
        with open(tmp, 'wb') as fh:
            p = subprocess.run(cmd, stdout=fh, stderr=subprocess.PIPE)
        if p.returncode == 0:
            os.replace(tmp, ast)
        else:
            os.unlink(tmp)
    else:
        p = subprocess.run(cmd, stderr=subprocess.PIPE)
    out_rel = cmd[cmd.index('-o') + 1]
    cut = cut_outputs(out_rel) if p.returncode == 0 else []
    if cut:
        try:
            os.unlink(out_rel)                   # make must not take it for a finished object
        except OSError:
            pass
        return 1, p.stderr + ('sdcc_cache: %s: the compiler reported no error but its output is cut short (%s): is the '
                              'disk full?\n' % (cmd[-1], ' '.join(cut))).encode()
    return p.returncode, p.stderr


def same(kind, a, b):
    if kind == 'ast':
        return C.ast_norm(a) == C.ast_norm(b)
    return a == b


def write_record(path, rec):
    if not path:
        return
    os.makedirs(os.path.dirname(path) or '.', exist_ok=True)
    tmp = path + '.tmp%d' % os.getpid()
    with open(tmp, 'w') as fh:
        json.dump(rec, fh, indent=1, sort_keys=True)
        fh.write('\n')
    os.replace(tmp, path)


def entry_ok(ent, meta):
    for k, h in meta['files'].items():
        p = os.path.join(ent, k)
        if not os.path.isfile(p) or C.sha256_file(p) != h:
            return False
    return True


def main():
    a = sys.argv[1:]
    if '--' not in a:
        raise SystemExit(__doc__)
    i = a.index('--')
    opts, cmd = a[:i], a[i + 1:]
    o = {}
    j = 0
    while j < len(opts):
        o[opts[j]] = opts[j + 1]
        j += 2
    store = o.get('--store') or C.default_store()
    mode = o.get('--mode', 'on')
    ast = o.get('--ast')
    rec_p = o.get('--record')
    if mode not in ('on', 'force', 'off'):
        raise SystemExit('sdcc_cache: --mode on|force|off')
    src, out_rel = parse(cmd)
    outs = outputs(out_rel, ast)
    shown = ' '.join(cmd)
    rec = {'source': src, 'command': cmd, 'ast': ast, 'mode': mode, 'outputs': outs}

    if mode == 'off':
        print('%s   # cache off' % shown, flush=True)
        rc, err = compile_(cmd, ast)
        sys.stderr.buffer.write(err)
        rec.update(result='off', rc=rc)
        write_record(rec_p, rec)
        return rc

    tid = o.get('--toolchain-id') or C.toolchain_id(os.path.dirname(cmd[0]))
    pp = subprocess.run(pp_command(cmd), capture_output=True)
    if pp.returncode != 0:
        # let the compiler report the error itself
        print('%s   # cache: preprocessing failed' % shown, flush=True)
        rc, err = compile_(cmd, ast)
        sys.stderr.buffer.write(err)
        return rc or 1
    desc = {'format': C.FORMAT, 'kind': 'sdcc-c+ast' if ast else 'sdcc-c', 'toolchain': tid, 'command': cmd,
            'env': C.env_subset(), 'pp': C.sha256_bytes(pp.stdout), 'files': marker_files(pp.stdout)}
    key = C.sha256_bytes(C.canon(desc))
    ent = os.path.join(store, 'obj', key[:2], key)
    rec['key'] = key
    meta_p = os.path.join(ent, 'meta.json')

    if mode == 'on' and os.path.isfile(meta_p):
        try:
            meta = json.load(open(meta_p))
            good = meta.get('key') == key and entry_ok(ent, meta)
        except (OSError, ValueError, KeyError):
            good = False
        if good:
            for k, dst in outs.items():
                os.makedirs(os.path.dirname(dst) or '.', exist_ok=True)
                C.copy_atomic(os.path.join(ent, k), dst)
            print('%s   # cache hit %s' % (shown, key[:12]), flush=True)
            with open(os.path.join(ent, 'stderr'), 'rb') as fh:
                sys.stderr.buffer.write(fh.read())
            C.touch_entry(ent)
            rec.update(result='hit', rc=0)
            write_record(rec_p, rec)
            return 0
        C.log('sdcc_cache: entry %s is damaged (SHA-256 differs): removed, compiling' % key[:12])
        C.remove_entry(store, ent)

    print('%s   # cache %s %s' % (shown, 'miss' if mode == 'on' else 'force', key[:12]), flush=True)
    before = stem_files(out_rel)
    rc, err = compile_(cmd, ast)
    sys.stderr.buffer.write(err)
    if rc != 0:
        rec.update(result='error', rc=rc)
        write_record(rec_p, rec)
        return rc
    after = stem_files(out_rel)
    base = os.path.basename(out_rel)[:-len('rel')]
    expected = {base + e for e in OBJ_EXTS}
    d = os.path.dirname(out_rel) or '.'
    mine = {os.path.abspath(p) for p in (ast, rec_p) if p}
    extra = sorted(n for n, s in after.items() if n not in expected and before.get(n) != s
                   and os.path.abspath(os.path.join(d, n)) not in mine)
    missing = sorted(n for n in expected if n not in after)
    if extra or missing:
        C.log('sdcc_cache: %s: compiler outputs %s (missing %s): not stored' % (src, extra, missing))
        rec.update(result='unstored', rc=0)
        write_record(rec_p, rec)
        return 0

    fresh = {k: open(p, 'rb').read() for k, p in outs.items()}
    fresh['stderr'] = err
    status = 0
    if os.path.isfile(meta_p):           # force mode, or an entry that appeared meanwhile
        diffs = []
        for k, data in fresh.items():
            p = os.path.join(ent, k)
            old = open(p, 'rb').read() if os.path.isfile(p) else None
            if old is None or not same(k, data, old):
                diffs.append(k)
        if diffs and diffs != ['stderr']:
            C.log('sdcc_cache: MISMATCH %s: a fresh compile differs from cache entry %s in %s; entry replaced'
                  % (src, key[:12], ' '.join(diffs)))
            status = 3
        elif diffs:
            C.log('sdcc_cache: note: %s: compiler messages differ from entry %s' % (src, key[:12]))
        if mode == 'force':
            rec['compared'] = 'differs: ' + ' '.join(diffs) if diffs else 'equal'
        if status == 0 and mode == 'on':
            rec.update(result='miss', rc=0)
            write_record(rec_p, rec)
            return 0
        C.remove_entry(store, ent)
    tmp = C.new_tmp(store)
    files = {}
    for k, data in fresh.items():
        with open(os.path.join(tmp, k), 'wb') as fh:
            fh.write(data)
        files[k] = C.sha256_bytes(data)
    meta = {'key': key, 'desc': desc, 'files': files, 'created': C.now_iso(), 'source': src}
    with open(os.path.join(tmp, 'meta.json'), 'w') as fh:
        json.dump(meta, fh, indent=1, sort_keys=True)
    C.publish(tmp, ent)
    rec.update(result='miss' if mode == 'on' else 'force', rc=status)
    write_record(rec_p, rec)
    return status


if __name__ == '__main__':
    sys.exit(main())
