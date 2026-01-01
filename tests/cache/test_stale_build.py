#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_stale_build.py SDCC_BIN [OTHER_SDCC_BIN]   (make cache-test)

Plain 'make' must never give or store a build that differs from a build from scratch. Each case works in its own
copy of this tree with its own store, makes the release variant the way that once went wrong, and compares every
file of build/<variant>/ with a reference: the same tree, an empty build directory, no object cache, no stored
build, one job (SILMA_CACHE=0 SILMA_REUSE=0 make -j1). The image is the one without the USB-C input and the updater
(PARTS=-usb-c LAYOUT=l0), the smallest the board has. astc/, cache/, .reuse-key and gates/time.tsv are left out
(they record how the build was made and how long it took), typed ASTs are compared without their heap addresses. The
style gate is off (SILMA_STYLE_GATE=0): it changes no image, takes most of a build without a cache, and its caches
have tests of their own (test_checkpatch_cache.py, tests/host/test_check_cache.py).

  flags      compiler flags given on the make command line (the Makefile's own CFLAGS line and --noinvariant: other
             code in many modules, no area larger by more than a few bytes, no gate against it), in the directory of
             a default build and in an empty one; then the default build again from the store
  toolchain  another SDCC installation chosen with SDCC_BIN in the directory of a build, then in an empty one.
             OTHER_SDCC_BIN when given, else a copy of SDCC_BIN's installation with a changed header
  header     a header of the SDCC installation changed in place (a copy of the installation), in the directory of
             a build made before the change, then in an empty one
  buildid    one C module edited (kernel/sched.c), in the directory of a build: the boot record module must get
             the new build id; then an empty directory (the stored build)
Every case also checks that its reference differs from the build before the change (the change is one that
shows). The cases run side by side (STALE_JOBS=N: N at a time), each in its own directory that is removed when the
case ends. STALE_CASES=flags,buildid runs only those (a build host short of disk: 'header', and 'toolchain' without
OTHER_SDCC_BIN, copy the SDCC installation). STALE_KEEP=DIR keeps the trees and the make logs. Exit 1 on any
failure."""
import concurrent.futures, hashlib, os, re, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'build_cache'))
import common as C

VARIANT = 'pcb800869'
SKIP_DIRS = ('astc' + os.sep, 'cache' + os.sep)
SKIP = ('.reuse-key', os.path.join('gates', 'time.tsv'))


def other_flags():
    """the Makefile's own CFLAGS, as written there, with --noinvariant: the make command line argument"""
    with open(os.path.join(ROOT, 'Makefile')) as fh:
        text = fh.read().replace('\\\n', ' ')
    found = re.findall(r'^CFLAGS *:?= *(.*)$', text, re.M)
    if len(found) != 1:
        raise RuntimeError('the Makefile has %d CFLAGS lines, not one' % len(found))
    return 'CFLAGS=' + found[0] + ' --noinvariant'


