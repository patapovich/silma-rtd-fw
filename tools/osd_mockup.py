#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""osd_mockup.py - FreeType side of the OSD style v2: font metrics table, glyph tiles, mockup pictures.

Needs freetype-py (tools/osd-fontenv of the Silma workspace); the firmware build does not run it. The font file:
$SILMA_INTER_TTF (required, no default: Inter-Regular.ttf of the Inter 4.1 release); its sha256 must equal the
font_sha256 line of spec/osd/font_inter_metrics.tsv (third_party/inter/README.md). Commands:
  metrics OUT.tsv                 advances + ink extents (font units) of the characters the pages use + ASCII
  tiles PROFILE VARIANT OUT.txt   every tile of every page of PROFILE at orientation 0 and 90 (committed for the
                                  host test of the bench profile; osd_design.read_tile_file reads it)
  glyphs PROFILE VARIANT OUT.txt  the single letters those text tiles are made of, once per text size (the driver puts a
                                  text together from them; osd_design.read_glyph_file reads it)
  letters OUT.txt                 every letter at every text size a panel can get (osd_design.LETTER_FILE): the source of
                                  the pages of a panel that has no tile file of its own
  mockups OUTDIR                  PNG per profile / orientation / page over a photo-like background, one contact
                                  sheet at one physical scale, budget.tsv, hashes.tsv (variant A, board key set)
  slider_mockups OUTDIR            A_slider_<profile>_<keyset>[_edit].png of the picture page (sliders, hint line
                                  per key set, value-edit state) + sheet_A_sliders.png
  place_mockups OUTDIR             A_place_<profile>[_portrait]_<page>_<preset>.png on the bench profile: the
                                  picture page at the default and one other preset, the quick card at its own
                                  default (STYLE.md "Position", "Quick card") + sheet_A_places.png
  compact_mockups OUTDIR           A_compact_<profile>[_portrait]_<item>.png: the compact edit card of Brightness and
                                  Aspect at the quick card preset + sheet_A_compact.png
  live_mockups OUTDIR              A_live_<profile>[_portrait]_<page>[_delay_on|_off].png on the bench profile: the
                                  Info page (details) at the menu position, the signal card at the quick card
                                  position with its delay row On and Off (STYLE.md "Info values") +
                                  sheet_A_live.png; example values = spec/osd/menu.tsv (the bench mode)
