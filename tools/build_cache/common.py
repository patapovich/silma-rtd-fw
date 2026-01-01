# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Shared parts of the build cache (tools/build_cache/README.md).

Store layout (SILMA_CACHE_DIR, default $HOME/.cache/silma-build):
  CACHEDIR.TAG            marks the directory as a cache (backup tools skip it; 'make cache-clean' requires it)
  obj/KK/KEY/             one compiled C module: the compiler's outputs (rel, asm, lst, sym), the typed AST (ast),
                          the compiler's stderr (stderr) and meta.json (key inputs, SHA-256 of every file)
  builds/KEY/             one whole build directory (build.tar) of a source tree id + build configuration
  toolchain/SIG           toolchain id memo (common.toolchain_id)
  checkpatch/KK/KEY.json  checkpatch's findings of one C file (tools/style/run_checkpatch.py; about 1 KB each,
                          never pruned, emptied by 'make cache-clean')
  checks/KK/KEY.json      the output of a slow check that passed, by its real inputs (tools/build_cache/check_cache.py:
                          cppcheck of the style gate, the OSD page check; never pruned, emptied by 'make cache-clean');
                          checks/modules-*.json: the own modules of each traced Python check
  tmp/                    entries being written; an entry appears in obj/ or builds/ by one rename, complete
