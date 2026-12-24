#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""osd_preview.py - render an OSD page on the host straight from the source data, print its page hash.

Reads spec/osd/font_12x18.txt (glyph bitmaps), palette.tsv, pages.tsv, layout.tsv, limits.tsv and the panel profile;
computes the layout with tools/osd_layout.py; draws the page as spec/osd/page_hash.md defines it (window fill, cells,
double size, crop) and prints the hash of that definition. It does NOT go through packed OSD memory bytes, so an equal
hash from the emulator model proves the firmware's packing. PNG: page_hash.md "PNG for humans".

  osd_preview.py --page info --version STR [--panel PROFILE|WxH] [--png OUT.png] [--hash] [--tree DIR]
"""
import argparse
import hashlib
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import osd_layout as L  # noqa: E402
import target  # noqa: E402

TRANSPARENT = 0xFF  # page_hash.md step 5 (pixel no window and no cell covers)
HASH_VERSION = 'v1'


def load_font(path, glyph_cols, glyph_rows):
    """Glyph code -> glyph_rows strings of glyph_cols characters ('#' ink); a short glyph is a LayoutError."""
    glyphs = {}
    cur = None
    for line in open(path, encoding='utf-8').read().splitlines():
        if cur is None and line.startswith('#'):  # file header; glyph rows may start with '#'
            continue
        if line.startswith('glyph '):
            cur = int(line.split()[1], 16)
            glyphs[cur] = []
        elif cur is not None and line:
            glyphs[cur].append(line)
    for code, bits in glyphs.items():
        if len(bits) != glyph_rows or any(len(b) != glyph_cols for b in bits):
            raise L.LayoutError('font: glyph 0x%02X is not %d rows x %d columns' % (code, glyph_rows, glyph_cols))
    return glyphs


def render_plane(geo, page_rows, glyphs, win_index):
    """Plane (before double size) as a list of rows of palette indexes / TRANSPARENT; page_hash.md steps 2-5."""
    cw, ch = geo['glyph_cols'], geo['glyph_rows']
    plane = [[win_index] * geo['plane_w'] for _ in range(geo['plane_h'])]
    for r, cells in enumerate(page_rows):
        for c, cell in enumerate(cells):
            if cell is None:
                continue
            code, fg, bg = ord(cell[0]), cell[1], cell[2]
            bits = glyphs.get(code)
            if bits is None:
                raise L.LayoutError('font has no glyph for character %r' % cell[0])
            for y in range(ch):
                row = plane[r * ch + y]
                for x in range(cw):
                    row[c * cw + x] = fg if bits[y][x] == '#' else bg
    return plane


def double_plane(plane, scale):
    if scale == 1:
        return plane
    out = []
    for row in plane:
        wide = [p for p in row for _ in range(scale)]
        out.extend([wide] * scale)
    return out


def crop(img):
    """Bounding box of the non-transparent pixels: (x0, y0, w, h, rows)."""
    xs = [x for row in img for x, p in enumerate(row) if p != TRANSPARENT]
    ys = [y for y, row in enumerate(img) if any(p != TRANSPARENT for p in row)]
    if not xs:
        return 0, 0, 0, 0, []
    x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
    return x0, y0, x1 - x0 + 1, y1 - y0 + 1, [row[x0:x1 + 1] for row in img[y0:y1 + 1]]


def page_hash(palette, x0, y0, w, h, rows):
    """sha256 hex as page_hash.md "Hash": header, 16 palette entries, crop index bytes."""
    m = hashlib.sha256()
    m.update(('SILMA-OSD-PAGE %s %d %d %d %d\n' % (HASH_VERSION, w, h, x0, y0)).encode('ascii'))
    for e in palette:
        m.update(bytes(e[0:3]))
    for row in rows:
        m.update(bytes(row))
    return m.hexdigest()


def png_bytes(palette, w, h, rows):
    """8-bit RGB PNG of the crop; transparent = 4 x 4 checker of FF00FF / 404040 from the crop origin
    (page_hash.md "PNG for humans"; the PNG is not hashed)."""
    raw = bytearray()
    for y, row in enumerate(rows):
        raw.append(0)
        for x, p in enumerate(row):
            if p == TRANSPARENT:
                raw += bytes((0xFF, 0x00, 0xFF) if ((x // 4) + (y // 4)) % 2 == 0 else (0x40, 0x40, 0x40))
            else:
                raw += bytes(palette[p][0:3])

    def chunk(tag, data):
        c = struct.pack('>I', len(data)) + tag + data
        return c + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)

    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b''))


def preview(tree, page, version, panel):
    """Render; returns dict with hash, crop box, geometry, png bytes."""
    osd = os.path.join(tree, 'spec', 'osd')
    pw, ph = L.load_panel_size(panel)
    limits = L.load_limits(os.path.join(osd, 'limits.tsv'))
    layout = L.load_layout(os.path.join(osd, 'layout.tsv'))
    palette = L.load_palette(os.path.join(osd, 'palette.tsv'), limits['palette_entries'])
    rows = L.load_page(os.path.join(osd, 'pages.tsv'), page, version, palette)
    geo = L.compute(pw, ph, limits, layout, rows)
    glyphs = load_font(os.path.join(osd, 'font_12x18.txt'), limits['glyph_cols'], limits['glyph_rows'])
    plane = render_plane(geo, rows, glyphs, L.palette_index(palette, layout['window_colour']))
    x0, y0, w, h, crop_rows = crop(double_plane(plane, geo['scale']))
    return {'hash': page_hash(palette, x0, y0, w, h, crop_rows), 'x0': x0, 'y0': y0, 'w': w, 'h': h, 'geo': geo,
            'png': png_bytes(palette, w, h, crop_rows)}


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--page', default='info')
    ap.add_argument('--version', required=True)
    ap.add_argument('--panel', default=os.path.join(root, 'spec', 'panel', target.load(root).panel + '.tsv'))
    ap.add_argument('--tree', default=root)
    ap.add_argument('--png')
    ap.add_argument('--hash', action='store_true')
    a = ap.parse_args()
    try:
        res = preview(a.tree, a.page, a.version, a.panel)
    except L.LayoutError as e:
        sys.exit('osd_preview: %s' % e)
    if a.png:
        open(a.png, 'wb').write(res['png'])
    if a.hash:
        print(res['hash'])
    print('crop %d x %d at %d,%d; window position %d,%d' % (res['w'], res['h'], res['x0'], res['y0'],
                                                        res['geo']['pos_x'], res['geo']['pos_y']), file=sys.stderr)


if __name__ == '__main__':
    main()