Tiles: a label is drawn whole with light hinting at the scene's em and baseline, glyph origins from the metrics
table (so widths equal osd_design.text_width), coverage quantised to 2 bits by gen_osd_font_aa.quantise.
"""
import argparse
import copy
import hashlib
import math
import os
import struct
import sys
import tempfile
import zlib

import freetype

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import osd_design as D  # noqa: E402
from gen_osd_font_aa import quantise  # noqa: E402
from gen_osd_page import HIDE_ROWS, hide_scene, pack_tile_2bit, zr_pack  # noqa: E402
import gen_osd_page as P  # noqa: E402
import target  # noqa: E402

ROOT = D.ROOT
FONT = os.environ.get('SILMA_INTER_TTF', '')
INTER_VERSION = '4.1 (Inter-4.1.zip release, Inter-Regular.ttf)'
OWN_PANEL = target.own_panel(ROOT, target.first_board(ROOT))        # the panel of the bench: the first pair of hw/tested.conf
SLIDER_PROFILES = ((OWN_PANEL, 0), ('p7_800x480', 0), (OWN_PANEL, 90))
SLIDER_KEYSETS = ('rocker5', 'buttons3', 'rocker3')
PLACE_PROFILE, PLACE_OTHER = OWN_PANEL, 'top_left'  # place_mockups: the preset beside the default


def font_check():
    """A clean checkout has no font file: the path comes from $SILMA_INTER_TTF (third_party/inter/README.md)."""
    if not os.path.isfile(FONT):
        sys.exit('osd_mockup: font %r not found; set SILMA_INTER_TTF to Inter-Regular.ttf of the Inter 4.1 release, '
                 'sha256 %s (third_party/inter/README.md)' % (FONT, font_want()))


def font_sha256():
    return hashlib.sha256(open(FONT, 'rb').read()).hexdigest()


def font_want():
    """The sha256 of the font that spec/osd/font_inter_metrics.tsv was made with."""
    return D.load_font_metrics(os.path.join(D.OSD, 'font_inter_metrics.tsv')).get('sha256')


def font_hash_check():
    want = font_want()
    if want and font_sha256() != want:
        sys.exit('osd_mockup: %s is not the font of font_inter_metrics.tsv (sha256 %s)' % (FONT, want))


def versions():
    return 'FreeType %s light hinting, Inter %s sha256 %s' % (
        '.'.join(str(v) for v in freetype.version()), INTER_VERSION, font_sha256())
SHEET_PX_PER_MM = 2.0


def write_metrics(out, data_chars):
    face = freetype.Face(FONT)
    upm = face.units_per_EM
    chars = sorted(set(chr(c) for c in range(0x20, 0x7F)) | set(data_chars))
    lines = ['# Inter Regular metrics in font units (written by tools/osd_mockup.py metrics; from the font file).',
             '# Copyright (c) 2016 The Inter Project Authors; derived Font Software under OFL-1.1 (third_party/inter).',
             '#@ font Inter-Regular.ttf (OFL-1.1, third_party/inter/README.md)', '#@ font_sha256 %s' % font_sha256(),
             '#@ upm %d' % upm]
    face.load_char('H', freetype.FT_LOAD_NO_SCALE)
    lines.append('#@ cap %d' % face.glyph.outline.get_bbox().yMax)
    lines.append('code\tchar\tadvance\tx_min\tx_max\ty_min\ty_max')
    for ch in chars:
        face.load_char(ch, freetype.FT_LOAD_NO_SCALE)
        g = face.glyph
        if face.get_char_index(ord(ch)) == 0:
            sys.exit('osd_mockup: the font has no glyph for %r' % ch)
        bb = g.outline.get_bbox() if g.outline.n_points else None
        box = (bb.xMin, bb.xMax, bb.yMin, bb.yMax) if bb else (0, 0, 0, 0)
        lines.append('%04X\t%s\t%d\t%d\t%d\t%d\t%d' % ((ord(ch), ch if ch != ' ' else 'space', g.advance.x) + box))
    open(out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')


class TileSource:
    def __init__(self, ctx, chars):
        self.ctx = ctx
        self.chars = chars
        self.face = freetype.Face(FONT)
        self.cache = {}

    def _canvas(self, text, em, width, offset):
        c, m = self.ctx, self.ctx['metrics']
        ch = c['cell_h']
        base = D.baseline_row(ch, em, m, self.chars)
        cov = [[0] * width for _ in range(ch)]
        self.face.set_pixel_sizes(0, em)
        pen = 0
        for t in text:
            self.face.load_char(t, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_LIGHT)
            g = self.face.glyph
            bm = g.bitmap
            x0 = int(math.floor(pen * em / m['upm'] + 0.5)) + g.bitmap_left + offset
            y0 = base - g.bitmap_top
            for y in range(bm.rows):
                if not 0 <= y0 + y < ch:
                    continue
                row = cov[y0 + y]
                for x in range(bm.width):
                    if 0 <= x0 + x < width:
                        v = bm.buffer[y * bm.pitch + x]
                        if v > row[x0 + x]:
                            row[x0 + x] = v
            pen += m['glyphs'][ord(t)][0]
        return [[quantise(v, 2, 1.0) for v in row] for row in cov]

    def __getitem__(self, key):
        if key in self.cache:
            return self.cache[key]
        cw, m = self.ctx['tile_w'], self.ctx['metrics']
        if key[0] == 'k':
            pix = D.slider_tile(self.ctx, key)
        elif key[0] == 'p':
            pix = D.place_tile(self.ctx, key)
        elif key[0] == D.EMPTY_TILE:
            pix = [[0] * cw for _ in range(self.ctx['cell_h'])]
        elif key[0] == D.LINE_TILE:
            _, i, em, _base, text = key
            pix = self[('s', text, em, 'left', i)] if i * cw < D.text_width(m, text, em) else self[(D.EMPTY_TILE, 0)]
        elif key[0] == 'd' and len(key[1]) == 2:
            # digit+dot cell ["30.00" without a dot cell, USER Amendment 13]: the digit's ink from x 0, the
            # dot's ink ending one pixel before the cell edge (both proportional widths do not fit one cell)
            g, k = m['glyphs'], key[2] / m['upm']
            a = self._canvas(key[1][0], key[2], cw, -D.rnd(g[ord(key[1][0])][1] * k))
            b = self._canvas(key[1][1], key[2], cw, cw - 1 - D.rnd(g[ord(key[1][1])][2] * k))
            pix = [[max(u, v) for u, v in zip(ra, rb)] for ra, rb in zip(a, b)]
        elif key[0] == 'd':
            adv = D.rnd(m['glyphs'][ord(key[1])][0] * key[2] / m['upm'])  # STYLE.md "Rounding": half up
            pix = self._canvas(key[1], key[2], cw, (cw - adv) // 2)
        else:
            _, text, em, align, i = key
            w = D.text_width(m, text, em)
            at = int(align[2:]) if align.startswith('at') else None  # live strip: offset of osd_design strip_form
            n = max(1, -(-(w + at) // cw)) if at is not None else max(1, -(-w // cw))
            off = at if at is not None else n * cw - w if align == 'right' else 0
            strip = self._canvas(text, em, n * cw, off)
            for j in range(n):
                self.cache[('s', text, em, align, j)] = [row[j * cw:(j + 1) * cw] for row in strip]
            return self.cache[key]
        self.cache[key] = pix
        return pix


def zero_run_bytes(src, keys, cw, ch):
    """Flash bytes of the tiles in the driver's form: SRAM bytes (gen_osd_page.pack_tile_2bit) zero-run packed per
    tile (gen_osd_page.zr_pack), the one packing rule."""
    return sum(len(zr_pack(pack_tile_2bit(src[key], cw, ch))) for key in keys)


def png(w, h, raw_rows):
    def chunk(tag, data):
        c = struct.pack('>I', len(data)) + tag + data
        return c + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = b''.join(b'\x00' + bytes(r) for r in raw_rows)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def background(w, h):
    """Photo-like test picture: sky gradient, sun, two hill bands (smooth, from a low-resolution grid)."""
    gw = 400
    gh = max(2, gw * h // w)
    grid = []
    for gy in range(gh):
        v = gy / (gh - 1)
        row = []
        for gx in range(gw):
            u = gx / (gw - 1)
            sky = (int(90 + 120 * v), int(140 + 70 * v), int(210 - 40 * v))
            d = math.hypot(u - 0.72, (v - 0.30) * h / w)
            sun = max(0.0, 1 - d / 0.22) ** 2
            col = tuple(min(255, int(s + (255 - s) * sun)) for s in sky)
            hill1 = 0.62 + 0.08 * math.sin(u * 5.0 + 0.6)
            hill2 = 0.78 + 0.06 * math.sin(u * 8.0 + 2.0)
            if v > hill2:
                col = (int(40 + 30 * u), int(80 + 20 * v), int(45 + 10 * u))
            elif v > hill1:
                col = (int(70 + 40 * u), int(120 + 30 * v), int(80 + 20 * u))
            row.append(col)
        grid.append(row)
    xs = [min(gw - 1, x * gw // w) for x in range(w)]
    rows = []
    for y in range(h):
        g = grid[min(gh - 1, y * gh // h)]
        rows.append(bytearray(b''.join(bytes(g[x]) for x in xs)))
    return rows


def composite(bg, img, px, py, palette, glass, opacity):
    out = [bytearray(r) for r in bg]
    for y, row in enumerate(img):
        o = out[py + y]
        for x, p in enumerate(row):
            if p == D.TRANSPARENT or p == 0:
                continue
            i = 3 * (px + x)
            rgb = palette[p]
            if p == glass:
                o[i:i + 3] = bytes(int(opacity * rgb[k] + (1 - opacity) * o[i + k] + 0.5) for k in range(3))
            else:
                o[i:i + 3] = bytes(rgb[0:3])
    return out


def shrink(rows, w, h, f):
    """Area-sampled downscale by factor f (< 1) for the contact sheet."""
    ow, oh = max(1, int(w * f)), max(1, int(h * f))
    out = []
    for oy in range(oh):
        sy = [min(h - 1, int((oy + a) / f)) for a in (0.25, 0.75)]
        line = bytearray()
        for ox in range(ow):
            sx = [min(w - 1, int((ox + a) / f)) for a in (0.25, 0.75)]
            acc = [0, 0, 0]
            for yy in sy:
                r = rows[yy]
                for xx in sx:
                    for k in range(3):
                        acc[k] += r[3 * xx + k]
            line += bytes(v // 4 for v in acc)
        out.append(line)
    return ow, oh, out


def page_png(lay, page, src, data, bgs, orient=0):
    """Composite of one page over the background at the panel's viewer resolution: (w, h, rows)."""
    pal = data['palette']
    vw, vh = lay['viewer']
    if (vw, vh) not in bgs:
        bgs[(vw, vh)] = background(vw, vh)
    sc = P.placed_scene(data, lay['scenes'][page], orient)
    img = D.scale_plane(D.render_scene(sc, src), lay['mode'][2])
    px, py = lay['pos'][page]
    if orient == 90:  # the panel corner stays: the grid's extra width goes to the viewer's left
        px -= (sc.w - lay['scenes'][page].w) * lay['mode'][2]
    return vw, vh, composite(bgs[(vw, vh)], img, px, py, pal, D.entry(pal, 'card'), data['style']['blend_opacity'])


