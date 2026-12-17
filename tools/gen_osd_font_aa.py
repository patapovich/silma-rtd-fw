#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_osd_font_aa.py - render an outline font to anti-aliased OSD glyph bitmaps, as a readable text file.

Build-time tool. It renders the characters of an OFL / open sans-serif TrueType font (for example Inter or Noto Sans)
with FreeType and writes spec/osd/font_<family>_<px>_<bits>b.txt: per glyph one line
"glyph 0xNN 'c' advance=<px> width=<px>" and cell-h rows of hex digits, one digit per pixel, 0 = paper, the highest
digit (2^bits - 1) = full ink. It does not pack anything for the OSD glyph SRAM; the packing is another step.

Size: --px is the em size in pixels (FreeType pixel size), any value from about 10 to 60. The cap height of the
result is about 0.72 * px for Inter and 0.71 * px for Noto Sans (the header states the measured value). Use
tools/gen_osd_font_aa.py --cap-mm to pick px from a panel (see cap_px_for_mm).

Hinting: light (default, FreeType auto-hinter vertical snapping only, keeps the horizontal shapes: best for a panel
of about 260 ppi), none (unhinted outline) or full (the font's own TrueType instructions, FreeType normal target).

Quantisation: FreeType gives 8-bit coverage c (0..255) per pixel, 0 = paper. The level is
round((c / 255) ** (1 / gamma) * (2^bits - 1)), rounding half up. Default gamma 1.0 (linear coverage); a value above
1 makes edges bolder, which helps light text on a dark panel. 1 bit = a plain threshold at 50 % coverage.

Cell: the glyph origin is at column 0 and the baseline row is --baseline (default: the font's ascender rounded up);
--cell-h defaults to ascender + descender rounded up. A glyph's width is the larger of its advance and its ink extent
(ink left of the origin is moved into the cell by shifting the whole glyph; the advance then grows by the shift).
Advances are kept proportional.

--check regenerates the file named by --out from the command stored in its header when the font and FreeType are
present, and compares; otherwise it compares the glyph part with the hash stored in the header (Body-hash).
Output is deterministic for one FreeType version (the version is in the header).
"""
import argparse
import hashlib
import importlib.metadata
import math
import os
import shlex
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# --check regenerates only with the fonts found in $SILMA_FONT_DIRS (':'-separated directories, e.g. the one holding
# Inter-Regular.ttf of the Inter 4.1 release, third_party/inter/README.md); no default, else the pinned hash is checked
FONT_DIRS = [d for d in os.environ.get('SILMA_FONT_DIRS', '').split(':') if d]
FIRST = 0x20
LAST = 0x7E
ALGO = 'sha' + '256'
LICENCE = 'SIL Open Font License 1.1 (OFL-1.1)'
TOOL = 'tools/gen_osd_font_aa.py'


def cap_px_for_mm(mm, ppi):
    """Cap height in pixels for a text of mm millimetres on a panel of ppi pixels per inch."""
    return mm / 25.4 * ppi


def parse_chars(spec):
    """'0x20-0x7E' or '32-126' or a list 'A,B,0x30-0x39' -> sorted code points."""
    out = set()
    for part in spec.split(','):
        a, _, b = part.partition('-')
        lo = int(a, 0)
        hi = int(b, 0) if b else lo
        out.update(range(lo, hi + 1))
    return sorted(out)


def quantise(cov, bits, gamma):
    top = (1 << bits) - 1
    return min(top, int(math.floor((cov / 255.0) ** (1.0 / gamma) * top + 0.5)))


def open_face(path, px, hinting):
    import freetype
    face = freetype.Face(path)
    face.set_pixel_sizes(0, px)
    flags = {'light': freetype.FT_LOAD_TARGET_LIGHT, 'none': freetype.FT_LOAD_NO_HINTING,
             'full': freetype.FT_LOAD_TARGET_NORMAL}[hinting]
    return face, flags | freetype.FT_LOAD_RENDER


def measure(path, px, hinting):
    """(ascent rows, descent rows, cap height rows) of the face at px."""
    face, flags = open_face(path, px, hinting)
    asc = int(math.ceil(face.size.ascender / 64.0))
    desc = int(math.ceil(-face.size.descender / 64.0))
    face.load_char('H', flags)
    return asc, desc, face.glyph.bitmap.rows


def render(path, px, bits, hinting, chars, cell_h=None, baseline=None, gamma=1.0):
    """Return (list of (code, advance, width, rows of int lists), cell_h, baseline, cap)."""
    face, flags = open_face(path, px, hinting)
    asc, desc, cap = measure(path, px, hinting)
    base = asc if baseline is None else baseline
    cell_h = (asc + desc) if cell_h is None else cell_h
    glyphs = []
    for code in chars:
        face.load_char(chr(code), flags)
        g = face.glyph
        bm = g.bitmap
        adv = int(round(g.advance.x / 64.0))
        left = g.bitmap_left
        shift = max(0, -left)
        width = max(adv + shift, left + shift + bm.width)
        rows = [[0] * width for _ in range(cell_h)]
        top_row = base - g.bitmap_top
        for y in range(bm.rows):
            ry = top_row + y
            if not 0 <= ry < cell_h:
                continue
            for x in range(bm.width):
                rows[ry][left + shift + x] = quantise(bm.buffer[y * bm.pitch + x], bits, gamma)
        glyphs.append((code, adv + shift, width, rows))
    return glyphs, cell_h, base, cap


def file_digest(path):
    with open(path, 'rb') as f:
        return hashlib.new(ALGO, f.read()).hexdigest()


def body_text(glyphs, bits):
    out = []
    for code, adv, width, rows in glyphs:
        ch = chr(code)
        out.append("glyph 0x%02X '%s' advance=%d width=%d" % (code, ch if ch != "'" else "\\'", adv, width))
        for r in rows:
            out.append(''.join('%X' % v for v in r))
    return '\n'.join(out) + '\n'


def family_of(path):
    return os.path.basename(path).split('-')[0].lower()


def default_out(args):
    return os.path.join(ROOT, 'spec/osd/font_%s_%d_%db.txt' % (family_of(args.font), args.px, args.bits))


def generate(args):
    import freetype
    chars = parse_chars(args.chars)
    glyphs, cell_h, base, cap = render(args.font, args.px, args.bits, args.hinting, chars, args.cell_h, args.baseline,
                                       args.gamma)
    body = body_text(glyphs, args.bits)
    cmd = '%s --font %s --px %d --bits %d --hinting %s --gamma %g --chars %s --cell-h %d --baseline %d' % (
        TOOL, os.path.basename(args.font), args.px, args.bits, args.hinting, args.gamma, args.chars, cell_h, base)
    head = [
        '# Silma OSD font: anti-aliased glyphs, %d-bit levels (0 = paper, %X = full ink), proportional advances.' % (
            args.bits, (1 << args.bits) - 1),
        '# Source font: %s' % os.path.basename(args.font),
        '# Source hash (256 bit): %s' % file_digest(args.font),
        '# Licence of the source font: %s; this file is a derivative bitmap rendering of it.' % LICENCE,
        '# SPDX-License-Identifier: OFL-1.1',
        '# Renderer: freetype %s via freetype-py %s, hinting %s, gamma %g' % (
            '.'.join(str(v) for v in freetype.version()), importlib.metadata.version('freetype-py'), args.hinting,
            args.gamma),
        '# Size: em %d px, cap height %d px, cell height %d rows, baseline row %d, %d glyphs' % (
            args.px, cap, cell_h, base, len(glyphs)),
        '# Command: %s' % cmd,
        '# Body-hash: %s' % hashlib.new(ALGO, body.encode()).hexdigest(),
        '#',
    ]
    return '\n'.join(head) + '\n' + body


def split_file(text):
    head, rest = [], []
    for row in text.splitlines():
        (head if row[:1] == '#' else rest).append(row)
    body = '\n'.join(rest) + '\n'
    return head, body


def find_font(name):
    for d in FONT_DIRS:
        p = os.path.join(d, name)
        if os.path.exists(p):
            return p
    return None


def build_parser():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--font', help='TrueType font file')
    ap.add_argument('--px', type=int, help='em size in pixels (any size, about 10..60)')
    ap.add_argument('--bits', type=int, choices=(1, 2, 4), default=2)
    ap.add_argument('--cell-h', type=int, default=None, help='rows per glyph (default ascender + descender)')
    ap.add_argument('--baseline', type=int, default=None, help='baseline row (default ascender)')
    ap.add_argument('--chars', default='0x20-0x7E')
    ap.add_argument('--hinting', choices=('light', 'none', 'full'), default='light')
    ap.add_argument('--gamma', type=float, default=1.0)
    ap.add_argument('--out', default=None)
    ap.add_argument('--check', action='store_true')
    return ap


def check(path):
    with open(path) as f:
        text = f.read()
    head, body = split_file(text)
    pinned = [ln.split(': ', 1)[1] for ln in head if ln.startswith('# Body-hash: ')]
    cmdline = [ln.split(': ', 1)[1] for ln in head if ln.startswith('# Command: ')]
    if not pinned or not cmdline:
        sys.stderr.write('gen_osd_font_aa: %s has no Body-hash / Command header' % path + '\n')
        return 1
    if hashlib.new(ALGO, body.encode()).hexdigest() != pinned[0]:
        sys.stderr.write('gen_osd_font_aa: %s glyph part does not match its pinned hash' % path + '\n')
        return 1
    ns = build_parser().parse_args(shlex.split(cmdline[0])[1:])
    font = find_font(ns.font)
    try:
        import freetype  # noqa: F401
    except ImportError:
        font = None
    if font is None:
        sys.stderr.write('gen_osd_font_aa: font or freetype absent, checked the pinned hash of %s' % path + '\n')
        return 0
    ns.font = font
    fresh = generate(ns)
    if split_file(fresh)[1] != body:
        sys.stderr.write('gen_osd_font_aa: %s differs from a fresh generation' % path + '\n')
        return 1
    return 0


def main(argv=None):
    ap = build_parser()
    args = ap.parse_args(argv)
    if args.check:
        return check(args.out or ap.error('--check needs --out FILE'))
    if not args.font or not args.px:
        ap.error('--font and --px are required')
    out = args.out or default_out(args)
    text = generate(args)
    with open(out, 'w') as f:
        f.write(text)
    print(split_file(text)[1] and hashlib.new(ALGO, split_file(text)[1].encode()).hexdigest())
    return 0


if __name__ == '__main__':
    sys.exit(main())
