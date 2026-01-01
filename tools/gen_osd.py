#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_osd.py - the OSD constants of the firmware, generated from spec/osd/ (rule 2: no hand-typed tables).

Writes ip/osd/osd_tables.h: the chip-format values the driver uses (word size, row command base), the driver values
of spec/osd/driver.tsv (fixed controls, engine wait) and the board's default panel orientation. The page data itself
(tiles, maps, windows, palette) is the code bank 2 page program stream of tools/gen_osd_page.py. The 1-bit 12 x 18
info page of the first driver (font, palette, page tables in code bank 1) is gone from the image; its pack helpers
stay here because the page program generator packs the same chip formats (character command, row command, window
record): every chip format is packed in ONE function here, named after the format, so a corrected fact is a
one-place change.

--check compares the committed file with a fresh generation (whitespace ignored), as the other generators do.
"""
import argparse
import functools
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import osd_layout as L  # noqa: E402
from style import cfmt  # noqa: E402
import target  # noqa: E402

TARGET = target.load(ROOT)
CHIP = TARGET.chip
OSD = os.path.join(ROOT, 'spec', 'osd')
PANEL = os.path.join(ROOT, 'hw', 'panels', TARGET.panel + '.conf')
BOARD_MK = os.path.join(ROOT, 'board', TARGET.board, 'board.mk')
# panel orientation of the board description (OSD_ORIENT := 0..3 in board.mk = 0, 90, 180, 270 degrees; absent = 0).
# Only the OSD turns. The build default stays 0 until the rotation facts are proven (OF-OSD-ROTATE); the DEBUG command
# C5 0A switches to the other page programs at run time.
ORIENTS = (0, 1, 2, 3)
ORIENT_PROVEN = (0,)


def board_orient(path):
    o = 0
    for line in open(path):
        m = re.match(r'\s*OSD_ORIENT\s*:?=\s*(\S+)', line)
        if m:
            o = int(m.group(1), 0)
    if o not in ORIENTS:
        die('%s: OSD_ORIENT %d is not 0..3 (0, 90, 180, 270 degrees)' % (path, o))
    if o not in ORIENT_PROVEN:
        die('%s: OSD_ORIENT %d needs the OSD rotation facts (OF-OSD-ROTATE open): only 0 builds' % (path, o))
    return o


SRAM_WORDS = 10240                       # limits.tsv SRAM size (3-byte words)
WORD_BYTES = 3
WINDOW_BASE = 0x100                      # sram_map.tsv window records: window-control space 0x100 + 4 n
WINDOW_WORDS = 4
WINDOWS = 10                             # window records 0-9 (README "Window record")


def die(msg):
    print('gen_osd: ' + msg, file=sys.stderr)
    sys.exit(1)


# ---------------------------------------------------------------- chip formats (one function per format)
class FormatError(ValueError):
    """a value that does not fit its field of a chip format, or two fields on one bit"""


def spec_fields(path):
    """{field: (byte, hi, lo)} of a format table of spec/osd/ (char_cmd.tsv, row_cmd.tsv, window_fields.tsv): the
    byte and bit columns of each field row; rows whose byte is not a number (compose, ext) are skipped"""
    out = {}
    for r in L.read_table(path):
        if not r['byte'].isdigit():
            continue
        bits = [int(x) for x in r['bits'].split(':')]
        out[r['field']] = (int(r['byte']), bits[0], bits[-1])
    return out


@functools.lru_cache(maxsize=None)
def spec_value(path, field):
    """the one value of the values column of a field row (for example char_cmd.tsv glyphs_1bit = 1)"""
    for r in L.read_table(path):
        if r['field'] == field:
            m = re.match(r'\s*(0[xX][0-9A-Fa-f]+|\d+)\s*($|=)', r['values'])
            if not m:
                raise FormatError('%s %s: no single value in %r' % (os.path.basename(path), field, r['values']))
            return int(m.group(1), 0)
    raise FormatError('%s: no field %s' % (os.path.basename(path), field))


def field_width(fmt, name):
    _, hi, lo = fmt[name]
    return hi - lo + 1


def split_value(v, *widths):
    """v cut into the parts that fields of the given widths hold, lowest field first (a 9-bit glyph index = glyph
    7:0 + glyph_b8; a 12-bit corner = x_start 7:0 + x_start_hi 11:8); bits above all the widths are an error"""
    parts = []
    for w in widths:
        parts.append(v & ((1 << w) - 1))
        v >>= w
    if v:
        raise FormatError('value does not fit %d bits' % sum(widths))
    return parts


def pack_fields(fmt, nbytes, values):
    """nbytes of one wire record with each (field, value) of values at its byte and bits of the format table fmt
    (spec_fields); fields left out stay 0. A value wider than its field or two fields on one bit is an error."""
    out, used = [0] * nbytes, [0] * nbytes
    for name, v in values:
        byte, hi, lo = fmt[name]
        mask = ((1 << (hi - lo + 1)) - 1) << lo
        if not 0 <= v <= mask >> lo:
            raise FormatError('%s = %d does not fit bits %d:%d' % (name, v, hi, lo))
        if used[byte] & mask:
            raise FormatError('%s overlaps another field of byte %d' % (name, byte))
        used[byte] |= mask
        out[byte] |= v << lo
    return out


CHAR_TSV = os.path.join(OSD, 'char_cmd.tsv')
CHAR = spec_fields(CHAR_TSV)
ROW_TSV = os.path.join(OSD, 'row_cmd.tsv')
ROW = spec_fields(ROW_TSV)
WIN = spec_fields(os.path.join(OSD, 'window_fields.tsv'))


def pack_cell_1bit(glyph, fg, bg, width):
    """char_cmd.tsv, 1-bit character: not_1bit and glyphs_1bit at their table values, the glyph index over glyph
    (byte 1) and glyph_b8, the cell width, fg and bg"""
    lo, b8 = split_value(glyph, field_width(CHAR, 'glyph'), field_width(CHAR, 'glyph_b8'))
    return pack_fields(CHAR, WORD_BYTES, [('not_1bit', spec_value(CHAR_TSV, 'not_1bit')),
                                          ('glyphs_1bit', spec_value(CHAR_TSV, 'glyphs_1bit')), ('glyph_b8', b8),
                                          ('width', width), ('glyph', lo), ('fg', fg), ('bg', bg)])


def cell_glyph_b8():
    """byte 0 of a character command with only glyph_b8 set (char_cmd.tsv glyph_b8): what the firmware adds for a
    glyph index of 256 and up"""
    return pack_fields(CHAR, 1, [('glyph_b8', 1)])[0]


def pack_row_cmd(height, length):
    """row_cmd.tsv: row_on 1 (a row), row_opts at its table value, height_m1 = height - 1, length"""
    return list(row_cmd(height, length))


@functools.lru_cache(maxsize=None)
def row_cmd(height, length):
    return pack_fields(ROW, WORD_BYTES, [('row_on', 1), ('row_opts', spec_value(ROW_TSV, 'row_opts')),
                                         ('height_m1', height - 1), ('length', length)])


def row_end():
    """byte 0 of the word after the last row: row_on 0 (row_cmd.tsv)"""
    return pack_fields(ROW, 1, [('row_on', 0)])[0]


def pack_window_record(xs, ys, xe, ye, colour, blend=0):
    """window_fields.tsv: 12 bytes; each 12-bit corner over its 8-bit field and its _hi field, the 6-bit colour over
    col and col_b5, enable 1, blend @blend (1 = the global level mixes this window with the video under transparency
    type WINDOW); shadow, border, gradient and button fields stay 0 (off)"""
    rec = []
    for name, v in (('x_start', xs), ('y_start', ys), ('x_end', xe), ('y_end', ye)):
        lo, hi = split_value(v, field_width(WIN, name), field_width(WIN, name + '_hi'))
        rec += [(name, lo), (name + '_hi', hi)]
    col, b5 = split_value(colour, field_width(WIN, 'col'), field_width(WIN, 'col_b5'))
    rec += [('col', col), ('col_b5', b5), ('enable', 1), ('blend', blend)]
    return pack_fields(WIN, WINDOW_WORDS * WORD_BYTES, rec)


def pack_window_box(w):
    """window record of a design window {x0, y0, x1, y1, colour}: the design's x1 / y1 are the last pixel and line
    (inclusive), the hardware x_end / y_end are exclusive (windows (x0, x) and (x, x1) tile a box exactly)
 (OF-OSD-WINEND). A window in the panel colour
    (style_palette.tsv 'card') gets the blend bit: only those windows mix with the video, text and the other windows
    stay opaque (text opaque, only the card colour blends)"""
    blend = 1 if w['colour'] == style_blend()[1] else 0
    return pack_window_record(w['x0'], w['y0'], w['x1'] + 1, w['y1'] + 1, w['colour'], blend)


def window_enable_byte():
    """the byte of the window record that holds enable (window_fields.tsv): 0 there hides the window"""
    return WIN['enable'][0]


# ---------------------------------------------------------------- data
def driver_items():
    return {r['item']: int(r['value'], 0) for r in L.read_table(os.path.join(OSD, 'driver.tsv'))}


BLEND_STEPS = 256  # the level is the video weight in 256ths
BLEND_LEVEL_MAX = BLEND_STEPS - 1  # 8-bit level register


@functools.lru_cache(maxsize=None)
def style_blend():
    """([level, level of the setting Low], palette entry) of the panel colour blend: style.tsv blend_opacity and
    blend_opacity_low, style_palette.tsv entry 'card'.
    The level L is the video's weight in 256ths: out = osd + floor((video - osd) x L / 256), so L = 0 is the opaque
    OSD and 255 the most video there is [OF-OSD-ALPHA]:
    level = round((1 - opacity) x 256), half up, at most 255."""
    rows = {}
    for path, key in ((os.path.join(OSD, 'style.tsv'), 'item'), (os.path.join(OSD, 'style_palette.tsv'), 'name')):
        with open(path) as f:
            lines = [ln.rstrip('\n').split('\t') for ln in f if ln.strip() and not ln.startswith('#')]
        head = lines[0]
        rows[path] = {r[head.index(key)]: dict(zip(head, r)) for r in lines[1:]}
    levels = []
    for item in ('blend_opacity', 'blend_opacity_low'):
        opacity = float(rows[os.path.join(OSD, 'style.tsv')][item]['value'])
        if not 0.0 <= opacity <= 1.0:
            die('style.tsv %s %r outside 0..1' % (item, opacity))
        levels.append(min(BLEND_LEVEL_MAX, int((1.0 - opacity) * BLEND_STEPS + 0.5)))
    entry = int(rows[os.path.join(OSD, 'style_palette.tsv')]['card']['index'])
    return levels, entry


def style_fade():
    """(step_ms, in_weights, out_weights) of the page fades: style.tsv fade_in_ms / fade_out_ms / fade_step_ms. A fade
    of round(ms / step) = n - 1 steps uses the ease-out video weight w(i) = (1 - i / n)^2 in 255ths, i = 1 .. n - 1 (the
    first frame of a fade already shows a change: i = 0 would be a frame that looks like no fade yet): the fade-in
    level is end + (255 - end) x w / 256, the fade-out level end + (255 - end) x (255 - w) / 256 (svc_osd),
    end = the page's own blend level [curve]"""
    rows = {r['item']: r['value'] for r in L.read_table(os.path.join(OSD, 'style.tsv'))}
    step = int(rows['fade_step_ms'])
    out = []
    for key in ('fade_in_ms', 'fade_out_ms'):
        n = max(1, int(int(rows[key]) / step + 0.5)) + 1
        out.append([int(BLEND_LEVEL_MAX * (1.0 - i / n) ** 2 + 0.5) for i in range(1, n)])
    if step < 1:
        die('style.tsv fade_step_ms %d below 1' % step)
    return step, out[0], out[1]