def write_sheet(path, lines, gap=24):
    """lines: list of rows of (w, h, rgb rows) pictures."""
    sw = max(sum(x[0] for x in ln) + gap * (len(ln) + 1) for ln in lines)
    sh = sum(max(x[1] for x in ln) for ln in lines) + gap * (len(lines) + 1)
    canvas = [bytearray(b'\x30\x30\x30' * sw) for _ in range(sh)]
    top = gap
    for ln in lines:
        x = gap
        for w, h, rows in ln:
            for y in range(h):
                canvas[top + y][3 * x:3 * (x + w)] = rows[y]
            x += w + gap
        top += max(x[1] for x in ln) + gap
    open(path, 'wb').write(png(sw, sh, canvas))


def mockups(outdir):
    font_hash_check()
    data = D.load_all()
    os.makedirs(outdir, exist_ok=True)
    budget = ['variant\tprofile\torientation\tcell\tscale\tem\tcap_px\tcap_mm\tarcmin\ttiles\tglyph_words\tmap_words\t'
              'total\tlimit\tflash_one_set\tflash_one_set_zero_run\tflash_all_sets_raw_worst_keyset\tshort\t'
              'worst_words\tworst_free\tworst_case']
    hashes = ['variant\tkeyset\tprofile\torientation\tpage\thash']
    bgs, land, port = {}, [], []
    for prof in data['panels']:
        fl = D.flash_sets(data, prof, 'A')
        worst = D.sram_worst(data, prof, 'A')
        for orient in (0, 90):
            lay = D.layout_pages(data, prof, orient, 'A')
            src = TileSource(lay['ctx'], lay['chars'])
            s, (cw, ch, sc) = lay['sram'], lay['mode']
            budget.append('A\t%s\t%d\t%dx%d\t%d\t%d\t%.1f\t%.2f\t%.1f\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%s\t%d\t%d\t'
                          '%s/%d/%s' % (
                prof['name'], orient, cw, ch, sc, lay['em'], lay['cap'], lay['cap'] / lay['density']['ppi'] * 25.4,
                lay['arcmin'], s['tiles'], s['glyph_words'], s['map_words'], s['total'], s['limit'], s['flash_bytes'],
                zero_run_bytes(src, lay['keys'], cw, ch), fl['total'],
                ','.join(p for p, x in lay['scenes'].items() if x.short) or '-', worst[0], worst[1],
                worst[2], worst[3], 'edit' if worst[4] else 'list'))
            for page, scene in lay['scenes'].items():
                for o in ((orient, orient + 180) if prof['name'] == OWN_PANEL else (orient,)):
                    hashes.append('A\t%s\t%s\t%d\t%s\t%s' % (lay['keyset'], prof['name'], o, page,
                                                             D.page_hash_v2(data['palette'], o,
                                                                            P.panel_image(data, scene, src, o))))
                vw, vh, rows = page_png(lay, page, src, data, bgs, orient)
                name = 'A_%s%s_%s.png' % (prof['name'], '_portrait' if orient else '', page)
                open(os.path.join(outdir, name), 'wb').write(png(vw, vh, rows))
                if page == 'picture':
                    (port if orient else land).append(shrink(rows, vw, vh, SHEET_PX_PER_MM * 25.4 / lay['density']['ppi']))
            print('A %s %d: mode %dx%d x%d em %d cap %.1f px %.1f arcmin, tiles %d, total %d / %d words, flash %d' % (
                prof['name'], orient, cw, ch, sc, lay['em'], lay['cap'], lay['arcmin'], s['tiles'], s['total'],
                s['limit'], fl['total']), flush=True)
    write_sheet(os.path.join(outdir, 'sheet_A.png'), [land, port])
    open(os.path.join(outdir, 'budget.tsv'), 'w').write('\n'.join(budget) + '\n')
    open(os.path.join(outdir, 'hashes.tsv'), 'w').write('\n'.join(hashes) + '\n')