"""
import hashlib, json, os, re, shutil, subprocess, sys, tempfile, time

FORMAT = 'silma-build-cache-1'
TAG = ('Signature: 8a477f597d28d172789f06886806bc55\n'
       '# Silma build cache (tools/build_cache/README.md); safe to delete.\n')
# environment variables that can change what SDCC, sdcpp or the gates produce (locale: number formats, sort order)
ENV_KEYS = ('LANG', 'LC_ALL', 'LC_COLLATE', 'LC_CTYPE', 'LC_NUMERIC', 'SDCC_HOME', 'SDCC_INCLUDE', 'SDCC_LIB',
            'SDCC_LEAVE_SIGNALS', 'SDCCOPTS')
# whole builds (reuse.py): format of the build key, and the further environment variables the gates read
BUILD_FORMAT = 'silma-build-reuse-2'
BUILD_ENV_KEYS = ENV_KEYS + ('SILMA_STYLE_GATE', 'SILMA_AST_PREFIXES')
# the effective make variables of a build (the Makefile exports them): every variable of this prefix is part of the
# build key
CFG_PREFIX = 'SILMA_CFG_'
# host tools the style gate runs (toolchain.lock pins them): the SHA-256 of each executable is part of the build key
HOST_TOOLS = ('clang-format', 'cppcheck')


def default_store():
    return os.environ.get('SILMA_CACHE_DIR') or os.path.join(os.path.expanduser('~'), '.cache', 'silma-build')


def ensure_store(store):
    for d in ('obj', 'builds', 'tmp'):
        os.makedirs(os.path.join(store, d), exist_ok=True)
    tag = os.path.join(store, 'CACHEDIR.TAG')
    if not os.path.exists(tag):
        with open(tag, 'w') as fh:
            fh.write(TAG)


def sha256_bytes(b):
    return hashlib.sha256(b).hexdigest()


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as fh:
        for blk in iter(lambda: fh.read(1 << 20), b''):
            h.update(blk)
    return h.hexdigest()


def canon(obj):
    """canonical JSON bytes of a key description (sorted keys, no spaces)"""
    return json.dumps(obj, sort_keys=True, separators=(',', ':')).encode()


def env_subset(keys=ENV_KEYS):
    return {k: os.environ[k] for k in keys if k in os.environ}


def cfg_vars():
    """the effective make variables the Makefile exports for the build key (SILMA_CFG_*)"""
    return {k: v for k, v in os.environ.items() if k.startswith(CFG_PREFIX)}


def host_tools():
    res = {}
    for t in HOST_TOOLS:
        p = shutil.which(t)
        res[t] = sha256_file(os.path.realpath(p)) if p else None
    return res


# ---- toolchain identity

def toolchain_files(sdcc_bin):
    """every file of the SDCC installation that a compile, assemble or link of this project reads: the compiler
    driver, the preprocessor and its back end (libexec), the assembler, the linker, the headers and the mcs51
    libraries"""
    root = os.path.dirname(os.path.abspath(sdcc_bin))
    top = os.path.dirname(root)
    fs = [os.path.join(root, b) for b in ('sdcc', 'sdcpp', 'sdas8051', 'sdld')]
    for sub in ('libexec', os.path.join('share', 'sdcc', 'include'), os.path.join('share', 'sdcc', 'lib', 'mcs51-large')):
        d = os.path.join(top, sub)
        for r, ds, names in os.walk(d):
            ds.sort()
            for n in sorted(names):
                fs.append(os.path.join(r, n))
    return [f for f in fs if os.path.isfile(f)]


def toolchain_id(sdcc_bin, store=None, fresh=False):
    """SHA-256 over 'sdcc --version' and the contents of toolchain_files(); computed once per make run. With STORE,
    the result is kept in STORE/toolchain/ under the files' stat signature (path, size, inode, mtime and ctime in
    ns: any write or replacement of a file changes it) and read back from there while the files stay the same;
    FRESH hashes the files in any case (and renews the memo)"""
    exe = os.path.join(sdcc_bin, 'sdcc')
    memo = None
    if store:
        sig = hashlib.sha256()
        for f in [exe] + toolchain_files(exe):
            st = os.stat(f)
            sig.update(('%s %d %d %d %d\n' % (os.path.realpath(f), st.st_size, st.st_ino, st.st_mtime_ns,
                                              st.st_ctime_ns)).encode())
        memo = os.path.join(store, 'toolchain', sig.hexdigest())
        try:
            v = open(memo).read().strip()
            if not fresh and re.fullmatch(r'[0-9a-f]{64}', v):
                return v
        except OSError:
            pass
    ver = subprocess.run([exe, '--version'], capture_output=True).stdout
    h = hashlib.sha256(b'toolchain\0' + ver + b'\0')
    top = os.path.dirname(os.path.dirname(os.path.abspath(exe)))
    for f in toolchain_files(exe):
        h.update(os.path.relpath(f, top).encode() + b'\0' + sha256_file(f).encode() + b'\0')
    tid = h.hexdigest()
    if memo:
        os.makedirs(os.path.dirname(memo), exist_ok=True)
        tmp = memo + '.tmp%d' % os.getpid()
        with open(tmp, 'w') as fh:
            fh.write(tid + '\n')
        os.replace(tmp, memo)
    return tid


# ---- git-format tree id of the working files

def _git_blob(path, st):
    if os.path.islink(path):
        data = os.readlink(path).encode()
        mode = b'120000'
    else:
        with open(path, 'rb') as fh:
            data = fh.read()
        mode = b'100755' if st.st_mode & 0o100 else b'100644'
    return mode, hashlib.sha1(b'blob %d\0' % len(data) + data).digest()


def git_tree_id(root, top_exclude=('build', '.git')):
    """the id 'git write-tree' gives for the files under ROOT (top-level build/ and .git/, __pycache__/ and *.pyc
    left out): equal to 'git rev-parse HEAD^{tree}' for a clean checkout or a 'git archive' extract, computed
    without git (the build host has no .git). Files git would ignore are included when present: more files can
    only make a different id, never a false match."""
    def tree(d, top):
        ents = []
        for n in os.listdir(d):
            p = os.path.join(d, n)
            if top and n in top_exclude:
                continue
            if n == '__pycache__' or n.endswith('.pyc'):
                continue
            st = os.lstat(p)
            if os.path.isdir(p) and not os.path.islink(p):
                sub = tree(p, False)
                if sub is not None:
                    ents.append((n.encode() + b'/', b'40000', n.encode(), sub))
            else:
                mode, sha = _git_blob(p, st)
                ents.append((n.encode(), mode, n.encode(), sha))
        if not ents:
            return None
        ents.sort(key=lambda e: e[0])
        body = b''.join(m + b' ' + n + b'\0' + s for _, m, n, s in ents)
        return hashlib.sha1(b'tree %d\0' % len(body) + body).digest()
    t = tree(root, True)
    return t.hex() if t is not None else hashlib.sha1(b'tree 0\0').hexdigest()


def git_mode(root):
    """True when the tree is a git work tree (the Makefile and the clean-room gate then list files with git)"""
    try:
        subprocess.run(['git', '-C', root, 'rev-parse', '--is-inside-work-tree'], capture_output=True, check=True)
        return True
    except (OSError, subprocess.CalledProcessError):
        return False


# ---- atomic entries

def new_tmp(store):
    ensure_store(store)
    return tempfile.mkdtemp(prefix='e-', dir=os.path.join(store, 'tmp'))


def publish(tmp, final):
    """move a complete entry into place with one rename; False when another process was first (tmp removed)"""
    os.makedirs(os.path.dirname(final), exist_ok=True)
    try:
        os.rename(tmp, final)
        return True
    except OSError:
        shutil.rmtree(tmp, ignore_errors=True)
        return False


def remove_entry(store, final):
    """take an entry out of use (rename first, so that no reader sees it half removed)"""
    dead = os.path.join(store, 'tmp', 'dead-%d-%s' % (os.getpid(), os.path.basename(final)))
    try:
        os.rename(final, dead)
    except OSError:
        return
    shutil.rmtree(dead, ignore_errors=True)


def copy_atomic(src, dst):
    """copy SRC to DST through a temporary name in DST's directory (a reader never sees a partial file)"""
    d = os.path.dirname(dst) or '.'
    fd, tmp = tempfile.mkstemp(prefix='.' + os.path.basename(dst) + '.', dir=d)
    os.close(fd)
    shutil.copyfile(src, tmp)
    os.replace(tmp, dst)


def touch_entry(path):
    try:
        os.utime(path)
    except OSError:
        pass


# ---- typed AST dumps: node and symbol addresses differ from run to run (heap addresses printed by --dump-ast);
# every other byte is deterministic. Comparisons replace the addresses only.

_AST_ADDR = re.compile(rb'(\(|=|@ )0x[0-9a-f]+(?=[ )])')


def ast_norm(data):
    return _AST_ADDR.sub(rb'\1P', data)


def log(msg):
    sys.stderr.write(msg + '\n')
    sys.stderr.flush()


def now_iso():
    return time.strftime('%Y-%m-%dT%H:%M:%S%z')
