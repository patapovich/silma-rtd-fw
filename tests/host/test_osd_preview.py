#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/osd_layout.py and tools/osd_preview.py: layout math, errors, pinned page hash, PNG size."""
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import osd_layout as L  # noqa: E402
import osd_preview as P  # noqa: E402

OSD = os.path.join(ROOT, 'spec', 'osd')
# Regression pin only: made by osd_preview.py itself, so it guards against change, not against page_hash.md.
# The independent check is test_hash_hand_built (hash computed in the test from the page_hash.md v1 rules).
PINNED_TEST = 'a2ea050c238860f51e5da777366ce9aef1bd73079afa4a7469898cedeaa304a4'  # page_hash.md v1, info, TEST, bench panel
LIMITS = L.load_limits(os.path.join(OSD, 'limits.tsv'))
LAYOUT = L.load_layout(os.path.join(OSD, 'layout.tsv'))
PAL = L.load_palette(os.path.join(OSD, 'palette.tsv'), LIMITS['palette_entries'])


def page(version):
    return L.load_page(os.path.join(OSD, 'pages.tsv'), 'info', version, PAL)


def test_limits_and_page():
    assert (LIMITS['glyph_cols'], LIMITS['glyph_rows'], LIMITS['windows']) == (12, 18, 10)
    p = page('TEST')
    assert [''.join(c[0] for c in r) for r in p] == ['Silma', 'TEST']


def test_two_panels_two_boxes():
    p = page('TEST')
    big = L.compute(2048, 1536, LIMITS, LAYOUT, p)
    small = L.compute(1024, 768, LIMITS, LAYOUT, p)
    assert big['scale'] == 2 and small['scale'] == 1
    assert (big['plane_w'], big['plane_h']) == (60, 36) == (small['plane_w'], small['plane_h'])
    assert (big['screen_w'], big['screen_h']) == (120, 72) and (small['screen_w'], small['screen_h']) == (60, 36)
    assert (big['pos_x'], big['pos_y']) == (24, 36) and (small['pos_x'], small['pos_y']) == (12, 18)
    assert big['win_x_end'] == 59 and big['win_y_end'] == 35


def test_anchor_and_step():
    lay = dict(LAYOUT, anchor='bottom-right')
    g = L.compute(1024, 768, LIMITS, lay, page('TEST'))
    assert g['pos_x'] == 1024 - 12 - 60 and g['pos_y'] == 768 - 18 - 36  # 952 is a multiple of the step 4
    g = L.compute(1000, 768, LIMITS, lay, page('TEST'))
    assert g['pos_x'] % LAYOUT['position_step'] == 0 and g['pos_x'] == 928


def test_errors():
    for args in ((80, 768, page('TEST')), (1024, 40, page('TEST')), (1024, 768, page('X' * 300))):
        try:
            L.compute(args[0], args[1], LIMITS, LAYOUT, args[2])
        except L.LayoutError as e:
            assert str(e)
        else:
            raise AssertionError('no error for %r' % (args[:2],))
    try:
        page('\xe4')
    except L.LayoutError:
        pass
    else:
        raise AssertionError('non-ASCII text accepted')


def test_hash_and_png():
    r = P.preview(ROOT, 'info', 'TEST', os.path.join(ROOT, 'spec', 'panel', 'lp097qx1.tsv'))
    assert r['hash'] == PINNED_TEST, r['hash']
    assert (r['w'], r['h'], r['x0'], r['y0']) == (120, 72, 0, 0)
    assert r['png'][:8] == b'\x89PNG\r\n\x1a\n'
    w, h = struct.unpack('>II', r['png'][16:24])
    assert (w, h) == (r['geo']['screen_w'], r['geo']['screen_h'])
    again = P.preview(ROOT, 'info', 'TEST', '2048x1536')
    assert again['hash'] == r['hash'] and again['png'] == r['png']
    assert P.preview(ROOT, 'info', 'TEST', '1024x768')['hash'] != r['hash']
    assert P.preview(ROOT, 'info', 'TEST2', '2048x1536')['hash'] != r['hash']