def slider_mockups(outdir):
    """Variant A picture page with sliders: profiles SLIDER_PROFILES x key sets SLIDER_KEYSETS x (list, edit)."""
    font_hash_check()
    data = D.load_all()
    os.makedirs(outdir, exist_ok=True)
    bgs, lines = {}, []
    for name, orient in SLIDER_PROFILES:
        prof = next(p for p in data['panels'] if p['name'] == name)
        line = []
        for ks in SLIDER_KEYSETS:
            for edit in (False, True):
                lay = D.layout_pages(data, prof, orient, 'A', pages=('picture',), keyset=ks, edit=edit)
                src = TileSource(lay['ctx'], lay['chars'])
                vw, vh, rows = page_png(lay, 'picture', src, data, bgs)
                out = 'A_slider_%s%s_%s%s.png' % (name, '_portrait' if orient else '', ks, '_edit' if edit else '')
                open(os.path.join(outdir, out), 'wb').write(png(vw, vh, rows))
                line.append(shrink(rows, vw, vh, 3.0 * 25.4 / lay['density']['ppi']))
                sc = lay['scenes']['picture']
                print('%s: em %d, %s slider, tiles %d, words %d' % (out, lay['em'], 'in-row' if sc.inline else
                                                                    'stacked', lay['sram']['tiles'],
                                                                    lay['sram']['total']), flush=True)
        lines.append(line)
    write_sheet(os.path.join(outdir, 'sheet_A_sliders.png'), lines)


