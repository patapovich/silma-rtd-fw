#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""OSD style v2 (spec/osd/STYLE.md): every panel profile builds every page in landscape and portrait, with every key
set and in the value-edit state, inside the chip limits and the OSD memory, with text at least the readable minimum;
sliders (tiles, value changes without tile upload, in-row and stacked layout), contrast floors, the software 180 page,
every build error path, and pinned page hashes (page_hash.md v2) of the bench profile at the four orientations from
the committed tiles (no FreeType needed). Prints the size and memory per profile."""
import copy
import os
import random
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import osd_design as D  # noqa: E402

PANEL = 'lp097qx1'
# tools/osd_mockup.py mockups -> hashes.tsv (variant A, board key set, version D.RELEASE_VERSION = the default of
# layout_pages;
# the Version line is drawn text, so a build with another version has other hashes). A change of style data or
# render rules changes them on purpose: re-pin from a new mockup run and say why in the commit.
# Re-pinned on purpose (all 12 + PINNED_EDIT + PINNED_EDIT_BOARD) for the optical vertical centring (USER
# Amendment 12, STYLE.md "Vertical metrics"): card padding split at the cap top / baseline, pill on the cap middle.
# Re-pinned on purpose again (all 12 + PINNED_EDIT + PINNED_EDIT_BOARD) for one right edge of the values (USER
# Amendment 13): the last text part of a number / live value (" %", " Hz") ends at the value column's edge.
# Re-pinned on purpose (info + picture of PINNED, PINNED_EDIT, PINNED_EDIT_BOARD; the quick card has no title) for
# the page title in the dim colour (USER U10 (b) 2026-12-16, menu-ux REVIEW.md L-b): map words only, no tile change.
# Re-pinned on purpose (the 4 quick card pins) for the quick card as wide as the picture page (USER U9 (a), STYLE.md
# "Quick card"): one box with the compact card.
# Re-pinned on purpose (picture + quick of PINNED, PINNED_EDIT, PINNED_EDIT_BOARD; info unchanged) for the Brightness
# start value 75 -> 100 (the backlight starts steady on, spec/backlight.md "Release slice", m3-3u).
PINNED = {
    (0, 'info'): '6fec0af6a36e36b383d8e18c44f602215adb19344265b823d6cf15b49068936a',
    (180, 'info'): '671b207d71316581c0c1f3be6f67b17c4978957eb8a1ee2b0a293d3d1dfa0811',
    (0, 'picture'): '240980d9e4ca2996e15e7d2682dad1cb3c24fa081f289df8b121c90a2ffa6265',
    (180, 'picture'): '6d826b9ddf57584b654332f82c93acd598e91974eee106a1e7476678100f4a78',
    (90, 'info'): 'e7552749ca7dd4604575cbdd6957e198f3713c79ab808ebf6e5ee396b4be0ad5',
    (270, 'info'): '0d74ad2b3bfb1504479f68f1a6508b4ce55c0e1bd7e017e49c2a5738e2d0228a',
    (90, 'picture'): '2faf6933b4cb9beb380e2e06cfffe5cdb5495963c49d5da877684358f18a3aa8',
    (270, 'picture'): '5c47554d18abfbb5a40b0cb5cf58b7ea5d3d82e3d6ecf5ce6e58f5dac9374d54',
    # the quick card (USER Amendment 8 / 9): pinned at its first generation; the emu2 OSD model must give the same
    (0, 'quick'): '3317656bbaf7938a8ce96a81b2291ccc98b9275bc288ee4831c584a5f63cd930',
    (90, 'quick'): '63080f74bdb210f866e7a029bf47ee81e419a28a13a73de98833d5e577bf2c56',
    (180, 'quick'): '8596df702179ae1d78f45e16338b6a79816b0452dab2b13cbc2013f971dfbe4c',
    (270, 'quick'): '9d75cc231239a121893846908609ff1027339f610af141fd4c59fcc00f7e4e8f',
}
PINNED_EDIT = 'cfc6d2d815c97937446e45642f49f549db3939f816ede3e3350081efc92639d1'  # picture page, orientation 0, key set rocker5, Brightness in value-edit state
# the bench board's own key set (spec/keys/boards.tsv: rocker3), Brightness in value-edit state,
# orientation 0 and 180; re-pinned on purpose for the rocker3 hint lines (the buttons5 pins were E3.2 v2 equal at
# 13e9807); the emu2 OSD model must give the same hashes from the DEBUG image's SRAM (E3.2 v2 rerun). Re-pinned on
# purpose for the edit cue (USER Amendment 7, AUTO osd edit cue): round thumb at the fill end, other labels dim; the
# list pages (PINNED) did not change. Re-pinned on purpose (PINNED_EDIT + PINNED_EDIT_BOARD, osd3 p3) for "Highlight
# only in the menu" (spec/osd/STYLE.md): no pill in value-edit state, the edited row's value and
# slider in their normal look + thumb; the list pages (PINNED) did not change
PINNED_EDIT_BOARD = {
    0: '86b17ca5586c06f820c4fe8253358fe3b26880f4e195fc2fcb1db7468d6b3b55',
    90: '3029337d8064aba9036513cb2f8e68af61fd4df99d1f02f15ba44bb64e644318',
    180: '5edba70787f094ae23d62e139289f5cda88c5ae39729cecf60b05408ce443e45',
    270: '1b5ff43ccaad46ad61d65b109b0288a525ad8a7fece2c5c81f7e5e44d51a2674',
}


def bench():
    data = D.load_all()
    return data, next(p for p in data['panels'] if p['name'] == PANEL)


def tiles():
    return D.read_tile_file(os.path.join(D.OSD, 'tiles_%s_A.txt' % PANEL))


def expect_error(fn, text):
    try:
        fn()
    except D.LayoutError as e:
        assert text in str(e), (text, str(e))
    else:
        raise AssertionError('no LayoutError with %r' % text)


def test_every_profile_fits():
    data = D.load_all()
    variant = data['style']['default_variant']
    assert variant in D.VARIANTS
    head = data['style']['sram_headroom_words']
    print('osd style %s, key set %s: profile orientation cell x scale em cap_px(min) arcmin tiles words(limit) '
          'flash_raw_worst_key_set; worst = largest page of every key set x orientation x edit state, free >= %d'
          % (variant, data['keyset'], head))
    for prof in data['panels']:
        flash = D.flash_sets(data, prof, variant)['total']
        worst = None
        for orient in D.ORIENTS:
            for ks in data['keys']['sets']:
                for edit in (False, True):
                    lay = D.layout_pages(data, prof, orient, variant, keyset=ks, edit=edit)
                    s, (cw, ch, sc) = lay['sram'], lay['mode']
                    assert lay['cap'] + 1e-9 >= lay['density']['cap_min'], (prof['name'], orient)
                    assert lay['cap_hint'] + 1e-9 >= lay['density']['cap_min'], (prof['name'], orient)
                    assert s['total'] <= s['limit'] and s['tiles'] <= data['style']['tiles_max']
                    assert s['free'] == s['limit'] - s['total'] >= head, (prof['name'], orient, ks, edit, s['free'])
                    if worst is None or s['total'] > worst[0]:
                        worst = (s['total'], s['free'], ks, orient, edit)
                    if orient in (90, 270):
                        assert sc == 1, 'auto rotation excludes double size'
                    vw, vh = lay['viewer']
                    for page, scene in lay['scenes'].items():
                        x, y = lay['pos'][page]
                        assert 0 <= x and x + scene.w * sc <= vw and 0 <= y and y + scene.h * sc <= vh
                        assert len(scene.rows) <= data['limits']['max_rows']
                        assert all(r['h'] <= data['limits']['max_row_height'] for r in scene.rows)
                    pic = lay['scenes']['picture']
                    for (page, label), (lo, hi, step) in data['values'].items():
                        for v in range(lo, hi + 1, step):
                            D.value_change(pic, label, v)  # every value has its tiles loaded
                    if ks == data['keyset'] and not edit:
                        print('  %-15s %3d  %dx%d x%d em %2d cap %4.1f (%4.1f) %4.1f arcmin tiles %3d words %5d (%d)'
                              ' flash %d' % (prof['name'], orient, cw, ch, sc, lay['em'], lay['cap'],
                                             lay['density']['cap_min'], lay['arcmin'], s['tiles'], s['total'],
                                             s['limit'], flash))
        print('  %-15s worst %5d words, %d free (key set %s, orientation %d, edit %s)' % ((prof['name'],) + worst))
        assert worst == D.sram_worst(data, prof, variant), worst


def test_too_small_panel_is_an_error():
    data = D.load_all()
    tiny = {'name': 'tiny', 'w': 320, 'h': 240, 'diag_in': 3.5, 'orient': 0, 'note': ''}
    expect_error(lambda: D.layout_pages(data, tiny, 0, 'A'), 'no cell mode fits')


def test_layout_error_paths():
    data, prof = bench()
    for key, value, text in (('sram_words', 500, 'OSD memory'), ('tiles_max', 40, 'tiles, OSD memory')):
        d = copy.deepcopy(data)
        d['style'][key] = value
        expect_error(lambda: D.layout_pages(d, prof, 0, 'A'), text)
    for key, value, text in (('max_cols', 3, 'chip limit 3'), ('max_rows', 5, 'rows, chip limit 5')):
        d = copy.deepcopy(data)
        d['limits'][key] = value
        expect_error(lambda: D.layout_pages(d, prof, 0, 'A'), text)
    expect_error(lambda: D.layout_pages(data, prof, 0, 'B'), 'only A')
    expect_error(lambda: D.layout_pages(data, prof, 0, 'A', keyset='nokeys'), 'no hint line')
    expect_error(lambda: D.ink_span(data['metrics'], {'一'}), 'no glyph')
    lay = D.layout_pages(data, prof, 0, 'A')
    sc = D.PageScene(lay['ctx'])
    expect_error(lambda: sc.row(10, [(0, 24, []), (10, 24, [])]), 'overlaps')
    expect_error(lambda: sc.row(data['limits']['max_row_height'] + 1, []), 'above the chip limit')
    expect_error(lambda: D.digit_cells(lay['ctx'], 1000, 3, (0, 1, 2, 3), 'x'), 'more than 3 digits')
    names = {5: 'text_card_1', 8: 'off'}  # level 1 in a base entry, level 2 in a mix entry: bit 3 differs
    pal = [e[:3] + (names.get(i, e[3]),) for i, e in enumerate(data['palette'])]
    expect_error(lambda: D.ramp(pal, 'text', 'card'), 'pairing')
    with tempfile.NamedTemporaryFile('w', suffix='.tsv', delete=False) as f:
        f.write('index\tname\tR\tG\tB\tmix\n0\tclear\t0\t0\t0\t\n')
    try:
        expect_error(lambda: D.load_style_palette(f.name), 'indexes 0-15')
    finally:
        os.unlink(f.name)
    d = copy.deepcopy(data)
    d['style']['slider_sub'] = 5
    expect_error(lambda: D.layout_pages(d, prof, 0, 'A'), 'not a multiple')
    d = copy.deepcopy(data)
    d['style']['sram_headroom_words'] = 9000
    expect_error(lambda: D.layout_pages(d, prof, 0, 'A'), 'headroom 9000')
    expect_error(lambda: D.flash_check(D.flash_sets(data, prof, 'A', keysets=['rocker5']), 1000), 'hold 1000')
    ctx = lay['ctx']
    expect_error(lambda: D.slider_cells(ctx, 8, 5, 5, 5, (0, 6, 7, 3), 'x'), 'empty range')
    expect_error(lambda: D.slider_cells(ctx, 8, 101, 0, 100, (0, 6, 7, 3), 'x'), 'outside 0..100')
    lo, hi, _ = data['values'][('picture', 'Brightness')]
    for v in (lo - 1, hi + 1):
        expect_error(lambda: D.value_change(lay['scenes']['picture'], 'Brightness', v), 'outside')
    small = dict(ctx, cell_h=4)
    expect_error(lambda: D.track_geometry(small, lay['chars']), 'does not fit')


def test_palette_pairs_and_mixes():
    pal = D.load_style_palette(os.path.join(D.OSD, 'style_palette.tsv'))
    assert D.mix_colour((255, 255, 255), (0, 0, 0), 3) == (255, 255, 255)
    assert D.mix_colour((255, 255, 255), (0, 0, 0), 0) == (0, 0, 0)
    for fg, bg in (('text', 'card'), ('text', 'accent'), ('dim', 'card'), ('off', 'card')):
        D.ramp(pal, fg, bg)
    for track, fill in (('track', 'accent'), ('card', 'text'), ('track', 'off')):
        D.slider_ramp(pal, track, fill)


def test_ramp_mix_values():
    """page_hash.md "Palette entries 8-15": the derived RGB of the hashed ramp entries"""
    pal = D.load_style_palette(os.path.join(D.OSD, 'style_palette.tsv'))
    want = [(150, 152, 154), (204, 206, 209), (152, 168, 240), (205, 212, 244), (98, 103, 111), (134, 140, 151),
            (57, 62, 70), (77, 84, 94)]
    assert [e[:3] for e in pal[8:16]] == want, [e[:3] for e in pal[8:16]]


def test_contrast_floors():
    """STYLE.md "Contrast": text 4.5:1, accent on card 3:1, disabled 3:1 (WCAG 2 ratios)"""
    data = D.load_all()
    st, pal = data['style'], data['palette']

    def c(a, b):
        return D.contrast_ratio(pal[D.entry(pal, a)][:3], pal[D.entry(pal, b)][:3])
    assert abs(D.contrast_ratio((255, 255, 255), (0, 0, 0)) - 21.0) < 1e-9
    for fg, bg in (('text', 'card'), ('dim', 'card'), ('text', 'accent')):
        assert c(fg, bg) >= st['contrast_text_min'], (fg, bg, c(fg, bg))
    assert c('accent', 'card') >= st['contrast_ui_min']
    assert c('card', 'accent') >= st['contrast_ui_min']  # selected slider track on the pill
    assert c('off', 'card') >= st['contrast_off_min']
    assert c('accent', 'card') >= st['contrast_ui_min'] and c('fill', 'card') >= st['contrast_ui_min']
    # WCAG 2.2 SC 1.4.11: the fill end shows the value, so fill against the track it ends on (normal + selected rows)
    data_b, prof = bench()
    ramps = D.layout_pages(data_b, prof, 0, 'A')['ctx']['ramps']
    for name in ('slider', 'slider_sel'):
        _, track, fill, _ = ramps[name]
        assert D.contrast_ratio(pal[track][:3], pal[fill][:3]) >= st['contrast_fill_min'], name
    # the floors are for the card / pill colours: dim and off never sit on the accent (no such mixes, no such roles)
    for fg in ('dim', 'off'):
        expect_error(lambda: D.ramp(pal, fg, 'accent'), 'unknown palette name')
    lab, val, _ = D.item_roles('selected', False)
    assert ramps[lab][3] == ramps[val][3] == D.entry(pal, 'text')
    # STYLE.md "Highlight only in the menu": the edited row has no pill, so its label stays text on
    # the card and its value / slider keep the not-selected look (never text on accent)
    assert D.item_roles('selected', True) == ('label',) + D.item_roles('normal', False)[1:]
    # USER Amendment 7 (AUTO osd edit cue): the selected row's empty track stands apart from the pill (2:1) while the
    # fill keeps 3:1 on it; the thumb (level 3) is the text colour on the pill
    _, track, fill, thumb = ramps['slider_sel']
    assert D.contrast_ratio(pal[track][:3], pal[D.entry(pal, 'accent')][:3]) >= st['contrast_track_pill_min']
    assert D.contrast_ratio(pal[thumb][:3], pal[D.entry(pal, 'accent')][:3]) >= st['contrast_ui_min']
    # why the track is dark: a track lighter than the pill needs luminance >= 2 x (L_pill + 0.05) - 0.05 for 2:1 and
    # <= (L_fill + 0.05) / 3 - 0.05 for 3:1 under the text fill; the first is above the second
    lp, lf = D.rel_luma(pal[D.entry(pal, 'accent')][:3]), D.rel_luma(pal[fill][:3])
    assert 2 * (lp + 0.05) - 0.05 > (lf + 0.05) / 3 - 0.05


def test_turn_vector():
    """page_hash.md v2 step 7 vector, written out by hand (independent of turn())"""
    img = [['a', 'b', 'c'], ['d', 'e', 'f']]
    assert D.turn(img, 0) == img
    assert D.turn(img, 90) == [['c', 'f'], ['b', 'e'], ['a', 'd']]
    assert D.turn(img, 270) == [['d', 'a'], ['e', 'b'], ['f', 'c']]
    assert D.turn(img, 180) == [['f', 'e', 'd'], ['c', 'b', 'a']]


def test_corner_profiles():
    assert [D.corner_cut(8, i) for i in range(8)] == [5, 3, 2, 1, 1, 0, 0, 0]
    assert [D.corner_cut(16, i) for i in range(16)] == [12, 9, 7, 6, 5, 4, 3, 2, 2, 1, 1, 1, 0, 0, 0, 0]
    assert D.corner_radius(13, 100) == 16 and D.corner_radius(13, 20) == 8 and D.corner_radius(13, 15) == 0


def test_small_helpers():
    data = D.load_all()
    m = data['metrics']
    assert [D.rnd(x) for x in (0.5, 1.5, 2.5, 17.5, 2.49)] == [1, 2, 3, 18, 2]  # half up, not to even
    assert D.text_width(m, 'H', 2048) == m['glyphs'][ord('H')][0]
    assert D.text_width(m, 'HH', 35) == -(-2 * m['glyphs'][ord('H')][0] * 35 // 2048)
    lim = data['limits']
    assert D.cell_modes(lim, 0) == [(12, 18, 1), (24, 36, 1), (12, 18, 2), (24, 36, 2)]
    assert D.cell_modes(lim, 90) == D.cell_modes(lim, 270) == [(12, 18, 1), (24, 36, 1)]
    chars = set('Hg0123456789')
    em = D.em_limit(24, 36, m, chars)
    top, bot = D.ink_span(m, chars)
    assert -(-top * em // 2048) + -(-(-bot) * em // 2048) + 1 <= 36
    assert D.em_limit(12, 3, m, chars) == 0
    assert D.value_parts({'vkind': 'live', 'value': '2048 × 1536 · 60 Hz', 'digits': '4|4|3', 'label': 's'}) == [
        ('d', '2048', 4), ('s', ' × '), ('d', '1536', 4), ('s', ' · '), ('d', '60', 3), ('s', ' Hz')]


def test_slider_tiles():
    data, prof = bench()
    lay = D.layout_pages(data, prof, 0, 'A')
    ctx = lay['ctx']
    tw, sub = ctx['tile_w'], int(data['style']['slider_sub'])
    y0, t = ctx['track']
    assert t % 2 == 0 and t >= 4
    assert len(D.slider_keys(ctx, 8)) == 3 * (sub + 1) and len(D.slider_keys(ctx, 1)) == sub + 1
    for a in range(sub + 1):
        mid = D.slider_tile(ctx, ('k', 'M', a, ctx['em']))
        assert all(v == 0 for y, row in enumerate(mid) if not y0 <= y < y0 + t for v in row)
        for row in mid[y0:y0 + t]:
            assert row == [2] * (a * tw // sub) + [1] * (tw - a * tw // sub)
    left = D.slider_tile(ctx, ('k', 'L', 0, ctx['em']))
    right = D.slider_tile(ctx, ('k', 'R', 0, ctx['em']))
    cut = D.corner_cut(t // 2, 0)
    assert left[y0][:cut] == [0] * cut and left[y0][cut] == 1 and right[y0][tw - cut:] == [0] * cut
    assert left[y0 + t // 2][0] == 1  # the round end reaches the cell edge in the middle line
    cells = D.slider_cells(ctx, 8, 100, 0, 100, (0, 6, 2, 3), 'x')
    assert [c[1][2] for c in cells] == [sub] * 8
    cells = D.slider_cells(ctx, 8, 0, 0, 100, (0, 6, 2, 3), 'x')
    assert [c[1][2] for c in cells] == [0] * 8
    cells = D.slider_cells(ctx, 8, 50, 0, 100, (0, 6, 2, 3), 'x')
    assert [c[1][2] for c in cells] == [4, 4, 4, 4, 0, 0, 0, 0]
    expect_error(lambda: D.slider_tile(ctx, ('k', 'M', 0, ctx['em'] + 1)), 'built at em')
    # one-cell track: both round ends in one tile; two cells: only the end tiles
    assert [c[1][1] for c in D.slider_cells(ctx, 1, 50, 0, 100, (0, 6, 7, 3), 'x')] == ['S']
    single = D.slider_tile(ctx, ('k', 'S', sub, ctx['em']))
    assert single[y0][:cut] == [0] * cut and single[y0][tw - cut:] == [0] * cut and single[y0][cut] == 2
    assert {k[1] for k in D.slider_keys(ctx, 2)} == {'L', 'R'}
    assert [c[1][1:3] for c in D.slider_cells(ctx, 2, 50, 0, 100, (0, 6, 7, 3), 'x')] == [('L', sub), ('R', 0)]


def test_fill_grid():
    """fill_pos = rnd(k / span x steps) in integers (the player's rule); the value-edit state moves fill and thumb on
    the slider_thumb_sub grid; the track length does not follow the value step (style.tsv slider_fill_min)"""
    for span in (1, 7, 100, 255):
        for steps in (1, 20, 40, 100):
            for k in range(span + 1):
                assert D.fill_pos(k, steps, span) == D.rnd(k * steps / span) or (2 * k * steps) % (2 * span) == span
                assert D.fill_pos(k, steps, span) == (2 * k * steps + span) // (2 * span)
    assert D.fill_pos(5, 2, 4) == 3 and D.fill_pos(1, 40, 100) == 0 and D.fill_pos(2, 40, 100) == 1  # half up
    data, prof = bench()
    ctx = D.layout_pages(data, prof, 0, 'A')['ctx']
    sub, g = int(data['style']['slider_sub']), int(data['style']['slider_thumb_sub'])
    assert sub % g == 0 and g < sub
    for v in range(101):
        fills = [c[1][2] for c in D.slider_cells(ctx, 10, v, 0, 100, (0, 6, 2, 3), 'x')]
        q = D.fill_pos(v, 10 * sub, 100)
        assert fills == [max(0, min(sub, q - sub * i)) for i in range(10)], v
        thumb = D.slider_cells(ctx, 10, v, 0, 100, (0, 6, 2, 3), 'x', True)
        qe = D.fill_pos(v, 10 * g, 100) * (sub // g)
        assert [c[1][2] for c in thumb] == [max(0, min(sub, qe - sub * i)) for i in range(10)], v
        assert any(len(c[1]) > 4 for c in thumb), v
    d = copy.deepcopy(data)
    d['style']['slider_thumb_sub'] = 3
    expect_error(lambda: D.slider_cells(dict(ctx, style=d['style']), 10, 5, 0, 100, (0, 6, 2, 3), 'x', True),
                 'does not divide')
    tracks = []
    for step in (1, 5):
        d = copy.deepcopy(data)
        d['values'] = {k: (lo, hi, step) for k, (lo, hi, _) in data['values'].items()}
        lay = D.layout_pages(d, prof, 0, 'A')
        tracks.append(len(lay['scenes']['picture'].live['Brightness']['slider']))
    assert tracks[0] == tracks[1], tracks


def test_value_change_and_layouts():
    """in-row slider on the bench, stacked slider when the track cannot fit the row; a change = map cells only"""
    data, prof = bench()
    for slider_w, inline in ((data['style']['slider_w_em'], True), (60, False)):
        d = copy.deepcopy(data)
        d['style']['slider_w_em'] = slider_w
        for edit in (False, True):
            lay = D.layout_pages(d, prof, 0, 'A', edit=edit)
            sc = lay['scenes']['picture']
            assert sc.inline == inline
            live = sc.live['Brightness']
            assert len(live['slider']) == live['meta']['n'] and len(live['digits']) == 3
            rows = {r for r, _ in live['slider']}
            assert len(rows) == 1 and (rows == {r for r, _ in live['digits']}) == inline
            # STYLE.md "Highlight only in the menu": the pill marks the list cursor, never an edit
            assert [w['n'] for w in sc.windows].count(5) == (0 if edit else 1)
            fresh_equals_patched(d, lay, sc, inline)
            img = D.render_scene(sc, tiles())
            assert D.render_scene(D.scene_180(sc), D.TurnedTiles(tiles())) == D.turn(img, 180)


def test_edit_cue():
    """USER Amendment 7: in value-edit state the edited slider shows one round thumb at its fill end (one or two thumb
    cells), the other rows' labels take the value colour; the list page has no thumb; the thumb tiles are in flash
    (alt_keys) and fit the slots the edit page frees or the headroom (page_tiles equal in both states)"""
    data, prof = bench()
    lay = D.layout_pages(data, prof, 0, 'A')
    lay_e = D.layout_pages(data, prof, 0, 'A', edit=True)
    sc, se = lay['scenes']['picture'], lay_e['scenes']['picture']
    thumb = {k for k in se.keys if k[0] == 'k' and len(k) > 4}
    assert thumb and thumb <= sc.alt_keys and not any(k[0] == 'k' and len(k) > 4 for k in sc.keys)
    assert D.page_tiles(sc) == D.page_tiles(se)
    ramps = lay_e['ctx']['ramps']
    for label, live in se.live.items():
        cells = [se.rows[r]['cells'][c] for r, c in live.get('slider', [])]
        n = [i for i, c in enumerate(cells) if len(c[1]) > 4]
        assert (label == 'Brightness') == bool(n) and n == list(range(n[0], n[0] + len(n))) if n else True
        assert len(n) <= 2
    first = [r for r in se.rows if any(len(c) > 3 and c[3] == ('digits', 'Contrast') for c in r['cells'])][0]
    assert ('t' == first['cells'][1][0]) and first['cells'][1][2] == ramps['value']  # Contrast label, dimmed
    d = lay_e['ctx']['thumb']
    assert d > lay_e['ctx']['track'][1] + 3 and d % 2 == 0


def fresh_equals_patched(data, lay, sc, check_render):
    """value_change() written into the page gives the page of a fresh layout at that value: every value of every
    range row, walking up then down; only changed cells (a one-step change never rewrites the whole slider)."""
    ctx, t = lay['ctx'], tiles()
    base = D.load_menu(data['menu_path'], 'picture', D.RELEASE_VERSION)
    cur = copy.deepcopy(sc)
    for label in [lb for (pg, lb) in data['values'] if pg == 'picture' and lb in sc.live]:
        lo, hi, step = data['values'][('picture', label)]
        meta = sc.live[label]['meta']
        start = next(int(r['value']) for r in base if r['label'] == label)
        values = list(range(lo, hi + 1, step)) + list(range(hi, lo - 1, -step)) + [start]
        for v in values:
            ch = D.value_change(cur, label, v)
            assert len(ch) < meta['n'] + meta['slots'] or abs(v - start) > step, (label, v, len(ch))
            for ri, ci, cell in ch:
                assert cur.rows[ri]['cells'][ci] != cell
                cur.rows[ri]['cells'][ci] = cell
            lines = copy.deepcopy(base)
            for r in lines:
                r['value'] = str(v) if r['label'] == label else r['value']
            fresh = D.list_scene(ctx, lines, 'A', sc.short)
            assert [r['cells'] for r in cur.rows] == [r['cells'] for r in fresh.rows], (label, v)
            if check_render and v in (0, 5, 75, 100):
                assert D.render_scene(cur, t) == D.render_scene(fresh, t), (label, v)
            start = v
        assert [r['cells'] for r in cur.rows] == [r['cells'] for r in sc.rows]  # back at the menu value


def test_hint_from_keyset():
    data, prof = bench()
    seen = set()
    for ks in data['keys']['sets']:
        for edit in (False, True):
            sc = D.layout_pages(data, prof, 0, 'A', keyset=ks, edit=edit)['scenes']['picture']
            shown = {k[1] for k in sc.hint_keys}
            assert len(shown) == 1 and not any('{' in t or t.strip() == '-' for t in shown), shown
            seen |= shown
            has_edit = D.has_state(data['keys'], ks, 'edit')
            assert bool(sc.alt_keys) == has_edit and not sc.alt_keys & sc.keys
            if not has_edit:  # a key set without edit state: the list page and its hint, never a '-' line
                lst = D.layout_pages(data, prof, 0, 'A', keyset=ks)['scenes']['picture']
                assert [r['cells'] for r in sc.rows] == [r['cells'] for r in lst.rows]
            ctx = D.layout_pages(data, prof, 0, 'A', keyset=ks)['ctx']
            for state in ('list', 'edit'):
                for short in (False, True):
                    text = D.hint_text(ctx, state, short)
                    assert (text is None) == (not D.has_state(data['keys'], ks, state)) and text != '-', (ks, state)
    assert len(seen) >= 8, seen  # every key set and state has its own line


def test_flash_budget():
    """STYLE.md "Memory": the zero-run packed tiles of the bench profile (landscape + portrait extra, 180 turned at
    upload) of the worst key set fit the OSD data bank of budget.toml (bank2_*)"""
    import gen_osd_page as G
    data, prof = bench()
    t = tiles()

    def packed(lay, key):
        cw, ch = lay['mode'][:2]
        return len(G.zr_pack(G.pack_tile_2bit(t[key], cw, ch)))
    fl = D.flash_sets(data, prof, 'A', size=packed)
    assert set(fl['keysets']) == set(data['keys']['sets'])
    room = D.flash_room()
    raw = D.flash_sets(data, prof, 'A')
    left = D.flash_check(fl, room)
    print('  flash %s: zero-run %d bytes (worst key set %s, %d tiles; raw %d), OSD data bank %d, left %d' %
          (PANEL, fl['total'], fl['worst'], fl['tiles'], raw['total'], room, left))


def test_portrait_tiles_equal_on_bench():
    """the committed tile file covers 0 + 90; 180 / 270 reuse them because the key sets are equal"""
    data, prof = bench()
    k0 = D.layout_pages(data, prof, 0, 'A')['keys']
    assert D.layout_pages(data, prof, 90, 'A')['keys'] == k0
    assert set(tiles()) >= k0


def test_bench_hashes():
    data, prof = bench()
    t = tiles()
    got_all = {}
    for orient in D.ORIENTS:
        lay = D.layout_pages(data, prof, orient, 'A')
        for page, scene in lay['scenes'].items():
            got_all[(orient, page)] = D.page_hash_v2(data['palette'], orient, D.panel_image(scene, t, orient))
            # the software 180 page as the chip draws it gives the same hash
            if orient == 180:
                s180 = D.scale_plane(D.render_scene(D.scene_180(scene), D.TurnedTiles(t)), lay['mode'][2])
                assert D.page_hash_v2(data['palette'], 180, s180) == got_all[(orient, page)]
    sc = D.layout_pages(data, prof, 0, 'A', keyset='rocker5', edit=True)['scenes']['picture']
    edit = D.page_hash_v2(data['palette'], 0, D.panel_image(sc, t, 0))
    assert got_all == PINNED and edit == PINNED_EDIT, (got_all, edit)
    for orient, want in PINNED_EDIT_BOARD.items():
        sc = D.layout_pages(data, prof, orient, 'A', edit=True)['scenes']['picture']  # board key set
        got = D.page_hash_v2(data['palette'], orient, D.panel_image(sc, t, orient))
        assert got == want, (orient, got)


def test_places():
    """STYLE.md "Position": every preset x profile x orientation x page fits with the margin; the viewer box of a
    preset survives the turn to the panel frame and back (only the step rounding moves it, inward); defaults: menu
    pages right / centre, the quick card bottom / centre"""
    data = D.load_all()
    variant, step, n = data['style']['default_variant'], data['position_step'], 0
    rnd = random.Random(9)
    for _ in range(200):
        o, vw, vh = rnd.choice(D.ORIENTS), rnd.randint(64, 4096), rnd.randint(64, 4096)
        w, h = rnd.randint(1, vw), rnd.randint(1, vh)
        x, y = rnd.randint(0, vw - w), rnd.randint(0, vh - h)
        px, py, pw, ph = D.view_to_panel(o, x, y, w, h, vw, vh)
        assert D.panel_to_view(o, px, py, pw, ph, vw, vh) == (x, y), (o, x, y, w, h, vw, vh)
    for prof in data['panels']:
        for orient in D.ORIENTS:
            lay = D.layout_pages(data, prof, orient, variant)
            vw, vh = lay['viewer']
            m, sc = lay['margin'], lay['mode'][2]
            for page, table in lay['places'].items():
                scene = lay['scenes'][page]
                w, h = scene.w * sc, scene.h * sc
                pw, ph = (h, w) if orient in (90, 270) else (w, h)
                assert lay['place'][page] == ('right' if page in D.MENU_PAGES else 'bottom'), (page, lay['place'])
                assert lay['origin'][page] == table[lay['place'][page]]
                for preset in D.PLACES:
                    hx, py = table[preset]
                    x, y = D.panel_to_view(orient, hx * step, py, pw, ph, vw, vh)
                    vx, vy = D.place_view(preset, w, h, vw, vh, m)
                    assert m <= x <= vw - m - w and m <= y <= vh - m - h, (prof['name'], orient, page, preset)
                    assert abs(x - vx) < step and abs(y - vy) < step, (prof['name'], orient, page, preset, x, vx)
                    n += 1
    expect_error(lambda: D.place_view('middle', 10, 10, 100, 100, 4), 'position')
    print('places: %d preset x profile x orientation x page origins fit' % n)


def test_ofl_ships():
    """third_party/inter/README.md "Redistribution": the licence text is in the tree and the tile file and README name
    it, so a package carrying the tiles ships it"""
    ofl = os.path.join(ROOT, 'third_party', 'inter', 'OFL.txt')
    with open(ofl, encoding='utf-8') as f:
        assert 'SIL OPEN FONT LICENSE, VERSION 1.1' in f.read().upper()
    with open(os.path.join(D.OSD, 'tiles_%s_A.txt' % PANEL), encoding='utf-8') as f:
        head = ''.join(next(f) for _ in range(6))
    assert 'third_party/inter/OFL.txt' in head and 'OFL-1.1' in head
    with open(os.path.join(ROOT, 'third_party', 'inter', 'README.md'), encoding='utf-8') as f:
        assert 'ships\n  `third_party/inter/OFL.txt`' in f.read()


if __name__ == '__main__':
    for name, fn in sorted(globals().items()):
        if name.startswith('test_') and callable(fn):
            fn()
    print('test_osd_design: PASS')