def style_xfade(fade):
    """(in_step_ms, out_step_ms) of a fade-through (svc_osd, spec/osd/README.md "Fade-through"): the page fades' weight
    tables played faster, step = round(style.tsv xfade_in_ms / xfade_out_ms / the steps of that table); at least 1 ms"""
    rows = {r['item']: r['value'] for r in L.read_table(os.path.join(OSD, 'style.tsv'))}
    out = []
    for key, n in (('xfade_in_ms', len(fade[1])), ('xfade_out_ms', len(fade[2]))):
        ms = int(rows[key])
        if ms < n:
            die('style.tsv %s %d is shorter than its %d steps of 1 ms' % (key, ms, n))
        out.append(int(ms / n + 0.5))
    return out[0], out[1]


def menu_card_default():
    """1 when spec/osd/menu.tsv's "Signal card" item is On by default (the product default, USER Amendment 10)"""
    for r in L.read_table(os.path.join(OSD, 'menu.tsv')):
        if r.get('label') == 'Signal card':
            return 1 if r['value'] == 'On' else 0
    die('menu.tsv has no "Signal card" item')


def card_defaults(drv):
    """(release, debug) boot values of the signal card setting: one driver.tsv row per build variant"""
    rel, dbg = drv['card_default_release'], drv['card_default_debug']
    if rel not in (0, 1) or dbg not in (0, 1):
        die('driver.tsv card_default_release / card_default_debug must be 0 or 1')
    if dbg != menu_card_default():
        die('driver.tsv card_default_debug %d differs from the menu.tsv "Signal card" default' % dbg)
    return rel, dbg


