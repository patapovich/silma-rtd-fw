#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_build_cache.py SDCC_BIN   (make cache-test)

The object cache (tools/build_cache/sdcc_cache.py) against the real compiler, in a scratch tree with its own store:
  1  first compile: miss; the same compile again: hit, outputs byte-identical to the compiled ones
  2  a comment edited in an included header (preprocessed text unchanged): miss, and the new .asm holds the edit
     (SDCC copies source lines into the listing, so the key must cover the files, not only the preprocessed text)
  3  a define changed on the command line: miss
  4  a copy of the tree in another directory: hit (outputs do not depend on the tree's place)
  5  a damaged cache entry: detected, compiled again, outputs correct
  6  --mode force: compiles, compares with the entry (equal), no lookup
  7  --mode force with an entry whose stored listing was changed: exit 3 (MISMATCH), entry replaced
  8  the build reuse tree id: equal for two copies, different after an edit
  9  a compiler that exits 0 with an empty or a cut object (a full disk): an error, no object, nothing stored
Exit 1 on any failure."""
import json, os, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, '..', '..', 'tools', 'build_cache')
sys.path.insert(0, TOOLS)
import common as C

SRC = '''#include "hdr.h"
unsigned char XVAL;
void f(void)
{
    XVAL = HVAL;     /* a line the listing copies */
}
'''
HDR = '''/* header comment one */
#define HVAL 0x12u
'''
fails = 0


def check(cond, what):
    global fails
    print('  %-5s %s' % ('ok' if cond else 'FAIL', what))
    if not cond:
        fails += 1


def run(tree, store, mode='on', defs='-DX=1', extra=()):
    cmd = [sys.executable, os.path.join(TOOLS, 'sdcc_cache.py'), '--store', store, '--mode', mode,
           '--ast', 'out/m.ast', '--record', 'out/m.json', *extra, '--',
           os.path.join(SDCC, 'sdcc'), '-c', '-mmcs51', '--model-large', '--fverbose-asm', '-I.', defs,
           '--dump-ast', '-o', 'out/m.rel', 'm.c']
    p = subprocess.run(cmd, cwd=tree, capture_output=True, text=True)
    rec = json.load(open(os.path.join(tree, 'out', 'm.json'))) if os.path.exists(os.path.join(tree, 'out', 'm.json')) else {}
    return p.returncode, rec.get('result'), p.stdout + p.stderr


def outs(tree):
    return {e: open(os.path.join(tree, 'out', 'm.' + e), 'rb').read() for e in ('rel', 'asm', 'lst', 'sym')}


def main():
    global SDCC
    if len(sys.argv) < 2 or not os.path.exists(os.path.join(sys.argv[1], 'sdcc')):
        print('usage: test_build_cache.py SDCC_BIN')
        return 1
    SDCC = sys.argv[1]
    w = tempfile.mkdtemp(prefix='silma-cache-test-')
    try:
        t1, t2, store = os.path.join(w, 't1'), os.path.join(w, 't2'), os.path.join(w, 'store')
        os.makedirs(os.path.join(t1, 'out'))
        open(os.path.join(t1, 'm.c'), 'w').write(SRC)
        open(os.path.join(t1, 'hdr.h'), 'w').write(HDR)
        print('build cache test')
        rc, r, _ = run(t1, store)
        first = outs(t1)
        check(rc == 0 and r == 'miss', '1 first compile is a miss')
        rc, r, _ = run(t1, store)
        check(rc == 0 and r == 'hit' and outs(t1) == first, '1 second compile is a hit with the same bytes')
        open(os.path.join(t1, 'hdr.h'), 'w').write(HDR.replace('one', 'two'))
        rc, r, _ = run(t1, store)
        check(rc == 0 and r == 'miss', '2 comment edit in a header: miss')
        open(os.path.join(t1, 'm.c'), 'w').write(SRC.replace('a line the listing copies', 'an edited comment'))
        rc, r, _ = run(t1, store)
        check(rc == 0 and r == 'miss' and b'an edited comment' in outs(t1)['asm'],
              '2 comment edit in the source: miss, the listing holds the new comment')
        rc, r, _ = run(t1, store, defs='-DX=2')
        check(rc == 0 and r == 'miss', '3 another define: miss')
        rc, r, _ = run(t1, store)
        ref = outs(t1)
        shutil.copytree(t1, t2)
        shutil.rmtree(os.path.join(t2, 'out'))
        os.makedirs(os.path.join(t2, 'out'))
        rc, r, _ = run(t2, store)
        check(rc == 0 and r == 'hit' and outs(t2) == ref, '4 a copy of the tree elsewhere: hit, same bytes')
        key = json.load(open(os.path.join(t1, 'out', 'm.json')))['key']
        ent = os.path.join(store, 'obj', key[:2], key)
        with open(os.path.join(ent, 'asm'), 'ab') as fh:
            fh.write(b'; damage\n')
        rc, r, txt = run(t1, store)
        check(rc == 0 and r == 'miss' and outs(t1) == ref and 'damaged' in txt, '5 damaged entry: detected, compiled again')
        rc, r, _ = run(t1, store, mode='force')
        rec = json.load(open(os.path.join(t1, 'out', 'm.json')))
        check(rc == 0 and r == 'force' and rec.get('compared') == 'equal' and outs(t1) == ref,
              '6 force: compiled, equal to the entry')
        meta_p = os.path.join(ent, 'meta.json')
        meta = json.load(open(meta_p))
        lst = open(os.path.join(ent, 'lst'), 'rb').read() + b'; changed\n'
        open(os.path.join(ent, 'lst'), 'wb').write(lst)
        meta['files']['lst'] = C.sha256_bytes(lst)          # a consistent but wrong entry
        json.dump(meta, open(meta_p, 'w'))
        rc, r, txt = run(t1, store, mode='force')
        check(rc == 3 and 'MISMATCH' in txt and open(os.path.join(ent, 'lst'), 'rb').read() == ref['lst'],
              '7 force against a wrong entry: MISMATCH (exit 3), entry replaced')
        s1, s2 = os.path.join(w, 's1'), os.path.join(w, 's2')
        for d in (s1, s2):
            os.makedirs(os.path.join(d, 'build', 'x'))
            shutil.copy(os.path.join(t1, 'm.c'), d)
            shutil.copy(os.path.join(t1, 'hdr.h'), d)
        open(os.path.join(s2, 'build', 'x', 'y'), 'w').write('build outputs are not part of the tree')
        check(C.git_tree_id(s1) == C.git_tree_id(s2), '8 tree id: two copies equal (build/ left out)')
        open(os.path.join(s2, 'hdr.h'), 'a').write('\n')
        check(C.git_tree_id(s1) != C.git_tree_id(s2), '8 tree id: differs after an edit')
        real, SDCC = SDCC, os.path.join(w, 'bin')
        os.makedirs(SDCC)
        for size in (0, 40):
            with open(os.path.join(SDCC, 'sdcc'), 'w') as fh:
                fh.write('#!/bin/sh\n"%s/sdcc" "$@" || exit\n' % os.path.abspath(real) +
                         'case " $* " in *" -c "*) truncate -s %d out/m.rel ;; esac\n' % size)
            os.chmod(os.path.join(SDCC, 'sdcc'), 0o755)
            for mode in ('on', 'force', 'off'):
                new = os.path.join(w, 'store9')
                rc, r, txt = run(t1, new, mode=mode, extra=['--toolchain-id', 'cut'])
                kept = [x for x in (os.path.join(t1, 'out', 'm.rel'), os.path.join(new, 'obj')) if os.path.exists(x)]
                check(rc == 1 and 'cut short (rel)' in txt and not kept,
                      '9 object of %d bytes, --mode %s: refused' % (size, mode))
    finally:
        shutil.rmtree(w, ignore_errors=True)
    print('build cache test: %s' % ('passed' if not fails else '%d failed' % fails))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
