#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""verify.py --build build/VARIANT [--pct 10] [--seed N] [--all-modules]

'make cache-verify': recompiles a random PCT % (rounded up, at least one) of the modules that the last build of
build/VARIANT took from the object cache (records in build/VARIANT/cache/, written by sdcc_cache.py), with the
recorded command, into a scratch directory, and compares the fresh outputs with the ones the build used: .rel .asm
.lst .sym byte for byte, the --dump-ast output without its heap addresses (common.ast_norm). --all-modules draws
from every module (cache hits and fresh compiles); --pct 100 checks all of them. Exit 1 on any difference.
The seed is printed; --seed repeats a draw."""
import glob, json, math, os, random, shutil, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C
import sdcc_cache as S


def main():
    a = sys.argv[1:]
    opt = lambda k, d=None: a[a.index(k) + 1] if k in a else d
    b = opt('--build')
    if not b:
        raise SystemExit(__doc__)
    pct = float(opt('--pct', '10'))
    seed = opt('--seed')
    seed = int(seed) if seed not in (None, '') else int.from_bytes(os.urandom(4), 'big')
    recs = []
    for p in sorted(glob.glob(os.path.join(b, 'cache', '*.json'))):
        r = json.load(open(p))
        if r.get('rc') == 0 and (r.get('result') == 'hit' or '--all-modules' in a):
            recs.append(r)
    pool = 'modules' if '--all-modules' in a else 'cache hits'
    if not recs:
        print('cache-verify: %s: no %s recorded in the last build: nothing to verify' % (b, pool))
        return 0
    n = max(1, math.ceil(len(recs) * pct / 100.0))
    pick = random.Random(seed).sample(recs, min(n, len(recs)))
    print('cache-verify: %s: %d of %d %s (%g %%), seed %d' % (b, len(pick), len(recs), pool, pct, seed))
    bad = 0
    tmp = tempfile.mkdtemp(prefix='silma-cache-verify-')
    try:
        for r in sorted(pick, key=lambda r: r['source']):
            cmd = list(r['command'])
            o = cmd.index('-o')
            out = os.path.join(tmp, os.path.basename(cmd[o + 1]))
            cmd[o + 1] = out
            ast = os.path.join(tmp, 'module.ast') if r.get('ast') else None
            rc, err = S.compile_(cmd, ast)
            if rc != 0:
                print('  FAIL  %s: the compile failed (rc %d)' % (r['source'], rc))
                sys.stdout.write(err.decode('utf-8', 'replace'))
                bad += 1
                continue
            fresh = S.outputs(out, ast)
            diffs = []
            for k, p in r['outputs'].items():
                old = open(p, 'rb').read() if os.path.isfile(p) else None
                new = open(fresh[k], 'rb').read()
                if old is None or not S.same(k, new, old):
                    diffs.append(k)
            if diffs:
                bad += 1
                print('  FAIL  %s (%s): %s differ from the build\'s files' % (r['source'], r.get('result'),
                                                                           ' '.join(diffs)))
            else:
                print('  ok    %s (%s, key %s): %s equal' % (r['source'], r.get('result'), r.get('key', '?')[:12],
                                                          ' '.join(sorted(r['outputs']))))
            for f in os.listdir(tmp):
                os.unlink(os.path.join(tmp, f))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print('cache-verify: %d checked, %d differ' % (len(pick), bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
