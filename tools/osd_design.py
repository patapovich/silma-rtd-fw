#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""osd_design.py - Silma OSD style v2 (spec/osd/STYLE.md): density rule, page scenes, SRAM fit, page hash v2.

Pure functions, no FreeType: glyph tiles come from a tile source (tools/osd_mockup.py renders them with FreeType; the
host test reads the committed tile file of the bench profile). Inputs: spec/osd/style.tsv (numbers of STYLE.md),
style_palette.tsv, menu.tsv (page text), panel_profiles.tsv, font_inter_metrics.tsv (advances and ink extents in font
units), limits.tsv (chip limits, through tools/osd_layout.py).

Frames. "Viewer" pixels: the panel as the user sees it after turning it (orientation 90 / 270 swap width and height).
"Plane" pixels: the OSD before double size (scale 1 or 2). The scene is built in the viewer frame; the panel frame
(what the scaler outputs and the hash covers) is the viewer crop turned by the orientation (page_hash.md v2).

Sliders. Every range item shows a track with a fill and its number; the slider tiles are pure
geometry (slider_tile), keys ('k', pos, filled steps, em); a value change rewrites map cells only (value_change).
Hint line: generated from the board's key set (spec/keys/hints.tsv), never fixed text. Only variant A is built.

Text. 2-bit cells are a fixed tile_w wide, so a label is rendered whole (proportional, anti-aliased) into a strip and
cut into tiles of tile_w x cell_h; live numbers use one centred digit per cell. Tile keys: ('s', text, em, align, i)
and ('d', digit, em). Tile pixels are levels 0-3; a cell maps level k to its colour entry k (level 0 = entry 0 =
clear, so the windows under the text show through).
"""
import collections
import hashlib
import math
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from osd_layout import LayoutError, read_table, load_limits  # noqa: E402
import target  # noqa: E402
from silmalib import values  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OSD = os.path.join(ROOT, 'spec', 'osd')
ORIENTS = (0, 90, 180, 270)
VARIANTS = ('A',)  # STYLE.md "Variants": B (edge rail) and C (bottom bar) were dropped


def board_leds(board=None):
    """how many of the lines led 1 and led 2 the file of a board has (default: the board the tool works for)"""
    pins = values.read(ROOT, 'board', board or target.board())
    return sum(pins.get('pins', 'led %d' % n) is not None for n in (1, 2))


# the page of the status LEDs (spec/led_menu.md "Boards with fewer LEDs"): not on a board without LEDs (USER Amendment 10);
# with one LED its colour rows offer On | Off (On = the board's LED)
LED_PAGE = 'led'
LED_COLOURS = 'Green|Red|Off'
LED_ONE = ('On', 'Off')
LEDS = board_leds()
SHOWN_PANEL = target.load(ROOT).panel    # the name of the panel's file, which the row Panel of the info page shows


def board_memory(board=None):
    """a board with a frame memory: the one whose never-write table for it is there (make FRAMEMEM=1 asks for the same file)"""
    return os.path.exists(os.path.join(ROOT, 'spec', 'board', '%s_mem_never_write.tsv' % (board or target.board())))


# the pages of such a board that open in place of another one, while an interlaced picture is shown and with any other input
# (README.md "Page of an interlaced input", "Page Source with a frame memory"): page -> the page it stands in for. No row opens it by its title, which is the other one's
MEM_OVER = 'menu_mem.tsv'
STAND_INS = {'fields': 'colour', 'turn': 'colour'}
# the page of the analog input opens in place of another one too, while a picture of that input stands (README.md "Rows of the analog
# input"): it is in the menu of the input variants with menu_vga.tsv, and its rows are its own
VGA_PAGE = 'vga'
OPENS_FOR = dict(STAND_INS, **{VGA_PAGE: 'colour'})
MEMORY = board_memory()
# the rows of a board with a second HDMI connector (README.md "Input rows with a second HDMI connector")
HDMI2_OVER = 'menu_hdmi2.tsv'
BOARD_OVERS = (MEM_OVER, HDMI2_OVER)


def board_second_hdmi(board=None):
    """a board with a second HDMI connector: its file has the section [hdmi 2]"""
    return 'hdmi 2' in values.read(ROOT, 'board', board or target.board()).sections


def board_overs(board=None):
    """the overlay files of BOARD_OVERS that the menu of @board has (default: the board the tool works for)"""
    return tuple(f for f, on in zip(BOARD_OVERS, (board_memory(board), board_second_hdmi(board))) if on)


OVERS = board_overs()


def menu_set(leds, overs=()):
    """the menu set of a board with @leds LEDs and the overlay files @overs (board_overs()); quick = the brightness card of the closed menu
    (STYLE.md "Quick card")"""
    return (('menu', 'picture', 'white', 'hub', 'colour', 'osd') + ((LED_PAGE,) if leds else ()) + ('settings', 'quick') +
            (tuple(STAND_INS) if MEM_OVER in overs else ()))


PAGES = menu_set(LEDS, OVERS)
MENU_PAGES = ('menu', 'picture', 'white', 'hub', 'colour', 'audio', 'osd', LED_PAGE, 'settings', 'details', 'system') + tuple(OPENS_FOR)  # pages placed by the "OSD position" setting
# pages with live digit runs refreshed while shown (STYLE.md "Info values"): laid out as their own set, so the set
# above (its cell mode, text size and pinned hashes) stays as it is; signal = the card of EV_OSD_SIGNAL at the quick
# card place
LIVE_PAGES = ('details', 'signal', 'system', 'nosig', 'refused', 'start1', 'start2', 'start3')  # page ids in this order after PAGES (svc_osd: live = id >= details)
# STYLE.md "Position": the nine viewer-relative presets, index = setting value (row by row, top-left first)
PLACES = ('top_left', 'top', 'top_right', 'left', 'centre', 'right', 'bottom_left', 'bottom', 'bottom_right')
GLYPH_NAMES = {'up': '\u2191', 'down': '\u2193', 'left': '\u2190', 'right': '\u2192'}  # spec/keys/hints.tsv names
TRANSPARENT = 0xFF
HASH_VERSION = 'v2'
DIGITS = '0123456789'
DIGIT_DASH = '-'  # a live digit cell with no value (lib/info_calc info_dash): loaded on the live pages only
BLANK_MAX = 255  # limits.tsv blank cell width 1-255
# narrowest blank cell drawn as its width: a blank of 1-5 px followed by another cell, or of 1-3 px at the row end,
# draws another picture (D CRC against wider blanks); 6 px and wider always match [
# ]
BLANK_MIN = 6
# lowest row height drawn as given: a 1-line row draws another picture than the line it stands for; 2 lines match
ROW_MIN_H = 2
# at 90 / 270 one map row below this height takes every character of the page away, 10 and more draw right, so no gap
# between rows is lower [2, 3, 4, 6, 8, 9 against 10-14, 16, 17, 20 at 270]
REMAP_ROW_MIN = 10
# a row of tiles draws other pixels when the map row the remap walks right before it (at 90 the row above, at 270 the
# row below) is lower than this: 16 and 17 lines draw right, 10-15 do not;
# tools/gen_osd_page.py joined
REMAP_TEXT_GAP = 16


def gap_blanks(width, col=0):
    """clear (col 0) or coloured blank cells for a gap of @width pixels: as few cells as BLANK_MAX allows, equal
    widths, none below BLANK_MIN (LayoutError for a gap 1..BLANK_MIN - 1)"""
    if width <= 0:
        return []
    if width < BLANK_MIN:
        raise LayoutError('blank gap of %d px is below the narrowest drawn blank (%d px)'
                          % (width, BLANK_MIN))
    n = -(-width // BLANK_MAX)
    return [('b', width // n + (1 if k < width % n else 0), col) for k in range(n)]
# Release version drawn on the info page (menu.tsv {version}): the one default of layout_pages, the mockups and the
# pinned host hashes (a build with another version draws other text, so other hashes).
RELEASE_VERSION = '0.3.0'


# ---------------------------------------------------------------- data
def rnd(x):
    """Round half up, the one rounding rule of every em-derived length (STYLE.md "Rounding")."""
    return int(math.floor(x + 0.5))


def load_numbers(path):
    out = {}
    for r in read_table(path):
        v = r['value']
        out[r['item']] = float(v) if re.fullmatch(r'-?\d+(\.\d+)?', v) else v
    return out


def load_panels(path):
    return [{'name': r['name'], 'w': int(r['h_active']), 'h': int(r['v_active']), 'diag_in': float(r['diagonal_in']),
             'orient': int(r['orientation']), 'em_max': int(r['em_max']), 'note': r['note']} for r in read_table(path)]


def drawn_profile(profiles, w, h, diagonal):
    """the profile a panel of this resolution and (within 2 %) this diagonal takes: the first such row whose tiles are committed
    (spec/osd/tiles_<name>_A.txt); None for a panel of another size"""
    for p in profiles:
        if (p['w'], p['h']) == (w, h) and abs(p['diag_in'] - diagonal) <= 0.02 * diagonal and \
                os.path.exists(os.path.join(OSD, 'tiles_%s_A.txt' % p['name'])):
            return p
    return None


def load_font_metrics(path):
    head = {}
    for line in open(path, encoding='utf-8').read().splitlines():
        if line.startswith('#@ '):
            k, v = line[3:].split(None, 1)
            head[k] = v.strip()
    glyphs = {}
    for r in read_table(path):
        glyphs[int(r['code'], 16)] = tuple(int(r[k]) for k in ('advance', 'x_min', 'x_max', 'y_min', 'y_max'))
    return {'upm': int(head['upm']), 'cap': int(head['cap']), 'font': head.get('font', ''), 'glyphs': glyphs,
            'sha256': head.get('font_sha256')}


def _lin(c):
    c /= 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def _srgb(v):
    v = v * 12.92 if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055
    return max(0, min(255, int(v * 255 + 0.5)))


def mix_colour(fg, bg, k, levels=3):
    """Linear-light mix of fg over bg at coverage k / levels (style_palette.tsv mix rows)."""
    a = k / levels
    return tuple(_srgb(a * _lin(f) + (1 - a) * _lin(b)) for f, b in zip(fg, bg))


def load_style_palette(path):
    """16 entries (R, G, B, name); mix rows 'fg/bg/k' are computed from the named base entries."""
    rows = read_table(path)
    base = {r['name']: (int(r['R']), int(r['G']), int(r['B'])) for r in rows if not r['mix']}
    pal = {}
    for r in rows:
        if r['mix']:
            fg, bg, k = r['mix'].split('/')
            rgb = mix_colour(base[fg], base[bg], int(k))
        else:
            rgb = base[r['name']]
        pal[int(r['index'])] = rgb + (r['name'],)
    if sorted(pal) != list(range(16)):
        raise LayoutError('style palette: need exactly the indexes 0-15')
    return [pal[i] for i in range(16)]


def rel_luma(rgb):
    return 0.2126 * _lin(rgb[0]) + 0.7152 * _lin(rgb[1]) + 0.0722 * _lin(rgb[2])


def contrast_ratio(a, b):
    """WCAG 2 contrast ratio of two sRGB colours (STYLE.md "Contrast")."""
    la, lb = rel_luma(a), rel_luma(b)
    return (max(la, lb) + 0.05) / (min(la, lb) + 0.05)


def entry(palette, name):
    for i, e in enumerate(palette):
        if e[3] == name:
            return i
    raise LayoutError('unknown palette name %r' % name)


def ramp(palette, fg, bg):
    """2-bit cell colours for text fg over a window of colour bg: (clear, mix 1/3, mix 2/3, fg).

    Chip rule (CAPABILITIES, README "Multi-bit glyphs"): entries of levels 0 and 3 share bit 3, levels 1 and 2 too.
    """
    out = (entry(palette, 'clear'), entry(palette, '%s_%s_1' % (fg, bg)), entry(palette, '%s_%s_2' % (fg, bg)),
           entry(palette, fg))
    if (out[0] ^ out[3]) & 8 or (out[1] ^ out[2]) & 8:
        raise LayoutError('ramp %s over %s breaks the 2-bit colour pairing rule: %r' % (fg, bg, out))
    return out


def slider_ramp(palette, track, fill):
    """2-bit cell colours of a slider tile: (clear, track, fill, text); the same pairing rule as ramp()."""
    out = (entry(palette, 'clear'), entry(palette, track), entry(palette, fill), entry(palette, 'text'))
    if (out[0] ^ out[3]) & 8 or (out[1] ^ out[2]) & 8:
        raise LayoutError('slider %s / %s breaks the 2-bit colour pairing rule: %r' % (track, fill, out))
    return out


def load_keys(tree):
    """spec/keys: hint lines per (key set, state); the key set of each board of the firmware (its file in hw/boards/), the first board first."""
    kd = os.path.join(tree, 'spec', 'keys')
    hints = {(r['keyset'], r['state']): (r['text'], r['text_short']) for r in read_table(os.path.join(kd, 'hints.tsv'))}
    first = target.first_board(tree)
    boards = {b: values.read(tree, 'board', b).get('board', 'buttons') for b in sorted(target.boards(tree), key=lambda b: b != first)}
    return {'hints': hints, 'boards': boards, 'sets': sorted({k for k, _ in hints})}


def load_lines(tree):
    """spec/osd/lines.tsv: {(page, row label): {choice, '' = the row itself: text}} of the bottom line"""
    out = {}
    for r in read_table(os.path.join(tree, 'spec', 'osd', 'lines.tsv')):
        mine = out.setdefault((r['page'], r['label']), {})
        if r['choice'] in mine:
            raise LayoutError('lines.tsv: two lines of %s / %s / %s' % (r['page'], r['label'], r['choice']))
        mine[r['choice']] = r['text']
    return out


def arrows(text):
    """@text of spec/keys/hints.tsv with the glyphs of its arrow names"""
    for name, glyph in GLYPH_NAMES.items():
        text = text.replace('{%s}' % name, glyph)
    return text


def board_keyset(keys, board=None):
    """the key set of the OSD's hint line for @board (default: the board the tool works for); that of the first board for a name that
    is no board of the firmware yet, whose trial image takes its pages"""
    own = keys['boards']
    return own.get(board or target.board(), next(iter(own.values()), None))


def second_stream(keys, board=None):
    """the name of @board (default: the board the tool works for) when it has a page stream of its own beside that of the
    first board, None for the first one and for a board that takes the first one's (spec/osd/README.md "Page stream of a
    second board")"""
    board = board or target.board()
    return board if board in list(keys['boards'])[1:] else None


def load_values(path):
    """spec/menu/values.tsv: {(page, label): (min, max, step)} of the number items."""
    return {(r['page'], r['label']): (int(r['min']), int(r['max']), int(r['step'])) for r in read_table(path)}


