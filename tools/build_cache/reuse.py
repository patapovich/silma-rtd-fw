#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""reuse.py key|prepare|restore|save|tree-id|clean --root DIR --build build/VARIANT --toolchain-id ID [--store DIR]
                 [--var NAME=VALUE]... [--key KEY] [--keep N]

Whole-build reuse (tools/build_cache/README.md): a firmware build of a source tree that was built before with the
same toolchain and the same variant is taken from the store instead of being built again (an implementer's and a
verifier's builds of the same commit). Used by the Makefile's 'firmware' goal; 'make FORCE_FULL=1' never restores.

Key = SHA-256 over
  - the source tree id: the git tree-object id of the working files (common.git_tree_id: build/, .git/,
    __pycache__/ left out), = 'git rev-parse HEAD^{tree}' for a clean checkout or a 'git archive' extract;
  - the build configuration, which is everything else that decides what a build holds:
    - whether the tree is a git work tree (the Makefile and the clean-room gate list files with git then);
    - the toolchain id (toolchain.py), the Python that runs the gates (sys.version and the SHA-256 of its
      executable), the style gate's host tools (the SHA-256 of each executable);
    - the make variables given with --var (board, variant switches, SDCC_BIN, make version) and the effective
      make variables the Makefile exports as SILMA_CFG_* (the compiler and linker flags as the commands get them,
      the module lists, the image layout, and every variable given on the make command line);
    - the environment that changes what the compiler or the gates read or print: SILMA_CLEANROOM_INDEX (the
      SHA-256 of its index files), locale, SDCC and gate variables (common.BUILD_ENV_KEYS).

key       print the key (stdout)
prepare   make build/VARIANT fit for an incremental build (the Makefile's stamp rule, before anything is built
          there): when the directory was built with another build configuration (build/VARIANT/.config differs),
          remove it, so that nothing made with other flags or another toolchain stays; then write .config, and
          .tree (the source tree id) when it changed. Every C module depends on .tree: after any change of the
          tree each module goes through the object cache, whose key decides what is compiled
restore   restore build/VARIANT from the stored build of --key: exit 0 when restored, 1 when there is none
save      store build/VARIANT (after a successful build) when the key, computed again, still equals --key
tree-id   print the source tree id
clean     empty the store (make cache-clean): its own subdirectories only, and only with its cache tag
build/VARIANT/.reuse-key holds the key of the successful build the directory holds (written by save and restore,
removed by the Makefile before any other build)."""
import hashlib, json, os, shutil, sys, tarfile, tempfile, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C


COMMANDS = ('key', 'prepare', 'restore', 'save', 'tree-id', 'clean')


def opts(argv):
    """(command, options): the command word anywhere, every option with one value"""
    o = {'--var': []}
    cmd = None
    i = 0
    while i < len(argv):
        k = argv[i]
        if k in COMMANDS and cmd is None:
            cmd = k
            i += 1
            continue
        if not k.startswith('--') or i + 1 >= len(argv):
            raise SystemExit('reuse.py: unexpected argument %r' % k)
        if k == '--var':
            o['--var'].append(argv[i + 1])
        else:
            o[k] = argv[i + 1]
        i += 2
    return cmd, o


def index_hash():
    idx = os.environ.get('SILMA_CLEANROOM_INDEX')
    if not idx:
        return None
    res = {'dir': idx}
    for n in ('identifiers.txt', 'ngrams6.txt'):
        p = os.path.join(idx, n)
        res[n] = C.sha256_file(p) if os.path.isfile(p) else None
    return res


def describe(o):
    root = o['--root']
    exe = os.path.realpath(sys.executable)
    return {
        'format': C.BUILD_FORMAT, 'kind': 'build',
        'tree': C.git_tree_id(root), 'git_mode': C.git_mode(root),
        'toolchain': o['--toolchain-id'],
        'python': {'version': sys.version, 'exe': C.sha256_file(exe)},
        'host_tools': C.host_tools(),
        'vars': sorted(o['--var']), 'cfg': C.cfg_vars(),
        'build_dir': os.path.relpath(os.path.join(root, o['--build']), root),
        'env': C.env_subset(C.BUILD_ENV_KEYS), 'cleanroom_index': index_hash(),
    }


def write_if_changed(path, text):
    try:
        if open(path).read() == text:
            return False
    except OSError:
        pass
    tmp = path + '.tmp%d' % os.getpid()
    with open(tmp, 'w') as fh:
        fh.write(text)
    os.replace(tmp, path)
    return True


def prepare(o):
    desc = describe(o)
    tree = desc.pop('tree')
    cfg = json.dumps(desc, indent=1, sort_keys=True) + '\n'
    b = os.path.join(o['--root'], o['--build'])
    rel = os.path.relpath(os.path.realpath(b), os.path.realpath(o['--root'])).split(os.sep)
    if len(rel) != 2 or rel[0] != 'build' or rel[1] in ('.', '..'):
        raise SystemExit('reuse.py prepare: --build must be build/VARIANT inside --root, not %r' % o['--build'])
    cfg_p = os.path.join(b, '.config')
    try:
        old = open(cfg_p).read()
    except OSError:
        old = None
    if old != cfg and os.path.isdir(b) and os.listdir(b):
        print('reuse: %s was built with another build configuration (flags, toolchain, variables or environment)'
              ' or without a record of it: removed, building from the object cache' % o['--build'])
        shutil.rmtree(b)
    os.makedirs(b, exist_ok=True)
    write_if_changed(cfg_p, cfg)
    write_if_changed(os.path.join(b, '.tree'), tree + '\n')
    return 0


def key_of(desc):
    return C.sha256_bytes(C.canon(desc))


def restore(o, store):
    key = o['--key']
    ent = os.path.join(store, 'builds', key)
    meta_p = os.path.join(ent, 'meta.json')
    tar_p = os.path.join(ent, 'build.tar')
    if not (os.path.isfile(meta_p) and os.path.isfile(tar_p)):
        return 1
    try:
        meta = json.load(open(meta_p))
    except (OSError, ValueError):
        return 1
    if meta.get('key') != key or C.sha256_file(tar_p) != meta.get('tar_sha256'):
        C.log('reuse: stored build %s is damaged: removed' % key[:12])
        C.remove_entry(store, ent)
        return 1
    root, b = o['--root'], o['--build']
    dst = os.path.join(root, b)
    parent = os.path.dirname(dst)
    os.makedirs(parent, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix='.reuse-', dir=parent)
    try:
        with tarfile.open(tar_p) as tf:
            members = tf.getmembers()
            for m in members:
                if m.name.startswith('/') or '..' in m.name.split('/') or not (m.isfile() or m.isdir()):
                    raise SystemExit('reuse: unexpected member %r in %s' % (m.name, tar_p))
            tf.extractall(tmp)
        src = os.path.join(tmp, os.path.basename(dst))
        # file times: now, in the stored order (make sees the restored outputs as newer than the sources and as
        # up to date among themselves)
        files = sorted((m.mtime, m.name) for m in members if m.isfile())
        now = time.time_ns()
        n = len(files)
        for i, (_, name) in enumerate(files):
            t = now - (n - i) * 1000
            os.utime(os.path.join(tmp, name), ns=(t, t))
        if os.path.lexists(dst):
            shutil.rmtree(dst)
        os.rename(src, dst)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    C.touch_entry(ent)
    print('reuse: %s restored: the stored build of source tree %s (toolchain %s, built %s; every gate passed then).'
          % (b, meta['desc']['tree'], meta['desc']['toolchain'][:12], meta.get('created', '?')))
    print("reuse: nothing was compiled or gated in this run; 'make FORCE_FULL=1' builds from scratch.")
    return 0


def save(o, store):
    key = o['--key']
    desc = describe(o)
    if key_of(desc) != key:
        print('reuse: the source tree changed during the build: build not stored')
        return 0
    root, b = o['--root'], o['--build']
    src = os.path.join(root, b)
    with open(os.path.join(src, '.reuse-key'), 'w') as fh:
        fh.write(key + '\n')
    tmp = C.new_tmp(store)
    tar_p = os.path.join(tmp, 'build.tar')
    with tarfile.open(tar_p, 'w', format=tarfile.PAX_FORMAT) as tf:
        tf.add(src, arcname=os.path.basename(src))
    meta = {'key': key, 'desc': desc, 'tar_sha256': C.sha256_file(tar_p), 'created': C.now_iso()}
    with open(os.path.join(tmp, 'meta.json'), 'w') as fh:
        json.dump(meta, fh, indent=1, sort_keys=True)
    ent = os.path.join(store, 'builds', key)
    if os.path.isdir(ent):
        C.remove_entry(store, ent)
    C.publish(tmp, ent)
    prune(store, int(o.get('--keep', '32')))
    prune_objects(store)
    print('reuse: %s stored for source tree %s' % (b, desc['tree']))
    return 0


def prune(store, keep):
    d = os.path.join(store, 'builds')
    ents = []
    for n in os.listdir(d):
        p = os.path.join(d, n)
        try:
            ents.append((os.stat(p).st_mtime, p))
        except OSError:
            pass
    ents.sort(reverse=True)
    for _, p in ents[keep:]:
        C.remove_entry(store, p)


def prune_objects(store, max_age_days=30, max_entries=6000):
    """at most once an hour: object entries not used (hit or stored) for MAX_AGE_DAYS go, and the oldest beyond
    MAX_ENTRIES"""
    stamp = os.path.join(store, 'tmp', 'last-prune')
    try:
        if time.time() - os.stat(stamp).st_mtime < 3600:
            return
    except OSError:
        pass
    open(stamp, 'w').close()
    ents = []
    d = os.path.join(store, 'obj')
    for a in os.listdir(d):
        for k in os.listdir(os.path.join(d, a)):
            p = os.path.join(d, a, k)
            try:
                ents.append((os.stat(p).st_mtime, p))
            except OSError:
                pass
    ents.sort(reverse=True)
    old = time.time() - max_age_days * 86400
    for i, (t, p) in enumerate(ents):
        if i >= max_entries or t < old:
            C.remove_entry(store, p)


def clean(store):
    """empty the store: only its own parts (obj/, builds/, tmp/, toolchain/, checkpatch/, checks/, the tag), and only when the tag says it
    is a Silma build cache"""
    tag = os.path.join(store, 'CACHEDIR.TAG')
    try:
        ok = 'Silma build cache' in open(tag).read()
    except OSError:
        ok = False
    if not ok:
        print('cache-clean: %s holds no Silma cache tag: nothing removed' % store)
        return 0
    for d in ('obj', 'builds', 'tmp', 'toolchain', 'checkpatch', 'checks'):
        shutil.rmtree(os.path.join(store, d), ignore_errors=True)
    os.unlink(tag)
    try:
        os.rmdir(store)
    except OSError:
        pass
    print('cache-clean: %s emptied' % store)
    return 0


def main():
    cmd, o = opts(sys.argv[1:])
    if cmd is None:
        raise SystemExit(__doc__)
    store = o.get('--store') or C.default_store()
    if cmd == 'tree-id':
        print(C.git_tree_id(o['--root']))
        return 0
    if cmd == 'key':
        print(key_of(describe(o)))
        return 0
    if cmd == 'clean':
        return clean(store)
    if cmd == 'prepare':
        return prepare(o)
    C.ensure_store(store)
    if cmd == 'restore':
        return restore(o, store)
    if cmd == 'save':
        return save(o, store)
    raise SystemExit(__doc__)


if __name__ == '__main__':
    sys.exit(main())
