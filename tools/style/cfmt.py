#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""The pinned clang-format (toolchain.lock) for tools/silma-format and the generators that emit C.

format_files({name: text}) returns the same files in the layout of .clang-format. The formatter is
  - a local clang-format of the pinned version: $SILMA_CLANG_FORMAT, 'git config silma.clangFormat', or clang-format /
    clang-format-19 on PATH; else
  - the one of a build host over ssh: $SILMA_FORMAT_HOST or 'git config silma.formatHost' (user@host). The files go to
    a scratch directory of their own under $SILMA_FORMAT_SCRATCH or 'git config silma.formatScratch' (default: the
    host's temporary directory), are formatted there and come back in the same call; the directory is removed before
    the call returns.
A formatter of another version is never used: its layout differs and the style gate would refuse the result.
"""
import functools
import io
import os
import re
import shlex
import subprocess
import tarfile
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
STYLE = os.path.join(ROOT, '.clang-format')


class NoFormatter(Exception):
    pass


@functools.lru_cache(None)
def pinned():
    """the clang-format version of toolchain.lock"""
    for ln in open(os.path.join(ROOT, 'toolchain.lock')):
        m = re.match(r'clang-format (\d+\.\d+\.\d+)\b', ln)
        if m:
            return m.group(1)
    raise NoFormatter('toolchain.lock names no clang-format version')


def git_config(key):
    if not os.path.exists(os.path.join(ROOT, '.git')):
        return None
    try:
        r = subprocess.run(['git', '-C', ROOT, 'config', '--get', key], capture_output=True, text=True)
    except OSError:
        return None
    return r.stdout.strip() or None


@functools.lru_cache(None)
def local_binary():
    """path of a local clang-format of the pinned version, or None"""
    want = 'version %s ' % pinned()
    for c in (os.environ.get('SILMA_CLANG_FORMAT'), git_config('silma.clangFormat'), 'clang-format',
              'clang-format-' + pinned().split('.')[0]):
        if not c:
            continue
        c = os.path.expanduser(c)
        try:
            r = subprocess.run([c, '--version'], capture_output=True, text=True)
        except OSError:
            continue
        if r.returncode == 0 and want in r.stdout.replace('\n', ' ') + ' ':
            return c
    return None


def remote_host():
    return os.environ.get('SILMA_FORMAT_HOST') or git_config('silma.formatHost')


def where():
    """one line: which formatter format_files() uses, or None"""
    b = local_binary()
    if b:
        return 'clang-format %s (%s)' % (pinned(), b)
    h = remote_host()
    if h:
        return 'clang-format %s on %s (ssh)' % (pinned(), h)
    return None


def _local(binary, files):
    with tempfile.TemporaryDirectory(prefix='silma-format-') as d:
        paths = []
        for n, txt in files.items():
            p = os.path.join(d, n)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'w', newline='') as fh:
                fh.write(txt)
            paths.append(p)
        r = subprocess.run([binary, '-i', '--style=file:' + STYLE] + paths, capture_output=True, text=True)
        if r.returncode:
            raise NoFormatter('clang-format failed: ' + r.stderr.strip())
        return {n: open(os.path.join(d, n), newline='').read() for n in files}


# runs on the build host: a directory of its own, removed on every exit path (absolute path from mktemp)
REMOTE = r'''set -eu
d=$(mktemp -d "%(scratch)s"/silma-format.XXXXXXXX)
trap 'rm -rf "$d"' EXIT
cd "$d"
tar xf -
clang-format --version | grep -q 'version %(ver)s' || { echo "clang-format on this host is not %(ver)s" >&2; exit 3; }
xargs -a .files clang-format -i --style=file:"$d/.clang-format" >&2
tar cf - -T .files
'''


def _remote(host, files):
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w') as tf:
        def add(name, data):
            ti = tarfile.TarInfo(name)
            ti.size = len(data)
            tf.addfile(ti, io.BytesIO(data))
        add('.clang-format', open(STYLE, 'rb').read())
        add('.files', ''.join(n + '\n' for n in files).encode())
        for n, txt in files.items():
            add(n, txt.encode())
    scratch = os.environ.get('SILMA_FORMAT_SCRATCH') or git_config('silma.formatScratch') or '${TMPDIR:-/tmp}'
    if not re.fullmatch(r'[\w./${}:-]+', scratch):
        raise NoFormatter('scratch directory not accepted: ' + scratch)
    script = REMOTE % {'scratch': scratch,
                       'ver': pinned().replace('.', r'\.')}
    r = subprocess.run(['ssh', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=10', host, 'bash -c ' + shlex.quote(script)],
                       input=buf.getvalue(), capture_output=True)
    if r.returncode:
        raise NoFormatter('clang-format on %s %s (exit %d): %s'
                          % (host, 'could not be reached' if r.returncode == 255 else 'failed', r.returncode,
                             r.stderr.decode(errors='replace').strip()))
    out = {}
    with tarfile.open(fileobj=io.BytesIO(r.stdout), mode='r') as tf:
        for ti in tf:
            if ti.name in files and ti.isfile():
                out[ti.name] = tf.extractfile(ti).read().decode()
    if set(out) != set(files):
        raise NoFormatter('clang-format on %s returned %d of %d files' % (host, len(out), len(files)))
    return out


def format_files(files):
    """{relative name: text} -> the same names in the layout of .clang-format (names: plain paths, no spaces)"""
    if not files:
        return {}
    bad = [n for n in files if not re.fullmatch(r'[\w./+-]+', n) or n.startswith(('/', '.')) or '..' in n]
    if bad:
        raise NoFormatter('file name not accepted: ' + ', '.join(bad))
    b = local_binary()
    if b:
        return _local(b, files)
    h = remote_host()
    if h:
        return _remote(h, files)
    raise NoFormatter(
        'no clang-format %s: install it (toolchain.lock), or name a binary (SILMA_CLANG_FORMAT, git config '
        'silma.clangFormat) or a build host that has it (SILMA_FORMAT_HOST, git config silma.formatHost user@host)'
        % pinned())


def squash(text):
    """a text without the formatter's freedom: whitespace, macro line continuations, comment reflow"""
    return re.sub(r'\s+', '', re.sub(r'\n[ \t]*\*(?!/)', ' ', text.replace('\\\n', '')))


def fresh(committed, generated):
    """is a committed file equal to what format_generated gave for it? Byte for byte where there is a formatter; on a
    computer without one (a person who only wants an image) the layout is left out of the compare."""
    return committed == generated or (where() is None and squash(committed) == squash(generated))


def format_generated(files, tool):
    """for the generators: {name: text} with the .c and .h members through the pinned formatter, so generated C is
    in the layout by construction. Without any formatter the text stays as generated, with a note (the style gate
    and the pre-commit hook still check the committed files)."""
    c = {n: t for n, t in files.items() if n.endswith(('.c', '.h'))}
    try:
        return dict(files, **format_files(c))
    except NoFormatter as e:
        import sys
        print('%s: generated C not formatted: %s' % (tool, e), file=sys.stderr)
        return files