def board_rows(rows, leds):
    """the menu @rows of a board with @leds LEDs (LED_PAGE above): none = no LED page and no row that opens it"""
    if leds > 1:
        return rows
    title = [r['label'] for r in rows if (r['page'], r['kind']) == (LED_PAGE, 'title')]
    if leds == 0:
        return [r for r in rows if r['page'] != LED_PAGE and not (r['vkind'] == 'page' and r['label'] in title)]
    out = []
    for r in rows:
        if r['page'] == LED_PAGE and r['choices'] == LED_COLOURS:
            r = dict(r, choices='|'.join(LED_ONE), value=LED_ONE[1] if r['value'] == LED_ONE[1] else LED_ONE[0])
        out.append(r)
    return out


def read_menu(path, leds=None):
    """menu rows of the board (board_rows; @leds: default the board the tool works for) from @path: a menu.tsv path, or (menu.tsv path, overlay path, ...) of an input variant (INPUTS): an overlay
    row replaces the menu.tsv row of the same page, kind and label in place (row order and numbers stay). A row that
    menu.tsv does not have names its place in the overlay's column `before`: the label of the row of its page it goes
    before, `-` = after the last one; rows of a page that menu.tsv does not have follow the last page in file order (spec/osd/README.md "Audio
    page"). A new row that two overlays have alike is one row, at the place the first one gives it"""
    leds = LEDS if leds is None else leds
    if isinstance(path, str):
        return board_rows(shown_names(label_forms(read_table(path))), leds)
    base, overs = path[0], path[1:]
    rows = shown_names(label_forms(read_table(base)))
    key = [(r['page'], r['kind'], r['label']) for r in rows]
    base_key = list(key)
    for over, r in [(o, r) for o in overs for r in shown_names(label_forms(read_table(o)))]:
        k = (r['page'], r['kind'], r['label'])
        before = r.pop('before', '')
        if before or r['page'] not in {p for p, _, _ in base_key}:
            at = [i for i, x in enumerate(key) if x[0] == r['page'] and x[2] == before] if before else [len(rows)]
            if before == '-':
                at = [max(i for i, x in enumerate(key) if x[0] == r['page']) + 1]
            if k in key and k not in base_key and same_row(rows[key.index(k)], r):
                continue    # the overlay before this one has it
            if len(at) != 1 or k in key:
                raise LayoutError('%s: row %r is no new row before one row %r of its page' % (over, k, before))
            rows.insert(at[0], r)
            key.insert(at[0], k)
            continue
        if key.count(k) != 1:
            raise LayoutError('%s: row %r is not one row of %s' % (over, k, base))
        if 'label_forms' in rows[key.index(k)] and 'label_forms' not in r:
            raise LayoutError('%s: row %r drops the label forms of %s' % (over, k, base))
        rows[key.index(k)] = r
    return board_rows(rows, leds)


def same_row(a, b):
    """two table rows that differ in their note at most"""
    return {k: v for k, v in a.items() if k != 'note'} == {k: v for k, v in b.items() if k != 'note'}


def label_forms(rows):
    """@rows with the label forms of an enum line split off: its label column `A|B` names one label per choice (the
    row's key and built label = A, r['label_forms'] = [A, B]; the no signal card's settings reset form, spec/keys/
    README.md "Settings reset at power-on") [one enum record changes label and value together]"""
    for r in rows:
        if '|' not in r['label']:
            continue
        forms = [t for t in r['label'].split('|') if t]
        if len(forms) < 2:
            raise LayoutError('row %r: label forms need two labels or more' % r['label'])
        if r['kind'] != 'line' or r['vkind'] != 'enum' or len(forms) != len([c for c in r['choices'].split('|') if c]):
            raise LayoutError('row %r: label forms only on an enum line, one per choice' % r['label'])
        r['label'], r['label_forms'] = forms[0], forms
    return rows


def shown_names(rows):
    """@rows with the bracketed names at the end of an enum item's choices opened: `A|B|(C)` = choices A|B|C and
    r['shown'] = 1, the number of names that the row can show but no key chooses (README.md "Loaded names")"""
    for r in rows:
        opts = r['choices'].split('|')
        shown = [c for c in opts if c[:1] == '(' and c[-1:] == ')']
        if not shown:
            continue
        if (r['kind'], r['vkind']) != ('item', 'enum') or opts[-len(shown):] != shown or len(opts) - len(shown) < 2:
            raise LayoutError('row %r: names in brackets only after two choices or more of an enum item' % r['label'])
        r['choices'] = '|'.join(c[1:-1] if c in shown else c for c in opts)
        r['shown'] = len(shown)
    return rows


def key_choices(r):
    """the choices of enum row @r a key can pick: all but the names that are only shown (shown_names)"""
    ch = r['choices'].split('|')
    return ch[:len(ch) - r.get('shown', 0)]


def load_menu(path, page, version, panel=None):
    """rows of @page (@path as read_menu takes it); {version} = @version, {panel} = the name of the
    panel's file, {native} = the active size of the panel profile @panel (static texts drawn whole at build time, STYLE.md
    "Info values"; without @panel the first profile's)"""
    lines = [r for r in read_menu(path) if r['page'] == page]
    if not lines:
        raise LayoutError('no page %r in %s' % (page, path))
    if panel is None:  # the first profile of panel_profiles.tsv = the bench panel
        base = path if isinstance(path, str) else path[0]
        panel = load_panels(os.path.join(os.path.dirname(base), 'panel_profiles.tsv'))[0]
    for r in lines:
        for k in ('label', 'value', 'choices'):
            r[k] = r[k].replace('{version}', version).replace('{panel}', SHOWN_PANEL).replace(
                '{native}', '%d × %d' % (panel['w'], panel['h']))
    return lines


# input variants of the page stream (spec/osd/README.md "Input rows in DP builds"): name -> menu overlay files of
# spec/osd/ (read_menu) and the code banks of its tile pool. None = the one-input menu without the page Audio (LAB). Both
# pools fill banks 3, 4 and then the growth bank 7, which also holds the large map images of the stream (gen_osd_page.py
# spill_secs) [bank 5 was the last one until 2026-12-23; the DP code needed that bank, and bank 2 had no room
# for the records of the Contrast and Colour rows; bank 7 keeps budget.toml bank7_code_reserve_bytes for code]
# The third entry: the menu set's pages of the stream (PAGES; the live pages follow). 'audio' = the images with the audio
# output and one input; the DP menu has the same rows (lib/audio_image.h; README.md "Audio page") but those of menu_hdmi.tsv
INPUTS = {None: ((), (3, 4, 7), PAGES), 'audio': (('menu_audio.tsv', 'menu_hdmi.tsv'), (3, 4, 7), PAGES + ('audio',)),
          'dp': (('menu_audio.tsv', 'menu_dp.tsv'), (3, 4, 7), PAGES + ('audio',)),
          # the images with the analog input, without and with the DP receiver; `vga_mute` = without the audio output. Their streams are
          # made by the build (tools/gen_pair.py), none is committed. Without menu_hdmi.tsv: the page Signal has no OSD memory for its row
          # beside the names of the inputs (65 words over at 90 degrees)
          'vga': (('menu_audio.tsv', 'menu_vga.tsv', 'menu_hdmi_vga.tsv'), (3, 4, 7), PAGES + ('audio', VGA_PAGE)),
          'vga_mute': (('menu_vga.tsv', 'menu_hdmi_vga.tsv'), (3, 4, 7), PAGES + (VGA_PAGE,)),
          'dp_vga': (('menu_audio.tsv', 'menu_vga.tsv', 'menu_dp_vga.tsv'), (3, 4, 7), PAGES + ('audio', VGA_PAGE))}
VGA_INPUTS = ('vga', 'vga_mute', 'dp_vga')


def load_all(tree=ROOT, inputs=None, own=OVERS):
    """the OSD spec data; @inputs = an INPUTS name (data['inputs'], data['pool_banks'], data['menu_path']); @own: the overlay files
    of the board (board_overs(); default: the board the tool works for), data['own']"""
    if inputs not in INPUTS:
        raise LayoutError('input variant %r: only %s' % (inputs, ', '.join(str(k) for k in INPUTS)))
    osd = os.path.join(tree, 'spec', 'osd')
    overs, banks, pages = INPUTS[inputs]
    overs = own + overs
    if MEM_OVER in own:
        pages += tuple(p for p in STAND_INS if p not in pages)
    style = load_numbers(os.path.join(osd, 'style.tsv'))
    lim = {r['item']: r['value'] for r in read_table(os.path.join(osd, 'limits.tsv'))}
    style['sram_words'] = int(lim['SRAM size'])  # single source: limits.tsv
    own_head = style.pop('sram_headroom_dp_vga_words')      # the one input variant with a margin of its own
    if inputs == 'dp_vga':
        style['sram_headroom_words'] = own_head
    style['tiles_max'] = int(re.search(r'-(\d+)', lim['2-bit / 4-bit glyph index range']).group(1)) + 1
    keys = load_keys(tree)
    lines = load_lines(tree)
    chars = {c for t in keys['hints'].values() for s in t for c in arrows(s)} | {c for by in lines.values() for t in by.values() for c in t}
    return {
        'style': style,
        'palette': load_style_palette(os.path.join(osd, 'style_palette.tsv')),
        'limits': load_limits(os.path.join(osd, 'limits.tsv')),
        'metrics': load_font_metrics(os.path.join(osd, 'font_inter_metrics.tsv')),
        'panels': load_panels(os.path.join(osd, 'panel_profiles.tsv')),
        'menu_path': os.path.join(osd, 'menu.tsv') if not overs else tuple(
            os.path.join(osd, f) for f in ('menu.tsv',) + overs),
        'inputs': inputs,
        'own': own,
        'pool_banks': banks,
        'pages': pages,
        'keys': keys,
        'keyset': board_keyset(keys),
        'values': load_values(os.path.join(tree, 'spec', 'menu', 'values.tsv')),
        'hint_chars': chars,
        'lines': lines,
        'position_step': int(load_numbers(os.path.join(osd, 'layout.tsv'))['position_step']),
    }


# ---------------------------------------------------------------- density and size
def page_set(data, page):
    """the page set a page is laid out with (one cell mode and text size per set)"""
    return LIVE_PAGES if page in LIVE_PAGES else data['pages']


def viewer_size(panel, orient):
    return (panel['h'], panel['w']) if orient in (90, 270) else (panel['w'], panel['h'])


def text_density(panel, orient, style):
    """ppi, viewing distance and cap heights (pixels) for the target and the minimum angle (STYLE.md "Size")."""
    vw, vh = viewer_size(panel, orient)
    ppi = math.hypot(vw, vh) / panel['diag_in']
    view_mm = style['view_base_mm'] + style['view_per_diag'] * panel['diag_in'] * 25.4

    def cap(arcmin):
        return view_mm * math.tan(math.radians(arcmin / 60.0)) / 25.4 * ppi

    return {'ppi': ppi, 'view_mm': view_mm, 'cap_target': cap(style['cap_arcmin_target']),
            'cap_min': max(cap(style['cap_arcmin_min']), style['cap_px_min'])}


def text_chars(lines):
    s = set(DIGITS)
    for r in lines:
        for k in ('label', 'label_short', 'value', 'choices', 'unit'):
            s.update(r.get(k, ''))
    s.discard('|')
    return s


def ink_span(metrics, chars):
    g = metrics['glyphs']
    miss = sorted(c for c in chars if ord(c) not in g)
    if miss:
        raise LayoutError('font metrics have no glyph for %r' % ''.join(miss))
    ink = [g[ord(c)] for c in chars if g[ord(c)][4] > g[ord(c)][3]]
    return max(v[4] for v in ink), min(v[3] for v in ink)


def em_limit(tile_w, cell_h, metrics, chars):
    """Largest em (pixels) whose ink of `chars` fits cell_h with one spare line and whose digits fit tile_w."""
    top, bot = ink_span(metrics, chars)
    upm = metrics['upm']
    dig = max(metrics['glyphs'][ord(d)][0] for d in DIGITS)
    em = 4
    if math.ceil(top * em / upm) + math.ceil(-bot * em / upm) + 1 > cell_h:
        return 0
    while (math.ceil(top * (em + 1) / upm) + math.ceil(-bot * (em + 1) / upm) + 1 <= cell_h and
           dig * (em + 1) / upm <= tile_w - 1):
        em += 1
    return em


def baseline_row(cell_h, em, metrics, chars):
    top, bot = ink_span(metrics, chars)
    asc = math.ceil(top * em / metrics['upm'])
    desc = math.ceil(-bot * em / metrics['upm'])
    return (cell_h - asc - desc) // 2 + asc


def cap_px(metrics, em):
    return metrics['cap'] * em / metrics['upm']


def text_width(metrics, text, em):
    return math.ceil(sum(metrics['glyphs'][ord(c)][0] for c in text) * em / metrics['upm'])


PLANE_MAX, LINES_MAX = 4096, 2048    # limits.tsv window coordinates (12 bits), vertical position (11 bits)


def cell_modes(limits, orient, big_only=False):
    """(tile_w, cell_h, scale) in order of preference (STYLE.md "Cell mode"): native cells before pixel doubling,
    small before large; 90 / 270 exclude double size (spec/osd/README.md "Rotation")."""
    small = (limits['glyph_cols'], limits['glyph_rows'])
    big = (2 * small[0], 2 * small[1])  # limits.tsv cell (24x36 mode)
    if big_only:
        return [big + (1,)]
    modes = [small + (1,), big + (1,)]
    if orient not in (90, 270):
        modes += [small + (limits['scale_double'],), big + (limits['scale_double'],)]
    return modes


def corner_radius(target, height):
    """Nearest chip corner size (limits.tsv rounded corner sizes 8, 16, 32) not above half the window height."""
    sizes = [s for s in (8, 16, 32) if 2 * s <= height]
    if not sizes:
        return 0
    return min(sizes, key=lambda s: (abs(s - target), s))


# ---------------------------------------------------------------- slider tiles (STYLE.md "Sliders")
def track_geometry(ctx, chars):
    """(top line, thickness) of the slider track in a cell: even thickness (round ends of radius t / 2), centred on
    the middle of the capital letters of the item text."""
    st, em, ch, m = ctx['style'], ctx['em'], ctx['cell_h'], ctx['metrics']
    t = 2 * max(2, rnd(st['slider_track_em'] * em / 2))
    y0 = baseline_row(ch, em, m, chars) - rnd(cap_px(m, em) / 2) - t // 2
    if y0 < 0 or y0 + t > ch:
        raise LayoutError('slider track of %d lines does not fit the %d-line cell' % (t, ch))
    return y0, t


