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
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_osd_page as P  # noqa: E402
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
# Contrast, the first number of the page picture now
PINNED = {
    (0, 'menu'): '07570f6b352efa96861d6cb10f275ed26c5d8fcb80fff180725acebcbacf22b6',
    (90, 'menu'): '9ee7d0e77763a8fdef156555fb2b9aeb459b7f8e6f6116236b7ad56abcdcf948',
    (180, 'menu'): 'bccf3c5055e38527075a5353ed46242dc7cd1d907f2d58b63b9ed24e5fac418b',
    (270, 'menu'): '5ee0067c24c4ea59e3d79661174a918b118371c382da04d6ff05a49b3b62b29c',
    (0, 'picture'): '2ee9f9311b54de959a6c1af36c5408c17f6b49136104b1284a4833da181f6b4b',
    (90, 'picture'): 'e102d2b2e704c429241305b550f9572c2657495c54ffb52417728ecebb4de584',
    (180, 'picture'): '7c2a07cd14eadd3cc97c7da126edc1f71ed343ace75db963268db96cbf92ad91',
    (270, 'picture'): '1f4e3c3c3cca8a9d9484a39058de82f819100fd6c6183330b2b5f70726e7b773',
    (0, 'white'): '0c453ca81b510c9ec030a489d1bf1f5a80d9162e16d55d75a088e83a2727da19',
    (90, 'white'): 'fbfca420f387669399f3a825a955cabba0e73b8f9d650568ca5418407af56688',
    (180, 'white'): '7ba573159d855bf7d4c323e4ac602a670339aaa767f9065c7a114c864e347541',
    (270, 'white'): 'c0e8e2be86a4789a558e81848f725df902883bbfac2ca1a594db110a41cf3e99',
    (0, 'hub'): '60d724754b6a6304720995a31da6bc76b5a8569f315892237c0e968ec4c557a4',
    (90, 'hub'): '33b98666f1c67b02698d438e14f9a1b5f484ba128ce779ad3c1c4f555102e6f7',
    (180, 'hub'): '84fab27a005b41865f2a3c999ba9481c375097713990725e76f3d5160512d7fd',
    (270, 'hub'): '609801f08a96899dd5e4099e782d693ea4f2a8e0f48f243d4c2657950bcb0da4',
    (0, 'colour'): '61b6301498f2e0a69ccc7158fcaa310973c6b9e044ee474d88718c9c87d15400',
    (90, 'colour'): '20fdc76a57b7936066d6e639eec5bcf5995fa9584d4773d2cb2d0fd818287731',
    (180, 'colour'): '99f5763c2f0876fcabf421638204de7bc43a9e1455a0bf36dd504e026750fe13',
    (270, 'colour'): '389541366262e9130a22bb56ea37974400b19e1fa97d5848e5eb2d2233105a3b',
    (0, 'osd'): '1158f4f9bec00289e2d86469e4719471ff10c9ef02fe6f11cc0cb130dc145016',
    (90, 'osd'): 'bf5b33cfb82fe4e8a326d2c7db68010d421e6d349cc2d45d5a4c33c171cd412f',
    (180, 'osd'): 'ab13a5d73b3e823d195faaa70a3e62483504fddcd53e695a661a5217283f23a9',
    (270, 'osd'): '860fe7508de0489e1d95cfd46f28e6802c911da067cee85f6c17eb7f4782c96b',
    (0, 'led'): 'dff6d964e52c438f043193b2db4f4d719b556ce4da25ad51ef20b60f0cfc44e2',
    (90, 'led'): '0863c64d273a054bd534bba84439cdff5e8c818c9ef28cca9f76463b468bf32c',
    (180, 'led'): '128461bfbb7b55cdb310d7dad60dfcc88623d9a61115f2f54e5ab05550787ee9',
    (270, 'led'): 'cc761484b256739fdd86d39bdabcd42c0261f7a502a66423c5a00bad729c560c',
    (0, 'look0'): '7a903c6629021efa6bb6ba56236f3d67b85bf6b9edc87bf020a758607afba196',
    (90, 'look0'): '841c1629d151287b63acf0c7e0a581f11bf5a256af2ea8ba86b63d884c3eefa9',
    (180, 'look0'): '2e9e250ac7f72bd088df4e54e8483d019db4fcc29c157230bb277801625b5d43',
    (270, 'look0'): 'cfc9660b4d2f7a9da064fe139c578dda35371dca34eb4a29a1f8c4aae96341b5',
    (0, 'look1'): '38e2e21721643985d5c9037d6bb29040ea86163fb390a7e7f98e0bd8fd4103e1',
    (90, 'look1'): '0c2a4f1b3dccf755beb8652456aa0c52f065e2c5d9de3263a94b84ff9a9e83e4',
    (180, 'look1'): '3b39680327e1da60206f84291984dcb328570d56504337b39aff00b3480e2f00',
    (270, 'look1'): '88ac7ae65c99c2e104c980611211a1e3775c29ec411a4fd6bb56009e46d3d5cf',
    (0, 'look2'): '8cf0c42c5f77dc145d570fde4eae6c5e50d9217f8f155208aadfe6d0c6662a6d',
    (90, 'look2'): '6e268b8683e4effa2ee6cfb46ec2742f8f37f6ab41a66d08e494826aa846f7bf',
    (180, 'look2'): '3ef00f3a9ed0ec48a727e9052ea599da3e49eb72cbc772f6c25e723b6c115f1b',
    (270, 'look2'): '0530411a5a1b7de455e3fe20849ea62fbb5e2a408bb5d4d9fa7892348b824851',
    (0, 'settings'): '33cf514549875b967c2728e15ec6510a8293a8324eb2efe7e7cabe6a4a63c2ad',
    (90, 'settings'): 'a897e5faeb0d0ebc7c7505d7de395a8b04d923bb750302d99e0f67e9ab77c8ba',
    (180, 'settings'): '3be01469686caad12c7651de3d96c0610b974c7e7a1f2325af05bf970cd4f7a3',
    (270, 'settings'): 'df4e65598a335de9c0cfdc976c2e38ae1a895a515b0ea42e76653536af661438',
    (0, 'quick'): '463ed0a8e50120d776990448e2f6885dff8bc090c165cb250ca25b2b2eb71adb',
    (90, 'quick'): 'c1f94f207c90605d222cae741400860a47392b0b25a28addded426f8eb667fb1',
    (180, 'quick'): 'd924daf5839318420760b49f0a75711eef2fc394ee504fc4a3eeaead4717d001',
    (270, 'quick'): '40d245ff39eb9cc8709bc64ee3d3ef4e14234fb818cefcc1beec48decbabf011',
}
PINNED_EDIT = 'be49a38e93ddf558f5a1b96a8cdb3088924d3327272e2517b4e8fc69d5fd8ce6'  # picture page, orientation 0, key set rocker5, Contrast in value-edit state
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
    0: 'c2b73718fa5176e6b1b190420e36818d125f8b1cef8cea042e1404e9ebb8a527',
    90: '9eb25cc725bc6379b7e5759c32d98f1da69c119bb96923a0de4065898fcc315a',
    180: '880eab9160b43e133f710490ac7790c38ff756e22e61f26fd010303847850e0a',
    270: 'bbe722aed74ce8936f3a207b95fc05b4e0058b206255498207deac62d7ccbb58',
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
    assert [r.get('label_forms') for r in nosig] == [['Input', 'Settings']], nosig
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
    """STYLE.md "Memory": what the bench profile's pages need of the pool banks (budget.toml) fits them with the worst key
    set: the tiles that are no text, zero-run packed, and every letter and text (README.md "Text from single letters",
    counted for all key sets together)"""
    import gen_osd_page as G
    data, prof = bench()
    t = tiles()

    texts, letters = set(), D.read_glyph_file(G.GLYPH_FILE % (prof['name'], 'A'))
    store = G.TextStore.__new__(G.TextStore)  # its letter records alone: no pool, no texts
    store.glyphs, store.glyph_no, store.gdata = letters, {}, []
    for em, c in letters:
        store.glyph(em, c)

    def packed(lay, key):
        cw, ch = lay['mode'][:2]
        if key[0] == 's':  # a text: its record = baseline, letter count, two bytes a letter, two bytes of table
            texts.add((key[1], key[2]))
            return 0
        return len(G.zr_pack(G.pack_tile_2bit(t[key], cw, ch)))
    fl = D.flash_sets(data, prof, 'A', size=packed)
    assert set(fl['keysets']) == set(data['keys']['sets'])
    room = D.flash_room()
    raw = D.flash_sets(data, prof, 'A')
    text = sum(len(r) + 2 for r in store.gdata) + sum(4 + 2 * len(s) for s, _em in texts)
    assert len(texts) > 50 and text > 8000, (len(texts), text)
    fl['total'] += text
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
    assert D.menu_set(2) == D.PAGES and D.menu_set(0) == tuple(p for p in D.PAGES if p not in D.LED_PAGES) and set(D.LED_PAGES) < set(D.PAGES)
    assert keys['hints'][('buttons5', 'list')][0].split() == ['{up}{down}', 'choose', 'MENU', 'open', 'EXIT', 'back']
    # both boards have two LEDs, so their streams have the same pages (a board without LEDs: every page after the LED pages lower)
    num = {}
    for tree in ('', os.path.join('variant', 'rtd2556t_97')):
        with open(os.path.join(ROOT, tree, 'ip', 'osd', 'osd_tiles.h'), encoding='utf-8') as f:
            num[tree] = {n: int(v) for n, v in re.findall(r'^#define OSD_PG_PAGE_(\w+)\s+(\d+)u', f.read(), re.M)}
    assert D.board_leds('rtd2556t_97') == D.board_leds('pcb800869') == 2 and 'LED' in num['']
    assert num[os.path.join('variant', 'rtd2556t_97')] == num[''], num


def test_ofl_letters():
    """the letter files (tools/osd_mockup.py glyphs) name the licence like the tile files"""
    names = [n for n in sorted(os.listdir(D.OSD)) if n.startswith(('glyphs_', 'letters_')) and n.endswith('.txt')]
    assert len(names) > 1
    for name in names:
        with open(os.path.join(D.OSD, name), encoding='utf-8') as f:
            text = f.read(1500)
        assert 'third_party/inter/OFL.txt' in text and 'OFL-1.1' in text, name


if __name__ == '__main__':
    for name, fn in sorted(globals().items()):
        if name.startswith('test_') and callable(fn):
            fn()
    print('test_osd_design: PASS')