def gen_h(orient):
    drv = driver_items()
    card_rel, card_dbg = card_defaults(drv)
    level, entry = style_blend()
    fade = style_fade()
    xfade = style_xfade(fade)
    return '''/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Generated by tools/gen_osd.py from spec/osd/ (sram_map.tsv, row_cmd.tsv, driver.tsv) and the board description;
 * do not edit (make osd). The pages are the code bank 2 page programs (ip/osd/osd_tiles.h).
 */
#ifndef SILMA_IP_OSD_OSD_TABLES_H
#define SILMA_IP_OSD_OSD_TABLES_H

#include "port/compiler.h"

/* sram_map.tsv whole SRAM: one word = 24 bits */
#define OSD_WORD_BYTES      %(wb)du
/* sram_map.tsv row commands: from SRAM word 0 (one-map mode reads there) */
#define OSD_ROWCMD_BASE     0u

/* driver values: spec/osd/driver.tsv item */
#define OSD_FIX_GLOBAL_VOFF   0x%(voff)02Xu /* global_voff */
#define OSD_FIX_GLOBAL_HOFF   0x%(hoff)02Xu /* global_hoff */
#define OSD_FIX_WIN_VOFF      0x%(wvoff)Xu /* win_voff */
#define OSD_FIX_WIN_HOFF      0x%(whoff)Xu /* win_hoff */
#define OSD_ENGINE_WAIT_MS    %(wait)du /* engine_wait_ms */
#define OSD_FIX_WIN_HOFF_ROT  0x%(whoff_rot)Xu /* win_hoff_rot */
#define OSD_FONT_TURN_POLL_MS %(turn_ms)du /* font_turn_poll_ms */
#define OSD_FONT_TURN_POLLS   %(turns)du /* font_turn_polls */

/*
 * blend of the panel colour: level from style.tsv blend_opacity, round((1 - opacity) x 256), the video's
 * weight in 256ths; the windows in style_palette.tsv 'card' carry the record blend bit
 */
#define OSD_BLEND_LEVEL %(level)du
/* the same of blend_opacity_low: Low of the setting Transparency (OSD_BLEND_LEVEL is High) */
#define OSD_BLEND_LEVEL_LOW %(level_low)du

/*
 * boot value of the setting "Signal card" (the signal card after a new lock or mode change), one driver.tsv row
 * per build variant: card_default_debug, card_default_release
 */
#if SILMA_DEBUG
#define OSD_CARD_DEFAULT %(card_dbg)du /* card_default_debug */
#else
#define OSD_CARD_DEFAULT %(card_rel)du /* card_default_release */
#endif

/* panel orientation, board.mk OSD_ORIENT: 0..3 = 0, 90, 180, 270 degrees */
#define OSD_ORIENT_DEFAULT %(orient)du

/*
 * page fades: style.tsv fade_step_ms, fade_in_ms, fade_out_ms; ease-out video weights
 * w(i) = (1 - i / n)^2 in 255ths per step (tools/gen_osd.py style_fade)
 */
#define OSD_LEVEL_MAX     %(lmax)du /* the blend level: osd_level_hi : level_lo, 8 bits */
#define OSD_FADE_STEP_MS  %(fstep)du
#define OSD_FADE_IN_STEPS  %(fin_n)du
#define OSD_FADE_OUT_STEPS %(fout_n)du
#define OSD_FADE_IN_W  { %(fin)s }
#define OSD_FADE_OUT_W { %(fout)s }
/* fade-through (svc_osd): the same weights, style.tsv xfade_in_ms / xfade_out_ms per step count */
#define OSD_XFADE_IN_STEP_MS  %(xin)du
#define OSD_XFADE_OUT_STEP_MS %(xout)du

/* fade level writes at the display enable stop (spec/osd/README.md "Fade timing") */
#define OSD_FADE_EDGE_GUARD_MS %(eguard)du /* fade_edge_guard_ms */
#define OSD_FADE_EDGE_WAIT_MS  %(ewait)du /* fade_edge_wait_ms */
#define OSD_FADE_SEEK_MAX_MS   %(eseek)du /* fade_seek_max_ms */
#define OSD_FADE_FREERUN_US    %(efree)du /* fade_freerun_us */
#define OSD_FADE_PREDICT_MS   %(xpred)du /* fade_predict_ms */

#endif /* SILMA_IP_OSD_OSD_TABLES_H */
''' % dict(wb=WORD_BYTES, voff=drv['global_voff'], hoff=drv['global_hoff'], wvoff=drv['win_voff'],
           whoff=drv['win_hoff'], wait=drv['engine_wait_ms'], whoff_rot=drv['win_hoff_rot'],
           turn_ms=drv['font_turn_poll_ms'], turns=drv['font_turn_polls'], orient=orient, entry=entry,
           level=level[0], level_low=level[1],
           lmax=BLEND_LEVEL_MAX, fstep=fade[0], fin_n=len(fade[1]), fout_n=len(fade[2]), fin=', '.join('%du' % v for v in fade[1]),
           fout=', '.join('%du' % v for v in fade[2]), xin=xfade[0], xout=xfade[1], eguard=drv['fade_edge_guard_ms'],
           ewait=drv['fade_edge_wait_ms'], eseek=drv['fade_seek_max_ms'], efree=drv['fade_freerun_us'],
           xpred=drv['fade_predict_ms'],
           card_rel=card_rel, card_dbg=card_dbg)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default=os.path.join(ROOT, 'ip', 'osd'))
    ap.add_argument('--board', default=BOARD_MK, help='board description (board.mk) with OSD_ORIENT')
    ap.add_argument('--check', action='store_true', help='fail if the committed file is stale')
    a = ap.parse_args()
    files = cfmt.format_generated({'osd_tables.h': gen_h(board_orient(a.board))}, 'gen_osd')
    if a.check:
        bad = [k for k, t in files.items()
               if not os.path.exists(os.path.join(a.out, k)) or cfmt.squash(open(os.path.join(a.out, k)).read()) != cfmt.squash(t)]
        if bad:
            die('stale: %s (run: make osd)' % ', '.join(bad))
        print('gen_osd: osd_tables.h: fresh')
        return
    for k, t in files.items():
        with open(os.path.join(a.out, k), 'w') as f:
            f.write(t)
    print('gen_osd: wrote %s' % ', '.join(files))


if __name__ == '__main__':
    main()
