#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""board_files.py: the C and assembler files made for every board of the firmware, build/board/<board>/. Prints the names of the boards.

What a board is stands in its file hw/boards/<board>.conf and in the tables of spec/. The files an image is compiled from are made of
them by the generators of tools/ and lie in the build folder, never in the tree: pins, wiring, keys, menu, flash places, EDID, panel
profile. The files of the input variants of the menu are in dp/ and audio/ below. make calls this tool before it looks at its sources.
It makes the files when a file they could depend on has changed, or when one of them is not as it was made.
A file whose text stays is not written again, so make compiles nothing twice.

The files of a board with another panel than its own are tools/gen_pair.py's (build/pair/). Files under build/ are not put through
the formatter: they are the same bytes, and give the same build id, on a computer without it.

put() writes or checks the files of a generator:
  SILMA_MADE_DIR set (this tool does it)   those of the boards' folders, in that folder
  else                                     the others: those that stand in the tree, and those of a pair
  check                                    all of them against a fresh generation
"""
import concurrent.futures
import fcntl
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_board  # noqa: E402
import target  # noqa: E402
from style import cfmt  # noqa: E402

STATE = '.made'                 # in build/board/: the hash of what the files were made from, then the hash and name of each one
# what the generators read, and more: tests/host/test_board_files.py follows them
READS = ('budget.toml', 'toolchain.lock', '.clang-format', 'hw', 'spec', 'tools', 'lib', 'chip')
SKIP = ('tools/third_party', 'tools/gates', 'tools/flash')
KINDS = ('.py', '.conf', '.tsv', '.txt', '.md', '.hex', '.h', '.toml', '.lock', '.clang-format')


def in_tree(rel):
    """does a file with this path stand in the tree (else in a folder of the build, or a temporary one)?"""
    return not rel.startswith(('build/', '../'))


def put(tool, root, files, check, again=None):
    """files: {path from root: text}. again: the make target that writes those of the tree"""
    into = os.environ.get('SILMA_MADE_DIR')
    if not check:
        files = {rel: text for rel, text in files.items() if rel.startswith((into or target.MADE) + '/') == bool(into)}
    files = dict(files, **cfmt.format_generated({rel: text for rel, text in files.items() if in_tree(rel)}, tool))
    for rel, text in files.items():
        path = os.path.join(root, rel)
        if not check:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, 'w', encoding='utf-8') as f:
                f.write(text)
            continue
        old = None
        if os.path.exists(path):
            with open(path, encoding='utf-8') as f:
                old = f.read()
        if old != text and not (old is not None and in_tree(rel) and cfmt.fresh(old, text)):
            sys.exit('%s: %s differs from a fresh generation (%s)' % (tool, rel, 'make ' + again if in_tree(rel) else 'remove ' + target.MADE))
    return files


def sha(path):
    with open(path, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()


def reads(root):
    """every file the generators could read, from the root"""
    out = []
    for top in READS:
        at = os.path.join(root, top)
        if os.path.isfile(at):
            out.append(top)
        for dp, dirs, names in os.walk(at):
            dirs[:] = [x for x in dirs if x != '__pycache__' and os.path.relpath(os.path.join(dp, x), root) not in SKIP]
            out += [os.path.relpath(os.path.join(dp, n), root) for n in names if n.endswith(KINDS)]
    return sorted(out)


def key(root):
    h = hashlib.sha256()
    for rel in reads(root):
        h.update(('%s\n%s\n' % (rel, sha(os.path.join(root, rel)))).encode())
    return h.hexdigest()


def found(at):
    """the made files below a folder, from it"""
    return sorted(os.path.relpath(os.path.join(dp, n), at) for dp, dirs, names in os.walk(at) for n in names
                  if not os.path.relpath(os.path.join(dp, n), at).startswith('.'))


def state(at, made_from):
    return '\n'.join([made_from] + ['%s %s' % (sha(os.path.join(at, rel)), rel) for rel in found(at)]) + '\n'


def generators(root):
    """[(board, tool, its arguments)]; the first one makes what others read. An image other than a first one or a trial image needs
    a word for every input: the tables of the USB-C port are made for a board whose file says status = works"""
    boards, one = target.boards(root), target.first_board(root)
    out = [(one, 'gen_board.py')] + [(one, 'gen_%s.py' % t) for t in ('flash', 'audio_cfg', 'ir', 'keys', 'edid')]
    out += [(one, 'first_edid.py', '--full')]
    for b in boards:
        out += [(b, 'gen_panel.py'), (b, 'gen_consts.py', '--pair')]
        out += [] if target.facts(root, b).first_only else [(b, 'gen_dpcd.py'), (b, 'gen_pd_cfg.py')]
        out += [(b, 'gen_vga_edid.py')] if gen_board.vga_port(root, b) else []
    return out


def run(root, into, job):
    env = {k: v for k, v in os.environ.items() if k not in ('SILMA_PANEL', 'SILMA_PAIR_DIR')}
    r = subprocess.run([sys.executable, os.path.join(root, 'tools', job[1])] + list(job[2:]), cwd=root, text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=dict(env, SILMA_BOARD=job[0], SILMA_MADE_DIR=into))
    return r.stdout.strip() if r.returncode else ''


def make(root, at, made_from):
    fresh = tempfile.mkdtemp(prefix='.new.', dir=at)
    try:
        into, jobs = os.path.relpath(fresh, root), generators(root)
        wrong = [run(root, into, jobs[0])]
        if not wrong[0]:
            with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
                wrong = list(pool.map(lambda j: run(root, into, j), jobs[1:]))
        if any(wrong):
            sys.exit('\n'.join(dict.fromkeys(w for w in wrong if w)))
        new = found(fresh)
        for rel in found(at):
            if rel not in new:
                os.remove(os.path.join(at, rel))
        for rel in new:
            old = os.path.join(at, rel)
            if not os.path.exists(old) or sha(old) != sha(os.path.join(fresh, rel)):
                os.makedirs(os.path.dirname(old), exist_ok=True)
                os.replace(os.path.join(fresh, rel), old)
    finally:
        shutil.rmtree(fresh)
    with open(os.path.join(at, STATE), 'w', encoding='utf-8') as f:
        f.write(state(at, made_from))


def main(argv):
    if argv[1:]:
        print(__doc__)
        return 2
    at = os.path.join(ROOT, target.MADE)
    os.makedirs(at, exist_ok=True)
    with open(os.path.join(at, '.lock'), 'w', encoding='utf-8') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)        # two builds of one tree
        made_from = key(ROOT)
        try:
            with open(os.path.join(at, STATE), encoding='utf-8') as f:
                same = f.read() == state(at, made_from)
        except FileNotFoundError:
            same = False
        if not same:
            make(ROOT, at, made_from)
    print(' '.join(target.boards(ROOT)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