def tile_layouts(profile, variant):
    """the layout of every page set of the profile at orientation 0 and 90, for every key set, both menu states and
    every input variant with a committed stream (osd_design.INPUTS, the one-input menu first), then the menu of a board with a frame memory and a second
    HDMI connector"""
    for inputs, own in [(i, ()) for i in D.INPUTS if i not in D.VGA_INPUTS] + [(None, D.BOARD_OVERS)]:
        data = D.load_all(inputs=inputs, own=own)
        prof = next(p for p in data['panels'] if p['name'] == profile)
        sets = [(o, k, e, p) for p in (data['pages'], D.LIVE_PAGES) for o in (0, 90) for k in data['keys']['sets']
                for e in (False, True)]  # the live pages are their own set (osd_design.LIVE_PAGES)
        for orient, ks, edit, pages in sets:
            yield D.layout_pages(data, prof, orient, variant, pages=pages, keyset=ks, edit=edit)


def write_glyphs(profile, variant, out):
    """Every letter of the text tiles of write_tiles(), once per text size: its box from the text origin (left, top above
    the baseline) and its levels, rendered like TileSource."""
    font_hash_check()
    lines = ['# OSD style v2 letters (2-bit levels 0-3, one digit per pixel) of profile %s variant %s: the letters of the'
             % (profile, variant),
             '# text tiles of tiles_%s_%s.txt, once per text size; written by tools/osd_mockup.py glyphs.' % (profile, variant),
             '# glyph <code point> <em> <left: first column from the pen> <top: first row above the baseline>, then its rows.',
             '# %s.' % versions(),
             '# Copyright (c) 2016 The Inter Project Authors. Derived Font Software under the SIL Open Font License 1.1',
             '# (third_party/inter/OFL.txt).',
             '# SPDX-License-Identifier: OFL-1.1']
    face, seen = freetype.Face(FONT), set()
    for lay in tile_layouts(profile, variant):
        seen |= {(k[2], ord(c)) for k in lay['keys'] if k[0] == 's' for c in k[1]}
        seen |= {(lay['em_hint'], ord(c)) for sc in lay['scenes'].values() if sc.line
                 for t in [sc.line.keys] + [t for own, by in sc.line.rows.values() for t in [own] + by] for c in t}
    for em, code in sorted(seen):
        face.set_pixel_sizes(0, em)
        face.load_char(chr(code), freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_LIGHT)
        g = face.glyph
        bm = g.bitmap
        if not bm.rows or not bm.width:
            continue
        lines.append('glyph\t%04X\t%d\t%d\t%d' % (code, em, g.bitmap_left, g.bitmap_top))
        lines += [''.join(str(quantise(bm.buffer[y * bm.pitch + x], 2, 1.0)) for x in range(bm.width))
                  for y in range(bm.rows)]
    open(out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')


def write_letters(out):
    """osd_design.LETTER_FILE: every letter a page of any panel can need, at every text size of the big cell, rendered like
    TileSource, so a build puts the tiles of a new panel together without FreeType (gen_osd_page.LetterTiles)."""
    font_hash_check()
    data = D.load_all()
    lines = ['# The letters of the OSD pages (2-bit levels) at every text size a panel can get; written by tools/osd_mockup.py letters.',
             '# letter <code point> <em> <left: first column from the pen> <top: first row above the baseline> <width>, then its rows:',
             '# one hex digit = two pixels, the left one in bits 3:2.',
             '# %s.' % versions(),
             '# Copyright (c) 2016 The Inter Project Authors. Derived Font Software under the SIL Open Font License 1.1',
             '# (third_party/inter/OFL.txt).',
             '# SPDX-License-Identifier: OFL-1.1']
    face = freetype.Face(FONT)
    for em in D.letter_sizes(data):
        face.set_pixel_sizes(0, em)
        for ch in sorted(D.letter_chars()):
            face.load_char(ch, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_LIGHT)
            g, bm = face.glyph, face.glyph.bitmap
            lines.append('letter\t%04X\t%d\t%d\t%d\t%d' % (ord(ch), em, g.bitmap_left, g.bitmap_top, bm.width))
            for y in range(bm.rows):
                v = [quantise(bm.buffer[y * bm.pitch + x], 2, 1.0) for x in range(bm.width)] + [0] * (bm.width % 2)
                lines.append(''.join(D.LETTER_LEVELS[v[k] << 2 | v[k + 1]] for k in range(0, len(v), 2)))
    open(out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')


def write_tiles(profile, variant, out):
    """Every tile of every page of the profile at orientation 0 and 90, for every key set, both menu states and every
    input variant (osd_design.INPUTS: the one-input menu first, then the tiles only a variant's rows add)."""
    font_hash_check()
    lines = ['# OSD style v2 tiles (2-bit levels 0-3, one digit per pixel) of profile %s variant %s, orientations 0 + 90,'
             % (profile, variant),
             '# every key set, list + edit state; written by tools/osd_mockup.py tiles; the host test renders the page',
             '# hash from them without FreeType. Text tiles: %s.' % versions(),
             '# Copyright (c) 2016 The Inter Project Authors. The text tiles are derived Font Software under the SIL',
             '# Open Font License 1.1 (third_party/inter/OFL.txt); slider and place tiles: osd_design.py.',
             '# SPDX-License-Identifier: OFL-1.1']
    seen = set()
    for lay in tile_layouts(profile, variant):
        src = TileSource(lay['ctx'], lay['chars'])
        for key in sorted(lay['keys'], key=lambda k: tuple(str(v) for v in k)):
            if (lay['mode'], key) in seen or key[0] == D.LINE_TILE:  # a bottom line is made of its letters
                continue
            if any(k == key for _, k in seen):
                sys.exit('osd_mockup: tile %r in two cell modes' % (key,))
            seen.add((lay['mode'], key))
            lines.append('tile\t' + D.key_text(key))
            lines += [''.join(str(v) for v in row) for row in src[key]]
    open(out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')


def place_mockups(outdir):
    """Bench profile, landscape and portrait: picture page at PLACE_PRESETS (default first), the quick card at the
    style's quick_position."""
    font_hash_check()
    data = D.load_all()
    os.makedirs(outdir, exist_ok=True)
    st, bgs, lines = data['style'], {}, []
    prof = next(p for p in data['panels'] if p['name'] == PLACE_PROFILE)
    for orient in (0, 90):
        line = []
        for page, preset in [('picture', p) for p in (st['osd_position'], PLACE_OTHER)] + [
                ('quick', st['quick_position'])]:
            lay = D.layout_pages(data, prof, orient, 'A', placement={page: preset})
            src = TileSource(lay['ctx'], lay['chars'])
            vw, vh, rows = page_png(lay, page, src, data, bgs)
            out = 'A_place_%s%s_%s_%s.png' % (prof['name'], '_portrait' if orient else '', page, preset)
            open(os.path.join(outdir, out), 'wb').write(png(vw, vh, rows))
            line.append(shrink(rows, vw, vh, 3.0 * 25.4 / lay['density']['ppi']))
            print('%s: origin %s (h steps, v lines), view %s' % (out, lay['origin'][page], lay['pos'][page]),
                  flush=True)
        lines.append(line)
    write_sheet(os.path.join(outdir, 'sheet_A_places.png'), lines)


def dash_scene(sc, label):
    """the scene with every digit cell of the live row @label a dash (a value not read yet; rows copied)"""
    cur = copy.copy(sc)
    cur.rows = [dict(r, cells=list(r['cells'])) for r in sc.rows]
    em, tw = sc.ctx['em'], sc.ctx['tile_w']
    r = next(x for p in D.LIVE_PAGES for x in D.load_menu(D.load_all()['menu_path'], p, D.RELEASE_VERSION)
             if x['label'] == label and x['vkind'] == 'live')
    cells = sc.live[label]['digits']
    ramp = next(sc.rows[a]['cells'][b][2] for a, b in cells if sc.rows[a]['cells'][b][0] == 't')
    keys = D.span_keys(sc.ctx, r, em, [None] * len(D.live_runs(r)))
    for (ri, ci), k in zip(cells, keys):
        cur.rows[ri]['cells'][ci] = ('b', tw, 0, ('digits', label)) if k is None else ('t', k, ramp, ('digits', label))
    return cur


def live_mockups(outdir):
    """Bench profile, landscape and portrait: the live page set (Signal page, Panel & system page with the panel's
    EDID read and not read, signal card with the rows of HIDE_ROWS shown and hidden: the short card at its own
    place), each at its own default position."""
    font_hash_check()
    data = D.load_all()
    os.makedirs(outdir, exist_ok=True)
    bgs, lines = {}, []
    prof = next(p for p in data['panels'] if p['name'] == PLACE_PROFILE)
    hidden = [label for page, label in HIDE_ROWS if page == 'signal']
    for orient in (0, 90):
        line = []
        for page, hide in (('details', False), ('system', 'edid'), ('system', 'no_edid'), ('signal', False),
                           ('signal', True)):
            lay = D.layout_pages(data, prof, orient, 'A', pages=D.LIVE_PAGES)
            if hide == 'edid':  # the panel answered: the id matches the profile (BL-098 reads it)
                lay['scenes'][page] = P.enum_scene(lay['scenes'][page], 'Panel ID', 'Not read yet', 'Match')
            elif hide == 'no_edid':  # nothing read: id and eDP revision not known
                lay['scenes'][page] = dash_scene(lay['scenes'][page], 'eDP')
            elif hide:
                for label in hidden:
                    lay['scenes'][page] = hide_scene(lay['scenes'][page], label, digits_blank=True)
                # the short card a viewer sees: the hidden rows cut, its own place (gen_osd_page.py card_short)
                short = P.card_short(data, lay, page, orient)
                lay['scenes'][page], lay['pos'][page] = short['scene'], short['pos']
                lay['origin'][page] = short['places'][D.PLACES.index(lay['place'][page])]
            src = TileSource(lay['ctx'], lay['chars'])
            vw, vh, rows = page_png(lay, page, src, data, bgs)
            tag = '' if page == 'details' else ('_' + hide) if page == 'system' else (
                '_delay_off' if hide else '_delay_on')
            out = 'A_live_%s%s_%s%s.png' % (prof['name'], '_portrait' if orient else '', page, tag)
            open(os.path.join(outdir, out), 'wb').write(png(vw, vh, rows))
            line.append(shrink(rows, vw, vh, 3.0 * 25.4 / lay['density']['ppi']))
            print('%s: origin %s (h steps, v lines), view %s, card %dx%d' % (
                out, lay['origin'][page], lay['pos'][page], lay['scenes'][page].w, lay['scenes'][page].h),
                flush=True)
        lines.append(line)
    write_sheet(os.path.join(outdir, 'sheet_A_live.png'), lines)


def selected_menu(data, page, label):
    """a copy of @data whose menu has row @label of @page selected (the other items of the page normal): the state
    in which the firmware shows that row's edit (written to a temporary menu file, removed by the caller)"""
    with open(data['menu_path'], encoding='utf-8') as f:
        lines = f.read().split('\n')
    head = next(ln.split('\t') for ln in lines if ln.startswith('page\t'))
    col = {name: i for i, name in enumerate(head)}
    rows = []
    for line in lines:
        c = line.split('\t')
        if len(c) > col['state'] and c[col['page']] == page and c[col['kind']] == 'item' and \
                c[col['state']] != 'disabled':
            c[col['state']] = 'selected' if c[col['label']] == label else 'normal'
        rows.append('\t'.join(c))
    fd, path = tempfile.mkstemp(suffix='.tsv')
    with os.fdopen(fd, 'w', encoding='utf-8') as f:
        f.write('\n'.join(rows))
    return dict(data, menu_path=path)


def compact_mockups(outdir):
    """Bench profile, landscape and portrait: the compact edit card of Brightness and Aspect (USER Amendment 15,
    gen_osd_page.py compact_scene) as the firmware shows it: the item selected, its value in the edit state, every
    other row blanked, the box of the item's row cut out and placed at the quick card preset like the live card
    (box_places)."""
    font_hash_check()
    data = D.load_all()
    os.makedirs(outdir, exist_ok=True)
    bgs, lines = {}, []
    prof = next(p for p in data['panels'] if p['name'] == PLACE_PROFILE)
    for orient in (0, 90):
        line = []
        for label in ('Brightness', 'Aspect'):
            sel = selected_menu(data, 'picture', label)
            try:
                lay = D.layout_pages(sel, prof, orient, 'A', edit=True)
            finally:
                os.unlink(sel['menu_path'])
            cur, top, height = P.compact_scene(lay['scenes']['picture'], label)
            _places, pos = P.box_places(data, lay, lay['scenes']['picture'], orient, top, height,
                                        data['style']['quick_position'])
            src = TileSource(lay['ctx'], lay['chars'])
            scale = lay['mode'][2]
            img = D.scale_plane(D.render_scene(cur, src), scale)[top * scale:(top + height) * scale]
            vw, vh = lay['viewer']
            if (vw, vh) not in bgs:
                bgs[(vw, vh)] = background(vw, vh)
            pal = data['palette']
            rows = composite(bgs[(vw, vh)], img, pos[0], pos[1], pal, D.entry(pal, 'card'),
                             data['style']['blend_opacity'])
            out = 'A_compact_%s%s_%s.png' % (prof['name'], '_portrait' if orient else '', label.lower())
            open(os.path.join(outdir, out), 'wb').write(png(vw, vh, rows))
            line.append(shrink(rows, vw, vh, 3.0 * 25.4 / lay['density']['ppi']))
            print('%s: box top %d height %d (map rows), view corner %s' % (out, top, height, pos), flush=True)
        lines.append(line)
    write_sheet(os.path.join(outdir, 'sheet_A_compact.png'), lines)


def main():
    cli = argparse.ArgumentParser(prog='osd_mockup.py', description=__doc__.split('\n')[0])
    sub = cli.add_subparsers(dest='cmd', required=True)
    a = sub.add_parser('metrics')
    a.add_argument('out')
    a = sub.add_parser('tiles')
    a.add_argument('profile')
    a.add_argument('variant')
    a.add_argument('out')
    a = sub.add_parser('glyphs')
    a.add_argument('profile')
    a.add_argument('variant')
    a.add_argument('out')
    a = sub.add_parser('letters')
    a.add_argument('out')
    a = sub.add_parser('mockups')
    a.add_argument('outdir')
    a = sub.add_parser('slider_mockups')
    a.add_argument('outdir')
    a = sub.add_parser('place_mockups')
    a.add_argument('outdir')
    a = sub.add_parser('live_mockups')
    a.add_argument('outdir')
    a = sub.add_parser('compact_mockups')
    a.add_argument('outdir')
    a = cli.parse_args()
    font_check()
    if a.cmd == 'metrics':
        data = D.load_all()
        chars = set(data['hint_chars'])
        for p in D.PAGES + D.LIVE_PAGES:
            chars |= D.text_chars(D.load_menu(os.path.join(D.OSD, 'menu.tsv'), p, '0123456789abcdef'))
        write_metrics(a.out, chars)
    elif a.cmd == 'tiles':
        write_tiles(a.profile, a.variant, a.out)
    elif a.cmd == 'glyphs':
        write_glyphs(a.profile, a.variant, a.out)
    elif a.cmd == 'letters':
        write_letters(a.out)
    elif a.cmd == 'slider_mockups':
        slider_mockups(a.outdir)
    elif a.cmd == 'place_mockups':
        place_mockups(a.outdir)
    elif a.cmd == 'live_mockups':
        live_mockups(a.outdir)
    elif a.cmd == 'compact_mockups':
        compact_mockups(a.outdir)
    else:
        mockups(a.outdir)


if __name__ == '__main__':
    main()
