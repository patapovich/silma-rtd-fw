#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""osd_layout.py - OSD page layout from data: panel size + chip limits + page rows -> window box and cell geometry.

Pure functions (no file access except the load_* readers) used by tools/osd_preview.py and by the firmware generator.
The rule (INTERFACES.md L13): nothing is fixed for one panel size. Inputs are the panel resolution, spec/osd/limits.tsv
(cell size, window count, rows, columns), spec/osd/layout.tsv (margin, anchor, double size threshold, position step),
spec/osd/palette.tsv and spec/osd/pages.tsv. A page that does not fit the panel is a LayoutError (a build error).

Units. The "plane" is the OSD picture before double size (page_hash.md step 6): cells are glyph_cols x glyph_rows pixels
there and the window box starts at the plane origin (0, 0). "Screen" pixels are plane pixels times scale (1 or 2).
The window position on the panel (screen pixels) is the box corner rounded down to the position step.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from silmalib import conf  # noqa: E402

ANCHORS = ('top-left', 'top-right', 'bottom-left', 'bottom-right')


class LayoutError(Exception):
    pass


def read_table(path):
    """Rows of a spec TSV as dicts keyed by the header line; lines starting with '#' are skipped."""
    rows = []
    head = None
    for line in open(path, encoding='utf-8').read().splitlines():
        if not line or line.startswith('#'):
            continue
        cols = line.split('\t')
        if head is None:
            head = cols
            continue
        cols += [''] * (len(head) - len(cols))
        rows.append(dict(zip(head, cols)))
    return rows


def _upper_bound(text):
    m = re.match(r'\s*(\d+)\s*-\s*(\d+)', text)
    if not m:
        raise LayoutError('limits: no range in %r' % text)
    return int(m.group(2))


def load_limits(path):
    """Chip OSD block limits: glyph_cols, glyph_rows, windows, max_rows, max_cols, max_row_height."""
    by = {r['item']: r['value'] for r in read_table(path)}
    m = re.match(r'\s*(\d+)\s*x\s*(\d+)', by['cell (1-bit font)'])
    return {
        'glyph_cols': int(m.group(1)),
        'glyph_rows': int(m.group(2)),
        'windows': int(re.match(r'\s*(\d+)', by['windows']).group(1)),
        'max_rows': _upper_bound(by['rows per map']),
        'max_cols': _upper_bound(by['columns per row']),
        'max_row_height': _upper_bound(by['row height']),
        'palette_entries': int(by['palette entries used by characters']),
        'scale_double': int(by['double size factor']),
        'scale_single': 1,  # no repeat; the off value of the double size bits
    }


def load_layout(path):
    by = {r['item']: r['value'] for r in read_table(path)}
    out = {
        'margin_cells': int(by['margin_cells']),
        'anchor': by['anchor'],
        'double_min_width': int(by['double_min_width']),
        'position_step': int(by['position_step']),
        'window_colour': by['window_colour'],
    }
    if out['anchor'] not in ANCHORS:
        raise LayoutError('layout: unknown anchor %r' % out['anchor'])
    return out


def load_palette(path, entries):
    """List of `entries` (limits palette_entries) entries (r, g, b, name) by index."""
    pal = {}
    for r in read_table(path):
        pal[int(r['index'])] = (int(r['R']), int(r['G']), int(r['B']), r['name'])
    if sorted(pal) != list(range(entries)):
        raise LayoutError('palette: need exactly the indexes 0-%d' % (entries - 1))
    return [pal[i] for i in range(entries)]


def palette_index(palette, name):
    for i, e in enumerate(palette):
        if e[3] == name:
            return i
    raise LayoutError('unknown palette name %r' % name)