def handle_geometry(ctx):
    """(width, height) of the bar handle of the value-edit state (STYLE.md "Sliders"): slider_handle_w_em and
    slider_handle_h_em made even, at least as wide as half the track and 4 lines higher than it (it must stand out of
    the track), centred on the track; it must fit the cell."""
    st, em = ctx['style'], ctx['em']
    y0, t = ctx['track']
    w = max(2 * max(1, t // 4), 2 * rnd(st['slider_handle_w_em'] * em / 2))
    h = max(t + 4, 2 * rnd(st['slider_handle_h_em'] * em / 2))
    cy2 = 2 * y0 + t  # twice the track centre line (t is even: a line boundary)
    if cy2 - h < 0 or cy2 + h > 2 * ctx['cell_h']:
        raise LayoutError('slider handle of %d lines does not fit the %d-line cell' % (h, ctx['cell_h']))
    return w, h


# the tiles of a track: position (left end, middle, right end) x its round end empty (0) or in the fill colour (1)
SLIDER_TILES = (('L', 0), ('L', 1), ('M', 0), ('R', 0), ('R', 1))
# the windows drawn OVER the characters (README "Windows over the characters"): the fill bar of
# each range item of a page in menu order, and the handle of the value-edit state above both
BAR_WINDOWS = (2, 8)
HANDLE_WINDOW = 9


def slider_tile(ctx, key):
    """Pixels (levels 0-3) of slider tile ('k', pos, a, em): pos L / M / R (left end, middle, right end), a = 1: the
    round end (half the track thickness long) in the fill colour. Level 1 = track, 2 = fill, 0 = clear. The round ends
    use the corner rule of the windows (corner_cut), so the track ends match the card corners. The fill between the
    ends is a window over the characters (slider_windows), not a tile."""
    pos, a, em = key[1:]
    if em != ctx['em']:
        raise LayoutError('slider tile %r built at em %d' % (key, ctx['em']))
    if (pos, a) not in SLIDER_TILES:
        raise LayoutError('no slider tile %r' % (key,))
    tw, ch = ctx['tile_w'], ctx['cell_h']
    y0, t = ctx['track']
    cap = t // 2
    pix = [[0] * tw for _ in range(ch)]
    for i in range(t):
        cut = corner_cut(cap, min(i, t - 1 - i))
        for x in range(cut if pos == 'L' else 0, tw - cut if pos == 'R' else tw):
            end = x < cap if pos == 'L' else x >= tw - cap
            pix[y0 + i][x] = 2 if a and end else 1
    return pix


def slider_keys(ctx):
    """Every tile of a track (loaded with the page: a value change rewrites map cells and windows only)."""
    return {('k', p, a, ctx['em']) for p, a in SLIDER_TILES}


def fill_pos(k, steps, span):
    """the fill end of value lo + k in 0..steps, rounded half up in integers: rnd(k / span * steps) without a float,
    the rule of the player (ip/osd fill_pos)"""
    return (2 * k * steps + span) // (2 * span)


# the Position row (STYLE.md "Position row"): its choices are PLACES and each is drawn as a picture two cells wide, the
# screen's outline with the card in its place. A half shows the card's part in it, so the places share halves.
PLACE_SIDES = 'LR'


def place_keys(preset, em):
    """tile keys ('p', side, card row, card column, em) of one place, left and right half; row and column - = this half
    holds no part of the card"""
    row, col = divmod(PLACES.index(preset), 3)
    return [('p', side) + ((str(row), str(col)) if col in ((0, 1) if side == 'L' else (1, 2)) else ('-', '-')) + (em,)
            for side in PLACE_SIDES]


def place_tile(ctx, key):
    """pixels (levels 0-3) of one half of a place picture: the outline level 2, the card level 3, centred on the middle
    line of the text"""
    side, row, col, _em = key[1:]
    cw, ch = ctx['tile_w'], ctx['cell_h']
    w = min(2 * cw - 2, 2 * rnd(ch * 0.525))
    h = 2 * rnd(w * 0.34)
    line = 2 if cw >= 20 else 1
    x0, y0 = 2 * cw - w, ctx['mid'] - h // 2
    pix = [[0] * (2 * cw) for _ in range(ch)]
    for y in range(h):
        for x in range(w):
            edge = x < line or x >= w - line or y < line or y >= h - line
            if edge and not (x in (0, w - 1) and y in (0, h - 1)):
                pix[y0 + y][x0 + x] = 2
    if row != '-':
        gap = 2 * line
        bw, bh = (w - 2 * gap) // 3, (h - 2 * gap) // 3
        bx = (gap, (w - bw) // 2, w - gap - bw)[int(col)]
        by = (gap, (h - bh) // 2, h - gap - bh)[int(row)]
        for y in range(bh):
            for x in range(bw):
                pix[y0 + by + y][x0 + bx + x] = 3
    return [r[:cw] if side == 'L' else r[cw:] for r in pix]


def bar_px(k, width, span, cap):
    """Filled pixels of a track of @width pixels at value lo + k of lo .. lo + span: none at the least value, the whole
    width at the greatest, and every value between them on the straight part between the two round ends (cap pixels
    each), so a step near an end moves the fill end like any other; the rule of the player (ip/osd/osd_bar.c fill_px)"""
    if k == span:
        return width
    return cap + fill_pos(k, width - 2 * cap, span) if k else 0


def bar_box(px, width, cap):
    """(first, end) pixel of the fill window of a bar with @px filled pixels: between the round ends, which are tiles;
    (0, 0) = no window (only the left end is filled)"""
    end = min(px, width - cap)
    return (cap, end) if end > cap else (0, 0)


def handle_box(px, width, hw):
    """(first, end) pixel of the handle window: centred on the fill end, kept inside the track"""
    c = max(hw // 2, min(width - hw // 2, px))
    return c - hw // 2, c + hw // 2


def slider_px(ctx, n, value, lo, hi, label):
    """bar_px of @value on a track of n cells, checked"""
    if hi <= lo:
        raise LayoutError('slider %r: empty range %d..%d' % (label, lo, hi))
    if not lo <= value <= hi:
        raise LayoutError('slider %r: value %s outside %d..%d (the menu clamps before)' % (label, value, lo, hi))
    if n < 3:
        raise LayoutError('slider %r: a track of %d cells (two ends and a middle at least)' % (label, n))
    return bar_px(value - lo, n * ctx['tile_w'], hi - lo, ctx['track'][1] // 2)


def slider_cells(ctx, n, value, lo, hi, ramp, label):
    """n cells of a track showing value in lo..hi: the empty track, its left end filled above the least value, its
    right end at the greatest; the fill between them is slider_windows()."""
    px = slider_px(ctx, n, value, lo, hi, label)
    ends = {0: ('L', int(px > 0)), n - 1: ('R', int(px == n * ctx['tile_w']))}
    return [('t', ('k',) + ends.get(i, ('M', 0)) + (ctx['em'],), ramp, ('slider', label)) for i in range(n)]


def slider_windows(ctx, meta, value, label):
    """The windows of one slider at @value (viewer frame, over the characters): its fill bar in steps of one pixel,
    and in value-edit state its handle. meta = live[label]['meta'] (x, y = the track's corner). A bar without a box
    (value at the least or only the round end filled) stays in the list as `empty`: the window is off."""
    w, (y, t) = meta['n'] * ctx['tile_w'], (meta['y'], ctx['track'][1])
    px = slider_px(ctx, meta['n'], value, meta['lo'], meta['hi'], label)
    a, b = bar_box(px, w, t // 2)
    one = dict(radius=0, corners='', over=True, bar=meta['x'], label=label)
    out = [dict(one, n=meta['win'], x0=meta['x'] + a, x1=meta['x'] + b - 1, y0=y, y1=y + t - 1,
                colour=meta['slider_ramp'][2], empty=a == b)]
    if meta['edit']:
        hw, hh = ctx['handle']
        a, b = handle_box(px, w, hw)
        out.append(dict(one, n=HANDLE_WINDOW, x0=meta['x'] + a, x1=meta['x'] + b - 1, y0=y + t // 2 - hh // 2,
                        y1=y + t // 2 + hh // 2 - 1, colour=meta['slider_ramp'][3], empty=False))
    return out


def digit_cells(ctx, value, slots, ramp, label):
    """A number in a fixed count of digit cells, right-aligned; unused leading cells are clear blanks of one cell
    width, so every value has the same cells (a change rewrites map words only)."""
    s = str(value)
    if len(s) > slots:
        raise LayoutError('value %s has more than %d digits' % (s, slots))
    tw, em = ctx['tile_w'], ctx['em']
    return ([('b', tw, 0, ('digits', label))] * (slots - len(s)) +
            [('t', ('d', d, em), ramp, ('digits', label)) for d in s])


def has_state(keys, keyset, state):
    """True when the key set enters the menu state; hints.tsv text '-' = never (a set without an OK key edits a value
    straight from the list), so no hint line of that state exists."""
    row = keys['hints'].get((keyset, state))
    return row is not None and row[0].strip() != '-'


def fixed_hint(ctx, hint, short):
    """the text of the row @hint (menu.tsv kind hint) of a card: `{NAME}` = the text NAME of spec/keys/hints.tsv, anything else is
    the text itself; None = no line (the menu pages' `{keys}`: page_lines)"""
    if hint is None or hint['label'] == '{keys}':
        return None
    return hint_text(ctx, hint['label'][1:-1], short) if hint['label'][:1] == '{' else hint['label']


def hint_text(ctx, state, short):
    """Hint line of the board's key set (spec/keys/hints.tsv; glyph names {up} ... as arrows), never fixed text;
    None for a state the key set never enters (the row text '-' is never drawn)."""
    if not has_state(ctx['keys'], ctx['keyset'], state):
        return None
    row = ctx['keys']['hints'][(ctx['keyset'], state)]
    return arrows(row[1] if short and row[1].strip() not in ('', '-') else row[0])


# first item of the key of a cell of the bottom line of a menu page: (LINE_TILE, cell, em, baseline row, text, piece of the text)
LINE_TILE = 'l'
LINE_ANY = '*'      # lines.tsv: the page of a row that is on every page
# the bottom line of a menu page, whose cells have glyph slots of their own (STYLE.md "Bottom line"): x = its left edge; keys = the
# keys that change a value ('' = the key set has no such state), nkeys = the cells they take before a text; rows = {row label: (its text,
# the texts of its choices or [])}; n = the cells of the line
Line = collections.namedtuple('Line', 'x keys nkeys rows n')


def page_lines(ctx, lines, hint):
    """{row label: (what the row is for, [what each choice does] or [])} of a menu page (spec/osd/lines.tsv); {} for a page with
    another kind of last line"""
    if hint is None or hint['label'] != '{keys}':
        return {}
    out = {}
    for r in lines:
        if r['kind'] != 'item':
            continue
        mine = {}
        for page in (r['page'], LINE_ANY):
            mine = mine or ctx['lines'].get((page, r['label']), {})
        if '' not in mine:
            raise LayoutError('lines.tsv: no line of %s / %s' % (r['page'], r['label']))
        names = [c for c in r['choices'].split('|') if c] if r['vkind'] == 'enum' else []
        have = [c for c in mine if c]
        if have and set(names) - set(have):
            raise LayoutError('lines.tsv: %s / %s has lines for %s, its choices are %s' % (r['page'], r['label'], have, names))
        out[r['label']] = mine[''], [mine[c] for c in names] if have else []
    return out


def line_step(metrics, c, em):
    """columns the pen goes on over letter @c on a bottom line: whole ones, so that its texts are letter numbers only (the other
    texts keep the rounding of each place, gen_osd_page.TEXT_WIDER)"""
    return rnd(metrics['glyphs'][ord(c)][0] * em / metrics['upm'])


def line_width(metrics, text, em):
    return sum(line_step(metrics, c, em) for c in text)


def page_line(ctx, lines, hint, x):
    """the Line of a menu page, None without one"""
    rows = page_lines(ctx, lines, hint)
    if not rows:
        return None
    m, em, tw = ctx['metrics'], ctx['em_hint'], ctx['tile_w']
    keys = hint_text(ctx, 'edit', False) or ''
    nkeys = -(-(line_width(m, keys, em) + line_step(m, ' ', em) // 2) // tw) if keys else 0
    cells = lambda t: -(-line_width(m, t, em) // tw)  # noqa: E731
    changed = {r['label'] for r in lines if r['kind'] == 'item' and r['vkind'] in NUMBER_KINDS + ('enum',)}
    n = max([cells(t) for t, _ in rows.values()] +
            [nkeys + cells(t) for r, (own, by) in rows.items() if r in changed and keys for t in by or [own]])
    return Line(x, keys, nkeys, rows, n)


def line_cells(ctx, line, label, change=False, choice=0):
    """the cells of the bottom line for row @label (None: the line is not there, its cells draw nothing): the row's text, or while its value is
    changed the keys and the text of choice number @choice. The last number of a cell is the piece of its text, of an empty one its width"""
    em = ctx['em_hint']
    base = baseline_row(ctx['cell_h'], em, ctx['metrics'], ctx['chars'])
    if label is None:
        return [('t', (LINE_TILE, i, em, base, '', ctx['tile_w']), CLEAR_RAMP) for i in range(line.n)]
    text, by = line.rows[label]
    k = line.nkeys if change else 0
    if change and by:
        text = by[choice]
    return [('t', (LINE_TILE, i, em, base) + ((line.keys, i) if i < k else (text, i - k)), ctx['ramps']['hint']) for i in range(line.n)]


def text_tile(glyphs, cell, letters, em, base, i):
    """levels of piece @i of a text: its letters over each other (a pixel two letters ink has the bits of both, what the chip side
    does; a committed tile file has no such pixel, gen_osd_page.TextStore compares)"""
    cw, ch = cell
    out = [[0] * cw for _ in range(ch)]
    for c, x in letters:
        _left, top, rows = glyphs[(em, c)]
        for y, row in enumerate(rows):
            for k, v in enumerate(row):
                if v and 0 <= x + k - i * cw < cw:
                    out[base - top + y][x + k - i * cw] |= v
    return out


def line_tile(metrics, glyphs, cell, key):
    """the levels of a LINE_TILE cell, put together from the letters @glyphs"""
    _kind, _cell, em, base, text, i = key
    letters, pen = [], 0
    for c in text:
        if (em, c) in glyphs:
            letters.append((c, pen + glyphs[(em, c)][0]))
        elif c != ' ':
            raise LayoutError('no letter %r at size %d for the line %r' % (c, em, text))
        pen += line_step(metrics, c, em)
    return text_tile(glyphs, cell, letters, em, base, i)


# ---------------------------------------------------------------- scene
class PageScene:
    """Rows of cells + windows in plane pixels of the viewer frame, plus the tile keys the page uses.

    Cells: ('b', width, colour[, tag]) | ('t', key, ramp[, tag]); tag ('slider' | 'digits', label) marks the cells a
    value change rewrites (value_change). live[label] = {'slider': [(row, cell)], 'digits': [...], meta}."""

    def __init__(self, ctx):
        self.ctx = ctx
        self.rows = []      # dicts: h, y, cells
        self.windows = []   # dicts: n, x0, y0, x1, y1, colour, radius, corners (+ slider_windows: over, empty, bar)
        self.keys = set()
        self.live = {}
        self.y = 0
        self.inline = True
        self.hint_keys = set()
        self.line = None        # a page with a bottom line of its own slots: (Line)
        self.own_keys = set()   # and those of the name it shows
        self.load_keys = set()  # in flash: the choices of a LOAD_CHOICES row the page does not show (place_value)
        # items[label] = {'rows': (first, end) scene rows, 'cue': the value-edit pill box (x0, y0, x1, y1) and its
        # 'radius'}: the compact card of a picture item (gen_osd_page.py card_compact, USER Amendment 15)
        self.items = {}

    def spacer(self, h):
        if h == 1:
            raise LayoutError('spacer of 1 line: rows below %d lines do not draw' % ROW_MIN_H)
        while h > 0:
            part = min(h, self.ctx['row_max'])
            if h - part == 1:       # no 1-line part at the end
                part -= 1
            self.rows.append({'h': part, 'y': self.y, 'cells': [('b', BLANK_MIN, 0)]})
            self.y += part
            h -= part

    def row(self, h, segs):
        """segs: (x, width, cells) placed left to right; gaps become clear blank cells."""
        if h > self.ctx['row_max']:
            raise LayoutError('row height %d above the chip limit %d' % (h, self.ctx['row_max']))
        cells, x = [], 0
        for sx, sw, sc in sorted(segs, key=lambda s: s[0]):
            if sx < x:
                raise LayoutError('page text overlaps at x %d' % sx)
            cells += gap_blanks(sx - x)
            cells += sc
            x = sx + sw
        if not cells:
            cells = [('b', BLANK_MIN, 0)]
        ri = len(self.rows)
        for ci, cell in enumerate(cells):
            if len(cell) > 3:
                self.live.setdefault(cell[3][1], {}).setdefault(cell[3][0], []).append((ri, ci))
        self.rows.append({'h': h, 'y': self.y, 'cells': cells})
        self.y += h

    def text(self, x, text, role, em, align='left'):
        """Segment for a strip; align right: x is the right edge. Returns (x, width, cells)."""
        c = self.ctx
        w = text_width(c['metrics'], text, em)
        n = max(1, -(-w // c['tile_w']))
        x0 = x - n * c['tile_w'] if align == 'right' else x
        keys = [('s', text, em, align, i) for i in range(n)]
        self.keys.update(keys)
        return (x0, n * c['tile_w'], [('t', k, c['ramps'][role]) for k in keys])

    def window(self, n, x0, y0, x1, y1, colour, radius, corners):
        self.windows.append({'n': n, 'x0': x0, 'y0': y0, 'x1': x1, 'y1': y1, 'colour': entry(self.ctx['palette'], colour),
                             'radius': radius, 'corners': corners})


# value kinds of a number the menu changes: with a slider, and without one (a table of numbers: a page has bar windows for
# two sliders, BAR_WINDOWS)
NUMBER_KINDS = ('number', 'plain')


def value_parts(r):
    """Value of a row as parts: ('d', digits, slots) for live digits, ('s', text) for fixed text.
    number: digits + unit, the zeros a unit starts with as digit cells of their own ('z', text: `65` + `00 K`); live: digit runs (slots from the digits column, '|' separated) between text runs."""
    if r['vkind'] in NUMBER_KINDS:
        parts = [('d', r['value'], int(r['digits']))]
        zeros = r['unit'][:len(r['unit']) - len(r['unit'].lstrip('0'))]
        text = r['unit'][len(zeros):].strip()
        return parts + ([('z', zeros)] if zeros else []) + ([('s', ' ' + text)] if text else [])
    if r['vkind'] == 'live':
        slots = [int(s) for s in r['digits'].split('|')]
        parts = []
        for run in re.findall(r'\d+|\D+', r['value']):
            parts.append(('d', run, slots.pop(0)) if run.isdigit() else ('s', run))
        if slots:
            raise LayoutError('row %r: %d digit slots left over' % (r['label'], len(slots)))
        return parts
    return [('s', r['value'])]


# live rows: one span of cells per row, the value composed right-aligned in it (the firmware's composer, svc/
# svc_osd_live.c): the digits of each run without leading blanks (a fraction keeps its zeros), a run followed by "."
# ends in a digit+dot cell, then the run's text strip; blanks fill the span on the left ["30.00 Hz" reads as
# one word, no inner gaps, USER Amendment 13]. Strip form (strip_form): the last strip is right-aligned in its cells
# (its last ink on the one right edge of every value, like an enum); a strip with a run after it is placed between the
# digits. Its edge spaces and the cell slack together make the gap on each side: the form (edge spaces kept or not)
# and pen offset whose gaps (with the digit cell's own margin) come closest to the text's own (a space where the text
# has one, none where it has none; never under half a space where it has one, like WORD_CHOICES), ties to the even
# split [no wide gap on one side, "2128 / 1545", "0.05 ms (2 lines)", USER Amendment 16]. Code table of a span (gen_osd_page
# digit_rows): 0-9, blank, dash (lib/info_calc), DIGIT_DOT + the same with a dot (blank+dot unused), then the strip
# cells of the runs in run order from DIGIT_STRIP. A row with a mark (row_mark: the `i` of an interlaced picture, "1920 × 1080i") has
# ten codes more before its strips, from DIGIT_STRIP: the last digit with the mark in its cell, right of it like the dot; the value
# keeps its cells and its right edge. MARK_DIGITS: two fields make an even number of lines, so an odd digit has no such tile (its
# code draws it plain) [OSD memory].
DOT = '.'
DIGIT_DOT = 12
DIGIT_STRIP = 24
MARK_DIGITS = '02468'


def live_runs(r):
    """runs of a live row: (example digits, slots, dot, text strip after the run or '')"""
    runs = []
    for p in value_parts(r):
        if p[0] == 'd':
            runs.append([p[1], p[2], False, ''])
        elif not runs:
            raise LayoutError('row %r: a live value starts with a digit run' % r['label'])
        elif p[1] == DOT:
            runs[-1][2] = True
        else:
            runs[-1][3] = p[1]
    return [tuple(x) for x in runs]


def row_mark(r):
    """the mark the last number of live row @r can carry in its last digit's cell, '' = none: a unit column `|i` (the built value
    has none)"""
    return r['unit'][1:] if r['vkind'] == 'live' and r['unit'][:1] == '|' else ''


def strip_base(r):
    """first code of the text strips of live row @r"""
    return DIGIT_STRIP + (len(DIGITS) if row_mark(r) else 0)


def unit_strips(r):
    """the other last texts of live row @r: its unit column names every unit, the first one the built value's
    (`kHz|Hz`: the value ends in " kHz", a code run of " Hz" follows the runs' own in the code table)"""
    if row_mark(r):
        if len(row_mark(r)) != 1 or live_runs(r)[-1][2:] != (False, ''):
            raise LayoutError('row %r: a mark is one character behind a number that ends the value' % r['label'])
        return []
    units = [u for u in r['unit'].split('|') if u]
    if units and not r['value'].endswith(' ' + units[0]):
        raise LayoutError('row %r: the value does not end in its first unit %r' % (r['label'], units[0]))
    return [' ' + u for u in units[1:]]


def all_strips(r):
    """[(runs, run number)] of every text strip of live row @r in code order: the runs' own, then unit_strips()"""
    runs = live_runs(r)
    return [(runs, i) for i in range(len(runs))] + \
        [(runs[:-1] + [runs[-1][:3] + (u,)], len(runs) - 1) for u in unit_strips(r)]


def strip_cells(ctx, text, em):
    return -(-text_width(ctx['metrics'], text, em) // ctx['tile_w']) if text else 0


def strip_form(ctx, runs, i, em):
    """(text, cells, align) of the strip after run @i of @runs; align 'atN' = pen offset N px in the first cell (may be
    negative by the first glyph's left bearing; cells = the fewest that hold N + advance)"""
    text = runs[i][3]
    if not text:
        return '', 0, 'at0'
    m, tw = ctx['metrics'], ctx['tile_w']
    sp = text_width(m, ' ', em)
    want_l, want_r = (sp if text[0] == ' ' else 0), (sp if text[-1] == ' ' else 0)
    last = i == len(runs) - 1
    edge = (tw - rnd(m['glyphs'][ord('0')][0] * em / m['upm'])) / 2  # a digit sits centred in its cell
    best = None
    for lead in {text, text.lstrip(' ')}:
        for form in {lead, lead.rstrip(' ')} if not last else {lead}:
            if not form.strip(' '):
                continue
            w = text_width(m, form, em)
            lsb = rnd(m['glyphs'][ord(form.lstrip(' ')[0])][1] * em / m['upm']) if form[0] != ' ' else 0
            n = -(-(w - lsb) // tw)  # the pen may start left of the cell: the first glyph's ink stays inside
            gl0, gr0 = len(form) - len(form.lstrip(' ')), len(form) - len(form.rstrip(' '))
            for o in ([n * tw - w] if last else range(-lsb, n * tw - w + 1)):
                gl, gr = gl0 * sp + o + edge, gr0 * sp + n * tw - w - o + edge
                if (want_l and gl < sp / 2) or (want_r and gr < sp / 2):
                    continue
                cost = (abs(gl - want_l) + (0 if last else abs(gr - want_r)), abs(gl - gr), n, form, o)
                best = min(best, cost) if best else cost
    _, _, n, form, o = best
    return form, n, 'at%d' % o


def run_strip_keys(ctx, runs, i, em):
    form, n, align = strip_form(ctx, runs, i, em)
    return [('s', form, em, align, j) for j in range(n)]


def span_size(ctx, r, em):
    """cells of the live span of row @r: every run's slots + its strip cells"""
    runs = live_runs(r)
    if any(strip_form(ctx, a, i, em)[1] > strip_form(ctx, runs, i, em)[1] for a, i in all_strips(r)[len(runs):]):
        raise LayoutError('row %r: the first unit is not the widest' % r['label'])
    return sum(x[1] + strip_form(ctx, runs, i, em)[1] for i, x in enumerate(runs))


def span_keys(ctx, r, em, values=None):
    """tile keys of the span of live row @r, None = a clear blank of the tile width. values: per run its digits as
    shown (a fraction keeps its zeros) or None = one dash (lib/info_calc info_dash); default the menu example; False = the row off
    (every cell blank)"""
    runs, n = live_runs(r), span_size(ctx, r, em)
    if values is False:
        return [None] * n
    keys = []
    for j, ((_, slots, dot, _), v) in enumerate(zip(runs, values or [x[0] for x in runs])):
        s = DIGIT_DASH if v is None else v
        if not 0 < len(s) <= slots:
            raise LayoutError('value %r does not fit %d slots of %r' % (s, slots, r['label']))
        ks = [('d', ch, em) for ch in s]
        if dot:
            ks[-1] = ('d', s[-1] + DOT, em)
        keys += ks + run_strip_keys(ctx, runs, j, em)
    return [None] * (n - len(keys)) + keys


def span_codes(ctx, r, em):
    """the code table of live row @r: tile key per code (None = clear blank); rows without a dot run leave the dot
    codes blank (their tiles stay unloaded)"""
    runs = live_runs(r)
    base = list(DIGITS) + [None, DIGIT_DASH]
    keys = [None if d is None else ('d', d, em) for d in base]
    dots = [None if d is None else ('d', d + DOT, em) for d in base] if any(x[2] for x in runs) else [None] * len(base)
    if len(keys + dots) != DIGIT_STRIP:
        raise LayoutError('code table base is not %d codes' % DIGIT_STRIP)
    marks = [('d', d + (row_mark(r) if d in MARK_DIGITS else ''), em) for d in DIGITS] if row_mark(r) else []
    return keys + dots + marks + [k for a, j in all_strips(r) for k in run_strip_keys(ctx, a, j, em)]


def part_width(ctx, p, em):
    tw = ctx['tile_w']
    if p[0] == 'z':
        return len(p[1]) * tw
    return p[2] * tw if p[0] == 'd' else -(-text_width(ctx['metrics'], p[1], em) // tw) * tw


# enum rows whose choices are built from word cells [OSD memory; the four polarity choices as whole strips
# load 19 tiles (lp097qx1 17), as the words "H+" / "H-" and " V+" / " V-" about 9]: every word is its own strip,
# right-aligned in its cells (the value keeps its right edge); a later word keeps its leading space only when its
# own cells leave less than half a space of room on the left ["H+ V+" read as two values with the space
# and the slack together, USER Amendment 13 look]; the same word in two choices is the same tiles
WORD_CHOICES = ('Polarity',)


# label choices: the choices column of a live line names the label's forms (the DP signal card: the label is the input,
# HDMI | USB-C, spec/osd/README.md "Input rows in DP builds"); every form's tiles stay loaded, the label starts at its
# left edge and clear blanks of the tile width after it fill the cells of the widest form, so a change of form is map
# writes in place (gen_osd_page.py label_scene) [like an enum value, mirrored]
def label_choices(r):
    """the label forms of row @r (its choices column on a live line, or the label forms of an enum line: read_menu
    label_forms), [] for a row with one label"""
    if 'label_forms' in r:
        return r['label_forms']
    return [c for c in r['choices'].split('|') if c] if r['vkind'] == 'live' else []


def place_label(scene, r, x, text, role, em):
    """segments of the label @text of row @r at x: the strip, then for a row with label choices the clear blanks up to
    the widest form's cells (every form's tiles loaded)"""
    seg = scene.text(x, text, role, em)
    forms = label_choices(r)
    if not forms:
        return [seg]
    if text not in forms:
        raise LayoutError('row %r: label %r is not one of its label choices %r' % (r['label'], text, forms))
    most = max(len(scene.text(x, t, role, em)[2]) for t in forms)
    pad = most - len(seg[2])
    tw = scene.ctx['tile_w']
    return [seg] + ([(seg[0] + seg[1], pad * tw, [('b', tw, 0)] * pad)] if pad > 0 else [])


def choice_parts(ctx, label, text, em):
    """strips of one enum choice of row @label: the whole text, or its words for WORD_CHOICES rows"""
    if label not in WORD_CHOICES:
        return [text]
    m, tw = ctx['metrics'], ctx['tile_w']
    half = text_width(m, ' ', em) / 2

    def word(w):
        slack = -(-text_width(m, w, em) // tw) * tw - text_width(m, w, em)
        return w if slack >= half else ' ' + w
    words = text.split(' ')
    return words[:1] + [word(w) for w in words[1:]]


def digit_choice(text):
    """an enum choice of one digit (Sharpness 1 .. 4) is the digit cell of the live numbers, centred in its tile, not a
    strip of its own [the number rows load every digit anyway, one tile less per choice (STYLE.md "Memory")]"""
    return len(text) == 1 and text in DIGITS


def drawn_keys(text, em):
    """tile keys of a choice that is no text strip: a digit, or a place picture; [] for a text"""
    if text in PLACES:
        return place_keys(text, em)
    return [('d', text, em)] if digit_choice(text) else []


def choice_seg(scene, x, text, role, em):
    """segment of one choice strip (or digit cell) with its right edge at x; its tiles stay loaded"""
    keys = drawn_keys(text, em)
    if not keys:
        return scene.text(x, text, role, em, 'right')
    w = len(keys) * scene.ctx['tile_w']
    scene.keys.update(keys)
    return (x - w, w, [('t', key, scene.ctx['ramps'][role]) for key in keys])


# enum rows (page, label) whose choices are not all loaded [OSD memory; the first five Colour names alone take
# 13 tiles more than the page has room for]: the page holds the tiles of the shown name only, in the glyph slots of the widest one; the player loads
# another name into the same slots, and the row's compact card has all of them (gen_osd_page.py load_row)
LOAD_CHOICES = (('menu', 'Colour mode'),)
# first item of the key of a clear tile that has a glyph slot of its own, (EMPTY_TILE, number): the cells of such a row that
# the built name leaves to a wider one (place_value; gen_osd_page.py tile_pool gives each its slot)
CLEAR_RAMP = (0, 0, 0, 0)     # a cell of a bottom line that is not there: a clear blank in the memory (gen_osd_page.pack_cell)
EMPTY_TILE = 'e'


# value kinds drawn as fixed choice strips, all loaded, but for LOAD_CHOICES: enum, and confirm (idle | asked, spec/keys/README.md
# "Confirm row"), and action (none | what became of it, "Action row")
IDLE_KINDS = ('confirm', 'action')      # their first choice may be empty
ENUM_KINDS = ('enum',) + IDLE_KINDS


def choice_width(ctx, text, em):
    """width of one part of an enum choice in whole cells"""
    keys = drawn_keys(text, em)
    return len(keys) * ctx['tile_w'] if keys else part_width(ctx, ('s', text), em)


def value_width(ctx, r, em, short=False):
    """Widest form of an item value: every enum choice, or the digit slots + text parts."""
    if r['vkind'] in ENUM_KINDS:
        opts = [o for o in r['choices'].split('|') if o]
        return max(sum(choice_width(ctx, t, em) for t in choice_parts(ctx, r['label'], o, em)) for o in opts) \
            if opts else 0
    if r['vkind'] == 'none':
        return 0
    if r['vkind'] == 'live':
        return span_size(ctx, r, em) * ctx['tile_w']
    return sum(part_width(ctx, p, em) for p in value_parts(r))


def place_value(scene, r, x_right, role, em):
    """Segments of a value, right-aligned at x_right; digit parts are tagged for value_change."""
    ctx = scene.ctx
    if r['vkind'] in ENUM_KINDS:
        most = 0
        loaded = set(scene.keys)
        for o in r['choices'].split('|'):  # every choice stays loaded: a change needs no tile upload
            most = max(most, sum(len(choice_seg(scene, 4095, t, 'label', em)[2])
                                 for t in choice_parts(ctx, r['label'], o, em)))
        if (r['page'], r['label']) in LOAD_CHOICES:
            scene.load_keys |= scene.keys - loaded
            scene.keys = loaded
        segs, x = [], x_right
        for t in reversed(choice_parts(ctx, r['label'], r['value'], em)):
            segs.insert(0, choice_seg(scene, x, t, role, em))
            x = segs[0][0]
        scene.load_keys -= scene.keys
        # clear blanks of the tile width up to the widest choice's cells: a choice change rewrites cells in place
        # (gen_osd_page.py enum_scene), the pixels are the gap's [map writes, no SRAM size change]
        pad = most - sum(len(sg[2]) for sg in segs)
        cells = [('b', ctx['tile_w'], 0)] * pad
        if (r['page'], r['label']) in LOAD_CHOICES:
            scene.own_keys |= {c[1] for sg in segs for c in sg[2] if c[0] == 't'}
            # a wider name is loaded into the row's own glyph slots: clear tiles in place of the blanks
            cells = [('t', (EMPTY_TILE, i), ctx['ramps'][role]) for i in range(pad)]
            scene.keys.update(c[1] for c in cells)
        if pad > 0:
            segs.insert(0, (x - pad * ctx['tile_w'], pad * ctx['tile_w'], cells))
        return segs
    if r['vkind'] == 'live':
        tw, n, tag = ctx['tile_w'], span_size(ctx, r, em), ('digits', r['label'])
        scene.keys.update(k for k in span_codes(ctx, r, em) if k is not None)
        ramp = ctx['ramps'][role]
        return [(x_right - n * tw, n * tw, [('b', tw, 0, tag) if k is None else ('t', k, ramp, tag)
                                            for k in span_keys(ctx, r, em)])]
    parts = value_parts(r)
    x = x_right - sum(part_width(ctx, p, em) for p in parts)
    segs = []
    for i, p in enumerate(parts):
        w = part_width(ctx, p, em)
        if p[0] == 'd':
            scene.keys.update(('d', d, em) for d in DIGITS + (DIGIT_DASH if ctx.get('dash') else ''))
            segs.append((x, w, digit_cells(ctx, p[1], p[2], ctx['ramps'][role], r['label'])))
        elif p[0] == 'z':
            segs.append((x, w, [('t', ('d', d, em), ctx['ramps'][role]) for d in p[1]]))
        else:
            # the last text part ends at the value's right edge like an enum (its slack on the left), the others
            # follow the digits on their left [one right edge for every value column, USER Amendment 13]
            last = i == len(parts) - 1
            seg = scene.text(x + w if last else x, p[1], role, em, 'right' if last else 'left')
            segs.append((x, w, seg[2]))
        x += w
    return segs


def item_roles(state, edit):
    """(label, value, slider) roles of a row (STYLE.md "States")."""
    if state == 'disabled':
        return 'off', 'off', 'slider_off'
    if state == 'selected':
        # STYLE.md "Highlight only in the menu": the edited row has no pill, its value and slider
        # keep their normal look (the handle is its marker), the label stays text while the other labels dim
        return ('label', 'value', 'slider') if edit else ('sel', 'sel', 'slider_sel')
    # the other rows dim while a value is edited: the label takes the value colour (map words only, no tile)
    return ('value' if edit else 'label'), 'value', 'slider'


GROUP_ROWS = (('menu', 'Picture'),)


def starts_group(r):
    """a small gap before this row (STYLE.md "Page tree"): the first of a page's doors that stand together, and Back / Exit"""
    return (r['page'], r['label']) in GROUP_ROWS or (r['kind'] == 'item' and r['vkind'] == 'none')


def remap_height(cell_h, h):
    """a row height the 90 / 270 remap can draw: the remap gets a row above the cell height as two map rows, the cell
    and the rest, so the rest is 0 or at least REMAP_ROW_MIN lines (the nearer of the two)"""
    rest = h - cell_h
    if rest >= REMAP_ROW_MIN or rest <= 0:
        return h
    return cell_h + (REMAP_ROW_MIN if 2 * rest >= REMAP_ROW_MIN else 0)


def list_scene(ctx, lines, variant, short):
    """Variant A (floating card, accent pill): title, items (range items with a slider), hint of the key set. short: the labels
    in their short form, True = every short form (short_steps)"""
    st, em, ch, tw, m = ctx['style'], ctx['em'], ctx['cell_h'], ctx['tile_w'], ctx['metrics']
    sc = PageScene(ctx)
    pad_x, pad_y = rnd(st['pad_x_em'] * em), rnd(st['pad_y_em'] * em)
    pitch = remap_height(ch, max(ch, min(ctx['row_max'], rnd(st['line_pitch_em'] * em))))
    gap_lv, gap_s = rnd(st['label_value_gap_em'] * em), rnd(st['slider_gap_em'] * em)
    pill = rnd(st['pill_pad_x_em'] * em)
    items = [r for r in lines if r['kind'] in ('item', 'line')]
    title = next((r for r in lines if r['kind'] == 'title'), None)
    hint = next((r for r in lines if r['kind'] == 'hint'), None)
    # the row that goes back names the held key (spec/keys/hints.tsv state `back`)
    back = hint_text(ctx, 'back', short is True or 'Back' in short)
    lab = lambda r: back if back and r['kind'] == 'item' and r['label'] == 'Back' else (  # noqa: E731
        (r['label_short'] or r['label']) if short is True or r['label'] in short else r['label'])
    # a hint row of the kind `short` keeps the short line where the long one fits [tile pool bytes]
    line = page_line(ctx, lines, hint, pad_x)
    fixed = fixed_hint(ctx, hint, short is True)
    nums = [r for r in items if r['vkind'] == 'number']
    # the track length does not follow the value step: the fill moves by pixels [style.tsv slider_cells_min]
    n_min = int(st['slider_cells_min']) if nums else 0
    n_row = max(n_min, -(-rnd(st['slider_w_em'] * em) // tw))
    # a row without a value (Back) has the whole width: it does not widen the column of the names
    lws = [[text_width(m, t, em) for r in items if (r['vkind'] == 'none') == bare for t in (label_choices(r) or [lab(r)])] + [0]
           for bare in (False, True)]
    lw = max(lws[0])
    vw = max([value_width(ctx, r, em) for r in items] + [0])
    # every page of the menu and every card has one width, so nothing jumps when one takes the place of another
    # (STYLE.md "One width")
    menu_w = rnd(st['menu_w_em'] * em)
    wide = menu_w <= ctx['avail_w']
    inner = max(lw + gap_lv + vw, max(lws[1]), (menu_w if wide else rnd(st['card_min_em'] * em)) - 2 * pad_x,
                text_width(m, title['label'], em) if title else 0,
                text_width(m, fixed or '', ctx['em_hint']), line.n * tw if line else 0)
    if nums:  # STYLE.md "Sliders": label | slider | number in one row when the viewer leaves room, else stacked
        lwn = max(text_width(m, lab(r), em) for r in nums)
        vwn = max(value_width(ctx, r, em) for r in nums)
        need = lwn + gap_s + n_row * tw + gap_s + vwn
        sc.inline = need <= ctx['avail_w'] - 2 * pad_x
        if sc.inline:
            inner = max(inner, need)
    # a page of the set needs more than that width: the others follow it (build_mode)
    inner = max(inner, ctx['page_w'] - 2 * pad_x)
    inner = -(-inner // tw) * tw
    n_stack = inner // tw
    if nums and not sc.inline and n_stack < n_min:
        raise LayoutError('slider needs %d cells, the card has %d' % (n_min, n_stack))
    card_w = inner + 2 * pad_x
    # STYLE.md "Vertical metrics": the card padding is measured to the optical edges of the text block, the cap top
    # of the first row and the baseline of the last row (Inter cap height, not the cell), equal above and below.
    top_ink = baseline_row(ch, em, m, ctx['chars']) - rnd(cap_px(m, em))
    last_em, last_h = (ctx['em_hint'], ch) if hint else (em, pitch)
    below = last_h - baseline_row(ch, last_em, m, ctx['chars'])
    # the card keeps its height (2 * pad_y around the rows); the split moves so both optical gaps are equal
    pad_top = max(0, min(2 * pad_y, (2 * pad_y + below - top_ink) // 2))
    pad_bot = 2 * pad_y - pad_top
    if 0 < pad_bot < REMAP_ROW_MIN:  # small cells: both sides grow alike, the lower one is a map row of the remap
        pad_top, pad_bot = pad_top + REMAP_ROW_MIN - pad_bot, REMAP_ROW_MIN
    sc.spacer(pad_top)
    if title:
        sc.row(remap_height(ch, ch + rnd(st['title_gap_em'] * em)), [sc.text(pad_x, title['label'], 'title', em)])
    for r in items:
        edit = ctx['edit'] and r['state'] == 'selected'
        lr, vr, sr = item_roles(r['state'], ctx['edit'])
        if starts_group(r):
            sc.spacer(max(REMAP_ROW_MIN, rnd(st['group_gap_em'] * em)))
        segs = place_label(sc, r, pad_x, lab(r), lr, em)
        first = len(sc.rows)
        if r['vkind'] != 'none':
            segs += place_value(sc, r, pad_x + inner, vr, em)
        if r['vkind'] == 'plain':  # digit cells alone (value_change)
            lo, hi, _ = ctx['values'][(r['page'], r['label'])]
            sc.live.setdefault(r['label'], {})['meta'] = {'n': 0, 'lo': lo, 'hi': hi, 'slots': int(r['digits']),
                                                          'digit_ramp': ctx['ramps'][vr]}
        ty = sc.y
        y_pill = ty + ctx['mid'] - pitch // 2  # pill centred on the cap-height middle, the slider track line
        if r['vkind'] == 'number':
            lo, hi, _ = ctx['values'][(r['page'], r['label'])]
            n = n_row if sc.inline else n_stack
            sc.keys |= slider_keys(ctx)
            bars = sum('win' in v['meta'] for v in sc.live.values() if 'meta' in v)
            if bars >= len(BAR_WINDOWS):
                raise LayoutError('page with more than %d sliders: no bar window left' % len(BAR_WINDOWS))
            cells = slider_cells(ctx, n, int(r['value']), lo, hi, ctx['ramps'][sr], r['label'])
            meta = {'n': n, 'lo': lo, 'hi': hi, 'slots': int(r['digits']), 'slider_ramp': ctx['ramps'][sr],
                    'digit_ramp': ctx['ramps'][vr], 'edit': edit, 'slider': bars, 'win': BAR_WINDOWS[bars],
                    'x': pad_x + inner - vwn - gap_s - n * tw if sc.inline else pad_x,
                    'y': ty + (0 if sc.inline else pitch) + ctx['track'][0]}
            sc.live.setdefault(r['label'], {})['meta'] = meta
            sc.windows += slider_windows(ctx, meta, int(r['value']), r['label'])
            if sc.inline:
                sx = meta['x']
                segs.append((sx, n * tw, cells))
                sc.row(pitch, segs)
                box = (pad_x - pill, y_pill, pad_x + inner + pill - 1, y_pill + pitch - 1)
            else:
                sc.row(pitch, segs)
                sc.row(pitch, [(pad_x, n * tw, cells)])
                box = ((pad_x - pill, y_pill + pitch) if edit else (pad_x - pill, y_pill)) + \
                    (pad_x + inner + pill - 1, y_pill + 2 * pitch - 1)
        else:
            sc.row(pitch, segs)
            vx = pad_x + inner - value_width(ctx, r, em)
            box = (vx - pill if edit else pad_x - pill, y_pill, pad_x + inner + pill - 1, y_pill + pitch - 1)
        # the value-edit pill of the row (the edit cue of a range or enum item, STYLE.md "Edit cue")
        if r['vkind'] == 'number' and sc.inline:
            cue = (sx - pill, y_pill, pad_x + inner + pill - 1, y_pill + pitch - 1)
        elif r['vkind'] == 'number':
            cue = (pad_x - pill, y_pill + pitch, pad_x + inner + pill - 1, y_pill + 2 * pitch - 1)
        else:
            cue = (pad_x + inner - value_width(ctx, r, em) - pill, y_pill, pad_x + inner + pill - 1,
                   y_pill + pitch - 1)
        sc.items[r['label']] = {'rows': (first, len(sc.rows)), 'cue': cue,
                                'radius': corner_radius(st['pill_radius_em'] * em, cue[3] - cue[1] + 1)}
        if r['state'] == 'selected' and not ctx['edit']:  # the pill marks the menu cursor only, never an edit
            sc.window(5, box[0], box[1], box[2], box[3], 'accent',
                      corner_radius(st['pill_radius_em'] * em, box[3] - box[1] + 1), 'tl tr bl br')
    if line:    # its cells have slots of their own, as many as the widest text takes: another text is tile writes only
        sc.hint_row = len(sc.rows) + 1
        sc.spacer(max(REMAP_ROW_MIN, rnd(st['hint_gap_em'] * em)))
        sc.line = line
        sel = next((r for r in items if r['state'] == 'selected'), None)
        names = [c for c in sel['choices'].split('|') if c] if sel else []
        cells = line_cells(ctx, line, sel and sel['label'], ctx['edit'], names.index(sel['value']) if sel and sel['value'] in names else 0)
        sc.hint_keys = {c[1] for c in cells}
        sc.keys |= sc.hint_keys
        sc.row(ch, [(pad_x, line.n * tw, cells)])
    elif fixed is not None:  # a key set may have no text for it (hints.tsv `-`)
        sc.hint_row = len(sc.rows) + 1  # the map row of the text, after its spacer (gen_osd_page.py hidden_rows)
        sc.spacer(max(REMAP_ROW_MIN, rnd(st['hint_gap_em'] * em)))
        before = set(sc.keys)
        seg = sc.text(pad_x, fixed, 'hint', ctx['em_hint'])
        sc.hint_keys = sc.keys - before
        sc.row(ch, [seg])
    card_h = sc.y + pad_bot
    sc.window(0, 0, 0, card_w - 1, card_h - 1, 'card', corner_radius(st['card_radius_em'] * em, card_h),
              'tl tr bl br')
    sc.w, sc.h = card_w, card_h
    return sc


def value_change(scene, label, value):
    """Map cells a value change rewrites (STYLE.md "Sliders": no tile upload): [(row, cell index, cell)] of the slider
    and digit cells of row `label` that differ from what the scene shows now (only those: 50 -> 51 is one or two
    cells); written into scene.rows they give the page of a fresh layout at `value` (host test). The driver generator
    turns them into map word writes. A value outside lo..hi is a LayoutError: the menu clamps before."""
    live = scene.live[label]
    meta, ctx = live['meta'], scene.ctx
    new = slider_cells(ctx, meta['n'], value, meta['lo'], meta['hi'], meta['slider_ramp'], label) if meta['n'] else []
    new += digit_cells(ctx, value, meta['slots'], meta['digit_ramp'], label)
    where = live.get('slider', []) + live['digits']
    if len(new) != len(where):
        raise LayoutError('value change of %r: %d cells for %d places' % (label, len(new), len(where)))
    for c in new:
        if c[0] == 't' and c[1] not in scene.keys:
            raise LayoutError('value %s of %r needs tile %r that the page does not load' % (value, label, c[1]))
    return [(ri, ci, c) for (ri, ci), c in zip(where, new) if scene.rows[ri]['cells'][ci] != c]


def value_windows(scene, label, value):
    """the windows of the page when row `label` shows @value: its bar (and handle) moved, every other as it is"""
    if not scene.live[label]['meta']['n']:
        return scene.windows  # a number without a slider
    mine = {w['n']: w for w in slider_windows(scene.ctx, scene.live[label]['meta'], value, label)}
    return [mine.get(w['n'], w) if w.get('label') == label and not w.get('off') else w for w in scene.windows]


def words_per_tile(tile_w, cell_h, bits):
    return tile_w * cell_h * bits // 24  # limits.tsv words per 2-bit glyph: 18 (12x18), 72 (24x36)


def strip_off(metrics, cw, name):
    """the column of the pen before the first letter of text @name = (text, em, align) in its strip of cells"""
    text, em, align = name
    return int(align[2:]) if align.startswith('at') else -text_width(metrics, text, em) % cw if align == 'right' else 0


_DRAWN = {}     # drawn_as(): id of the metrics -> (the metrics, so that the id stays theirs, the answers by tile width and key)


def drawn_as(ctx, key):
    """_drawn_as(), each answer worked out once: the layouts of a page set ask for the same few thousand tiles millions of times"""
    if key[0] != 's':
        return key
    m = ctx['metrics']
    known = _DRAWN.setdefault(id(m), (m, {}))[1]
    at = (ctx['tile_w'], key)
    if at not in known:
        known[at] = _drawn_as(ctx, key)
    return known[at]


def _drawn_as(ctx, key):
    """what a tile of the page shows: keys with equal results are one tile in the memory (gen_osd_page.tile_pool compares the pixels;
    this one knows the letters only, so it may take two equal tiles for different ones, never the other way round)"""
    text, em, align, i = key[1:]
    m, cw = ctx['metrics'], ctx['tile_w']
    pen, out, off = 0, [], strip_off(m, cw, key[1:4])
    for c in text:
        adv, x0, x1 = m['glyphs'][ord(c)][:3]
        x = off + rnd(pen * em / m['upm']) - i * cw
        # a pixel more on each side for the rounding of the ink
        if c != ' ' and x + math.floor(x0 * em / m['upm']) - 1 < cw and x + math.ceil(x1 * em / m['upm']) + 1 > 0:
            out.append((c, x))
        pen += adv
    return ('s', em, tuple(out))


def page_tiles(scene):
    """Tile slots of a page; equal for the list and the value-edit scene of a page. Equal pieces of two texts take one slot, but the
    slots of a name another one is loaded over (LOAD_CHOICES) are its own."""
    own = {drawn_as(scene.ctx, k) for k in scene.own_keys}
    rest = [drawn_as(scene.ctx, k) for k in scene.keys - scene.own_keys]
    return len(own) + len(set(rest) - own) + sum(d in own for d in rest)


def row_split(r, cell_h):
    """scene row @r takes two map rows (sram_rows): it holds tiles, or held them before a
    blanking, and is taller than one"""
    return bool(r.get('fold') or (r['h'] > cell_h and (r.get('tiles') or any(c[0] == 't' for c in r['cells']))))


def joined(prev, r, cell_h):
    """at 90 / 270 the gap row @r and the rest of the text row @prev above it are one map row: the chip draws a row of
    tiles wrong when the map row it walks right before it is lower than REMAP_TEXT_GAP lines. That is the row above
    it at 90 and the row below it at 270, so of two low rows one is wrong at one of the two in either order"""
    return prev is not None and row_split(prev, cell_h) and not (r.get('tiles') or r.get('fold') or
                                                                 any(c[0] == 't' for c in r['cells']))


def map_rows(rows, cell_h):
    """map rows of the scene rows @rows at 90 / 270 (sram_rows)"""
    return sum(2 if row_split(r, cell_h) else 0 if joined(p, r, cell_h) else 1 for p, r in zip([None] + rows, rows))


def map_words(scene):
    """words of the row commands, the end marker and the map of a page: one a row and one a cell, at the orientation that takes the
    most. At 90 / 270 every map row has a word for each column of the card (gen_osd_page.sram_rows)"""
    flat = len(scene.rows) + 1 + sum(len(r['cells']) for r in scene.rows)
    n = map_rows(scene.rows, scene.ctx['cell_h']) - (-(scene.h - scene.y) // scene.ctx['row_max'])
    return max(flat, n * (1 - (-scene.w // scene.ctx['tile_w'])) + 1)


def short_steps(ctx, lines):
    """what the page @lines may shorten, step by step, and whether the step comes before smaller text: nothing; the held key in the
    text of its last row ("Back (or hold)" -> "Back"); on an information page then a name at a time, the one that gives the most
    cells first; last every short form (True) [a name in full words is worth more than one word saved in all of them]"""
    m, tw, em = ctx['metrics'], ctx['tile_w'], ctx['em']

    def cells(text):
        return -(-text_width(m, text, em) // tw)
    names = sorted((r for r in lines if r['kind'] in ('item', 'line') and r['label_short'] and r['page'] in LIVE_PAGES),
                   key=lambda r: cells(r['label_short']) - cells(r['label']))
    out = [frozenset(), frozenset({'Back'})]
    for r in names:
        out.append(out[-1] | {r['label']})
    return [(s, True) for s in out] + [(True, False)]


def build_mode(data, menus, variant, mode, em, em_min, vw, vh, pages, keyset, edit, chars, mem_short=True):
    """Scenes + memory of every page for one cell mode and text size; LayoutError if a page does not fit. mem_short:
    a page over the OSD memory may use its short forms (else only a page over the viewer does; the text shrinks
    first, STYLE.md "Memory")."""
    st, lim, m, pal = data['style'], data['limits'], data['metrics'], data['palette']
    words_max = int(st['sram_words']) - int(st['sram_headroom_words'])  # STYLE.md "Memory": headroom
    cw, ch, scale = mode
    em_hint = max(em_min, rnd(st['hint_scale'] * em))
    margin = max(rnd(st['margin_em'] * em * scale), rnd(st['margin_share'] * min(vw, vh)))
    ctx = {'style': st, 'metrics': m, 'palette': pal, 'tile_w': cw, 'cell_h': ch, 'scale': scale, 'em': em,
           'em_hint': em_hint, 'viewer_w': vw, 'viewer_h': vh, 'row_max': lim['max_row_height'],
           'avail_w': (vw - 2 * margin) // scale, 'keys': data['keys'], 'keyset': keyset, 'edit': edit,
           'values': data['values'], 'dash': any(p in LIVE_PAGES for p in pages),
           'ramps': {'title': ramp(pal, 'dim', 'card'), 'label': ramp(pal, 'text', 'card'),
                     'value': ramp(pal, 'dim', 'card'), 'hint': ramp(pal, 'dim', 'card'),
                     'off': ramp(pal, 'off', 'card'), 'sel': ramp(pal, 'text', 'accent'),
                     'slider': slider_ramp(pal, 'track', 'fill'), 'slider_sel': slider_ramp(pal, 'card', 'text'),
                     'slider_off': slider_ramp(pal, 'track', 'off')}}
    ctx['chars'], ctx['lines'] = chars, data['lines']
    ctx['mid'] = baseline_row(ch, em, m, chars) - rnd(cap_px(m, em) / 2)  # STYLE.md "Vertical metrics"
    ctx['track'] = track_geometry(ctx, chars)
    ctx['handle'] = handle_geometry(ctx)
    wpt = words_per_tile(cw, ch, int(st['tile_bits']))
    scenes, ctx['page_w'] = {}, 0
    for _ in range(2):  # STYLE.md "One width": the second pass widens the pages narrower than the widest one
        for p in pages:
            if p in scenes and scenes[p].w == ctx['page_w']:
                continue
            sc, last = None, None
            for short, early in short_steps(ctx, menus[p]):
                try:
                    cand = list_scene(ctx, menus[p], variant, short)
                except LayoutError as e:
                    last = e
                    continue
                words = page_tiles(cand) * wpt + map_words(cand)
                if cand.w * scale + 2 * margin > vw or cand.h * scale + 2 * margin > vh:
                    last = LayoutError('page %s %d x %d px (+ margin %d) does not fit the viewer %d x %d' %
                                       (p, cand.w * scale, cand.h * scale, margin, vw, vh))
                elif page_tiles(cand) > int(st['tiles_max']) or words > words_max:
                    last = LayoutError('page %s: %d tiles, OSD memory %d words above %d (limit %d - headroom %d; %d tiles)'
                                       % (p, page_tiles(cand), words, words_max, int(st['sram_words']),
                                          int(st['sram_headroom_words']), int(st['tiles_max'])))
                    if not mem_short and not early:
                        break
                else:  # STYLE.md "Portrait and small panels": the short forms when the long ones do not fit
                    sc = cand
                    sc.short = short
                    break
            if sc is None:
                raise last
            if p == 'quick':
                ctx['quick_h'] = sc.h  # the compact card's height (gen_osd_page.compact_scene)
            for r in sc.rows:
                if len(r['cells']) > lim['max_cols']:
                    raise LayoutError('page %s: a row has %d cells, chip limit %d' % (p, len(r['cells']), lim['max_cols']))
            if len(sc.rows) > lim['max_rows']:
                raise LayoutError('page %s: %d rows, chip limit %d' % (p, len(sc.rows), lim['max_rows']))
            scenes[p] = sc
        ctx['page_w'] = max(sc.w for sc in scenes.values())
    keys = set()
    for sc in scenes.values():
        keys |= sc.keys | sc.load_keys
    # STYLE.md "Memory": only the shown page's tiles are loaded (the OSD is off while a page loads), so the largest
    # page counts; a page holds the tiles of every value its items can show and slots for the longer hint line.
    ptiles = max(page_tiles(sc) for sc in scenes.values())
    page_total = max(page_tiles(sc) * wpt + map_words(sc) for sc in scenes.values())
    sram = {'tiles': ptiles, 'tiles_all_pages': len(keys), 'words_per_tile': wpt, 'glyph_words': ptiles * wpt,
            'map_words': max(map_words(sc) for sc in scenes.values()), 'total': page_total,
            'limit': int(st['sram_words']), 'headroom': int(st['sram_headroom_words']),
            'free': int(st['sram_words']) - page_total, 'flash_bytes': len(keys) * wpt * 3}
    if ptiles > int(st['tiles_max']):
        raise LayoutError('%d tiles above the 2-bit index range %d' % (ptiles, int(st['tiles_max'])))
    if page_total > words_max:
        raise LayoutError('OSD memory %d words (largest page) above %d (limit %d - headroom %d)' %
                          (page_total, words_max, sram['limit'], sram['headroom']))
    return ctx, scenes, keys, sram, margin, em_hint


def made_profile(data, name, w, h, diagonal, em_max=0):
    """the profile of a panel no page has been drawn for, worked out from its file (STYLE.md "A panel of another size"): the
    big cell only (the one the driver puts text together in), and one text size for the menu and the information pages at every
    orientation, the largest that fits all of them (at most @em_max, 0 = no limit), so they share their letters. LayoutError when
    the pages do not fit, or only with text that is too small"""
    if max(w, h) > PLANE_MAX or h > LINES_MAX:
        raise LayoutError('%d x %d: the OSD reaches %d x %d pixels (spec/osd/limits.tsv)' % (w, h, PLANE_MAX, LINES_MAX))
    p = {'name': name, 'w': w, 'h': h, 'diag_in': diagonal, 'orient': 0, 'em_max': em_max, 'note': '', 'made': True}
    var = data['style']['default_variant']
    for _ in range(3):              # a smaller size can only make room: the second round settles it, the third shows it
        ems = [layout_pages(data, p, o, var, pages=s)['em'] for o in (0, 90) for s in (data['pages'], LIVE_PAGES)]
        if em_max and min(ems) > em_max:
            raise LayoutError('%s: text of %d pixels is smaller than STYLE.md allows' % (name, em_max))
        if len(set(ems)) == 1:
            return dict(p, em_max=ems[0])
        p['em_max'] = min(ems)
    raise LayoutError('%s: no one text size for every page: %s' % (name, ems))


def panel_sizes(data, panel):
    """the text sizes the pages of the panel use: of an item and of a hint line"""
    var, out = data['style']['default_variant'], set()
    for o in (0, 90):
        for s in (data['pages'], LIVE_PAGES):
            lay = layout_pages(data, panel, o, var, pages=s)
            out |= {lay['em'], lay['em_hint']}
    return out


_MENU_EM = {}  # layout_pages: (mode, em) of the menu set per panel, orientation, variant, version, key set


def select_menu(lines, label):
    """the rows of one page with the selection moved (the OSD's select records, tools/gen_osd_page.py select_rows):
    the `selected` row of menu.tsv turns `normal` and item @label `selected`; @label None = no row selected. A disabled
    row cannot be selected."""
    out = [dict(r, state='normal') if r['state'] == 'selected' else dict(r) for r in lines]
    if label is not None:
        at = [i for i, r in enumerate(out) if r['kind'] == 'item' and r['label'] == label]
        if len(at) != 1 or out[at[0]]['state'] != 'normal':
            raise LayoutError('select: %r is not one selectable item of the page' % label)
        out[at[0]]['state'] = 'selected'
    return out


def layout_pages(data, panel, orient, variant, pages=None, version=RELEASE_VERSION, keyset=None, edit=False,
                 placement=None, select=None):
    """All pages of one panel orientation in the first cell mode that is large enough and fits; LayoutError lists
    why every mode failed. keyset: key set of spec/keys (default: the board's, data['keyset']); edit: the selected
    row is in value-edit state (a key set that never enters it, has_state, shows the list state). Text shrinks towards
    the minimum before a page uses its short forms for memory (STYLE.md "Memory"). Returns dict: mode, em, cap, density,
    scenes {page: scene}, keys, sram {...}, margin, places / place / origin / pos (page_places;
    placement: a preset name for every page or {page: name}). select: {page: item label or None}, the selection of
    those pages moved (select_menu)."""
    if variant not in VARIANTS:
        raise LayoutError('style variant %r: only %s are built (STYLE.md "Variants")' % (variant, '/'.join(VARIANTS)))
    st, lim, m = data['style'], data['limits'], data['metrics']
    pages = pages or data['pages']
    keyset = keyset or data['keyset']
    if not has_state(data['keys'], keyset, 'list'):
        raise LayoutError('no hint line for key set %r (spec/keys/hints.tsv)' % keyset)
    edit = edit and has_state(data['keys'], keyset, 'edit')
    dens = text_density(panel, orient, st)
    vw, vh = viewer_size(panel, orient)
    menus = {p: load_menu(data['menu_path'], p, version, panel) for p in pages}
    for p, label in (select or {}).items():
        menus[p] = select_menu(menus[p], label)
    # the live set (info pages, signal card) never draws larger text than the menu set of the same panel and
    # orientation: one text size from the menu into the info pages, and the two sets share their tiles in the pool
    em_cap = None
    if tuple(pages) == LIVE_PAGES:
        key = (id(data), panel['name'], panel['w'], panel['h'], panel['diag_in'], panel.get('em_max'), orient, variant, version, keyset)
        if key not in _MENU_EM:
            ml = layout_pages(data, panel, orient, variant, data['pages'], version, keyset)
            _MENU_EM[key] = (ml['mode'], ml['em'])
        em_cap = _MENU_EM[key]
    chars = set(data['hint_chars'])
    for p in pages:
        chars |= text_chars([r for r in menus[p] if r['kind'] != 'hint' or r['label'][:1] != '{'])
    why = []
    for cw, ch, scale in cell_modes(lim, orient, panel.get('made')):
        em_hi = em_limit(cw, ch, m, chars)
        if panel.get('made') and cap_px(m, em_hi - 2) < dens['cap_min']:     # STYLE.md "A panel of another size": too dense
            dens['cap_min'] = max(st['cap_px_min'], dens['cap_min'] * st['cap_arcmin_dense'] / st['cap_arcmin_min'])
        cap_hi = cap_px(m, em_hi) * scale
        if cap_hi < dens['cap_min']:
            why.append('%dx%d x%d: largest text %.1f px below the minimum %.1f' % (cw, ch, scale, cap_hi, dens['cap_min']))
            continue
        em_min = math.ceil(dens['cap_min'] / scale / (m['cap'] / m['upm']))
        em_pick = max(em_min, min(em_hi, rnd(dens['cap_target'] / scale / (m['cap'] / m['upm']))))
        if em_cap and (cw, ch, scale) == em_cap[0]:
            em_pick = max(em_min, min(em_pick, em_cap[1]))
        if panel.get('em_max'):  # the panel's own limit (panel_profiles.tsv): the tile pool holds one text size
            em_pick = max(em_min, min(em_pick, panel['em_max']))
        got = None
        for mem_short in (False, True):  # memory: smaller text first, short forms after (STYLE.md "Memory")
            for em in range(em_pick, em_min - 1, -1):  # text shrinks towards the minimum before the mode changes
                try:
                    got = build_mode(data, menus, variant, (cw, ch, scale), em, em_min, vw, vh, pages, keyset, edit,
                                     chars, mem_short)
                    break
                except LayoutError as e:
                    last = e
            if got is not None:
                break
        if got is None:
            why.append('%dx%d x%d em %d..%d: %s' % (cw, ch, scale, em_pick, em_min, last))
            continue
        ctx, scenes, keys, sram, margin, em_hint = got
        cap = cap_px(m, em) * scale
        lay = {'mode': (cw, ch, scale), 'em': em, 'em_hint': em_hint, 'cap': cap, 'margin': margin,
               'cap_hint': cap_px(m, em_hint) * scale, 'density': dens, 'scenes': scenes, 'keys': keys,
               'sram': sram, 'viewer': (vw, vh), 'ctx': ctx, 'chars': chars, 'keyset': keyset,
               'made': bool(panel.get('made'))}
        # STYLE.md "Position": every preset must fit (LayoutError); pos = viewer-frame corner of the page's preset
        # after the step rounding, origin = (h, v) of the position registers, places = all nine (the run-time table)
        lay['places'], lay['place'], lay['origin'], lay['pos'] = {}, {}, {}, {}
        step = data['position_step']
        for p, sc in scenes.items():
            table, pick = page_places(lay, data, orient, p, placement)
            if pick not in table:
                raise LayoutError('position %r: one of %s (STYLE.md "Position")' % (pick, ', '.join(PLACES)))
            hx, py = table[pick]
            pw, ph = (sc.h * scale, sc.w * scale) if orient in (90, 270) else (sc.w * scale, sc.h * scale)
            lay['places'][p], lay['place'][p], lay['origin'][p] = table, pick, (hx, py)
            lay['pos'][p] = panel_to_view(orient, hx * step, py + band_rest(sc, orient, scale), pw, ph, vw, vh)
        return dict(lay, **{
                'arcmin': math.degrees(math.atan(cap / dens['ppi'] * 25.4 / dens['view_mm'])) * 60})
    raise LayoutError('%s %s orientation %d variant %s: no cell mode fits:\n  %s' %
                      (panel['name'], '%dx%d' % (panel['w'], panel['h']), orient, variant, '\n  '.join(why)))


def place_view(preset, w, h, vw, vh, margin):
    """STYLE.md "Position": top-left corner of a w x h card in the vw x vh viewer at one of the nine presets, the
    margin from the edges it is anchored to, centred on the other axis (floor)."""
    if preset not in PLACES:
        raise LayoutError('position %r: one of %s (STYLE.md "Position")' % (preset, ', '.join(PLACES)))
    row, col = divmod(PLACES.index(preset), 3)
    return tuple((margin, (v - n) // 2, v - n - margin)[k] for k, v, n in ((col, vw, w), (row, vh, h)))


def view_to_panel(orient, x, y, w, h, vw, vh):
    """Viewer-frame box (x, y, w, h) -> its panel-frame top-left corner and size, the same turn as turn()."""
    if orient == 0:
        return x, y, w, h
    if orient == 180:
        return vw - x - w, vh - y - h, w, h
    if orient == 90:
        return y, vw - x - w, h, w
    return vh - y - h, x, h, w


def panel_to_view(orient, px, py, pw, ph, vw, vh):
    """Inverse of view_to_panel: panel-frame box -> viewer-frame top-left corner."""
    if orient in (0, 180):
        return view_to_panel(orient, px, py, pw, ph, vw, vh)[:2]
    if orient == 90:
        return vw - py - ph, px
    return py, vh - px - pw


def band_rest(sc, orient, scale):
    """lines between the origin and the first line of the card: at 90 the map's bands stack from the origin over whole
    tile widths, the last band first, so the part of it that is wider than the card lies before the card
    [R5]; the windows move with the bands (gen_osd_page.turn_window)"""
    tw = sc.ctx['tile_w']
    return (-sc.w % tw) * scale if orient == 90 else 0


def place_origin(preset, orient, w, h, vw, vh, margin, step):
    """(h, v) of the OSD position registers for the card: the panel-frame top-left corner of the turned card box
    (spec/osd/README.md "Position", until OF-OSD-ROTATE closes), h in `step` pixels,
    v in lines. The horizontal corner is rounded down to the step, up when that would eat the left margin; a card
    closer than the margin to any panel edge is a LayoutError (every preset x profile x orientation is checked)."""
    x, y = place_view(preset, w, h, vw, vh, margin)
    px, py, pw, ph = view_to_panel(orient, x, y, w, h, vw, vh)
    pvw, pvh = (vh, vw) if orient in (90, 270) else (vw, vh)
    hx = px // step
    if hx * step < margin <= px:
        hx += 1
    if hx * step < margin or hx * step + pw > pvw - margin or py < margin or py + ph > pvh - margin:
        raise LayoutError('position %s at %d: card %d x %d at (%d, %d) leaves less than the margin %d of the panel '
                          '%d x %d' % (preset, orient, pw, ph, hx * step, py, margin, pvw, pvh))
    return hx, py


def page_places(lay, data, orient, page, placement=None):
    """{preset: (h, v)} of one laid-out page for all nine presets, and the page's preset (placement: preset name or
    {page: name}; default style.tsv osd_position for the menu pages, quick_position for the quick card)."""
    st = data['style']
    sc, scale = lay['scenes'][page], lay['mode'][2]
    vw, vh = lay['viewer']
    w, h = sc.w * scale, sc.h * scale
    rest, table = band_rest(sc, orient, scale), {}
    for p in PLACES:
        hx, py = place_origin(p, orient, w, h, vw, vh, lay['margin'], data['position_step'])
        if py < rest:
            raise LayoutError('position %s at %d: the origin would be line %d' % (p, orient, py - rest))
        table[p] = hx, py - rest
    if isinstance(placement, dict):
        placement = placement.get(page)
    pick = placement or (st['osd_position'] if page in MENU_PAGES else
                         st['quick_position'])
    return table, pick


def flash_sets(data, panel, variant, keysets=None, size=None):
    """Flash bytes of every tile set a build ships for one panel (STYLE.md "Memory"), for every key set (default all
    of spec/keys; a build ships the board's one, the worst counts): the landscape set (0 and the chip-rotated 90 / 270
    share upright tiles when the key and cell mode are equal) and the portrait tiles not in it, each tile once (the
    driver's tile pool). The software 180 page stores no turned set: the player turns each upright tile at upload
    (ip/osd osd_tile_turn). Edit state adds no tile (both hint lines are in lay['keys']).
    size(lay, key) -> flash bytes of one tile (default raw: words x 3; the host test passes the zero-run packed
    size). Returns {'keysets': {keyset: {landscape, portrait, total, tiles}}, 'worst', 'total', 'tiles'}."""
    bits = int(data['style']['tile_bits'])

    def raw(lay, key):
        return words_per_tile(lay['mode'][0], lay['mode'][1], bits) * 3
    size = size or raw
    out = {}
    for ks in keysets or data['keys']['sets']:
        lays = {o: layout_pages(data, panel, o, variant, keyset=ks) for o in (0, 90)}
        sets = {o: {(lay['mode'][:2], k) for k in lay['keys']} for o, lay in lays.items()}
        port = sets[90] - sets[0]
        land = sum(size(lays[0], k) for _, k in sets[0])
        portb = sum(size(lays[90], k) for _, k in port)
        out[ks] = {'landscape': land, 'portrait': portb, 'total': land + portb, 'tiles': len(sets[0]) + len(port)}
    worst = max(sorted(out), key=lambda k: out[k]['total'])
    return {'keysets': out, 'worst': worst, 'total': out[worst]['total'], 'tiles': out[worst]['tiles']}


# the code banks of the OSD tile pool, filled in this order (AUTO osd bank 3 / bank 4 2026-12-14, docs/banking.md
# "Bank 3", "Bank 4"); the stream offsets from POOL_AT up are pool offsets [bank 2 keeps 26.25 KB for the
# directories, programs and tables (16.6 KB at the bank 4 split, 18.4 KB with the second info page, 22.3 KB with the
# compact cards of USER Amendment 15, 25.3 KB with the 90 / 270 grid maps of 2026-12-15 (no zero words there,
# ), 25.9 KB of the DP stream with the Exit row and the no signal card; 29.5 KB since the slider bars
# left bank 2 (BL-126 stage 4c): bank 2 keeps 2 KB of its 31.5 KB area for its own code, the stream reader and the
# turn table, 1369 B at the move; 29.75 KB since the Sharpness row, 30.1 KB since the page Audio), each section entry names its code bank, so the pool grows by one more bank here
# (docs/banking.md "Bank 4")]
POOL_BANKS = INPUTS[None][1]
POOL_AT = 0x7880
POOL_READER_BYTES = 160  # bytes of each pool bank kept for its reader function [the reader links to 145 B]


def pool_rooms(tree=ROOT, banks=POOL_BANKS, inputs=None):
    """Pool bytes each bank of @banks (POOL_BANKS, or an input variant's, INPUTS) holds: the smaller of budget.toml
    bankN_limit_bytes and the area bankN_start..bankN_end, less POOL_READER_BYTES and less bankN_code_reserve_bytes
    (other code in that bank; bankN_code_reserve_<inputs>_bytes of an input variant whose images hold more there,
    bankN_code_reserve_mem_bytes of a board with a frame memory)."""
    import tomllib
    with open(os.path.join(tree, 'budget.toml'), 'rb') as f:
        flat = {k: v for t in tomllib.load(f).values() if isinstance(t, dict) for k, v in t.items()}
    return [min(flat['bank%d_limit_bytes' % n], flat['bank%d_end' % n] - flat['bank%d_start' % n] + 1)
            - POOL_READER_BYTES - flat.get('bank%d_code_reserve_%s_bytes' % (n, 'mem' if MEMORY else inputs),
                                         flat.get('bank%d_code_reserve_bytes' % n, 0)) for n in banks]


def flash_room(tree=ROOT):
    """Flash bytes of the OSD tile pool: the pool banks together (pool_rooms; docs/banking.md "Bank 3", "Bank 4":
    the tiles live in the pool banks, the page programs in bank 2; each section entry names its bank, so the 16-bit
    offsets bind each bank's part only)."""
    return sum(pool_rooms(tree))


def flash_check(fl, room):
    """Bytes left in the OSD tile pool banks after the tiles of the worst key set (flash_sets); LayoutError when over.
    The stream's directories and page programs are in bank 2 (gate_image counts both banks whole)."""
    if fl['total'] > room:
        raise LayoutError('OSD tiles in flash: key set %s needs %d bytes, the OSD tile pool banks hold %d (budget.toml '
                          'bankN_*, docs/banking.md "Bank 3", "Bank 4")' % (fl['worst'], fl['total'], room))
    return room - fl['total']


def sram_worst(data, panel, variant):
    """Largest page memory over every key set x orientation x edit state (STYLE.md "Memory" headroom):
    (words, free words, key set, orientation, edit)."""
    worst = None
    for orient in (0, 90):  # 180 / 270 lay out as 0 / 90
        for ks in data['keys']['sets']:
            for edit in (False, True):
                s = layout_pages(data, panel, orient, variant, keyset=ks, edit=edit)['sram']
                if worst is None or s['total'] > worst[0]:
                    worst = (s['total'], s['free'], ks, orient, edit)
    return worst


# ---------------------------------------------------------------- render + hash v2
def corner_cut(radius, i):
    """Pixels cut on corner line i (0 = outermost) of a circle of `radius` (STYLE.md corners; OF-OSD-ROUND)."""
    d = radius - i - 0.5
    return radius - int(math.floor(math.sqrt(max(0.0, radius * radius - d * d)) + 0.5))


def render_scene(scene, tiles):
    """Plane (viewer frame, before double size) as rows of palette indexes / TRANSPARENT (page_hash.md v2)."""
    c = scene.ctx
    w, h = scene.w, scene.h
    plane = [[TRANSPARENT] * w for _ in range(h)]

    def draw(win):
        r = win['radius']
        for y in range(max(0, win['y0']), min(h, win['y1'] + 1)):
            lo, hi = win['x0'], win['x1']
            top, bot = y - win['y0'], win['y1'] - y
            if r:
                if top < r:
                    lo += corner_cut(r, top) if 'tl' in win['corners'] else 0
                    hi -= corner_cut(r, top) if 'tr' in win['corners'] else 0
                elif bot < r:
                    lo += corner_cut(r, bot) if 'bl' in win['corners'] else 0
                    hi -= corner_cut(r, bot) if 'br' in win['corners'] else 0
            row = plane[y]
            for x in range(max(0, lo), min(w, hi + 1)):
                row[x] = win['colour']

    # a window a state turns off (gen_osd_page.py compact_scene) and a bar without a box draw nothing
    wins = sorted((v for v in scene.windows if not v.get('off') and not v.get('empty')), key=lambda v: v['n'])
    for win in wins:
        if not win.get('over'):
            draw(win)
    for r in scene.rows:
        x = 0
        for cell in r['cells']:
            if cell[0] == 'b':
                if cell[2]:
                    for y in range(r['y'], min(h, r['y'] + r['h'])):
                        plane[y][x:x + cell[1]] = [cell[2]] * min(cell[1], w - x)
                x += cell[1]
                continue
            pix = tiles[cell[1]]
            cols = cell[2]
            for ty in range(min(c['cell_h'], r['h'])):
                if r['y'] + ty >= h:
                    break
                row = plane[r['y'] + ty]
                for tx in range(c['tile_w']):
                    lv = cols[pix[ty][tx]]  # page_hash.md v2: palette index 0 is clear
                    if lv and x + tx < w:
                        row[x + tx] = lv
            x += c['tile_w']
    for win in wins:  # the slider bars and the handle: over the characters
        if win.get('over'):
            draw(win)
    return plane


def scale_plane(plane, s):
    if s == 1:
        return plane
    out = []
    for row in plane:
        wide = [p for p in row for _ in range(s)]
        out.extend([wide] * s)
    return out


def turn(img, orient):
    """Viewer-frame image -> panel frame: the panel is turned by `orient` degrees clockwise for the viewer."""
    if orient == 0:
        return img
    if orient == 180:
        return [row[::-1] for row in img[::-1]]
    h, w = len(img), len(img[0])
    if orient == 90:   # viewer frame turned back counter-clockwise
        return [[img[y][w - 1 - x] for y in range(h)] for x in range(w)]
    return [[img[h - 1 - y][x] for y in range(h)] for x in range(w)]


def page_hash_v2(palette, orient, img):
    """sha256 of page_hash.md v2: header with orientation and size, 16 palette entries, pixel bytes."""
    h = len(img)
    w = len(img[0]) if h else 0
    m = hashlib.sha256()
    m.update(('SILMA-OSD-PAGE %s %d %d %d 0 0\n' % (HASH_VERSION, orient, w, h)).encode('ascii'))
    for e in palette:
        m.update(bytes(e[0:3]))
    for row in img:
        m.update(bytes(row))
    return m.hexdigest()


def panel_image(scene, tiles, orient):
    return turn(scale_plane(render_scene(scene, tiles), scene.ctx['scale']), orient)


# ---------------------------------------------------------------- software 180 (STYLE.md "Orientation")
CORNER_180 = {'tl': 'br', 'br': 'tl', 'tr': 'bl', 'bl': 'tr'}


class TurnedTiles:
    """Tile source of the software-180 page: key ('r', key) = tile `key` turned by 180 degrees."""

    def __init__(self, tiles):
        self.tiles = tiles

    def __getitem__(self, key):
        return [row[::-1] for row in self.tiles[key[1]][::-1]]


def scene_180(scene):
    """The page as the chip draws it for orientation 180 in software (page_hash.md v2): rows and cells reversed,
    tiles turned, a clear blank in front so each row ends at the card edge, a row taller than the cell split into a
    clear row above + a cell-high row, the bottom card padding as clear rows on top, windows mirrored with their corner
    bits swapped. Rendered with TurnedTiles it
    must equal turn(image, 180) (tests/host/test_osd_design.py)."""
    c = scene.ctx
    out = PageScene(c)
    out.w, out.h = scene.w, scene.h
    out.spacer(scene.h - scene.y)  # the bottom card padding (no rows) comes first
    for r in reversed(scene.rows):
        width = sum(cl[1] if cl[0] == 'b' else c['tile_w'] for cl in r['cells'])
        cells = gap_blanks(scene.w - width)
        cells += [cl[:3] if cl[0] == 'b' else ('t', ('r', cl[1]), cl[2]) for cl in reversed(r['cells'])]
        if r['h'] > c['cell_h'] and any(cl[0] == 't' for cl in cells):
            out.rows.append({'h': r['h'] - c['cell_h'], 'y': out.y, 'cells': [('b', BLANK_MIN, 0)]})
            out.y += r['h'] - c['cell_h']
            out.rows.append({'h': c['cell_h'], 'y': out.y, 'cells': cells})
            out.y += c['cell_h']
        else:
            out.rows.append({'h': r['h'], 'y': out.y, 'cells': cells})
            out.y += r['h']
    for w in scene.windows:
        out.windows.append(dict(w, x0=scene.w - 1 - w['x1'], x1=scene.w - 1 - w['x0'], y0=scene.h - 1 - w['y1'],
                                y1=scene.h - 1 - w['y0'],
                                corners=' '.join(CORNER_180[k] for k in w['corners'].split())))
    return out


# ---------------------------------------------------------------- tile file (committed tiles for the host test)
class TileFile(dict):
    """the tiles of a tile file; a cell of a bottom line (LINE_TILE) is put together from the letters beside it"""

    def __init__(self, path):
        super().__init__()
        self.path, self.letters = path, None

    def __missing__(self, key):
        if key[0] != LINE_TILE:
            raise KeyError(key)
        if self.letters is None:
            here, name = os.path.split(self.path)
            self.metrics = load_font_metrics(os.path.join(here, 'font_inter_metrics.tsv'))
            self.letters = read_glyph_file(os.path.join(here, name.replace('tiles_', 'glyphs_', 1)))
            one = next(iter(self.values()))
            self.cell = len(one[0]), len(one)
        self[key] = line_tile(self.metrics, self.letters, self.cell, key)
        return self[key]


def read_tile_file(path):
    tiles, cur = TileFile(path), None
    for line in open(path, encoding='utf-8').read().splitlines():
        if not line or line[0] == '#':
            continue
        if line.startswith('tile\t'):
            cur = eval_key(line.split('\t', 1)[1])
            tiles[cur] = []
        else:
            tiles[cur].append([int(ch) for ch in line])
    return tiles


def read_glyph_file(path):
    """{(em, character): (left, top, rows)} of tools/osd_mockup.py glyphs: the letters of the text tiles; left = first
    column from the pen position, top = first row above the baseline, rows of levels 0-3"""
    out, rows = {}, None
    for line in open(path, encoding='utf-8').read().splitlines():
        if not line or line[0] == '#':
            continue
        if line.startswith('glyph\t'):
            code, em, left, top = line.split('\t')[1:]
            rows = []
            out[(int(em), chr(int(code, 16)))] = (int(left), int(top), rows)
        else:
            rows.append([int(ch) for ch in line])
    return out


LETTER_FILE = 'letters_inter.txt'    # spec/osd: every character the pages can need at every text size of the 24 x 36 cell
LETTER_LEVELS = '0123456789ABCDEF'    # one hex digit = two pixels, the left one in bits 3:2


def letter_chars(tree=ROOT):
    """the characters LETTER_FILE holds: those of every page of every input variant and board and of every hint line, the
    digits, and those of a panel file's name (the row Panel shows it)"""
    osd, chars = os.path.join(tree, 'spec', 'osd'), set(DIGITS + DIGIT_DASH + '.abcdefghijklmnopqrstuvwxyz_')
    for (_set, _state), texts in load_keys(tree)['hints'].items():
        for t in texts:
            chars.update(arrows(t))
    for by in load_lines(tree).values():
        for t in by.values():
            chars.update(t)
    for overs in [v[0] for v in INPUTS.values()] + [BOARD_OVERS]:
        path = tuple(os.path.join(osd, f) for f in ('menu.tsv',) + overs)
        for leds in (0, 1, 2):
            rows = read_menu(path if overs else path[0], leds)
            for page in {r['page'] for r in rows}:
                chars |= text_chars(load_menu(path if overs else path[0], page, RELEASE_VERSION))
    return chars - {' '}


def letter_sizes(data):
    """the text sizes LETTER_FILE holds: from the least capital height (style.tsv cap_px_min) to the cell's largest"""
    m, big = data['metrics'], (2 * data['limits']['glyph_cols'], 2 * data['limits']['glyph_rows'])
    lo = math.ceil(data['style']['cap_px_min'] / (m['cap'] / m['upm']))
    return range(lo, em_limit(big[0], big[1], m, set(DIGITS)) + 1)


def read_letters(path, ems):
    """as read_glyph_file(), of LETTER_FILE: a line `letter <code point> <em> <left> <top> <width>`, then its rows; only the
    sizes in @ems"""
    out, rows = {}, None
    with open(path, encoding='utf-8') as f:
        for line in f:
            if line[0] == '#':
                continue
            if line.startswith('letter\t'):
                code, em, left, top, width = line.split('\t')[1:]
                rows, w = None, int(width)
                if int(em) in ems:
                    rows = []
                    out[(int(em), chr(int(code, 16)))] = (int(left), int(top), rows)
            elif rows is not None:
                v = [LETTER_LEVELS.index(c) for c in line.rstrip()]
                rows.append([x for d in v for x in (d >> 2, d & 3)][:w])
    return out


def eval_key(text):
    parts = text.split('\t')
    if parts[0] == 'd':
        return ('d', parts[1], int(parts[2]))
    if parts[0] == EMPTY_TILE:
        return (EMPTY_TILE, int(parts[1]))
    if parts[0] == 'k':
        return ('k', parts[1]) + tuple(int(p) for p in parts[2:])
    if parts[0] == 'i':
        return ('i', parts[1], int(parts[2]))
    if parts[0] == 'p':
        return ('p',) + tuple(parts[1:4]) + (int(parts[4]),)
    return ('s', parts[1], int(parts[2]), parts[3], int(parts[4]))


def key_text(key):
    return '\t'.join(str(k) for k in key)
