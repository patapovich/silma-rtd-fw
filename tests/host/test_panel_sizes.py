#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Panels of another size than the one the menu and the list of timings were drawn up for: one file in hw/panels/ is enough.
  - the letters of spec/osd/letters_inter.txt give every tile of the drawn pages, pixel for pixel, and hold every letter of
    every page, at every text size;
  - each size of SIZES gets one text size for all pages, and what does not fit is refused with the reason;
  - in a copy of the tree with made-up panels tools/gen_pair.py makes the files of each: test_edid_caps.c lets the C mode policy
    judge the list of timings, and tools/edid_fit.py says of every format of the tables what that policy says;
  - one page stream is made (half a minute), kept while its inputs stay, and make takes it in place of the committed one;
  - every check of a generated file that an image waits for (GEN_OK of the Makefile) passes in a build for that panel, and an image
    with an analog input is refused for a panel its list of timings was not made for."""
import concurrent.futures
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import edid_fit  # noqa: E402
import gen_osd_page as P  # noqa: E402
import osd_design as D  # noqa: E402
from silmalib import values  # noqa: E402

EXAMPLE = os.path.join(ROOT, 'tests', 'host', 'hw_examples', 'panels', 'example_fhd_133.conf')
BOARD = P.G.TARGET.board
# width, height, diagonal, lowest refresh
SIZES = ((1920, 1080, 13.3, 40), (1920, 1080, 7, 40), (1920, 1200, 10.1, 48), (1280, 800, 10.1, 40), (1366, 768, 15.6, 40), (1600, 900, 14, 23),
         (2048, 1536, 7.9, 23), (1024, 768, 9.7, 40), (1200, 1920, 10.1, 40), (1280, 1024, 19, 50), (2160, 1440, 12, 40), (1024, 600, 7, 40),
         (1920, 720, 12.3, 40))
TOO_SMALL = ((800, 480, 7), (1920, 515, 12.6), (3840, 2160, 15.6))
# panels from a data sheet alone (their writers had nothing else): "not known" on the lines that no data sheet names, so an image takes
# what tools/silmalib/values.py says; {name: (width, height, diagonal, other lines)}
SHEETS = {'kv133fh2_a1': (1920, 1080, 13.3, ()),
          'tm116wx31': (1366, 768, 11.6, (('panel ready to link training', '0 ms'), ('picture off to supply off', '0 ms')))}
SHEET_LINES = ('stream timing ignored', 'vertical blank', 'v total in a window')
DIRS = ('chip', 'hal', 'hw', 'ip', 'kernel', 'lib', 'mk', 'port', 'spec', 'svc', 'tools', 'variant', 'tests/host/boards')
FILES = ('Makefile', '.clang-format', 'budget.toml', 'toolchain.lock', 'tests/host/test_edid_caps.c') + tuple(
    'tests/host/' + f for f in sorted(os.listdir(os.path.join(ROOT, 'tests', 'host'))) if f.endswith('.h'))
STREAM = 'p1920x1080_13'         # the panel whose page stream is made
SAME_SIZE = 'p2048x1536_7'       # the resolution of the board's own panel, another glass
fails = 0


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail).strip()[-700:]))
    fails += 0 if ok else 1


def layouts(data, panel):
    for o in (0, 90):
        for pages in (data['pages'], D.LIVE_PAGES):
            yield D.layout_pages(data, panel, o, data['style']['default_variant'], pages=pages)


def test_letters():
    """the tiles made of single letters are the drawn ones"""
    seen, bad = set(), []
    every = D.read_letters(P.LETTER_FILE, set(D.letter_sizes(D.load_all())))
    for inputs in D.INPUTS:
        data = D.load_all(inputs=inputs)
        panel = P.board_profile(data)
        drawn = D.read_tile_file(P.TILE_FILE % (panel['name'], data['style']['default_variant']))
        for lay in layouts(data, panel):
            made = P.LetterTiles(data, {lay['em'], lay['em_hint']}).layout(lay)
            for k in lay['keys'] - seen:
                seen.add(k)
                if k in drawn or inputs not in D.VGA_INPUTS:     # the words of the analog input have no drawn tiles
                    if [list(r) for r in drawn[k]] != [list(r) for r in made[k]]:
                        bad.append(k)
        need = {c for lay in layouts(data, panel) for k in lay['keys'] if k[0] in 'sd' for c in k[1]} | \
            {c for by in data['lines'].values() for t in by.values() for c in t} | {c for c in D.letter_chars() if c != ' '}
        gone = [(em, c) for em in D.letter_sizes(data) for c in need - {' '} if (em, c) not in every]
        check('every letter at every size, menu %s' % (inputs or 'one input'), not gone, gone[:8])
    check('%d tiles of single letters are the drawn ones' % len(seen), not bad and len(seen) > 500, bad[:5])


def test_layouts():
    """one text size for the pages of a panel, or a reason"""
    for inputs in D.INPUTS:
        data = D.load_all(inputs=inputs)
        got = []
        for w, h, inch, _ in SIZES:
            p = D.made_profile(data, 'made_up', w, h, inch)
            lays = list(layouts(data, p))
            got.append((w, h, inch, p['em_max'], {x['mode'] for x in lays} == {(24, 36, 1)}, {x['em'] for x in lays} == {p['em_max']},
                        min(x['arcmin'] for x in lays) >= data['style']['cap_arcmin_dense']))
        check('one text size each, menu %s: %s' % (inputs or 'one input', ' '.join(str(g[3]) for g in got)), all(all(g[4:]) for g in got), got)
        for size in TOO_SMALL:
            try:
                got = D.made_profile(data, 'made_up', *size)
            except D.LayoutError as e:
                got = str(e)
            check('no pages for %d x %d, %g in: %s' % (size + (str(got).split('\n')[0],)), isinstance(got, str), got)


def panel_file(w, h, inch, slowest, clock=None):
    """a panel file with the numbers a data sheet has: blanks of 160 pixels and 30 lines, 12 % of spare clock"""
    ht, vt = w + 160, h + 30
    ck, mm = ht * vt * 60 / 1e6, inch * 25.4 / math.hypot(w, h)
    new = {'size': '%g in' % inch, 'active area': '%.2f x %.2f mm' % (w * mm, h * mm), 'resolution': '%d x %d' % (w, h), 'lanes': 4,
           'timing pixel clock': '%.2f MHz' % ck, 'timing h total': ht, 'timing v total': vt, 'v back porch': 14,
           'limits pixel clock': clock or '%.1f .. %.1f MHz' % (ck * .6, ck * 1.12), 'vertical blank': 'up to 2000 us',
           'limits refresh': 'from %g Hz' % slowest, 'limits h total': '%d .. %d' % (w + 100, ht + 200),
           'limits v total': 'from %d' % (h + 12), 'v total in a window': 'from %d' % (h + 16)}
    out, part = [], ''
    with open(EXAMPLE, encoding='utf-8') as f:
        for ln in f.read().splitlines():
            part = ln[1:-1] if ln.startswith('[') else part
            name = ln.split(' = ')[0].strip()
            key = name if name in new else '%s %s' % (part, name)
            out.append('%s = %s' % (name, new.pop(key)) if key in new else ln)
    assert not new, new
    return '\n'.join(out) + '\n'


def sheet_file(name, more):
    with open(os.path.join(os.path.dirname(EXAMPLE), name + '.conf'), encoding='utf-8') as f:
        text = f.read()
    for key, value in [(k, 'not known') for k in SHEET_LINES] + list(more):
        text, n = re.subn(r'(?m)^(%s +)= .*$' % re.escape(key), r'\1= ' + value, text)
        assert n == 1, key
    return text


def run(d, args, panel=None, **more):
    env = {k: v for k, v in os.environ.items() if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL', 'SILMA_PANEL', 'PANEL', 'SILMA_PAIR_DIR')}
    env.update(PYTHONDONTWRITEBYTECODE='1', SILMA_BOARD=BOARD, **more)
    if panel:
        env.update(SILMA_PANEL=panel, SILMA_PAIR_DIR='build/pair/' + panel)
    r = subprocess.run(args, cwd=d, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    return r.returncode, r.stdout


def one_list(d, name, size):
    """(problems, what is in the list) of one made-up panel"""
    rc, out = run(d, [sys.executable, 'tools/gen_pair.py'], name)
    if rc:
        return ['gen_pair: ' + out], ''
    at, chip = 'build/pair/' + name, P.G.CHIP
    rc, out = run(d, ['gcc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-DOTHER_PANEL=1', '-I.', '-Ichip/' + chip, '-I' + at, '-Ibuild/board/' + BOARD, '-o', at + '/caps',
                      'tests/host/test_edid_caps.c', 'lib/edid_gen.c', at + '/edid_cfg.c', 'lib/mode_policy.c', 'lib/xcopy.c', 'lib/work_arena.c',
                      'lib/long_div.c', at + '/panel_profile.c', '-lm'])
    if rc:
        return ['gcc: ' + out], ''
    rc, out = run(d, [at + '/caps'])
    bad = [out] if rc else []
    shown = dict(re.findall(r'^SHOWN (\S+) ([01])$', out, re.M))
    conf = values.read(d, 'panel', name)
    panel = {k: n.value for k, n in values.panel(conf).items()}
    pol = edid_fit.Policy(d, size[0], size[1], panel['v_start'], {k: n.value for k, n in values.limits(conf).items()})
    for r in edid_fit.table(d, edid_fit.VICS):
        if r['interlaced'] == '0':
            s = edid_fit.Timing(int(r['pixel_khz']), int(r['h_total']), int(r['v_total']), int(r['h_active']), int(r['v_active']))
            slow = s._replace(khz=(s.khz * 1000 + 500) // 1001) if r['ntsc'] == '1' else s
            if (pol.shown(s) and pol.shown(slow)) != (shown.pop('VIC' + r['vic']) == '1'):
                bad.append('VIC %s: the C policy says otherwise' % r['vic'])
    for r in edid_fit.table(d, edid_fit.DMT):
        s = edid_fit.Timing(int(r['pixel_khz']), int(r['h_total']), int(r['v_total']), int(r['h_active']), int(r['v_active']))
        if pol.shown(s) != (shown.pop('DMT%d x%d@%s'.replace(' ', '') % (s.w, s.h, r['refresh_hz'])) == '1'):
            bad.append('%d x %d at %s Hz: the C policy says otherwise' % (s.w, s.h, r['refresh_hz']))
    if shown:
        bad.append('not compared: %s' % shown)
    first = re.search(r'DTD at 0x36 +(\d+)x(\d+) ', out)
    if not first or (int(first.group(1)), int(first.group(2))) != size[:2]:
        bad.append('the first timing is not the panel\'s own: %s' % (first and first.group(0)))
    return bad, re.search(r'\d+ listed timings checked.*', out).group(0)


def test_pairs():
    with tempfile.TemporaryDirectory() as d:
        for x in DIRS:
            shutil.copytree(os.path.join(ROOT, x), os.path.join(d, x), ignore=shutil.ignore_patterns('__pycache__'))
        for x in FILES:
            os.makedirs(os.path.dirname(os.path.join(d, x)), exist_ok=True)
            shutil.copy(os.path.join(ROOT, x), os.path.join(d, x))
        rc, out = run(d, [sys.executable, 'tools/board_files.py'])
        check('the files of the boards are made', rc == 0, out)
        names = {'p%dx%d_%d' % (w, h, inch): (w, h, inch, lo) for w, h, inch, lo in SIZES}
        for name, size in dict(names, too_small=TOO_SMALL[0] + (40,), too_fast=(1920, 1080, 13.3, 40, '25 .. 40 MHz')).items():
            with open(os.path.join(d, 'hw', 'panels', name + '.conf'), 'w', encoding='utf-8') as f:
                f.write(panel_file(*size))
        for name, (w, h, inch, more) in SHEETS.items():
            with open(os.path.join(d, 'hw', 'panels', name + '.conf'), 'w', encoding='utf-8') as f:
                f.write(sheet_file(name, more))
            names[name] = (w, h, inch, 0)
        with concurrent.futures.ThreadPoolExecutor(4) as ex:
            stream = ex.submit(run, d, [sys.executable, 'tools/gen_pair.py', 'osd', 'audio'], STREAM)
            for (name, size), (bad, text) in zip(names.items(), ex.map(lambda n: one_list(d, n, names[n]), names)):
                check('the list of timings for %d x %d, %g in: %s' % (size[:3] + (text,)), not bad, '\n'.join(bad))
            rc, out = stream.result()
        rel = 'build/pair/%s/osd/audio' % STREAM
        check('a page stream is made for the panel', rc == 0 and out.splitlines()[-1:] == [rel] and 'is drawn' in out, out)
        head = os.path.join(d, rel, 'ip/osd/osd_tiles.h')
        with open(head, encoding='utf-8') as f:
            text = f.read()
        check('it is for that panel', re.search(r'OSD_PG_PANEL_W +1920u', text) and re.search(r'OSD_PG_PANEL_H +1080u', text), text[:600])
        then = os.stat(head).st_mtime_ns
        rc, out = run(d, [sys.executable, 'tools/gen_pair.py', 'osd', 'audio'], STREAM)
        check('and kept', rc == 0 and out.strip() == rel and os.stat(head).st_mtime_ns == then, out)
        ask = '--eval=ask: ; @echo "$(CFLAGS) @ $(CSRCS) @ $(HDRS)"'
        os.rename(os.path.join(d, 'build/pair', STREAM), os.path.join(d, 'build/pair', '%s-%s' % (BOARD, STREAM)))
        rel = rel.replace(STREAM, '%s-%s' % (BOARD, STREAM), 1)
        rc, out = run(d, ['make', '-s', 'BOARD=' + BOARD, 'PANEL=' + STREAM, ask, 'ask'])
        flags, srcs, heads = [x.split() for x in out.split(' @ ')] if out.count(' @ ') == 2 else ([], [], [])
        check('make takes it in place of the committed one', rc == 0 and rel + '/ip/osd/osd_tiles.c' in srcs and rel + '/ip/osd/osd_pool7.c' in srcs and
              'variant/audio/ip/osd/osd_tiles.c' not in srcs and rel + '/ip/osd/osd_tiles.h' in heads and
              '-I' + rel in flags and flags.index('-I' + rel) < flags.index('-Ivariant/audio'), out)
        word = ['make', '-s', '-j4', 'BOARD=' + BOARD, 'PANEL=' + STREAM]
        rc, out = run(d, word + ['--eval=ask: ; @echo $(GEN_OK:%=$(GEN)/%.ok)', 'ask'])
        stamps = out.split()
        rc, out = run(d, word + ['-k'] + stamps) if rc == 0 and len(stamps) > 15 else (1, out)
        check('the %d checks of generated files pass in a build for the panel' % len(stamps), rc == 0 and all(
            os.path.exists(os.path.join(d, x)) for x in stamps), '\n'.join(ln for ln in out.splitlines() if not re.search(r'\bfresh$', ln)))
        for name, want in ((STREAM, 'outside the range limits of %s with the panel %s' % (BOARD, STREAM)), (SAME_SIZE, 'no image with an analog input')):
            for args, ok in (([], True), (['--with', 'vga'], False)):
                rc, out = run(d, [sys.executable, 'tools/gen_vga_edid.py', '--check'] + args, name)
                check('the analog input\'s timings, panel %s, %s: %s' % (name, 'an image with it' if args else 'an image without it', 'fine' if ok else 'refused'),
                      rc == 0 if ok else rc != 0 and want in out, out)
        for name, want in (('too_small', 'the menu does not fit'), ('too_fast', 'leave no picture of 1920 x 1080')):
            rc, out = run(d, [sys.executable, 'tools/gen_pair.py', 'why'], name)
            check('refused with a reason: %s' % name, rc != 0 and want in out, out)
        rc, out = run(d, [sys.executable, 'tools/gen_pair.py', 'why'], STREAM)
        check('nothing to say against the others', (rc, out) == (0, ''), out)


test_letters()
test_layouts()
test_pairs()
print('test_panel_sizes: %d failures' % fails)
sys.exit(1 if fails else 0)