class Case:
    def __init__(self, work, name):
        self.name, self.dir = name, os.path.join(work, name)
        self.tree, self.store = os.path.join(self.dir, 't'), os.path.join(self.dir, 'store')
        self.lines, self.fails, self.n = [], 0, 0
        os.makedirs(self.store)
        shutil.copytree(ROOT, self.tree, symlinks=True,
                        ignore=lambda d, ns: [n for n in ns if n in ('__pycache__', 'worktrees') or n.endswith('.pyc') or
                                              (d == ROOT and n in ('build', '.git'))])

    def make(self, *args, ref=False, clean=False):
        """one make run; (rc, output). REF: the from-scratch reference build"""
        if clean or ref:
            shutil.rmtree(os.path.join(self.tree, 'build'), ignore_errors=True)
        env = {k: v for k, v in os.environ.items()
               if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL') and not k.startswith(C.CFG_PREFIX)}
        env['SILMA_CACHE_DIR'] = self.store
        env.pop('SILMA_CACHE', None)
        env.pop('SILMA_REUSE', None)
        env['SILMA_STYLE_GATE'] = '0'
        cmd = ['make', 'PARTS=-usb-c', 'LAYOUT=l0', 'SDCC_BIN=' + self.sdcc] + list(args)
        if ref:
            env.update(SILMA_CACHE='0', SILMA_REUSE='0')
            cmd.insert(1, '-j1')
        p = subprocess.run(cmd, cwd=self.tree, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.n += 1
        with open(os.path.join(self.dir, 'make%02d%s.log' % (self.n, '_ref' if ref else '')), 'w') as fh:
            fh.write(' '.join(cmd) + '\n' + p.stdout)
        if p.returncode:
            why = [ln.strip() for ln in p.stdout.splitlines() if re.search(r'\berror\b|\*\*\*| FAIL ', ln, re.I)]
            self.lines.append('        %s: make run %d ended with %d: %s' % (self.name, self.n, p.returncode,
                                                                            ' | '.join(w[:160] for w in why[:3]) or '?'))
        return p.returncode, p.stdout

    def manifest(self):
        b = os.path.join(self.tree, 'build', VARIANT)
        res = {}
        for d, ds, fs in os.walk(b):
            for n in fs:
                p = os.path.join(d, n)
                rel = os.path.relpath(p, b)
                if rel.startswith(SKIP_DIRS) or rel in SKIP:
                    continue
                data = open(p, 'rb').read()
                res[rel] = hashlib.sha256(C.ast_norm(data) if n.endswith('.ast') else data).hexdigest()
        return res

    def check(self, cond, what):
        self.lines.append('  %-5s %s: %s' % ('ok' if cond else 'FAIL', self.name, what))
        if not cond:
            self.fails += 1

    def same(self, got, ref, what):
        diff = sorted(k for k in set(got) | set(ref) if got.get(k) != ref.get(k))
        self.check(bool(ref) and not diff, what + (' (differs in %d files: %s)' % (len(diff), ' '.join(diff[:6]))
                                                   if diff else ''))

    def edit(self, rel, text):
        with open(os.path.join(self.tree, rel), 'a') as fh:
            fh.write(text)


def sdcc_copy(case, sdcc):
    """a copy of the SDCC installation of SDCC (bin/..) in the case's directory; its bin directory"""
    top = os.path.dirname(os.path.abspath(sdcc))
    dst = os.path.join(case.dir, 'sdcc')
    shutil.copytree(top, dst, symlinks=True)
    return os.path.join(dst, os.path.basename(os.path.abspath(sdcc)))


# a toolchain header change that changes the code of many modules and passes every gate: the same as --noinvariant
HDR_EDIT = '\n#pragma noinvariant\n'


def toolchain_header(sdcc_bin):
    return os.path.join(os.path.dirname(sdcc_bin), 'share', 'sdcc', 'include', 'stdint.h')


def case_flags(c, sdcc, other):
    c.sdcc = sdcc
    rc, _ = c.make()
    c.check(rc == 0, 'the default build passes')
    base = c.manifest()
    flags = other_flags()
    rc1, _ = c.make(flags)
    incr = c.manifest()
    rc2, out = c.make(flags, clean=True)
    clean = c.manifest()
    rc3, out3 = c.make(clean=True)
    back = c.manifest()
    rcr, _ = c.make(flags, ref=True)
    ref = c.manifest()
    c.check(rc == 0 and rc1 == 0 and rc2 == 0 and rc3 == 0 and rcr == 0, 'every build passes')
    c.check(ref != base, 'the reference with the other flags differs from the default build')
    c.same(incr, ref, 'CFLAGS on the command line, in the directory of the default build = reference')
    c.same(clean, ref, 'CFLAGS on the command line, empty directory = reference')
    c.check('restored' in out3, 'the default build comes back from the store')
    c.same(back, base, 'the default build again = the first default build')


def case_toolchain(c, sdcc, other):
    c.sdcc = sdcc
    if not other:
        other = sdcc_copy(c, sdcc)
        with open(toolchain_header(other), 'a') as fh:
            fh.write(HDR_EDIT)
    rc, _ = c.make()
    base = c.manifest()
    c.sdcc = other
    rc1, _ = c.make()
    incr = c.manifest()
    rc2, _ = c.make(clean=True)
    clean = c.manifest()
    rcr, _ = c.make(ref=True)
    ref = c.manifest()
    c.check(rc == 0 and rc1 == 0 and rc2 == 0 and rcr == 0, 'every build passes')
    c.check(ref != base, 'the reference of the other toolchain differs from the first build')
    c.same(incr, ref, 'SDCC_BIN changed, in the directory of the first build = reference')
    c.same(clean, ref, 'SDCC_BIN changed, empty directory = reference')


def case_header(c, sdcc, other):
    c.sdcc = sdcc_copy(c, sdcc)
    rc, _ = c.make()
    base = c.manifest()
    with open(toolchain_header(c.sdcc), 'a') as fh:
        fh.write(HDR_EDIT)
    rc1, _ = c.make()
    incr = c.manifest()
    rc2, _ = c.make(clean=True)
    clean = c.manifest()
    rcr, _ = c.make(ref=True)
    ref = c.manifest()
    c.check(rc == 0 and rc1 == 0 and rc2 == 0 and rcr == 0, 'every build passes')
    c.check(ref != base, 'the reference with the changed header differs from the first build')
    c.same(incr, ref, 'toolchain header changed in place, in the directory of the first build = reference')
    c.same(clean, ref, 'toolchain header changed in place, empty directory = reference')


def case_buildid(c, sdcc, other):
    c.sdcc = sdcc
    rc, _ = c.make()
    base = c.manifest()
    c.edit('kernel/sched.c', '\n/* stale-build test: one more comment */\n')
    rc1, out = c.make()
    incr = c.manifest()
    rc2, _ = c.make(clean=True)
    clean = c.manifest()
    rcr, _ = c.make(ref=True)
    ref = c.manifest()
    c.check(rc == 0 and rc1 == 0 and rc2 == 0 and rcr == 0, 'every build passes')
    rel = os.path.join('obj', 'kernel_bootrec.rel')
    c.check(ref.get(rel) != base.get(rel), 'the reference boot record module differs from the first build (build id)')
    c.same(incr, ref, 'one module edited, in the directory of the first build = reference')
    c.same(clean, ref, 'one module edited, empty directory = reference')


CASES = (('flags', case_flags), ('toolchain', case_toolchain), ('header', case_header), ('buildid', case_buildid))


def run(work, name, fn, sdcc, other):
    c = Case(work, name)
    try:
        fn(c, sdcc, other)
    except Exception as e:                                   # a case that cannot run has failed
        c.check(False, 'stopped: %r' % e)
    if not os.environ.get('STALE_KEEP'):
        shutil.rmtree(c.dir, ignore_errors=True)
    return c


def main():
    if len(sys.argv) < 2 or not os.path.exists(os.path.join(sys.argv[1], 'sdcc')):
        print('usage: test_stale_build.py SDCC_BIN [OTHER_SDCC_BIN]')
        return 1
    sdcc = os.path.abspath(sys.argv[1])
    other = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 and sys.argv[2] else None
    keep = os.environ.get('STALE_KEEP')
    if keep:
        os.makedirs(keep, exist_ok=True)
    work = tempfile.mkdtemp(prefix='silma-stale-test-', dir=keep or None)
    fails = 0
    want = [n for n in os.environ.get('STALE_CASES', '').split(',') if n]
    unknown = [n for n in want if n not in dict(CASES)]
    if unknown:
        print('test_stale_build.py: unknown case in STALE_CASES: %s' % ' '.join(unknown))
        return 1
    cases = [(n, f) for n, f in CASES if not want or n in want]
    jobs = max(1, int(os.environ.get('STALE_JOBS') or len(cases)))
    print('stale build test (cases %s, %d at a time, several builds each)' % (' '.join(n for n, _ in cases), jobs),
          flush=True)
    if len(cases) < len(CASES):
        print('  NOTE  not run: %s' % ' '.join(n for n, _ in CASES if (n, _) not in cases), flush=True)
    try:
        with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
            futs = [ex.submit(run, work, n, f, sdcc, other) for n, f in cases]
            for f in futs:
                c = f.result()
                print('\n'.join(c.lines), flush=True)
                fails += c.fails
    finally:
        if not keep:
            shutil.rmtree(work, ignore_errors=True)
    print('stale build test: %s' % ('passed' if not fails else '%d failed' % fails))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