def test_overlap_and_gaps():
    import tempfile
    pal = PAL
    def run(rows):
        with tempfile.TemporaryDirectory() as d:
            f = os.path.join(d, 'pages.tsv')
            with open(f, 'w') as o:
                o.write('page\trow\tcol\ttext\tfg\tbg\n')
                for col, text in rows:
                    o.write('t\t0\t%d\t%s\twhite\tpanel\n' % (col, text))
            return L.load_page(f, 't', 'V', pal)
    a = run([(5, 'ab'), (0, 'xyz')])
    b = run([(0, 'xyz'), (5, 'ab')])
    assert a == b and len(a[0]) == 7 and a[0][3] is None and a[0][4] is None
    try:
        run([(0, 'xyz'), (2, 'ab')])
    except L.LayoutError:
        pass
    else:
        raise AssertionError('overlap accepted')
    g = L.compute(1024, 768, LIMITS, LAYOUT, a)
    assert g['cols'] == 7


def test_anchors_and_bad_inputs():
    p = page('TEST')
    tr = L.compute(1024, 768, LIMITS, dict(LAYOUT, anchor='top-right'), p)
    bl = L.compute(1024, 768, LIMITS, dict(LAYOUT, anchor='bottom-left'), p)
    assert (tr['pos_x'], tr['pos_y']) == (1024 - 12 - 60, 18) and (bl['pos_x'], bl['pos_y']) == (12, 768 - 18 - 36)
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        f = os.path.join(d, 'prof.tsv')
        open(f, 'w').write('path\tvalue\nh_active\t800\n')
        try:
            L.load_panel_size(f)
        except KeyError:
            pass
        else:
            raise AssertionError('bad profile accepted')
    assert L.load_panel_size('640x480') == (640, 480)


def test_font_checks():
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        f = os.path.join(d, 'font.txt')
        open(f, 'w').write('# hdr\nglyph 41\n' + '#' * 12 + '\n' * 1)
        try:
            P.load_font(f, 12, 18)
        except L.LayoutError:
            pass
        else:
            raise AssertionError('short glyph accepted')
    try:
        P.render_plane({'glyph_cols': 12, 'glyph_rows': 18, 'plane_w': 12, 'plane_h': 18}, [[('A', 1, 0)]], {}, 5)
    except L.LayoutError as e:
        assert "'A'" in str(e)
    else:
        raise AssertionError('missing glyph accepted')


def test_hash_hand_built():
    """2 x 1 cells, 2 glyphs built here; expected hash from page_hash.md v1 rules, not from osd_preview functions."""
    import hashlib
    cw, ch = LIMITS['glyph_cols'], LIMITS['glyph_rows']
    font = {0x41: ['#' * cw] * ch,  # all ink
            0x42: [('#' + '.' * (cw - 1))] * ch}  # left column ink
    fg, bg, win = 1, 14, 5
    geo = {'glyph_cols': cw, 'glyph_rows': ch, 'plane_w': 2 * cw, 'plane_h': ch}
    plane = P.render_plane(geo, [[('A', fg, bg), ('B', 6, 7)]], font, win)
    x0, y0, w, h, rows = P.crop(P.double_plane(plane, 1))
    assert (x0, y0, w, h) == (0, 0, 2 * cw, ch)
    exp = hashlib.sha256()
    exp.update(('SILMA-OSD-PAGE v1 %d %d 0 0\n' % (2 * cw, ch)).encode())
    for e in PAL:
        exp.update(bytes((e[0], e[1], e[2])))
    line = bytes([fg] * cw + [6] + [7] * (cw - 1))
    exp.update(line * ch)
    assert P.page_hash(PAL, x0, y0, w, h, rows) == exp.hexdigest()
    # double size: every pixel repeated 2 x 2 before the crop
    x0, y0, w, h, rows = P.crop(P.double_plane(plane, LIMITS['scale_double']))
    dline = bytes(b for b in line for _ in range(2))
    exp = hashlib.sha256()
    exp.update(('SILMA-OSD-PAGE v1 %d %d 0 0\n' % (4 * cw, 2 * ch)).encode())
    for e in PAL:
        exp.update(bytes((e[0], e[1], e[2])))
    exp.update(dline * (2 * ch))
    assert P.page_hash(PAL, x0, y0, w, h, rows) == exp.hexdigest()


def test_cli():
    out = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'osd_preview.py'), '--version', 'TEST', '--hash'],
                         capture_output=True, text=True, check=True).stdout.split()
    assert out == [PINNED_TEST]
    bad = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'osd_preview.py'), '--version', 'T', '--panel',
                          '60x40'], capture_output=True, text=True)
    assert bad.returncode != 0 and 'does not fit' in bad.stderr


def main():
    for name, fn in sorted(globals().items()):
        if name.startswith('test_') and callable(fn):
            fn()
    print('test_osd_preview: ok')


if __name__ == '__main__':
    main()
