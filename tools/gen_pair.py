#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_pair.py - the files made for a board with another panel than its own.

The files of the board's own pair (hw/tested.conf) are committed in board/<board>/ and a build only checks them. Another
pair has none in the tree: the Makefile calls this tool before it looks at its sources, with SILMA_BOARD, SILMA_PANEL and
SILMA_PAIR_DIR (a folder of the build). It runs the same generators: panel_profile.c, panel_policy.h and the EDID. A file
whose text did not change is not written again, so make compiles nothing twice.

  gen_pair.py            the files above
  gen_pair.py why        nothing is kept: exit 1 and one line with the reason when no image can be made for the pair (./silma check)
  gen_pair.py osd NAME   the menu's page stream (tools/gen_osd_page.py) of the input variant NAME (dp, audio; one = the menu
                         without a variant): prints `drawn` when the committed one is of the panel's size (the panel then shows
                         the same pages as the board's own panel), else the folder with the stream made for the panel. That takes
                         about half a minute, so a stream is kept until a file it could depend on changes"""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import edid_values  # noqa: E402
import osd_design  # noqa: E402
import osd_layout  # noqa: E402
import target  # noqa: E402


KEY = 'made_from'               # beside a stream: the hash of what it was made from
READS = ('budget.toml', 'toolchain.lock', '.clang-format', 'tools', 'tools/style', 'tools/silmalib', 'spec/osd', 'spec/keys',
         'spec/menu', 'spec/update')


def profile(panel):
    """the drawn profile of a panel (tools/osd_design.py), None when no pages were drawn for its size"""
    size = osd_layout.load_panel(os.path.join(ROOT, 'hw', 'panels', panel + '.conf'))
    p = osd_design.drawn_profile(osd_design.load_panels(os.path.join(osd_design.OSD, 'panel_profiles.tsv')), *size)
    return p and p['name']


def reads_hash(t, name):
    """the hash of every file the stream could depend on: more than it reads, so that it is never an old one"""
    files = [os.path.join('hw', 'panels', t.panel + '.conf')]
    for d in READS + (os.path.join('spec', 'chip', t.chip), os.path.join('board', t.board)):
        at = os.path.join(ROOT, d)
        files += [os.path.join(d, f) for f in os.listdir(at)] if os.path.isdir(at) else [d]
    h = hashlib.sha256(repr((t, name, os.environ.get('SILMA_CLANG_FORMAT'))).encode())
    for f in sorted(files):
        at = os.path.join(ROOT, f)
        if os.path.isfile(at) and not f.endswith('.pyc'):
            with open(at, 'rb') as fh:
                h.update(('\n%s\n' % f).encode() + hashlib.sha256(fh.read()).digest())
    return h.hexdigest()


def stream(out, t, name):
    """the menu's page stream for the pair: `drawn`, or its folder relative to the tree"""
    drawn, own = profile(t.panel), target.own_panel(ROOT, t.board)
    if drawn and own and drawn == profile(own):
        return 'drawn'
    rel = os.path.join(out, 'osd', name)
    at, key = os.path.join(ROOT, rel), reads_hash(t, name)
    try:
        with open(os.path.join(at, KEY)) as f:
            if f.read() == key:
                return rel
    except FileNotFoundError:
        pass
    print('The menu is drawn for the panel %s: about half a minute, once.' % t.panel, file=sys.stderr, flush=True)
    os.makedirs(at, exist_ok=True)
    fresh = tempfile.mkdtemp(prefix='new.', dir=at)
    try:
        run(['gen_osd_page.py', '--tiles', '--out', fresh] + ([] if name == 'one' else ['--inputs', name]), os.environ)
        place(fresh, os.path.join(at, 'ip', 'osd'))
    finally:
        shutil.rmtree(fresh)
    with open(os.path.join(at, KEY), 'w') as f:
        f.write(key)
    return rel


def pages_fit(t):
    """stop when the menu does not fit the panel (tools/osd_design.py)"""
    if profile(t.panel):
        return
    size = osd_layout.load_panel(os.path.join(ROOT, 'hw', 'panels', t.panel + '.conf'))
    for inputs in osd_design.INPUTS:
        data = osd_design.load_all(inputs=inputs)
        if inputs and osd_design.second_stream(data['keys']):
            continue
        try:
            osd_design.made_profile(data, t.panel, *size)
        except osd_layout.LayoutError as e:
            sys.exit('gen_pair: the menu does not fit the panel: %s' % ' '.join(str(e).split()))


def run(args, env):
    r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', args[0])] + args[1:], cwd=ROOT, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        sys.exit('gen_pair: %s' % r.stdout.strip())


def place(fresh, at):
    """the files of the folder fresh into the folder at, those with a new text only"""
    os.makedirs(at, exist_ok=True)
    for name in sorted(os.listdir(fresh)):
        new, old = os.path.join(fresh, name), os.path.join(at, name)
        with open(new, 'rb') as f:
            text = f.read()
        if not os.path.exists(old) or open(old, 'rb').read() != text:
            os.replace(new, old)


def main(argv):
    out = os.environ.get('SILMA_PAIR_DIR') or sys.exit('gen_pair: SILMA_PAIR_DIR names no folder')
    t = target.load(ROOT)
    if len(argv) == 3 and argv[1] == 'osd':
        print(stream(out, t, argv[2]))
        return 0
    if argv[1:] not in ([], ['why']):
        sys.exit(__doc__)
    edid = ['first_edid.py', '--full'] if edid_values.based_on(ROOT, t.board) else ['gen_edid.py']
    os.makedirs(os.path.join(ROOT, out), exist_ok=True)
    if len(argv) == 2:
        pages_fit(t)
    fresh = tempfile.mkdtemp(prefix='new.', dir=os.path.join(ROOT, out))
    try:
        env = dict(os.environ, SILMA_PAIR_DIR=os.path.relpath(fresh, ROOT))
        for args in (['gen_panel.py'], ['gen_consts.py', '--pair'], edid):
            run(args, env)
        if len(argv) == 1:
            place(fresh, os.path.join(ROOT, out))
    finally:
        shutil.rmtree(fresh)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