def load_page(path, page, version, palette):
    """Page rows: list over page rows of lists of cells (char, fg_index, bg_index); gaps between runs are None.

    A run is one pages.tsv row. {version} in the text is replaced by the given version string.
    """
    runs = [r for r in read_table(path) if r['page'] == page]
    if not runs:
        raise LayoutError('no page %r in %s' % (page, path))
    rows = {}
    for r in runs:
        text = r['text'].replace('{version}', version)
        for ch in text:
            if not 0x20 <= ord(ch) <= 0x7E:
                raise LayoutError('page %s row %s: character %r is not printable ASCII' % (page, r['row'], ch))
        fg = palette_index(palette, r['fg'])
        bg = palette_index(palette, r['bg'])
        line = rows.setdefault(int(r['row']), [])
        col = int(r['col'])
        if any(c is not None for c in line[col:col + len(text)]):
            raise LayoutError('page %s row %s: runs overlap at column %d' % (page, r['row'], col))
        line.extend([None] * (col - len(line)))
        line[col:col + len(text)] = [(ch, fg, bg) for ch in text]
    nrows = max(rows) + 1
    return [rows.get(i, []) for i in range(nrows)]


def compute(panel_w, panel_h, limits, layout, page_rows):
    """Window box and cell geometry for one page; raises LayoutError if the page does not fit.

    Returns a dict: scale, glyph_cols, glyph_rows (plane pixels), cols, rows, plane_w, plane_h (window box in the plane,
    from (0, 0)), win_x_end, win_y_end (inclusive plane corner), screen_w, screen_h (box size on the panel), pos_x,
    pos_y (window position on the panel, screen pixels, rounded down to the position step).
    """
    cols = max((len(r) for r in page_rows), default=0)
    nrows = len(page_rows)
    if cols < 1 or nrows < 1:
        raise LayoutError('page is empty')
    if nrows > limits['max_rows'] or cols > limits['max_cols']:
        raise LayoutError('page %d x %d exceeds the chip limit %d rows x %d columns' %
                          (cols, nrows, limits['max_rows'], limits['max_cols']))
    if limits['glyph_rows'] > limits['max_row_height']:
        raise LayoutError('cell height %d exceeds the chip row height limit' % limits['glyph_rows'])
    scale = limits['scale_double'] if panel_w >= layout['double_min_width'] else limits['scale_single']
    plane_w = cols * limits['glyph_cols']
    plane_h = nrows * limits['glyph_rows']
    sw, sh = plane_w * scale, plane_h * scale
    mx = layout['margin_cells'] * limits['glyph_cols'] * scale
    my = layout['margin_cells'] * limits['glyph_rows'] * scale
    if sw + 2 * mx > panel_w or sh + 2 * my > panel_h:
        raise LayoutError('page %d x %d pixels (with margin %d, %d) does not fit the panel %d x %d' %
                          (sw, sh, mx, my, panel_w, panel_h))
    right = layout['anchor'].endswith('right')
    bottom = layout['anchor'].startswith('bottom')
    x = panel_w - mx - sw if right else mx
    y = panel_h - my - sh if bottom else my
    step = layout['position_step']
    return {
        'scale': scale, 'glyph_cols': limits['glyph_cols'], 'glyph_rows': limits['glyph_rows'], 'cols': cols, 'rows': nrows,
        'plane_w': plane_w, 'plane_h': plane_h, 'win_x_end': plane_w - 1, 'win_y_end': plane_h - 1,
        'screen_w': sw, 'screen_h': sh, 'pos_x': x - x % step, 'pos_y': y,  # vertical: one-line steps, limits.tsv vertical position (11 bits, lines): no rounding
    }


def load_panel_size(spec):
    """Panel size from a panel file (hw/panels/NAME.conf) or the text 'WxH'."""
    m = re.fullmatch(r'(\d+)x(\d+)', spec)
    if m:
        return int(m.group(1)), int(m.group(2))
    return load_panel(spec)[:2]


def load_panel(path):
    """(width, height, diagonal in inches) of a panel file"""
    p = conf.read(path, 'panel')
    try:
        w, h = conf.pair(p.get('panel', 'resolution') or '')
        return int(w), int(h), conf.qty(p.get('panel', 'size') or '', 'in')
    except ValueError as e:
        raise LayoutError('%s: %s' % (path, e)) from None
