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
import re
import random
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_osd_page as P  # noqa: E402
import osd_design as D  # noqa: E402
import target  # noqa: E402

PANEL = 'p97_2048x1536'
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
# Re-pinned on purpose (picture + quick of PINNED, PINNED_EDIT, PINNED_EDIT_BOARD; info unchanged) for the Aspect row
# (spec/osd/menu.tsv): one row more, the page in its short forms (STYLE.md "Memory"), so a narrower card, which the
# quick card follows. Re-pinned on purpose (picture of PINNED, PINNED_EDIT, PINNED_EDIT_BOARD) for the Exit row and its
# hint words. Re-pinned on purpose (the 90 / 270 pins of PINNED and PINNED_EDIT_BOARD) for the tile
# grid of the 90 / 270 remap in the host preview (gen_osd_page.placed_scene): the pages did not change, the preview
# did not draw what the chip draws (the emu2 model gives these hashes from the firmware's SRAM). Re-pinned on purpose
# (picture of PINNED, PINNED_EDIT, PINNED_EDIT_BOARD) for the Sharpness row in the place of Power saving (2026-12-22),
# again for the Colour row's shown default Neutral (was Warm). Re-pinned on purpose (PINNED, PINNED_EDIT,
# PINNED_EDIT_BOARD) for the page tree (STYLE.md "Page tree"): the first page `menu`, the pages picture, osd and
# settings with one card width, the highlight over the whole slider row and a small gap before the last rows; the
# quick card did not change. Re-pinned on purpose (menu of PINNED) for the row LED of the first page (2026-12-23)
# Re-pinned on purpose (menu and osd of PINNED; every other pin unchanged) for the icons of the first page (STYLE.md
# "Icons") and the choice High of the row Transparency (2026-12-23). Re-pinned on purpose (osd and settings of PINNED;
# every other pin unchanged) for the rows Quick card, Rocker direction and Power saving (2026-12-24). Re-pinned on
# purpose (picture of PINNED, PINNED_EDIT, PINNED_EDIT_BOARD; every other pin unchanged) for the page rows Colour settings
# and White balance (BL-511); their two pages are new. Re-pinned on purpose (every pin but quick) for the
# page tree of BL-602 (STYLE.md "Page tree"): new pages hub and look0-2, new words, no icons; the edit pins show the row
# Contrast, the first number of the page picture now. Re-pinned on purpose (every pin of a menu page) for the bottom line
# (STYLE.md "Bottom line", 2026-12-29): the key help at the item size, `Back (or hold)`, the line of the changed row
# and once more (every pin of a menu page, the quick card unchanged) for the text of the row in the list. Re-pinned on
# purpose (led of PINNED; every other pin unchanged) for the one page Status lights (BL-659), look0-2 are gone. Re-pinned on
# purpose (osd of PINNED; every other pin unchanged) for the rows Close after and Notifications (BL-658, BL-661)
PINNED = {
    (0, 'menu'): 'a3d0a033b3b6ac11e186ad15dd68cbb9d89597d71090a902e878b430fea09754',
    (90, 'menu'): 'f718468282124112ec9bd8ff068b174bcad62aa802a5055adfd79e5a5961d8a6',
    (180, 'menu'): '3d834c26abf0ade4c2c93192f83f0a8820d692bb5a3f2a56e029bc0f233b689e',
    (270, 'menu'): '442170d4805fb24cb8c75f20cd13082193fb96cf304670e2b65f64983b2d91f2',
    (0, 'picture'): 'c7f247b1e89ee414749f43ca389b203f4ca3787e3d1121cc9d848527c0ea5c36',
    (90, 'picture'): '8322c560bf4a27d2fb4e65c80306d697154c5a950a742cda0b222293e9fb3043',
    (180, 'picture'): 'b88935410211f116992fedc9dc401d1cbdcbf409343f937db80bc68e54bc65e7',
    (270, 'picture'): 'accbff39c816afb5b488a691063a544147b27436093aa1239815b772465f9455',
    (0, 'white'): '7e4dd62e6611649a7f1c226473138bbbf6cb5b832d8144260a35b52813d6512a',
    (90, 'white'): 'a9f9c1b065a3a5fc20b58fc1c3ffbf03b1eb60ed2906db3e39ad586bec3c1530',
    (180, 'white'): 'a7316048b5e9f28b7a5a8be6878f45ca7298cab6f393fcc835064d9d99d81a44',
    (270, 'white'): 'ad1fb138de1c087c710561c0d5175d9ebc21ecc6c0851ded50169ef5616304c0',
    (0, 'hub'): '15f6fc684233b3cb94086f3a121763a48fdcdf07d172673365b3e9de84cbc823',
    (90, 'hub'): '76ca2c30e7306bc727c0e492991922542189e28db8b22a7a9a2420d22a2246d7',
    (180, 'hub'): '383a463f11066dfd7359c5dcf5cd8f0262130403cbada063a9b63865a0b854f7',
    (270, 'hub'): 'c3e9a1e69b388932dc8f01cca87285b402a06245ce0ea447e5866a7c70045043',
    (0, 'colour'): 'e0f2a81a061375fcbd0a0b9f24e8f601b425f64491c0c354a365a1790d9808bc',
    (90, 'colour'): '5d0ce4d410d197f23e0744c44f57b1e5b764e9c405bf10c8fbfc0c6a0c63413b',
    (180, 'colour'): '21b2664955f1a4668dd215e89a6b62fac21c0cd8c571092c2c2770b2942b8c10',
    (270, 'colour'): 'b8c919a4fe99caeda869bcd80c572480513221c2b16bc826e105c502a565e20a',
    (0, 'osd'): 'f45efa290c4f04173ad4c3211dc8b99ffff134c55f9546f2de0eaa768d1b9c01',
    (90, 'osd'): '0d08e6c7f1ba71f775adff1ba35006d7ef87e8d392d972862ef8ab06a439b116',
    (180, 'osd'): '4dab7d1a543d7acb0ffee58f958aa4ed55a906bb440be57177791212f6ed3906',
    (270, 'osd'): '2745938c535eaed6dda4fef5acc4d1fbd2b6a78a75e6ee83204a6ed091a2e49e',
    (0, 'led'): 'd4732faaec46e6c0c0041913fbac13f784531125cf445051544ccab540a86237',
    (90, 'led'): '3c5442766d708b3b7ca31f91e21d6d0a3a4a86b6a7bcacb363770533e4cdb353',
    (180, 'led'): '6086a4c51e02fc896d84f3e0226dd710852c28aa4fd946fb44b2f3c0faf50971',
    (270, 'led'): 'b172ed3fe3d9da236b5ff5d1f84028b19b985c7f5146df8c349de7917051842a',
    (0, 'settings'): 'b929629bed8601341bccc6cbad9bc742d64b5d330278b9cde1f4ae3f970c60ec',
    (90, 'settings'): '8f72737e9e7f3e264e22722dbfe88cee0620f153dd49e7e1ad995a09f3d2153c',
    (180, 'settings'): '79dde5f44b6a9b65a1afc0f9f6d1a6f0ecf6721cb08c2e8479b958ac62882205',
    (270, 'settings'): 'ccd5f9fa76fd1a5c7dfbf8b8a996de9c47a8e4d413ed416a0e28dba431ad88b9',
    (0, 'quick'): '463ed0a8e50120d776990448e2f6885dff8bc090c165cb250ca25b2b2eb71adb',
    (90, 'quick'): 'c1f94f207c90605d222cae741400860a47392b0b25a28addded426f8eb667fb1',
    (180, 'quick'): 'd924daf5839318420760b49f0a75711eef2fc394ee504fc4a3eeaead4717d001',
    (270, 'quick'): '40d245ff39eb9cc8709bc64ee3d3ef4e14234fb818cefcc1beec48decbabf011',
}
PINNED_EDIT = '869a35080e167ed820f67e159c0537b944ef22b0f82cc545e0b7842ce17b97e8'  # picture page, orientation 0, key set rocker5, Contrast in value-edit state
# the bench board's own key set (hw/boards/pcb800869.conf: rocker3), Contrast in value-edit state,
# orientation 0 and 180; re-pinned on purpose for the rocker3 hint lines (the buttons5 pins were E3.2 v2 equal at
# 13e9807); the emu2 OSD model must give the same hashes from the DEBUG image's SRAM (E3.2 v2 rerun). Re-pinned on
# purpose for the edit cue (USER Amendment 7, AUTO osd edit cue): round thumb at the fill end, other labels dim; the
# list pages (PINNED) did not change. Re-pinned on purpose (PINNED_EDIT + PINNED_EDIT_BOARD, osd3 p3) for "Highlight
# only in the menu" (spec/osd/STYLE.md): no pill in value-edit state, the edited row's value and
# slider in their normal look + thumb; the list pages (PINNED) did not change. Re-pinned on purpose (PINNED_EDIT +
# PINNED_EDIT_BOARD) for the slider as a window (spec/osd/STYLE.md "Sliders"): the round thumb is a handle bar at the
# exact fill end; the list pages (PINNED) did not change
PINNED_EDIT_BOARD = {
    0: 'c92495d64b7c22e3b14eee897f50952ef1e04c1f60270713af6bef4abc80814a',
    90: '9382d2d1247a754ef97e7440a03db290ceac06a5722b357493a1054c1d28b906',
    180: '2acba98844973eab0d77782c9274efceb00f879801557ac5580ce8ab0f4fe4a0',
    270: '0a8c6d67080215b9aeca88594f7564cc173c69539928c734b5cbbf335f535fa8',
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
    items = {(r['page'], r['label']) for r in D.read_menu(data['menu_path'])}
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
                    for (page, label), (lo, hi, step) in data['values'].items():
                        if (page, label) not in items:  # a row of an input variant (test_audio_page)
                            continue
                        for v in range(lo, hi + 1, step):
                            D.value_change(lay['scenes'][page], label, v)  # every value has its tiles loaded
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


def test_shown_names():
    """a choice in brackets is drawn like the others and no key chooses it; only behind the choices of an enum item"""
    row = lambda c, kind='item', vkind='enum': [{'kind': kind, 'vkind': vkind, 'label': 'x', 'choices': c}]  # noqa: E731
    r = D.shown_names(row('A|B|(C)'))[0]
    assert (r['choices'], r['shown'], D.key_choices(r)) == ('A|B|C', 1, ['A', 'B'])
    r = D.shown_names(row('A|B'))[0]
    assert 'shown' not in r and D.key_choices(r) == ['A', 'B']
    for bad in (row('A|(C)|B'), row('A|(C)'), row('A|B|(C)', 'line'), row('A|B|(C)', vkind='confirm')):
        expect_error(lambda: D.shown_names(bad), 'names in brackets')


def test_panel_name():
    """the row Panel of the info page shows the name of the image's own panel, also of a second one of the same size"""
    for board in target.boards(D.ROOT):
        r = subprocess.run([sys.executable, '-c', 'import osd_design as D; print([r["value"] for r in D.load_menu(D.load_all()["menu_path"], '
                            '"system", "1") if r["label"] == "Panel"])'], cwd=os.path.join(ROOT, 'tools'), capture_output=True, text=True,
                           env=dict(os.environ, SILMA_BOARD=board, SILMA_PANEL=''))
        assert r.stdout.strip() == repr([target.own_panel(D.ROOT, board)]), (board, r.stdout, r.stderr)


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
    d['style']['slider_handle_h_em'] = 2
    expect_error(lambda: D.handle_geometry(dict(lay['ctx'], style=d['style'])), 'slider handle of')
    d = copy.deepcopy(data)
    d['style']['sram_headroom_words'] = 9000
    expect_error(lambda: D.layout_pages(d, prof, 0, 'A'), 'headroom 9000')
    expect_error(lambda: D.flash_check(D.flash_sets(data, prof, 'A', keysets=['rocker5']), 1000), 'hold 1000')
    ctx = lay['ctx']
    expect_error(lambda: D.slider_cells(ctx, 8, 5, 5, 5, (0, 6, 7, 3), 'x'), 'empty range')
    expect_error(lambda: D.slider_cells(ctx, 8, 101, 0, 100, (0, 6, 7, 3), 'x'), 'outside 0..100')
    lo, hi, _ = data['values'][('menu', 'Brightness')]
    for v in (lo - 1, hi + 1):
        expect_error(lambda: D.value_change(lay['scenes']['menu'], 'Brightness', v), 'outside')
    small = dict(ctx, cell_h=4)
    expect_error(lambda: D.track_geometry(small, lay['chars']), 'does not fit')
    check_label_forms()


def check_label_forms():
    """label forms of an enum line (spec/keys/README.md "Settings reset at power-on"): the no
    signal line's two labels as the spec names them, and the errors of a wrong label column or an overlay row that drops them"""
    nosig = [r for r in D.read_menu(os.path.join(D.OSD, 'menu.tsv')) if r['page'] == 'nosig' and r['kind'] == 'line']
    assert [r.get('label_forms') for r in nosig] == [['HDMI', 'Settings']], nosig
    over = [r for r in D.read_menu(tuple(os.path.join(D.OSD, f) for f in ('menu.tsv', 'menu_dp.tsv')))
            if r['page'] == 'nosig' and r['kind'] == 'line']
    assert [r.get('label_forms') for r in over] == [['HDMI', 'USB-C', 'HDMI/USB-C', 'Settings']], over
    head = 'page\tkind\tlabel\tlabel_short\tvalue\tvkind\tdigits\tunit\tchoices\tstate\tpicture\tnote\n'
    line = 'nosig\tline\t%s\t\tA\tenum\t\t\t%s\tnormal\t\tx\n'
    for label, choices, text in (('In|', 'A|B', 'two labels or more'), ('In|Set', 'A|B|C', 'one per choice')):
        expect_error(lambda: D.label_forms([dict(zip(head.split('\t'), (line % (label, choices)).split('\t')))]),
                     text)
    tmp = tempfile.mkdtemp()
    try:
        base, over = os.path.join(tmp, 'menu.tsv'), os.path.join(tmp, 'over.tsv')
        with open(base, 'w') as f:
            f.write(head + line % ('In|Set', 'A|B'))
        with open(over, 'w') as f:
            f.write(head + line % ('In', 'A|B'))
        expect_error(lambda: D.read_menu((base, over)), 'drops the label forms')
    finally:
        for p in (os.path.join(tmp, 'menu.tsv'), os.path.join(tmp, 'over.tsv')):
            if os.path.exists(p):
                os.unlink(p)
        os.rmdir(tmp)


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
    # fill keeps 3:1 on it; the handle (level 3) is the text colour, 3:1 on the pill too
    _, track, fill, handle = ramps['slider_sel']
    assert D.contrast_ratio(pal[track][:3], pal[D.entry(pal, 'accent')][:3]) >= st['contrast_track_pill_min']
    assert D.contrast_ratio(pal[handle][:3], pal[D.entry(pal, 'accent')][:3]) >= st['contrast_ui_min']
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
    """a track is five tiles (two ends empty / filled, one empty middle); the fill between the ends is a window"""
    data, prof = bench()
    lay = D.layout_pages(data, prof, 0, 'A')
    ctx = lay['ctx']
    tw, (y0, t), em = ctx['tile_w'], ctx['track'], ctx['em']
    cap = t // 2
    assert t % 2 == 0 and t >= 4 and D.slider_keys(ctx) == {('k', p, a, em) for p, a in D.SLIDER_TILES}
    assert len(D.slider_keys(ctx)) == 5
    tile = {k[1:3]: D.slider_tile(ctx, k) for k in D.slider_keys(ctx)}
    for pix in tile.values():
        assert all(v == 0 for y, row in enumerate(pix) if not y0 <= y < y0 + t for v in row)
    assert all(row == [1] * tw for row in tile['M', 0][y0:y0 + t])
    cut = D.corner_cut(cap, 0)
    for a in (0, 1):
        left, right = tile['L', a], tile['R', a]
        assert left[y0][:cut] == [0] * cut and left[y0][cut] == 1 + a and right[y0][tw - cut:] == [0] * cut
        assert left[y0 + cap][0] == 1 + a  # the round end reaches the cell edge in the middle line
        # only the round end takes the fill colour: the window draws from its last pixel on
        assert all(row[cap:] == [1] * (tw - cap) for row in left[y0:y0 + t])
        assert all(row[:tw - cap] == [1] * (tw - cap) for row in right[y0:y0 + t])
        assert [row[::-1] for row in left] == right
    ramp = (0, 6, 2, 3)
    for v, ends in ((0, (0, 0)), (1, (1, 0)), (50, (1, 0)), (99, (1, 0)), (100, (1, 1))):
        cells = [c[1][1:3] for c in D.slider_cells(ctx, 8, v, 0, 100, ramp, 'x')]
        assert cells == [('L', ends[0])] + [('M', 0)] * 6 + [('R', ends[1])], (v, cells)
    expect_error(lambda: D.slider_tile(ctx, ('k', 'M', 0, em + 1)), 'built at em')
    expect_error(lambda: D.slider_tile(ctx, ('k', 'M', 1, em)), 'no slider tile')
    expect_error(lambda: D.slider_cells(ctx, 2, 50, 0, 100, ramp, 'x'), 'two ends and a middle')


def test_fill_grid():
    """fill_pos = rnd(k / span x steps) in integers (the player's rule) and the fill end in pixels (bar_px): none at
    the least value, the whole track at the greatest, between them on the straight part: every step of a 1 % item on
    a track of 110 pixels or more moves it; the track length does not follow the value step"""
    for span in (1, 7, 100, 255):
        for steps in (1, 20, 40, 100):
            for k in range(span + 1):
                assert D.fill_pos(k, steps, span) == D.rnd(k * steps / span) or (2 * k * steps) % (2 * span) == span
                assert D.fill_pos(k, steps, span) == (2 * k * steps + span) // (2 * span)
    assert D.fill_pos(5, 2, 4) == 3 and D.fill_pos(1, 40, 100) == 0 and D.fill_pos(2, 40, 100) == 1  # half up
    for width, cap in ((110, 4), (240, 5), (264, 5)):
        px = [D.bar_px(k, width, 100, cap) for k in range(101)]
        assert px[0] == 0 and px[1] > cap and px[100] == width and px[99] < width - cap and px[50] == width // 2
        assert all(b > a for a, b in zip(px, px[1:])), (width, px)
        for q in px:
            a, b = D.bar_box(q, width, cap)
            assert (a, b) == (0, 0) if q <= cap else (a == cap and b == min(q, width - cap)), (q, a, b)
            x0, x1 = D.handle_box(q, width, 6)
            assert x1 - x0 == 6 and 0 <= x0 and x1 <= width and (abs(x0 + 3 - q) == 0 or q < 3 or q > width - 3)
    data, prof = bench()
    tracks = []
    for step in (1, 5):
        d = copy.deepcopy(data)
        d['values'] = {k: (lo, hi, step) for k, (lo, hi, _) in data['values'].items()}
        lay = D.layout_pages(d, prof, 0, 'A')
        tracks.append(len(lay['scenes']['picture'].live['Contrast']['slider']))
    assert tracks[0] == tracks[1], tracks


def test_bar_pixels():
    """the drawn slider at every value, read back from the rendered page: on the track's middle line exactly bar_px
    pixels have the fill colour and the rest the track colour (tiles and window meet without a gap)"""
    data, prof = bench()
    lay = D.layout_pages(data, prof, 0, 'A')
    sc, t = lay['scenes']['picture'], tiles()
    meta = sc.live['Contrast']['meta']  # the list page: no handle
    width, mid = meta['n'] * lay['ctx']['tile_w'], meta['y'] + lay['ctx']['track'][1] // 2
    _, track, fill, _ = meta['slider_ramp']
    lo, hi, step = data['values'][('picture', 'Contrast')]
    for v in list(range(lo, lo + 12, step)) + [(lo + hi) // 2] + list(range(hi - 12, hi + 1, step)):
        cur = copy.deepcopy(sc)
        for ri, ci, cell in D.value_change(sc, 'Contrast', v):
            cur.rows[ri]['cells'][ci] = cell
        cur.windows = D.value_windows(sc, 'Contrast', v)
        line = D.render_scene(cur, t)[mid][meta['x']:meta['x'] + width]
        px = D.bar_px(v - lo, width, hi - lo, lay['ctx']['track'][1] // 2)
        assert line == [fill] * px + [track] * (width - px), (v, px)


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
            live = sc.live['Contrast']
            assert len(live['slider']) == live['meta']['n'] and len(live['digits']) == 3
            rows = {r for r, _ in live['slider']}
            assert len(rows) == 1 and (rows == {r for r, _ in live['digits']}) == inline
            # STYLE.md "Highlight only in the menu": the pill marks the list cursor, never an edit
            assert [w['n'] for w in sc.windows].count(5) == (0 if edit else 1)
            fresh_equals_patched(d, lay, sc, inline)
            img = D.render_scene(sc, tiles())
            assert D.render_scene(D.scene_180(sc), D.TurnedTiles(tiles())) == D.turn(img, 180)


def test_edit_cue():
    """USER Amendment 7: in value-edit state the edited slider has a handle at its fill end (a window over the
    characters, higher than the track, above its bar), the other rows' labels take the value colour; the list page has
    no handle, and the state needs no slider tile of its own (page_tiles equal in both states)"""
    data, prof = bench()
    lay = D.layout_pages(data, prof, 0, 'A')
    lay_e = D.layout_pages(data, prof, 0, 'A', edit=True)
    sc, se = lay['scenes']['picture'], lay_e['scenes']['picture']
    assert {k for k in se.keys if k[0] == 'k'} == {k for k in sc.keys if k[0] == 'k'} == D.slider_keys(lay['ctx'])
    assert D.page_tiles(sc) == D.page_tiles(se)
    assert not any(w['n'] == D.HANDLE_WINDOW for w in sc.windows)
    hand = [w for w in se.windows if w['n'] == D.HANDLE_WINDOW]
    bar = next(w for w in se.windows if w.get('label') == 'Contrast' and w['n'] in D.BAR_WINDOWS)
    assert len(hand) == 1 and hand[0]['label'] == 'Contrast' and D.HANDLE_WINDOW > max(D.BAR_WINDOWS)
    (hw, hh), (_, t) = lay_e['ctx']['handle'], lay_e['ctx']['track']
    assert (hand[0]['x1'] - hand[0]['x0'] + 1, hand[0]['y1'] - hand[0]['y0'] + 1) == (hw, hh)
    assert hh >= t + 4 and hw % 2 == 0 and hh % 2 == 0
    assert hand[0]['y0'] + hand[0]['y1'] == bar['y0'] + bar['y1']  # on the track's centre line
    ramps = lay_e['ctx']['ramps']
    first = [r for r in se.rows if any(len(c) > 3 and c[3] == ('digits', 'Hue') for c in r['cells'])][0]
    assert ('t' == first['cells'][1][0]) and first['cells'][1][2] == ramps['value']  # Hue label, dimmed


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
            assert len(ch) < meta['n'] + meta['slots'] or not meta['n'] or abs(v - start) > step, (label, v, len(ch))
            for ri, ci, cell in ch:
                assert cur.rows[ri]['cells'][ci] != cell
                cur.rows[ri]['cells'][ci] = cell
            cur.windows = D.value_windows(cur, label, v)
            lines = copy.deepcopy(base)
            for r in lines:
                r['value'] = str(v) if r['label'] == label else r['value']
            fresh = D.list_scene(ctx, lines, 'A', sc.short)
            assert [r['cells'] for r in cur.rows] == [r['cells'] for r in fresh.rows], (label, v)
            assert cur.windows == fresh.windows or sc.ctx['edit'], (label, v)
            if check_render and v in (0, 5, 75, 100):
                assert D.render_scene(cur, t) == D.render_scene(fresh, t), (label, v)
            start = v
        assert [r['cells'] for r in cur.rows] == [r['cells'] for r in sc.rows]  # back at the menu value


def test_hint_from_keyset():
    """the bottom line of a menu page: the selected row's text, in the change state the keys of the key set before the text of the row or
    of its choice; every text, with the keys where they come, fits the cells the page keeps for the line"""
    data, prof = bench()
    seen = set()
    for ks in data['keys']['sets']:
        for edit in (False, True):
            lay = D.layout_pages(data, prof, 0, 'A', keyset=ks, edit=edit)
            ctx = lay['ctx']
            for page, sc in lay['scenes'].items():
                if not sc.line:
                    continue
                n, m, em, tw = sc.line.n, data['metrics'], sc.ctx['em_hint'], sc.ctx['tile_w']
                menu = {r['label']: r for r in D.load_menu(data['menu_path'], page, '0')}
                has_edit = D.has_state(data['keys'], ks, 'edit')
                keys = D.hint_text(sc.ctx, 'edit', False) if has_edit else ''
                assert sc.line.keys == keys and '{' not in keys, (ks, keys)
                assert (sc.line.nkeys == 0) == (not keys) and sc.line.nkeys * tw >= D.line_width(m, keys, em)
                for label, (own, by) in sc.line.rows.items():
                    assert own and D.line_width(m, own, em) <= n * tw, (ks, page, own)
                    if keys and menu[label]['vkind'] in D.NUMBER_KINDS + ('enum',):
                        for t in by or [own]:
                            assert D.line_width(m, t, em) <= (n - sc.line.nkeys) * tw, (ks, page, t)
                assert {k[1] for k in sc.hint_keys} == set(range(n)), (ks, page)
                shown = {k[4] for k in sc.hint_keys}
                sel = next((r['label'] for r in menu.values() if r['state'] == 'selected'), None)
                if sel in sc.line.rows and page == 'picture':
                    own, by = sc.line.rows[sel]
                    want = {own} | ({keys} if edit and has_edit else set())
                    assert shown == want, (ks, edit, shown)
                    seen |= shown
            for state in ('list', 'edit'):
                for short in (False, True):
                    text = D.hint_text(ctx, state, short)
                    assert (text is None) == (not D.has_state(data['keys'], ks, state)) and text != '-', (ks, state)
    assert len(seen) >= 3, seen  # the row's text and the keys of the key sets that change a value


def test_flash_budget():
    """STYLE.md "Memory": what the bench profile's pages need of the pool banks (budget.toml) fits them with the worst key
    set: the tiles that are no text, zero-run packed, and every letter and text (README.md "Text from single letters",
    counted for all key sets together)"""
    import gen_osd_page as G
    data, prof = bench()
    t = tiles()

    texts, letters = set(), D.read_glyph_file(G.GLYPH_FILE % (prof['name'], 'A'))
    store = G.TextStore.__new__(G.TextStore)  # its letter records alone: no pool, no texts
    store.glyphs, store.metrics, recs = letters, data['metrics'], []
    for em, c in letters:  # one at a time: a store takes only as many as one key set needs
        store.glyph_no, store.gdata = {}, []
        store.glyph(em, c, 27)
        recs += store.gdata

    def packed(lay, key):
        cw, ch = lay['mode'][:2]
        if key[0] == D.LINE_TILE:  # a bottom line, all of its cells
            texts.add((key[4], key[2]))
            return 0
        if key[0] == 's':  # a text: its record = pen, letter count, a byte a letter, two bytes of table
            texts.add((key[1], key[2]))
            return 0
        return len(G.zr_pack(G.pack_tile_2bit(t[key], cw, ch)))
    fl = D.flash_sets(data, prof, 'A', size=packed)
    assert set(fl['keysets']) == set(data['keys']['sets'])
    room = D.flash_room()
    raw = D.flash_sets(data, prof, 'A')
    text = sum(len(r) + 2 for r in recs) + sum(4 + len(s) for s, _em in texts)
    assert len(texts) > 80 and text > 6000, (len(texts), text)
    fl['total'] += text
    left = D.flash_check(fl, room)
    print('  flash %s: zero-run %d bytes (worst key set %s, %d tiles; raw %d), OSD data bank %d, left %d' %
          (PANEL, fl['total'], fl['worst'], fl['tiles'], raw['total'], room, left))


def test_portrait_tiles_equal_on_bench():
    """the committed tile file covers 0 + 90; 180 / 270 reuse them because the key sets are equal"""
    data, prof = bench()
    k0 = D.layout_pages(data, prof, 0, 'A')['keys']
    assert D.layout_pages(data, prof, 90, 'A')['keys'] == k0
    assert set(tiles()) >= {k for k in k0 if k[0] != D.LINE_TILE}


def test_bench_hashes():
    data, prof = bench()
    t = tiles()
    got_all = {}
    for orient in D.ORIENTS:
        lay = D.layout_pages(data, prof, orient, 'A')
        for page, scene in lay['scenes'].items():
            got_all[(orient, page)] = D.page_hash_v2(data['palette'], orient, P.panel_image(data, scene, t, orient))
            # the software 180 page as the chip draws it gives the same hash
            if orient == 180:
                s180 = D.scale_plane(D.render_scene(D.scene_180(scene), D.TurnedTiles(t)), lay['mode'][2])
                assert D.page_hash_v2(data['palette'], 180, s180) == got_all[(orient, page)]
    sc = D.layout_pages(data, prof, 0, 'A', keyset='rocker5', edit=True)['scenes']['picture']
    edit = D.page_hash_v2(data['palette'], 0, D.panel_image(sc, t, 0))
    assert got_all == PINNED and edit == PINNED_EDIT, (got_all, edit)
    for orient, want in PINNED_EDIT_BOARD.items():
        sc = D.layout_pages(data, prof, orient, 'A', edit=True)['scenes']['picture']  # board key set
        got = D.page_hash_v2(data['palette'], orient, P.panel_image(data, sc, t, orient))
        assert got == want, (orient, got)


def test_one_width():
    """STYLE.md "One width": all pages of a set are equally wide, on the bench panel the menu and every card, in every
    input variant; the 90 / 270 remap can draw every map row of every profile (REMAP_ROW_MIN)"""
    home = bench()[1]
    assert [D.remap_height(36, h) for h in (36, 37, 40, 41, 45, 46, 50)] == [36, 36, 36, 46, 46, 46, 50]
    for inputs in D.INPUTS:
        data = D.load_all(inputs=inputs)
        for prof in data['panels']:
            for orient in (0, 90):
                sets = [D.layout_pages(data, prof, orient, 'A', pages=p)['scenes'] for p in (data['pages'], D.LIVE_PAGES)]
                widths = [{sc.w for sc in s.values()} for s in sets]
                assert [len(w) for w in widths] == [1, 1], (inputs, prof['name'], orient, widths)
                assert prof != home or widths[0] == widths[1], widths
                for sc in [sc for s in sets for sc in s.values()] if orient else []:
                    for o in (90, 270):  # raises PageError at a map row the remap cannot draw
                        P.sram_rows(sc, o, sc.ctx['cell_h'], data['limits']['max_row_height'])


def test_audio_page():
    """the page Sound and the row Volume of the input variants 'audio' and 'dp' (spec/osd/menu_audio.tsv): both pages fit the bench panel at every orientation
    and edit state with the headroom, every volume has its tiles loaded, a change writes map cells only; the hint kind
    `short` keeps the short line; the menu without an overlay has no such page"""
    assert 'audio' not in D.load_all()['pages']
    for inputs in ('audio', 'dp'):
        audio_page(D.load_all(inputs=inputs), bench()[1], inputs)


def audio_page(data, prof, inputs):
    assert 'audio' in data['pages']
    variant, head = data['style']['default_variant'], data['style']['sram_headroom_words']
    base = D.load_menu(data['menu_path'], 'audio', D.RELEASE_VERSION)
    lo, hi, step = data['values'][('menu', 'Volume')]
    assert (lo, hi) == (0, 100)
    for orient in D.ORIENTS:
        for edit in (False, True):
            lay = D.layout_pages(data, prof, orient, variant, edit=edit)
            assert lay['sram']['free'] >= head, (orient, edit, lay['sram'])
            for sc in (lay['scenes']['audio'], lay['scenes']['menu']):
                assert sc.w * lay['mode'][2] <= lay['viewer'][0] and sc.h * lay['mode'][2] <= lay['viewer'][1]
            for v in range(lo, hi + 1, step):
                D.value_change(sc, 'Volume', v)
    ctx = lay['ctx']
    hint = next(r for r in base if r['kind'] == 'hint')
    assert hint['vkind'] == 'short' and D.hint_text(ctx, 'list', True) != D.hint_text(ctx, 'list', False)
    print('audio page (%s): fits, %d words free at the least headroom %d' % (inputs, lay['sram']['free'], head))


def test_places():
    """STYLE.md "Position": every preset x profile x orientation x page fits with the margin; the viewer box of a
    preset survives the turn to the panel frame and back (only the step rounding moves it, inward); defaults: menu
    pages bottom left, the quick card bottom / centre"""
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
                assert lay['place'][page] == ('bottom_left' if page in D.MENU_PAGES else 'bottom'), (page, lay['place'])
                assert lay['origin'][page] == table[lay['place'][page]]
                for preset in D.PLACES:
                    hx, py = table[preset]
                    # at 90 the card starts behind the part of its last band that is wider than the card
                    py += (-scene.w % scene.ctx['tile_w']) * sc if orient == 90 else 0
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


def test_second_stream():
    """the hint line and the page stream of each board (spec/osd/README.md "Page stream of a second board")"""
    data = D.load_all()
    keys = data['keys']
    assert keys['boards'] == {'pcb800869': 'rocker3', 'rtd2556t_97': 'buttons5'}, keys['boards']
    assert [D.board_keyset(keys, b) for b in ('pcb800869', 'rtd2556t_97', 'a board without a menu')] == ['rocker3', 'buttons5', 'rocker3']
    assert [D.second_stream(keys, b) for b in ('pcb800869', 'rtd2556t_97', 'a board without a menu')] == [None, 'rtd2556t_97', None]
    assert data['keyset'] == 'rocker3'
    assert D.menu_set(2) == D.PAGES and D.menu_set(0) == tuple(p for p in D.PAGES if p != D.LED_PAGE) and D.LED_PAGE in D.PAGES
    assert keys['hints'][('buttons5', 'list')][0].split() == ['{up}{down}', 'choose', 'MENU', 'open', 'EXIT', 'back']
    # both boards have two LEDs, so their streams have the same pages (a board without LEDs: every page after the LED page one lower), and the
    # second one has a frame memory: its two pages in the place of Source are the last of the menu set, the live pages after them are two higher
    num = {}
    for tree in ('', os.path.join('variant', 'rtd2556t_97')):
        with open(os.path.join(ROOT, tree, 'ip', 'osd', 'osd_tiles.h'), encoding='utf-8') as f:
            num[tree] = {n: int(v) for n, v in re.findall(r'^#define OSD_PG_PAGE_(\w+)\s+(\d+)u', f.read(), re.M)}
    assert D.board_leds('rtd2556t_97') == D.board_leds('pcb800869') == 2 and 'LED' in num['']
    at = len(D.PAGES)
    assert D.menu_set(2, (D.MEM_OVER,)) == D.PAGES + ('fields', 'turn') and D.menu_set(2, (D.HDMI2_OVER,)) == D.PAGES
    assert D.board_overs('rtd2556t_97') == D.BOARD_OVERS == (D.MEM_OVER, D.HDMI2_OVER) and D.board_overs('pcb800869') == D.OVERS == ()
    assert num[os.path.join('variant', 'rtd2556t_97')] == dict({n: v + 2 * (v >= at) for n, v in num[''].items()}, FIELDS=at, TURN=at + 1), num


def test_ofl_letters():
    """the letter files (tools/osd_mockup.py glyphs) name the licence like the tile files"""
    names = [n for n in sorted(os.listdir(D.OSD)) if n.startswith(('glyphs_', 'letters_')) and n.endswith('.txt')]
    assert len(names) > 1
    for name in names:
        with open(os.path.join(D.OSD, name), encoding='utf-8') as f:
            text = f.read(1500)
        assert 'third_party/inter/OFL.txt' in text and 'OFL-1.1' in text, name


def test_mark_of_an_interlaced_picture():
    """a unit column `|i` gives the row ten more codes before its text strips, the even digits with the i in their cell; the
    same number of cells as without it"""
    data, prof = bench()
    ctx = D.layout_pages(data, prof, 0, 'A', pages=D.LIVE_PAGES)['scenes']['details'].ctx
    r = next(q for q in D.load_menu(data['menu_path'], 'details', D.RELEASE_VERSION) if q['label'] == 'Resolution')
    plain = dict(r, unit='')
    assert D.row_mark(r) == 'i' and D.row_mark(plain) == '' and D.strip_base(r) == D.strip_base(plain) + 10
    codes, before = D.span_codes(ctx, r, 33), D.span_codes(ctx, plain, 33)
    at = D.strip_base(plain)
    assert codes[:at] == before[:at] and codes[at + 10:] == before[at:]
    assert [k[1] for k in codes[at:at + 10]] == [c + ('i' if c in D.MARK_DIGITS else '') for c in '0123456789']
    try:
        D.span_codes(ctx, dict(r, unit='|ii'), 33)
    except D.LayoutError:
        return
    raise AssertionError('a mark of two characters taken')


def test_short_names_before_smaller_text():
    """a page over the memory gives up one name at a time and keeps the text size of its set (short_steps)"""
    data, prof = bench()
    ctx = D.layout_pages(data, prof, 0, 'A', pages=D.LIVE_PAGES)['scenes']['details'].ctx
    lines = D.load_menu(data['menu_path'], 'details', D.RELEASE_VERSION)
    steps = D.short_steps(ctx, lines)
    assert steps[0] == (frozenset(), True) and steps[1] == (frozenset({'Back'}), True) and steps[-1] == (True, False)
    assert all(a[0] < b[0] for a, b in zip(steps[:-2], steps[1:-1])), steps
    assert len(D.short_steps(ctx, D.load_menu(data['menu_path'], 'picture', D.RELEASE_VERSION))) == 3


if __name__ == '__main__':
    for name, fn in sorted(globals().items()):
        if name.startswith('test_') and callable(fn):
            fn()
    print('test_osd_design: PASS')
