#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_osd_page.py - wire data of the style v2 OSD pages (spec/osd/STYLE.md), for tools/gen_osd.py.

Geometry, tiles, palette and windows come from tools/osd_design.py (layout_pages of the board's panel profile and
orientation); nothing here re-derives them. This module only turns that scene into the chip's wire formats, each
packed in ONE function named after the format (spec/osd/char_cmd.tsv, row_cmd.tsv, window_fields.tsv):
  - pack_tile_2bit: a 2-bit tile into SRAM words (open fact OF-OSD-MBITPACK, see there);
  - pack_cell_2bit: a 2-bit character with its four palette entries (the shared bit 3 rule of README "Multi-bit
    glyphs"), pack_cell_blank: a blank cell (width + colour), the row command of tools/gen_osd.py with the row height;
  - pack_round_word + corner_profile: rounded windows 0 / 5 and the shared corner profile of each size;
  - zr_pack / zr_unpack: the zero-run packing of the tile bytes in flash (the firmware unpacks in the upload step).
--budget prints the flash and SRAM budget of every panel profile x orientation (info page, info + picture).
"""
import collections
import argparse
import copy
import functools
import math
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_osd as G  # noqa: E402
import osd_design as D  # noqa: E402
from style import cfmt  # noqa: E402

WORD_BYTES = G.WORD_BYTES
TILE_FILE = os.path.join(ROOT, 'spec', 'osd', 'tiles_%s_%s.txt')
GLYPH_FILE = os.path.join(ROOT, 'spec', 'osd', 'glyphs_%s_%s.txt')
LETTER_FILE = os.path.join(ROOT, 'spec', 'osd', D.LETTER_FILE)
# generated files of an input variant (osd_design.INPUTS) or of a second board (osd_design.second_stream), one tree each:
# VARIANT_DIR/<name>/ip/osd/ keeps the include paths of ip/osd/, so the Makefile of those builds puts -I VARIANT_DIR/<name>
# before -I . and names the .c files there (spec/osd/README.md "Input rows in DP builds", "Page stream of a second board")
VARIANT_DIR = os.path.join(ROOT, 'variant')
ROUND_SIZES = (8, 16, 32)          # limits.tsv rounded corner sizes; round_size field = index
ROUND_WINDOWS = (0, 5)             # README "Window corners and blending": windows 0 and 5 of the main set
# zero-run packing (host model + firmware unpacker): a control byte c; c < ZR_RUN: c + 1 literal bytes follow;
# c >= ZR_RUN: (c - ZR_RUN) + 1 zero bytes. Runs and literals 1..ZR_RUN bytes.
ZR_RUN = 0x80
BLANK_MAX = 255                    # char_cmd.tsv blank_width: 8 bits
GLYPH_MAX = 256                    # 2bit_glyph: 8 bits
BIG_CELL = (24, 36)                # limits.tsv cell (24x36 mode)
CYCLES_PER_US = 21.925             # driver.tsv header: MCU clock 87.70 MHz / 4 clocks per machine cycle
LINE_US = 3                        # driver.tsv header: each 16 B code line touched, no code cache


class PageError(ValueError):
    """a scene the wire formats cannot hold (colour sharing rule, sizes)"""


# ---------------------------------------------------------------- formats
@functools.lru_cache(maxsize=None)
def form_code(what):
    """the cell form code of char_cmd.tsv row `form` (its meaning lists 'bits = what'), e.g. '2-bit glyph' -> 2.
    Kept per name: every cell packer asks (700 000 times per stream, each a read of the table: 89 % of a stream
    build before 2026-12-17); the table is a fact of the run, as gen_osd.CHAR read at import is."""
    for r in G.L.read_table(G.CHAR_TSV):
        if r['field'] == 'form':
            m = re.search(r'([01]+) = %s' % re.escape(what), r['meaning'])
            if m:
                return int(m.group(1), 2)
    raise PageError('char_cmd.tsv: no form %r' % what)


def pack_tile_2bit(pix, tile_w, cell_h):
    """SRAM bytes of one 2-bit tile (levels 0-3, rows of tile_w). (D CRC against blank-cell
    pictures; closes OF-OSD-MBITPACK for 24 x 36): a 24 x 36 glyph is
    four 12 x 18 sub-glyphs (top-left, top-right, bottom-left, bottom-right; 18 words each); a sub-glyph is the bit
    plane of level bit 0 (9 words) then of level bit 1 (9 words); plane word k holds sub-glyph rows 2k and 2k + 1 as
    the 24-bit value V = row 2k << 12 | row 2k + 1 (leftmost pixel = most significant bit), stored byte 0 = V bits 7:0,
    byte 1 = bits 15:8, byte 2 = bits 23:16 (README hypothesis H1R). A 12 x 18 tile is one sub-glyph."""
    if len(pix) != cell_h or any(len(r) != tile_w for r in pix):
        raise PageError('tile is not %d x %d' % (tile_w, cell_h))
    qn = tile_w // SUB_W
    if tile_w % SUB_W or cell_h != qn * SUB_H or qn not in (1, 2):
        raise PageError('tile %d x %d is not made of %d x %d sub-glyphs' % (tile_w, cell_h, SUB_W, SUB_H))
    out = []
    for qy in range(qn):
        for qx in range(qn):
            for k in range(2):
                for r in range(0, SUB_H, 2):
                    v = 0
                    for row in (pix[qy * SUB_H + r], pix[qy * SUB_H + r + 1]):
                        for lev in row[qx * SUB_W:(qx + 1) * SUB_W]:
                            v = v << 1 | (lev >> k) & 1
                    out += [v & 0xFF, v >> 8 & 0xFF, v >> 16]
    return out


SUB_W, SUB_H = 12, 18  # the 2-bit sub-glyph (the 12 x 18 cell)
TURN_CHUNKS = 8         # 4 sub-glyphs x 2 planes of a 24 x 36 tile
TURN_XOR = 6            # chunk q * 2 + k turns into (3 - q) * 2 + k = chunk ^ 6


def pack_cell_2bit(glyph, cols):
    """char_cmd.tsv 2-bit character: form 10, glyph index, four palette entries (pixel levels 0-3). Entries 0 and 3
    share bit 3 (2bit_hi03), 1 and 2 share bit 3 (2bit_hi12)."""
    return list(cell_2bit(glyph, tuple(cols)))


@functools.lru_cache(maxsize=None)
def cell_2bit(glyph, cols):
    c0, c1, c2, c3 = cols
    if (c0 >> 3) != (c3 >> 3) or (c1 >> 3) != (c2 >> 3) or max(cols) > 15:
        raise PageError('2-bit colours %s break the shared bit 3 rule' % (cols,))
    if c0 == 8:                         # the chip tests only the low three bits of colour 0
        raise PageError('2-bit colours %s: entry 8 as colour 0 shows as clear' % (cols,))
    if 0 in cols[1:]:                   # only level 0 is clear in it
        raise PageError('2-bit colours %s: entry 0 at the levels 1-3 is drawn, not clear' % (cols,))
    return G.pack_fields(G.CHAR, WORD_BYTES, [
        ('form', form_code('2-bit glyph')), ('2bit_hi03', c0 >> 3), ('2bit_hi12', c1 >> 3),
        ('2bit_c3', c3 & 7), ('2bit_c0b2', c0 >> 2 & 1), ('2bit_glyph', glyph), ('2bit_c0lo', c0 & 3),
        ('2bit_c2', c2 & 7), ('2bit_c1', c1 & 7)])


def pack_cell_blank(width, colour):
    """char_cmd.tsv blank cell: form 00, blank type 0 (plain), width 1-255 pixels, colour 0-63"""
    return list(cell_blank(width, colour))


@functools.lru_cache(maxsize=None)
def cell_blank(width, colour):
    return G.pack_fields(G.CHAR, WORD_BYTES, [('form', form_code('blank cell')), ('blank_type', 0), ('blank_width', width),
                                              ('blank_col', colour)])


def corner_profile(size):
    """the shared corner profile of one size: pixels cut on corner line i (page_hash.md v2, OF-OSD-ROUND)"""
    return [D.corner_cut(size, i) for i in range(size)]


def pack_profiles():
    """corner profile register bytes: size 8 = 3-bit values two per byte, 16 = 4-bit two per byte (low nibble first),
    32 = 5-bit one per byte (README "Window corners and blending")"""
    out = []
    for size in ROUND_SIZES:
        # register value = size - 1 - cut (the kept pixels of the corner square - 1)
        # [membership probes, sizes 8 / 16 / 32] (OF-OSD-ROUND)
        v = [size - 1 - c for c in corner_profile(size)]
        if size == 32:
            out += v
        else:
            out += [v[i] | v[i + 1] << 4 for i in range(0, size, 2)]
    return out


def pack_round_word(win):
    """window_fields.tsv ext round_*: the rounded-corner control byte of window 0 or 5"""
    if not win['radius']:
        return 0
    if win['n'] not in ROUND_WINDOWS or win['radius'] not in ROUND_SIZES:
        raise PageError('window %d: rounded corners only on windows %s, sizes %s' % (win['n'], ROUND_WINDOWS,
                                                                                    ROUND_SIZES))
    if win['x1'] - win['x0'] + 1 < 2 * win['radius'] or win['y1'] - win['y0'] + 1 < 2 * win['radius']:
        # a size-32 window under 64 lines cuts lines below its corner too
        # (OF-OSD-ROUND); the width rule is the same (not tested)
        raise PageError('window %d: rounded window %d x %d under 2 x size %d' % (
            win['n'], win['x1'] - win['x0'] + 1, win['y1'] - win['y0'] + 1, win['radius']))
    c = win['corners'].split()
    b = 1 | ('tl' in c) << 6 | ('bl' in c) << 5 | ('tr' in c) << 4 | ('br' in c) << 3
    return b | ROUND_SIZES.index(win['radius']) << 1


# ---------------------------------------------------------------- zero-run packing
def zr_pack(data):
    out, i, n = [], 0, len(data)
    while i < n:
        j = i
        if data[i] == 0:
            while j < n and data[j] == 0 and j - i < ZR_RUN:
                j += 1
            out.append(ZR_RUN + j - i - 1)
        else:
            while j < n and j - i < ZR_RUN and not (data[j] == 0 and j + 1 < n and data[j + 1] == 0):
                j += 1
            out.append(j - i - 1)
            out += data[i:j]
        i = j
    return out


def zr_unpack(packed):
    """host model of the firmware unpacker (the upload step)"""
    out, i = [], 0
    while i < len(packed):
        c = packed[i]
        i += 1
        if c >= ZR_RUN:
            out += [0] * (c - ZR_RUN + 1)
        else:
            out += packed[i:i + c + 1]
            i += c + 1
    return out


def map_xor(raw):
    """map words, each XORed with the word before it (the first with 0): the cells of a row repeat their colours and
    count their tiles up, so most bytes become 0"""
    return [b ^ (raw[i - WORD_BYTES] if i >= WORD_BYTES else 0) for i, b in enumerate(raw)]


def map_words(xored):
    """host model of the player's sink SRAM_MAP: the words back from map_xor()"""
    out = []
    for i, b in enumerate(xored):
        out.append(b ^ (out[i - WORD_BYTES] if i >= WORD_BYTES else 0))
    return out


def pack_sec(sink, raw):
    """(sink, packed bytes) of a section of plain bytes as it is stored: whole SRAM words in the shorter of their two
    forms, as they are or through map_xor() for the sink SRAM_MAP"""
    return pack_bytes(sink, bytes(raw))


@functools.lru_cache(maxsize=None)
def pack_bytes(sink, raw):
    z = tuple(zr_pack(raw))
    if sink == 'sram' and len(raw) % WORD_BYTES == 0:
        x = tuple(zr_pack(map_xor(raw)))
        if len(x) < len(z):
            return 'sram_map', x
    return sink, z


# ---------------------------------------------------------------- page
def build_page(data, panel, orient, page, tiles, variant=None):
    """wire data of one page: tiles (index order), cells, row commands, windows, budget"""
    variant = variant or data['style']['default_variant']
    lay = D.layout_pages(data, panel, orient, variant, pages=(page,))
    sc = lay['scenes'][page]
    cw, ch, scale = lay['mode']
    keys = sorted(sc.keys, key=D.key_text)
    index = {k: i for i, k in enumerate(keys)}
    glyphs = [pack_tile_2bit(tiles[k], cw, ch) for k in keys]
    rowcmd, cells = [], []
    for r in sc.rows:
        rowcmd += G.pack_row_cmd(r['h'], len(r['cells']))
        for c in r['cells']:
            cells += pack_cell(c, index)
    wins = [(w['n'], G.pack_window_box(w), pack_round_word(w))
            for w in sc.windows]
    raw = sum(len(g) for g in glyphs)
    packed = sum(len(zr_pack(g)) for g in glyphs)
    map_words = len(sc.rows) + 1 + len(cells) // WORD_BYTES
    return dict(page=page, mode=lay['mode'], em=lay['em'], pos=lay['pos'][page], glyphs=glyphs, rowcmd=rowcmd,
                cells=cells, windows=wins, rows=len(sc.rows), ncells=len(cells) // WORD_BYTES, map_words=map_words,
                sram_words=map_words + raw // WORD_BYTES, flash_raw=raw, flash_zr=packed, scene=sc,
                palette=[e[0:3] for e in data['palette']])


def map_write_us(ncells):
    """L6 time of one osd_page_digits of @ncells map cells rewritten at run time (slider + number, USER
    Amendment 5): the call, each cell's code path (lookup + port bytes) and the code lines, driver.tsv digit_row_us"""
    drv = G.driver_items()
    return ((drv['digit_call_cycles'] + ncells * drv['digit_cell_cycles']) / CYCLES_PER_US +
            drv['meas_digits_lines'] * LINE_US)


def budget(data, tiles_for):
    """rows: profile, orientation, page set, mode, em, tiles, SRAM words, flash raw / zero-run bytes"""
    rows = []
    for p in data['panels']:
        for o in D.ORIENTS:
            for pages in (('menu',), ('menu', 'picture')):
                lay = D.layout_pages(data, p, o, data['style']['default_variant'], pages=pages)
                t = tiles_for(p)
                zr = sum(len(zr_pack(pack_tile_2bit(t[k], *lay['mode'][:2]))) for k in lay['keys']) if t else -1
                rows.append((p['name'], o, '+'.join(pages), '%dx%d x%d' % lay['mode'], lay['em'],
                             len(lay['keys']), lay['sram']['total'], lay['sram']['flash_bytes'], zr))
    return rows


# ---------------------------------------------------------------- code bank 2: the page programs
PAGES = D.PAGES + D.LIVE_PAGES     # pages of the one-input stream, directory index = page x 4 + orientation / 90


def stream_pages(data):
    """the pages of the data's stream in id order (osd_design.INPUTS)"""
    return data['pages'] + D.LIVE_PAGES


# sinks of a program section (the firmware player in ip/osd/osd.c takes the same codes); sram_turn = SRAM,
# each tile turned by 180 degrees while it is written (turn_packed: the 180 page needs no stored turned tile set)
SINKS = ('sram', 'winctrl', 'winctrl_b0', 'lut', 'regs', 'sram_turn', 'text', 'text_turn', 'sram_map')
DIR_HEAD = 20                      # map base, font base, origin h, origin v (16 bits each), flags, sections,
#                                    value table offset, edit table offset (16 bits each, 0 = none), place table
#                                    record offset (16 bits, place_record: STYLE.md "Position"; a preset change
#                                    writes only the position registers), digit table offset, select table offset
#                                    (16 bits each, 0 = none)
PLACE_VALS = 3                     # origin values per axis of a place record: the nine presets use 3 h x 3 v
# the tile pool lives in the code banks data['pool_banks'] (D.POOL_BANKS; both input variants end in bank 7,
# osd_design.INPUTS) (AUTO osd bank 3 / bank 4 2026-12-14, docs/banking.md "Bank 3",
# "Bank 4"): stream offsets from POOL_AT up are pool offsets + POOL_AT, the pool filled bank after bank with whole
# tiles; bank 2 (directories, programs, tables) stays below POOL_AT. Every section entry names its code bank
# (STREAM_BANK or a pool bank) and its offset inside that bank's part, so only the bank 2 part and each bank's part
# are bound to the player's 16-bit offsets, not the stream as a whole (docs/banking.md "Bank 4").
POOL_AT = D.POOL_AT
STREAM_BANK = 2                    # code bank of the stream part below POOL_AT (osd_tile_read)
PART_END = 1 << 16                 # the player's offsets inside one bank part are 16 bits
# packed sections of a program or list from this size on (map images, the row changes of the lists) go behind the tiles of a pool bank
# with room, the largest first; bank 2 keeps the rest and every table [bank 2 room, the player reads both alike]
SPILL_MIN = 8
LOW_ROOM = 2100                    # and only until so much is free below POOL_AT: bank 7 has other tenants


class Stream(list):
    """the page stream as one offset space: bank 2 bytes, filler up to POOL_AT, the tile pool; low = bytes of bank 2,
    pool = pool bytes, parts = (bank, stream offset, bytes) of each pool bank in data['pool_banks'] order; store = the
    letters and texts (TextStore), beside the stream"""
    low = 0
    pool = 0
    parts = ()
    store = None


def pool_parts(sizes, rooms, pool_banks=D.POOL_BANKS):
    """place the packed tiles (sizes = bytes of each) bank after bank in pool_banks order (D.POOL_BANKS or the
    input variant's, data['pool_banks']), a tile never split over two banks (rooms = bytes each bank holds):
    (parts, bank of each tile); parts = (bank, stream offset, bytes), a bank left empty still gets its part (0
    bytes, offset = stream end) so the player's tests stay fixed"""
    parts, banks, at, b = [], [], POOL_AT, 0
    used = [0] * len(rooms)
    for n in sizes:
        while b < len(rooms) and used[b] + n > min(rooms[b], PART_END):
            b += 1
        if b == len(rooms):
            raise PageError('tile pool: %d bytes do not fit the pool banks %s (budget.toml bankN_*, docs/banking.md)'
                            % (sum(sizes) - sum(used), '/'.join(map(str, pool_banks))))
        used[b] += n
        banks.append(pool_banks[b])
    for bank, n in zip(pool_banks, used):
        parts.append((bank, at, n))
        at += n
    return parts, banks


def sec_what(what):
    """(sink, code bank) of the byte `what` of a section entry"""
    return SINKS[what & ((1 << SEC_BANK_SHIFT) - 1)], what >> SEC_BANK_SHIFT


def stream_at(stream, bank, off):
    """stream offset of a section entry's (bank, offset inside that bank's part)"""
    return off if bank == STREAM_BANK else {b: at for b, at, _ in stream.parts}[bank] + off


def split_pool_secs(secs, banks, wpt):
    """a pool section whose tiles lie in two banks becomes one section per bank (the next starts wpt SRAM words per
    tile further on)"""
    out = []
    for sink, addr, raw in secs:
        while isinstance(raw, tuple) and raw[0] == 'pool' and banks[raw[1]] != banks[raw[2] - 1]:
            k = next(i for i in range(raw[1], raw[2]) if banks[i] != banks[raw[1]])
            out.append((sink, addr, (raw[0], raw[1], k)))
            sink, addr, raw = sink, addr + (k - raw[1]) * wpt, (raw[0], k, raw[2])
        out.append((sink, addr, raw))
    return out


def place_record(places, put):
    """the place record of one program (osd_page_move): 16-bit offset of a 9-byte preset map (byte =
    h index << 4 | v index; equal maps stored once), then PLACE_VALS origin h and PLACE_VALS origin v values (16 bits)"""
    hs, vs = sorted({h for h, _ in places}), sorted({v for _, v in places})
    if len(hs) > PLACE_VALS or len(vs) > PLACE_VALS:
        raise PageError('place table: more than %d origin values on one axis' % PLACE_VALS)
    hs += [hs[-1]] * (PLACE_VALS - len(hs))
    vs += [vs[-1]] * (PLACE_VALS - len(vs))
    m = put([hs.index(h) << 4 | vs.index(v) for h, v in places])[0]
    return put([m >> 8, m & 0xFF] + [b for x in hs + vs for b in (x >> 8, x & 0xFF)])[0]
# value table (osd_page_value of ip/osd/osd.c): a count byte, then one record per range item: menu row number
# (title = 0, spec/osd/menu.tsv order), first value, step, last value index, cell count, index of the menu value, stream
# offset of the cells' SRAM words (16 bits each) and of the cells of every value (count x cells x one SRAM word)
# record fields (name, bytes; 16-bit values high byte first): the offsets are emitted as OSD_PG_VAL_AT_* for the player
# A number item's record is DRAWN (track > 0, silma-osdnum 2026-12-16: 101 values of a 1 % item do not fit the
# stream): words = its track cells, then its digit cells (one SRAM word each, logical order); data = its glyph words
# (GLYPH_DIGITS digit codes, then the cell word of every osd_design.SLIDER_TILES tile), and the player composes the
# cells of a value from them (compose_cells, the model of ip/osd osd_value_cells); bar = its bar record (BAR_FIELDS):
# the fill between the track's ends is a window over the characters. span = max - min (the fill position). An index
# record (track 0: enum rows, hidden rows) keeps a cells block per value and has no bar (0).
# role: which colours its glyph cells have on the page with no row selected (ROLES; ROLE_TWO: two of them); the player
# gives them the colours of the look the row shows (LOOKS). A cell is stored as one byte (cell_codes): the glyph
# number, CELL_BLANK = a clear blank of the tile width
VALUE_FIELDS = (('row', 1), ('first', 1), ('step', 1), ('last', 1), ('cells', 1), ('menu', 1), ('words', 2),
                ('data', 2), ('track', 1), ('span', 1), ('role', 1), ('bar', 2))
# the glyph cells of a menu row by their colours on the page with no row selected, and those colours in every look:
# a row not selected, the selected row (over the pill), and the other rows while one row is changed (STYLE.md
# "States"; osd_design.item_roles)
ROLES = ('label', 'value', 'slider')
LOOKS = (('list', ('label', 'value', 'slider')), ('selected', ('sel', 'sel', 'slider_sel')),
         ('other', ('value', 'value', 'slider')))
ROLE_TWO = len(ROLES)              # the cells of the record are labels, with CELL_VALUE values
CELL_VALUE = 0x80
CELL_BLANK = 0xFF
GLYPH_DIGITS = 11                  # digit codes 0..9, then GLYPH_BLANK (a clear blank of one cell)
GLYPH_BLANK = 10
# bar record of a drawn record (osd_design.slider_windows; ip/osd/osd_bar.c): window number; axis (BAR_VERTICAL: the
# fill end moves along y, BAR_DOWN: towards smaller coordinates, the turned pages); cap = pixels of a round end, half =
# half the handle's width; base = the window coordinate of the track's pixel 0, width = its pixels, c0 / c1 and h0 / h1
# = first and end coordinate of the bar and of the handle across the track; k0 / k1 = c0 / c1 on the row's compact card
# (compact_fold moves it in the plane; c0 / c1 again without a card); colours of the bar with its row not
# selected and selected, and of the handle
BAR_FIELDS = (('win', 1), ('axis', 1), ('cap', 1), ('half', 1), ('base', 2), ('width', 2), ('c0', 2), ('c1', 2),
              ('h0', 2), ('h1', 2), ('k0', 2), ('k1', 2), ('col', 1), ('selcol', 1), ('hcol', 1))
BAR_VERTICAL, BAR_DOWN = 1, 2
BAR_MAX = len(D.BAR_WINDOWS)
VALUE_MENU = 0xFF                  # player marker (OSD_PG_VAL_MENU): the shown value is the menu value; > any index
VALUE_WORD_BYTES = 2               # an SRAM word address in the words block, high byte first
# section entry: sink, code bank of its bytes (STREAM_BANK or a pool bank), target address, offset inside that bank's
# part, length (16 bits high byte first): OSD_PG_SEC_AT_*
# what = the number of its sink (SINKS) + its code bank << SEC_BANK_SHIFT.
SEC_FIELDS = (('what', 1), ('addr', 2), ('off', 2), ('len', 2))
SEC_BANK_SHIFT = 4
# edit table (osd_page_edit of ip/osd/osd.c): a count byte, then one record per state the page can enter: the
# change state of any of its rows (row EDIT_ANY: the hint line, edit_page), the card of one picture row (row |
# COMPACT_ROW), the short card (the hidden row's number): stream offset of the section list that enters the state and of
# the one that leaves it. A section list = a count byte + that many section entries (SEC_FIELDS), played like a program.
# The player owns the looks of the rows, the pill, the value cells, the bars and the handle (ip/osd/osd.c rows_draw).
# pon / poff: stream offset of the place record the program uses once the `on` / `off` list played, 0 = the one it
# has (the short card of a hidden row moves by its own height, card_short; osd_page_move reads it). walk: the map rows
# the 90 / 270 remap walks while the state is on (0x3A3E, osd_orientation), 0 = every row (compact_cut)
EDIT_FIELDS = (('row', 1), ('on', 2), ('off', 2), ('pon', 2), ('poff', 2), ('walk', 1))
EDIT_ANY = 0x7F                    # above every menu row (card_compact), without COMPACT_ROW
# select table (BL-185 item 3: the menu cursor on every row): SELECT_HEAD bytes (the menu row the program
# builds selected, SELECT_NONE = none; count of records; how many of them, the first ones, the menu can select), then
# one record per row with a label: menu row, stream offset and count of its runs, the two corners of the pill on it as
# the window record holds them (0: a row the menu cannot select). A run (RUN_FIELDS) = glyph cells of the row outside
# the value records in SRAM words that follow each other, all of one role: a look writes their two colour bytes, the
# glyph numbers stay (OSD_PORT_WOPT.bytesel)
SELECT_FIELDS = (('row', 1), ('nruns', 1), ('runs', 2), ('pill', 6))
SELECT_HEAD = 3
SELECT_NONE = 0xFF
RUN_FIELDS = (('word', 2), ('count', 1), ('role', 1))
# digit table (live refresh of svc_osd, STYLE.md "Info values"): a count byte, then one record per live row:
# menu row number, cell count (the row's digit runs back to back, menu.tsv digits column order), stream offset of
# the cells' SRAM words (16 bits each, run order; reversed in the map at 180 but listed per cell, so the player
# needs no turn), of the cell (one byte, cell_codes) of each digit code and the code count (osd_design span_codes: lib/info_calc 0-9,
# blank, dash, the same with a dot from DIGIT_DOT, the row's text strip cells from DIGIT_STRIP)
DIGIT_FIELDS = (('row', 1), ('cells', 1), ('words', 2), ('codes', 2), ('ncodes', 1))
DIGIT_ROLE = 1                     # ROLES: live digits and strips are values
DIGIT_CODES = 12                   # info_digits codes 0..9, INFO_DIGIT_BLANK 10, INFO_DIGIT_DASH 11
READ_BYTES = 32                    # packed bytes the player reads from bank 2 per call (its XDATA buffer)


def field_at(fields):
    """{name: byte offset} of a record layout"""
    at, out = 0, {}
    for name, n in fields:
        out[name] = at
        at += n
    return out


def put_fields(fields, **v):
    """the bytes of one record, every field given, 16-bit fields high byte first"""
    out = []
    for name, n in fields:
        x = v[name]
        if isinstance(x, (list, tuple)):  # bytes as they are
            if len(x) != n:
                raise PageError('field %s of %d bytes, not %d' % (name, len(x), n))
            out += x
            continue
        if not 0 <= x < 1 << 8 * n:
            raise PageError('field %s = %d does not fit %d bytes' % (name, x, n))
        out += [x >> 8, x & 0xFF] if n == 2 else [x]
    return out


SEC_BYTES = sum(n for _, n in SEC_FIELDS)
SEC_ROWS = 2        # the section of a page program with the row commands (page_program: palette, corners, SRAM image)
VALUE_REC = sum(n for _, n in VALUE_FIELDS)
DIGIT_REC = sum(n for _, n in DIGIT_FIELDS)
EDIT_REC = sum(n for _, n in EDIT_FIELDS)
SELECT_REC = sum(n for _, n in SELECT_FIELDS)
RUN_REC = sum(n for _, n in RUN_FIELDS)
BAR_REC = sum(n for _, n in BAR_FIELDS)
FLAG_BIG, FLAG_DOUBLE = 0x01, 0x02
FLAG_LINE_SHIFT = 2                # program flags above it: the page's bottom line set (line_table), 0 = none
FLAG_LINES = 0xFF >> FLAG_LINE_SHIFT


def board_profile(data):
    """panel profile of the panel the image is for: the row of its size (osd_design.drawn_profile) when its tiles are committed,
    else one worked out from the panel's file (osd_design.made_profile), whose pages are made of LETTER_FILE"""
    size = G.L.load_panel(G.PANEL)
    if 'profile' not in data:
        data['profile'] = D.drawn_profile(data['panels'], *size) or D.made_profile(data, G.TARGET.panel, *size)
    return data['profile']


class LetterTiles:
    """the tiles of a panel without a tile file: put together from the letters of osd_design.LETTER_FILE as
    osd_mockup.TileSource draws them (tests/host/test_gen_osd_page.py: the same pixels as the committed tiles), so a build
    needs no FreeType. layout(lay) -> the mapping {tile key: rows of levels} of one page set"""

    def __init__(self, data, ems):
        self.metrics, self.glyphs = data['metrics'], D.read_letters(LETTER_FILE, set(ems))

    def layout(self, lay):
        return _LayoutTiles(self, lay)


class _LayoutTiles:
    def __init__(self, src, lay):
        self.src, self.ctx, self.chars = src, lay['ctx'], lay['chars']

    def draw(self, text, em, off):
        """one cell with the letters of @text from pixel @off"""
        c, m = self.ctx, self.src.metrics
        letters, pen = [], 0
        for ch in text:
            if (em, ch) in self.src.glyphs:
                letters.append((ch, D.rnd(pen * em / m['upm']) + self.src.glyphs[(em, ch)][0] + off))
            pen += m['glyphs'][ord(ch)][0]
        return text_tile(self.src.glyphs, (c['tile_w'], c['cell_h']), letters, em,
                         D.baseline_row(c['cell_h'], em, m, self.chars), 0)

    def __getitem__(self, key):
        c, m, kind = self.ctx, self.src.metrics, key[0]
        if kind == D.EMPTY_TILE:
            return [[0] * c['tile_w'] for _ in range(c['cell_h'])]
        if kind == D.LINE_TILE:
            return D.line_tile(m, self.src.glyphs, (c['tile_w'], c['cell_h']), key)
        if kind in 'kpi':
            return {'k': D.slider_tile, 'p': D.place_tile}[kind](c, key)
        if kind == 'd':
            text, em = key[1:]
            g, k = [m['glyphs'][ord(ch)] for ch in text], em / m['upm']
            if len(text) == 1:
                return self.draw(text, em, (c['tile_w'] - D.rnd(g[0][0] * k)) // 2)
            # a digit and its dot in one cell: the digit's ink from column 0, the dot's to the last but one
            a, b = self.draw(text[0], em, -D.rnd(g[0][1] * k)), self.draw(text[1], em, c['tile_w'] - 1 - D.rnd(g[1][2] * k))
            return [[max(x, y) for x, y in zip(p, q)] for p, q in zip(a, b)]
        _, text, em, align, i = key
        base = D.baseline_row(c['cell_h'], em, m, self.chars)
        return text_tile(self.src.glyphs, (c['tile_w'], c['cell_h']), text_at(m, self.src.glyphs, c['tile_w'], (text, em, align)),
                         em, base, i)


class NamedTiles:
    """the tiles of a tile file, and those of the panel's name from the letters when the file has another name"""

    def __init__(self, tiles, more):
        self.tiles, self.more = tiles, more

    def layout(self, lay):
        mine, letters = self.tiles, self.more.layout(lay)

        class Both(dict):
            def __missing__(self, key):
                named = key[0] == 's' and key[1] == D.SHOWN_PANEL and key not in mine
                self[key] = letters[key] if named else mine[key]
                return self[key]
        return Both()


def of_letters(data, panel):
    """the tiles of the pages are put together from LETTER_FILE: those of a panel without a tile file, and those of the images with
    the analog input, whose streams the build makes (osd_design.VGA_INPUTS)"""
    return bool(panel.get('made')) or data['inputs'] in D.VGA_INPUTS


def tile_source(data, panel):
    """(tiles, letters) of the panel's pages: the committed files of its profile, or LETTER_FILE (of_letters)"""
    if of_letters(data, panel):
        ems = D.panel_sizes(data, panel)
        src = LetterTiles(data, ems)
        return src, src.glyphs
    out = []
    for path, read in ((TILE_FILE, D.read_tile_file), (GLYPH_FILE, D.read_glyph_file)):
        f = path % (panel['name'], data['style']['default_variant'])
        if not os.path.exists(f):
            G.die('no file %s for the panel (tools/osd_mockup.py)' % f)
        out.append(read(f))
    tiles, glyphs = out
    # the tile files hold the name of one panel; the name of another panel of this size (the row Panel) comes from LETTER_FILE
    more = LetterTiles(data, D.panel_sizes(data, panel))
    glyphs.update({k: v for k, v in more.glyphs.items() if k[1] in D.SHOWN_PANEL and k not in glyphs})
    return NamedTiles(tiles, more), glyphs


def spec_number(path, key, col=1):
    """the value column of a key row of a spec TSV (first column = key)"""
    for line in open(path):
        f = line.rstrip('\n').split('\t')
        if f[0] == key:
            return int(f[col], 0)
    G.die('%s: no row %s' % (path, key))


def reg_addr(name, must=True):
    """address of a register by its Silma name (spec/chip/<chip>/regs.tsv column name); without @must None for a name the
    chip's table does not have"""
    for line in open(os.path.join(ROOT, 'spec', 'chip', G.CHIP, 'regs.tsv')):
        f = line.split('\t')
        if len(f) > 4 and f[4] == name:
            return int(f[2], 16)
    if must:
        G.die('regs.tsv: no register %s' % name)
    return None


def round_word_addr(n):
    """window_fields.tsv round_word: the window-control word of window n's rounded-corner byte"""
    for r in G.L.read_table(os.path.join(ROOT, 'spec', 'osd', 'window_fields.tsv')):
        if r['field'] == 'round_word':
            m = re.search(r'window %d = (0x[0-9A-Fa-f]+)' % n, r['meaning'])
            if m:
                return int(m.group(1), 16)
    raise PageError('window_fields.tsv: no round word of window %d' % n)


REGS_FIRST = 'OSD_ROUND_PROF8'   # first register of the register sink window (OSD_PG_REGS_FIRST)


def regs_window():
    """(first register, bytes) of the register sink: the corner profiles OSD_ROUND_PROF8 .. PROF32 back to back; the
    player refuses any other register (OSD_PG_REGS_FIRST / OSD_PG_REGS_BYTES). The table of a second chip has only the names
    its code uses, the first one here: the other two are compared where the table has them, the first chip's always"""
    first, n = reg_addr(REGS_FIRST), len(pack_profiles())
    must = D.second_stream(D.load_keys(ROOT)) is None
    p16, p32 = reg_addr('OSD_ROUND_PROF16', must), reg_addr('OSD_ROUND_PROF32', must)
    # size 8: two corner lines a byte; size 32: one, up to the end of the run
    if p16 not in (None, first + ROUND_SIZES[0] // 2) or p32 not in (None, first + n - ROUND_SIZES[-1]):
        raise PageError('corner profiles are not one register run of %d bytes from 0x%04X' % (n, first))
    return first, n


def turn_180(levels):
    return [row[::-1] for row in levels[::-1]]


def bit_rev_table():
    """256 bytes: entry b = b with its bit order reversed (the firmware's table, code bank 2)"""
    return [int('{:08b}'.format(b)[::-1], 2) for b in range(256)]


def turn_packed(tile, table=None):
    """host model of the firmware's 180 turn of one packed tile (osd_tile_turn): in the pack_tile_2bit order a 180
    turn moves the plane chunk (sub-glyph q, plane k) to (3 - q, k) with its bytes in reverse order, each byte
    bit-reversed (the chunk's bit string reversed). Chunk c pairs with c ^ TURN_XOR. Equals
    pack_tile_2bit(turn_180(levels)) for a 24 x 36 tile."""
    table = table or bit_rev_table()
    cb = len(tile) // TURN_CHUNKS
    out = list(tile)
    for c in range(TURN_CHUNKS):
        d = c ^ TURN_XOR
        out[d * cb:(d + 1) * cb] = [table[b] for b in reversed(tile[c * cb:(c + 1) * cb])]
    return out


row_split, joined, map_rows = D.row_split, D.joined, D.map_rows


def sram_rows(scene, orient, cell_h, row_max):
    """rows of the SRAM page (height, cells) for one orientation (page_hash.md v2 'Generator rules'):
    0: the scene rows, a row taller than the cell split into a cell-high row + a row of its blanks below (a cell
    in a taller row draws a gap at mid height). 90 / 270 the same rows but a gap row joined to
    the rest above it (joined), and the chip's map remap walks the map as a GRID: every row holds the same count of one-cell words, word c
    of each row is the panel band c, a row is a panel column as wide as its height. So each row becomes
    ceil(card width / tile width) words: a tile in the column its left edge is nearest to (snapped to the tile
    lattice of the card's left edge, at most half a tile off), every other column a blank of one tile width in the
    colour under the column's middle (a full-cell clear blank draws nothing, a coloured one paints its band,
 R4); clear spacer rows of that width pad the card's bottom. 180 (software turn): rows and cells reversed, tiles turned, a clear blank in front so each row
    ends at the card's left edge, a row taller than the cell split into a clear row above + a cell-high row, the
    bottom card padding as spacer rows on top."""
    W, H = scene.w, scene.h
    tw = scene.ctx['tile_w']

    def blanks(width, col=0):
        return D.gap_blanks(width, col)

    def spacer(h):
        out = []
        while h > 0:
            out.append((min(h, row_max), blanks(W)))
            h -= row_max
        return out

    def width(cells):
        return sum(c[1] if c[0] == 'b' else tw for c in cells)

    def split(r):
        # heights of the cell-high row and the row below it: compact_fold gives its own
        return r.get('fold') or (cell_h, r['h'] - cell_h)

    def rest(cells):
        # the cells of the rest of a row taller than the cell
        out = [c if c[0] == 'b' else ('b', tw, 0) for c in cells]
        return out if any(c[2] for c in out) else [('b', D.BLANK_MIN, 0)]

    rows, prev = [], None
    for r in scene.rows:
        cells = list(r['cells'])
        if orient == 180:
            cells = [c if c[0] == 'b' else ('t', ('turned', c[1]), c[2]) for c in cells[::-1]]
            cells = blanks(W - width(cells)) + cells
            if row_split(r, cell_h):
                top = rest(cells)
                rows.append([(split(r)[1], top), (split(r)[0], cells)])
            else:
                rows.append([(r['h'], cells)])
        else:
            if r['h'] < cell_h and any(c[0] == 't' for c in cells):
                raise PageError('row of %d lines holds a tile of %d' % (r['h'], cell_h))
            if row_split(r, cell_h):
                # a 24 x 36 cell in a taller row draws its bottom sub-glyphs from line h / 2, the lines between
                # in the level-0 colour: the cells get a cell-high row, the rest
                # of the scene row is a row below: one clear blank when the row's blanks are all clear (a clear blank
                # draws nothing), else its blanks with the tiles as clear blanks
                low = rest(cells)
                rows.append([(split(r)[0], cells), (split(r)[1], low)])
            elif orient in (90, 270) and joined(prev, r, cell_h):
                h, low = rows[-1][1]
                if h + r['h'] > row_max or any(c[2] for c in low + cells):
                    raise PageError('a gap row of %d lines does not join the rest of the row above it' % r['h'])
                rows[-1][1] = (h + r['h'], low)
            else:
                rows.append([(r['h'], cells)])
        prev = r
    like = sram_rows(scene.like, orient, cell_h, row_max) if hasattr(scene, 'like') and orient in (0, 180) else None
    if orient == 180:
        flat = spacer(H - scene.y) + [x for part in rows[::-1] for x in part]
        return flat if like is None else words_stay(flat[::-1], like[::-1])[::-1]
    flat = [x for part in rows for x in part]
    if like is not None:
        return words_stay(flat, like)
    if orient in (90, 270):
        flat += spacer(H - scene.y)
        if len(flat) > REMAP_ROWS_MAX:
            raise PageError('%d map rows: the remap row total (0x3A3E, 8 bits) holds %d' % (len(flat), REMAP_ROWS_MAX))
        if min(h for h, _cells in flat[:getattr(scene, 'walk', 0) or len(flat)]) < REMAP_ROW_MIN:
            raise PageError('a map row below %d lines under the 90 / 270 remap: no character draws' % REMAP_ROW_MIN)
        return [(h, grid_cells(cells, W, tw)) for h, cells in flat]
    return flat


def words_stay(rows, like):
    """the map rows @rows of a compact card, from the item on, with the words of the page @like below its bottom line: the row
    that took the line has more words than on the page, and the hidden rows right behind it give them up. So the words of the
    other rows are the same on every card and stored once (card_compact). A row that draws nothing may have any count of blanks"""
    def is_line(cells):
        return any(c[0] == 't' and (c[1][1] if c[1][0] == 'turned' else c[1])[0] == D.LINE_TILE for c in cells)
    if len(rows) != len(like):
        raise PageError('a compact card of %d map rows, the page has %d' % (len(rows), len(like)))
    at = next(i for i, (_h, cells) in enumerate(rows) if is_line(cells))
    more = len(rows[at][1]) - len(like[at][1])
    out = list(rows)
    for i in range(at + 1, len(rows)):
        (h, cells), n = rows[i], len(like[i][1])
        want = max(1, n - more)
        if len(cells) != want:
            if any(c[0] != 'b' or c[2] for c in cells):
                raise PageError('a row behind the bottom line of a compact card draws something')
            out[i] = h, [('b', D.BLANK_MIN, 0)] * want
        more += want - n
    if more:
        raise PageError('the bottom line of a compact card has %d words too many' % more)
    return out


# the row total of the 90 / 270 remap is one 8-bit register (spec/chip/<chip>/regs.tsv P3A.3E.remap_rows)
REMAP_ROWS_MAX = 0xFF
REMAP_ROW_MIN = D.REMAP_ROW_MIN


def grid_cells(cells, W, tw):
    """one map row of the 90 / 270 grid (sram_rows): ceil(W / tw) one-cell words; a tile goes to the column its left
    edge is nearest to (and after the previous tile's), a column without a tile is a blank of width tw in the colour
    of the scene blank under its middle (clear when none). No all-zero word: under the remap a zero word, in any row,
    moves or drops the words around it [R7, R8, R10]"""
    ncol = -(-W // tw)
    out, spans, x, last = [None] * ncol, [], 0, -1
    for c in cells:
        if c[0] == 'b':
            spans.append((x, x + c[1], c[2]))
            x += c[1]
            continue
        col = max((x + tw // 2) // tw, last + 1)
        if col >= ncol:
            raise PageError('90 / 270 grid: a tile at x %d falls outside the %d columns' % (x, ncol))
        out[col], last = c, col
        x += tw
    for k in range(ncol):
        if out[k] is None:
            mid = k * tw + tw // 2
            out[k] = ('b', tw, next((col for a, b, col in spans if a <= mid < b), 0))
    return out


def placed_scene(data, sc, orient):
    """scene @sc as the chip draws it at @orient (viewer frame). 0 / 180: the scene itself. 90 / 270: the remap draws a
    grid (sram_rows), so each tile stands in its grid column, up to half a tile from the design's x, a slider bar goes
    with its track (turn_window), and the plane is as wide as the grid. The host preview and the page hash show this
    picture (spec/osd/page_hash.md v2 "Orientation")"""
    if orient not in (90, 270):
        return sc
    tw, y, out = sc.ctx['tile_w'], 0, copy.copy(sc)
    out.w, out.rows, out.windows = -(-sc.w // tw) * tw, [], []
    for h, cells in sram_rows(sc, orient, sc.ctx['cell_h'], data['limits']['max_row_height']):
        out.rows.append(dict(y=y, h=h, cells=cells))
        y += h
    for w in sc.windows:
        dx = bar_shift(w, tw)
        out.windows.append(dict(w, x0=w['x0'] + dx, x1=w['x1'] + dx))
    return out


def panel_image(data, sc, tiles, orient):
    """page picture in the panel frame as the chip draws it (placed_scene)"""
    return D.panel_image(placed_scene(data, sc, orient), tiles, orient)


def bar_shift(win, tw):
    """pixels a slider bar moves at 90 / 270 with its track cells, which snap to the tile lattice (grid_cells)"""
    return (win['bar'] + tw // 2) // tw * tw - win['bar'] if 'bar' in win else 0


def turn_window(win, orient, W, H, tw=None):
    """viewer box -> panel box of the chip (windows are not turned by the auto rotation, page_hash.md v2). tw (the
    tile width): at 90 the remap's CCW bands stack from the panel top over ceil(W / tw) tile widths, so the viewer
    width is that lattice width there [R5]"""
    if tw and orient == 90:
        W = -(-W // tw) * tw
    x0, y0, x1, y1 = win['x0'], win['y0'], win['x1'], win['y1']
    if tw and orient in (90, 270):
        x0, x1 = x0 + bar_shift(win, tw), x1 + bar_shift(win, tw)
    corners = win['corners'].split()
    move = {90: dict(tl='bl', tr='tl', br='tr', bl='br'), 270: dict(tl='tr', tr='br', br='bl', bl='tl'),
            180: dict(tl='br', tr='bl', br='tl', bl='tr')}.get(orient)
    if orient == 90:
        x0, y0, x1, y1 = y0, W - 1 - x1, y1, W - 1 - x0
    elif orient == 270:
        x0, y0, x1, y1 = H - 1 - y1, x0, H - 1 - y0, x1
    elif orient == 180:
        x0, y0, x1, y1 = W - 1 - x1, H - 1 - y1, W - 1 - x0, H - 1 - y0
    if move:
        corners = [move[c] for c in corners]
    return dict(win, x0=x0, y0=y0, x1=x1, y1=y1, corners=' '.join(corners))


def window_words(win, orient, sc):
    """the 12 bytes of window record @win of scene @sc on the panel. A window that is off and a bar without a box
    (osd_design.slider_windows `empty`): all zero, for the chip draws an empty box that is on"""
    if win.get('off') or win.get('empty'):
        return [0] * (G.WINDOW_WORDS * WORD_BYTES)
    return G.pack_window_box(turn_window(win, orient, sc.w, sc.h, sc.ctx['tile_w']))


def fixed_windows(sc):
    """the windows the section lists may change: all but the bars and the handle, which the player draws"""
    return [w for w in sc.windows if not w.get('over')]


def bar_record(sc, label, orient):
    """BAR_FIELDS values of the slider of row @label: the linear map of a track pixel to its window coordinate, taken
    from the turned box of the first and the last pixel; proven for every value by value_rows() (bar_words)"""
    meta, ctx = sc.live[label]['meta'], sc.ctx
    assert meta['slider_ramp'] == ctx['ramps'][LOOKS[0][1][2]], 'bar %s: a row that shows selected' % label
    width, t, (hw, hh) = meta['n'] * ctx['tile_w'], ctx['track'][1], ctx['handle']

    def box(a, b, y0, y1):
        return turn_window(dict(x0=meta['x'] + a, x1=meta['x'] + b - 1, y0=y0, y1=y1 - 1, corners='', bar=meta['x']),
                           orient, sc.w, sc.h, ctx['tile_w'])

    whole, first = box(0, width, meta['y'], meta['y'] + t), box(0, 1, meta['y'], meta['y'] + t)
    mid = meta['y'] + t // 2
    hand = box(0, width, mid - hh // 2, mid + hh // 2)
    vert = orient in (90, 270)
    lo, hi, c0, c1 = ('y0', 'y1', 'x0', 'x1') if vert else ('x0', 'x1', 'y0', 'y1')
    down = first[lo] != whole[lo]
    assert width > 2 * (t // 2), 'bar %s: no track between its round ends (osd_bar.c fill_on)' % label
    return dict(win=meta['win'], axis=(BAR_VERTICAL if vert else 0) | (BAR_DOWN if down else 0), cap=t // 2,
                half=hw // 2, base=whole[hi] + 1 if down else whole[lo], width=width, c0=whole[c0], c1=whole[c1] + 1,
                h0=hand[c0], h1=hand[c1] + 1, k0=whole[c0], k1=whole[c1] + 1, col=meta['slider_ramp'][2],
                selcol=ctx['ramps'][LOOKS[1][1][2]][2], hcol=meta['slider_ramp'][3])


def bar_words(bar, px, colour, handle=False):
    """window record of the bar (or its handle) at @px filled pixels, the player's rule (ip/osd/osd_bar.c)"""
    if handle:
        a, b = D.handle_box(px, bar['width'], 2 * bar['half'])
        c0, c1 = bar['h0'], bar['h1']
    else:
        a, b = D.bar_box(px, bar['width'], bar['cap'])
        c0, c1 = bar['c0'], bar['c1']
    if a == b:
        return [0] * (G.WINDOW_WORDS * WORD_BYTES)
    lo, hi = (bar['base'] - b, bar['base'] - a) if bar['axis'] & BAR_DOWN else (bar['base'] + a, bar['base'] + b)
    return G.pack_window_record(*((c0, lo, c1, hi) if bar['axis'] & BAR_VERTICAL else (lo, c0, hi, c1)), colour)


def page_layout(data, panel, orient, page, pages=None, edit=False, select=None):
    """one page of its page set laid out together (one cell mode and text size for every page of the set, as
    tools/osd_design.py lays out the set and pins its hashes; osd_design.page_set); edit: the selected row in
    value-edit state; select: {page: item label or None} = the selection moved (osd_design.select_menu)"""
    lay = D.layout_pages(data, panel, orient, data['style']['default_variant'], pages=pages or D.page_set(data, page),
                         edit=edit, select=select)
    return lay, line_off(lay['scenes'][page])


def line_with(sc, cells):
    """the scene @sc with the tile cells of its bottom line replaced by @cells (rows copied, rest shared)"""
    cur = copy.copy(sc)
    cur.rows = [dict(r, cells=list(r['cells'])) for r in sc.rows]
    at = [(r['cells'], i) for r in cur.rows for i, c in enumerate(r['cells']) if c[0] == 't' and c[1][0] == D.LINE_TILE]
    if len(at) != len(cells):
        raise PageError('%d cells for a bottom line of %d' % (len(cells), len(at)))
    for (row, i), c in zip(at, cells):
        row[i] = c
    cur.hint_keys = {c[1] for c in cells}
    cur.keys = {k for k in sc.keys if k[0] != D.LINE_TILE} | cur.hint_keys
    return cur


def line_off(sc):
    """the page as it is built: its bottom line is not there yet, the cells draw nothing. The player puts the text into their glyph
    slots once the viewer rests on a row and gives them their colours then (ip/osd/osd_line.c)"""
    return line_with(sc, D.line_cells(sc.ctx, sc.line, None)) if sc.line else sc


def line_on(sc, label, change=False, choice=0):
    """the scene of line_off() with the bottom line of row @label (osd_design.line_cells)"""
    return line_with(sc, D.line_cells(sc.ctx, sc.line, label, change, choice))


def line_word(rows, base):
    """the SRAM word of the first cell of the bottom line in the map rows @rows, whose words start at @base, and its cells: the
    player writes their colours in one go, so they are side by side"""
    cells = [c for _h, row in rows for c in row]
    at = [i for i, c in enumerate(cells) if c[0] == 't' and (c[1][1] if c[1][0] == 'turned' else c[1])[0] == D.LINE_TILE]
    if at != list(range(at[0], at[0] + len(at))):
        raise PageError('the cells of a bottom line are not side by side')
    return base + at[0], len(at)


def page_program(data, panel, orient, page, font):
    """one orientation of one page: SRAM image (rows | end word | map), font runs of the tile pool (turned at 180 by
    the player), window records, rounded-corner bytes, corner profiles, palette; bases, origin, flags.
    font = (glyph index of each key, [(first glyph, pool first, pool end)]) of the page's set (program_stream)."""
    lay, sc = page_layout(data, panel, orient, page)
    cw, ch, scale = lay['mode']
    rows = sram_rows(sc, orient, ch, data['limits']['max_row_height'])
    turned = orient == 180
    gidx, runs, _pidx = font
    index = GlyphIndex({(('turned', k) if turned else k): i for k, i in gidx.items()})
    nglyphs = max([*gidx.values(), sc.line.n - 1 if sc.line else 0]) + 1
    if nglyphs > GLYPH_MAX:
        raise PageError('%d tiles: more than one glyph bank' % nglyphs)
    image, map_base = sram_image(rows, index)
    # every record is made from the page with no row selected: the player gives a row its look (LOOKS)
    plain = plain_page(data, panel, page, lay, sc, orient)
    pim = sram_image(sram_rows(plain, orient, ch, data['limits']['max_row_height']), index)[0]
    vals = value_rows(data, page, plain, orient, ch, index, pim)
    digs = digit_rows(data, page, plain, orient, ch, index, pim)
    hides = hide_rows(data, page, plain, orient, ch, index, pim)
    load = load_row(data, page, sc, font, (G.SRAM_WORDS - lay['sram']['headroom'] - len(image) // WORD_BYTES) //
                    lay['sram']['words_per_tile'])
    enums = enum_rows(data, page, plain, orient, ch, index, pim, load=load) + label_records(data, page, plain, orient,
                                                                                            ch, index, pim)
    glyph_base = len(image) // WORD_BYTES
    wpt = len(pack_tile_2bit([[0] * cw] * ch, cw, ch)) // WORD_BYTES
    sel_built, sels = select_rows(data, panel, page, lay, sc, plain, pim, orient, index, vals + enums)
    edits = edit_page(data, panel, page, lay, plain, pim, orient, vals + enums, sels, index)
    places = [lay['places'][page][p] for p in D.PLACES]
    cards = card_edit(data, page, lay, sc, orient, places, ch, index, image)
    edits += cards
    edits += card_compact(data, page, lay, plain, pim, orient, image, index, places, vals + enums, font, glyph_base, wpt)
    if load:
        load['lists'] = load_lists(load, font, glyph_base, wpt, 'sram_turn' if turned else 'sram')
    if orient in (90, 270):
        # the value-edit lists and the compact cards play with the font library turned back upright (svc_osd: turn
        # back, the list, the turn again; spec/osd/README.md "Rotation"); the remap walks the row total that
        # osd_orientation writes from the program's map base, so a list may change a row command's height only
        for e in edits:
            for key in ('on', 'off'):
                for sec in e[key]:
                    if sec[0] == 'sram' and sec[1] < map_base and not isinstance(sec[2], tuple) and \
                            row_counts(sec[2][:(map_base - sec[1]) * WORD_BYTES]) != \
                            row_counts(image[sec[1] * WORD_BYTES:map_base * WORD_BYTES][:len(sec[2])]):
                        raise PageError('%s at %d: a state list changes more than row heights' % (page, orient))
    if glyph_base + nglyphs * wpt > G.SRAM_WORDS:
        raise PageError('page does not fit the OSD SRAM')
    pal = []
    for e in data['palette'][:16]:
        pal += list(e[:3])
    secs = [('lut', 0, pal), ('regs', regs_window()[0], pack_profiles()), ('sram', 0, image),
            ] + [('sram_turn' if turned else 'sram', glyph_base + g0 * wpt, ('pool', i0, i1)) for g0, i0, i1 in runs]
    # the slots of EMPTY_TILE in one section: every directory has room for the longest program (sec_max)
    secs += clear_secs(sorted(g for k, g in gidx.items() if k[0] == D.EMPTY_TILE), glyph_base, wpt)
    # every window record 0-9 in one section, the page's windows packed and the others zero (enable 0): a page shown
    # after another one must not keep that page's extra windows (silma_osd_pswitch: info after the
    # picture page, window 5 left, differed from a fresh info show); the zero runs pack to a byte or two
    block = [0] * (G.WINDOWS * G.WINDOW_WORDS * WORD_BYTES)
    rounds = []
    for w in sc.windows:
        if not 0 <= w['n'] < G.WINDOWS:
            raise PageError('window %d outside the %d window records' % (w['n'], G.WINDOWS))
        tw = turn_window(w, orient, sc.w, sc.h, sc.ctx['tile_w'])
        at = w['n'] * G.WINDOW_WORDS * WORD_BYTES
        block[at:at + G.WINDOW_WORDS * WORD_BYTES] = window_words(w, orient, sc)
        if w['radius']:
            rounds.append(('winctrl_b0', round_word_addr(w['n']), [pack_round_word(tw)]))
    secs += [('winctrl', G.WINDOW_BASE, block)] + rounds
    # osd_page_unshut() of ip/osd/osd.c: the row commands lead section OSD_PG_SEC_ROWS, the window records end the list
    if [s[0] for s in secs[:SEC_ROWS + 1]] != ['lut', 'regs', 'sram'] or secs[SEC_ROWS][1] != 0 or \
            [s[0].startswith('winctrl') for s in secs] != sorted(s[0].startswith('winctrl') for s in secs):
        raise PageError('%s at %d: sections out of order' % (page, orient))
    hx, vy = lay['origin'][page]  # osd_design.place_origin: h in position steps, v in lines, panel frame
    flags = (FLAG_BIG if (cw, ch) == BIG_CELL else 0) | (FLAG_DOUBLE if scale == 2 else 0)
    return dict(line_word=line_word(rows, map_base) if sc.line else None, map_base=map_base, glyph_base=glyph_base, pos_h=hx, pos_v=vy, places=places, flags=flags, secs=secs,
                nglyphs=nglyphs, mode=lay['mode'], scene=sc, image=image, index=index, values=vals, hides=hides,
                enums=enums, edits=edits, page=page, load=load, digits=digs, sel_built=sel_built, selects=sels,
                plain=plain, plain_image=pim)


def plain_page(data, panel, page, lay, sc, orient):
    """the page @sc with no row selected; a page built so is its own"""
    menu = D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)
    if not any(r['state'] == 'selected' for r in menu):
        return sc
    la, plain = page_layout(data, panel, orient, page, select={page: None})
    if la['mode'] != lay['mode'] or la['pos'][page] != lay['pos'][page] or (plain.w, plain.h) != (sc.w, sc.h) or \
            [x['h'] for x in plain.rows] != [x['h'] for x in sc.rows]:
        raise PageError('%s: the page with no row selected has another cell mode, origin, size or rows' % page)
    return plain


def row_counts(words):
    """row command bytes without the heights (spec/osd/row_cmd.tsv byte 1): what makes a row and how long it is"""
    return [b for i, b in enumerate(words) if i % WORD_BYTES != 1]


def pack_cell(c, index):
    """the word of cell @c; one in CLEAR_RAMP (a bottom line that is not there) is a clear blank, for a glyph draws its levels 1-3 in entry 0"""
    if c[0] == 't' and c[2] == D.CLEAR_RAMP:
        return pack_cell_blank((c[1][1] if c[1][0] == 'turned' else c[1])[-1], 0)
    return pack_cell_blank(c[1], c[2]) if c[0] == 'b' else pack_cell_2bit(index[c[1]], c[2])


def sram_image(rows, index):
    """SRAM words 0.. of a page: row commands, the end word, then the map (cells); returns (bytes, map base)"""
    for h, cells in rows:
        if h < D.ROW_MIN_H or any(c[0] == 'b' and c[1] < D.BLANK_MIN for c in cells):
            raise PageError('row of %d lines with blanks %s: below ROW_MIN_H / BLANK_MIN'
                            % (h, [c[1] for c in cells if c[0] == 'b']))
    image, cells = [], []
    for h, rc in rows:
        image += G.pack_row_cmd(h, len(rc))
        for c in rc:
            cells += pack_cell(c, index)
    image += [G.row_end()] + [0] * (WORD_BYTES - 1)
    return image + cells, len(rows) + 1


def cell_word(sc, orient, cell_h, row_max, index, image, ri, ci):
    """the SRAM word of cell (ri, ci) of the scene: found by writing a marker tile of the same width into that one
    cell and comparing the SRAM image (a blank would change the 180 split row's top cells)"""
    em = sc.ctx['em']
    rows = [dict(x, cells=list(x['cells'])) for x in sc.rows]
    c = rows[ri]['cells'][ci]
    if c[0] == 't' and c[1][0] == 'k':
        other = ('k',) + next(x for x in D.SLIDER_TILES if x != c[1][1:3]) + (em,)
    else:
        other = ('d', '1' if c[0] == 't' and c[1][1] == '0' else '0', em)
    rows[ri]['cells'][ci] = ('t', other, c[2] if c[0] == 't' else sc.ctx['ramps']['value'])
    mark = copy.copy(sc)
    mark.rows = rows
    im = sram_image(sram_rows(mark, orient, cell_h, row_max), index)[0]
    diff = [w for w in range(len(image) // WORD_BYTES)
            if im[w * WORD_BYTES:(w + 1) * WORD_BYTES] != image[w * WORD_BYTES:(w + 1) * WORD_BYTES]]
    if len(im) != len(image) or len(diff) != 1:
        raise PageError('cell %d of row %d is not one SRAM word' % (ci, ri))
    return diff[0]


def ink(ctx, look, role):
    """the colour bytes (0 and 2) of a glyph cell of role number @role in look number @look"""
    b = pack_cell_2bit(0, ctx['ramps'][LOOKS[look][1][role]])
    return b[0], b[2]


def role_of(ctx, word):
    """the role number of a glyph cell of the page with no row selected, None = a blank or other colours"""
    return next((r for r in range(len(ROLES)) if ink(ctx, 0, r) == (word[0], word[2])), None)


def cell_codes(ctx, cells):
    """(role, code of every cell) of the cell words of a value record on the page with no row selected"""
    blank = pack_cell_blank(ctx['tile_w'], 0)
    roles = [None if list(c) == blank else role_of(ctx, c) for c in cells]
    if any(r is None and list(c) != blank for r, c in zip(roles, cells)):
        raise PageError('a value cell in colours of no role')
    have = sorted(set(roles) - {None})
    if len(have) > 1 and have != [0, 1]:
        raise PageError('value cells of the roles %s in one record' % have)
    two = len(have) > 1
    out = [CELL_BLANK if r is None else c[1] | (CELL_VALUE if two and r else 0) for r, c in zip(roles, cells)]
    if any(r is not None and (c[1] >= (CELL_VALUE if two else CELL_BLANK)) for r, c in zip(roles, cells)):
        raise PageError('a value cell with a glyph number its byte cannot hold')
    return ROLE_TWO if two else (have or [1])[0], out


def code_cell(ctx, code, role, look):
    """the cell word of a cell code in @look, the player's rule (ip/osd/osd_tile_read.c osd_cells)"""
    if code == CELL_BLANK:
        return pack_cell_blank(ctx['tile_w'], 0)
    if role == ROLE_TWO:
        role, code = code >> 7, code & ~CELL_VALUE
    a, b = ink(ctx, look, role)
    return [a, code, b]


GLYPH_COUNT = GLYPH_DIGITS + len(D.SLIDER_TILES)  # glyph words of a drawn record: digit codes, then the track tiles


def glyph_words(sc, label, index, turned):
    """the glyph words of drawn record `label` (VALUE_FIELDS): digit codes 0-9 and blank in the digit colours, then
    the cell of every osd_design.SLIDER_TILES tile in the track colours"""
    meta, ctx = sc.live[label]['meta'], sc.ctx
    em, tw = ctx['em'], ctx['tile_w']
    key = (lambda k: ('turned', k)) if turned else (lambda k: k)
    out = [pack_cell_2bit(index[key(('d', d, em))], meta['digit_ramp']) for d in D.DIGITS]
    out.append(pack_cell_blank(tw, 0))
    return out + ([pack_cell_2bit(index[key(('k', p, a, em))], meta['slider_ramp']) for p, a in D.SLIDER_TILES]
                  if meta['n'] else [])


def compose_cells(rec, glyphs, idx):
    """the cell words of value index idx of drawn record rec (VALUE_FIELDS names + its bar record), the player's rule
    (ip/osd osd_value_cells): the left end filled from the first fill pixel on, the right end at the full width, the
    middles empty (the bar window covers them); the digits are right-aligned with leading blanks"""
    k = idx * rec['step']
    n, nd = rec['track'], rec['cells'] - rec['track']
    out = []
    if n:
        px = D.bar_px(k, rec['bar']['width'], rec['span'], rec['bar']['cap'])
        tile = lambda p, a: glyphs[GLYPH_DIGITS + D.SLIDER_TILES.index((p, int(a)))]  # noqa: E731
        out = [tile('L', px > 0)] + [tile('M', 0)] * (n - 2) + [tile('R', px == rec['bar']['width'])]
    v, digs = rec['first'] + k, []
    for j in range(nd):
        digs.insert(0, glyphs[v % 10] if j == 0 or v else glyphs[GLYPH_BLANK])
        v //= 10
    return out + digs


def bar_check(sc, label, orient, rec, idx):
    """the windows of slider @label in scene @sc (value index @idx) = the player's rule (bar_words)"""
    if not rec['bar']:
        return
    px = D.bar_px(idx * rec['step'], rec['bar']['width'], rec['span'], rec['bar']['cap'])
    for w in sc.windows:
        if w.get('label') != label or w.get('off'):
            continue
        if bar_words(rec['bar'], px, w['colour'], w['n'] == D.HANDLE_WINDOW) != window_words(w, orient, sc):
            raise PageError('%r at index %d: window %d differs from its bar record' % (label, idx, w['n']))


def value_rows(data, page, sc, orient, cell_h, index, image, labels=None):
    """range items of the page (USER Amendment 5, sliders): DRAWN records (VALUE_FIELDS): per item the SRAM word of
    each track and digit cell (cell_word) and its glyph words; the player composes a value's cells (compose_cells).
    Proven here for every value: the composed cells written into the menu page's image give the image of the scene
    at that value (osd_design.value_change() cells written in), so the player writes a cell only where the old and
    the new value differ, which are exactly the cells value_change() lists (host test test_value_table)."""
    out = []
    row_max = data['limits']['max_row_height']
    for num, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)):
        label = r['label']
        if label not in sc.live or (page, label) not in data['values'] or (labels is not None and label not in labels):
            continue
        lo, hi, step = data['values'][(page, label)]
        values = list(range(lo, hi + 1, step))
        live = sc.live[label]
        cells = live.get('slider', []) + live['digits']
        words = [cell_word(sc, orient, cell_h, row_max, index, image, ri, ci) for ri, ci in cells]
        glyphs = glyph_words(sc, label, index, orient == 180)
        default = values.index(int(r['value']))
        rec = dict(first=lo, step=step, cells=len(words), track=live['meta']['n'], span=hi - lo,
                   bar=bar_record(sc, label, orient) if live['meta']['n'] else None)
        for x in (num, lo, hi, step, len(values) - 1, max(words) >> 8, len(words), hi - lo):
            if not 0 <= x <= 255:
                raise PageError('value table of %r: %d does not fit a byte' % (label, x))
        if rec['bar'] and 2 * (hi - lo) * rec['bar']['width'] + (hi - lo) > 0xFFFF:
            raise PageError('%r: a track of %d pixels over %d: the player fill position is 16 bits' %
                            (label, rec['bar']['width'], hi - lo))
        # index VALUE_MENU is the marker of the menu value: it may only be that one
        if VALUE_MENU in range(len(values)) and default != VALUE_MENU or not rec['span'] or len(set(words)) != len(words):
            raise PageError('%r: %d values (the player marks the menu value with %d), %d track cells' %
                            (label, len(values), VALUE_MENU, rec['track']))
        nw = len(image) // WORD_BYTES
        if value_scene(sc, label, values[default]).rows != sc.rows:
            raise PageError('the menu value of %r does not give the page' % label)  # the player starts there
        for i, v in enumerate(values):
            cur = value_scene(sc, label, v)
            im = sram_image(sram_rows(cur, orient, cell_h, row_max), index)[0]
            bar_check(cur, label, orient, rec, i)
            got = list(image)
            for w, c in zip(words, compose_cells(rec, glyphs, i)):
                got[w * WORD_BYTES:(w + 1) * WORD_BYTES] = c
            if len(im) != len(image) or got != im:
                bad = [w for w in range(nw) if got[w * WORD_BYTES:(w + 1) * WORD_BYTES] !=
                       im[w * WORD_BYTES:(w + 1) * WORD_BYTES]] if len(im) == len(image) else 'size'
                raise PageError('%r = %d: the drawn cells differ from the page at words %s' % (label, v, bad))
        out.append(dict(row=num, label=label, lo=lo, step=step, values=values, default=default, words=words,
                        glyphs=glyphs, rec=rec, codes=drawn_codes(sc.ctx, glyphs)))
    return out


def drawn_codes(ctx, glyphs):
    """(role, codes) of the glyph words of a drawn record: digits are values, the track's cells the slider's"""
    role, out = cell_codes(ctx, glyphs[:GLYPH_DIGITS])
    if len(glyphs) > GLYPH_DIGITS:
        track, more = cell_codes(ctx, glyphs[GLYPH_DIGITS:])
        if track != 2:
            raise PageError('track cells of role %d' % track)
        out = out + more
    if role != 1:
        raise PageError('digit cells of role %d' % role)
    return role, out


def index_codes(ctx, cells):
    """(role, codes) of the cells block of an index record: the cells of every value"""
    return cell_codes(ctx, [c[k:k + WORD_BYTES] for c in cells for k in range(0, len(c), WORD_BYTES)])


def digit_rows(data, page, sc, orient, cell_h, index, image):
    """live rows of the page (STYLE.md "Info values"): per row the SRAM word of each span cell (found by writing a
    marker tile into that one cell and comparing the SRAM image), the cell word of every code (osd_design span_codes;
    blank = clear blank of one cell width), the span size and each run's strip codes (first, count). The refresh
    rewrites only these words (map writes, no tile upload)."""
    out = []
    if page not in D.LIVE_PAGES:  # the menu set's pages keep their program (no dash tile, no refresh)
        return out
    row_max = data['limits']['max_row_height']
    tw, em = sc.ctx['tile_w'], sc.ctx['em']
    turned = orient == 180
    for num, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)):
        cells = sc.live.get(r['label'], {}).get('digits', [])
        if r['vkind'] != 'live' or not cells:
            continue
        try:
            words = [cell_word(sc, orient, cell_h, row_max, index, image, ri, ci) for ri, ci in cells]
        except PageError:
            raise PageError('%r: a digit cell is not one SRAM word' % r['label'])
        ramp = sc.rows[cells[0][0]]['cells'][cells[0][1]][2] if sc.rows[cells[0][0]]['cells'][cells[0][1]][0] == 't' \
            else next(sc.rows[a]['cells'][b][2] for a, b in cells if sc.rows[a]['cells'][b][0] == 't')
        codes = [pack_cell_blank(tw, 0) if k is None else pack_cell_2bit(index[('turned', k) if turned else k], ramp)
                 for k in D.span_codes(sc.ctx, r, em)]
        if len(words) != D.span_size(sc.ctx, r, em) or len(codes) > 255 or num > 255 or len(words) > 255:
            raise PageError('digit table of %r does not fit its record' % r['label'])
        strips, at = [], D.strip_base(r)
        for runs, i in D.all_strips(r):
            strips.append((at, D.strip_form(sc.ctx, runs, i, em)[1]))
            at += strips[-1][1]
        role, codes = cell_codes(sc.ctx, codes)
        if role != DIGIT_ROLE:
            raise PageError('digit table of %r: cells of role %s' % (r['label'], role))
        out.append(dict(row=num, label=r['label'], words=words, codes=codes, strips=strips))
    return out


# live rows a setting hides: every cell of the row becomes a clear blank by one value record (index OSD_PG_ROW_OFF /
# OSD_PG_ROW_ON), the span cells (digits and text strips) by the digit path, so the ON record never writes the example
# value over a composed span; the card then shrinks to the rows left by window and place writes (card_short)
# [map and window writes, the row stays in the program; AUTO osd delay row blank 2026-12-14; USER
# Amendment 13 two card heights]
# The last line of the no signal card is one too (DP builds, menu_dp.tsv), hidden with the inputs on Auto and on the settings
# reset card: text only, too long for a value record, so its cells go and come with the card's height (card_edit)
HIDE_ROWS = (('signal', 'Scaler delay'), ('nosig', '{input}'))


def hidden_rows(sc, label):
    """(map rows, digit cells) of the row @label of HIDE_ROWS: a live row, or the page's last line with the spacer
    before it"""
    if label[:1] == '{':
        return [sc.hint_row - 1, sc.hint_row], set()
    digits = set(sc.live.get(label, {}).get('digits', []))
    if not digits:
        raise PageError('%r: a hidden row without digit cells' % label)
    return sorted({a for a, _ in digits}), digits


def hide_scene(sc, label, digits_blank=False):
    """the scene with the live row @label hidden (rows copied, rest shared): its text and blank cells become clear
    blanks of their width (colour 0: the short card's window ends above the row, card_short, so no cell of it may
    paint the card colour); digits_blank also blanks its digit cells (clear blanks, as the digit path writes them
    while the row is off) - the page a viewer sees, for mockups and the emulator check"""
    tw = sc.ctx['tile_w']
    rows, digits = hidden_rows(sc, label)
    cur = copy.copy(sc)
    cur.rows = [dict(x, cells=list(x['cells'])) for x in sc.rows]
    for ri in rows:
        cells = cur.rows[ri]['cells']
        for ci, c in enumerate(cells):
            if (ri, ci) not in digits:
                cells[ci] = ('b', tw if c[0] == 't' else c[1], 0)
            elif digits_blank:
                cells[ci] = ('b', tw, 0, ('digits', label))
    return cur


SHORT_SLACK = 4                    # a short card may sit margin / 4 further in than the margin (180 / 270)


def card_short(data, lay, page, orient):
    """the card of @page without its rows of HIDE_ROWS (USER Amendment 13: one card height per shown row count,
    picked by the setting), None for a page without one. The hidden rows must be the card's last rows, so every row
    above keeps its offset from the origin; the windows end the hidden rows' height higher (the bottom padding
    stays) and the short card is placed by its own height at the same presets (STYLE.md "Position", Amendment 12
    centring). Returns dict: scene = the short card alone (rows above the hidden ones, its height and windows: the
    page a viewer sees, mockups), wins = its windows over the full map (viewer frame), places = [(h, v)] of the
    origin of the full map per preset (D.PLACES order), pos = viewer corner of the short card at the page's preset.
    [window and position writes, no tile or map upload]"""
    sc = lay['scenes'][page]
    have = {r['label'] for r in D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)}
    labels = [lb for pg, lb in HIDE_ROWS if pg == page and lb in have]
    if not labels:
        return None
    hid = sorted({ri for lb in labels for ri in hidden_rows(sc, lb)[0]})
    if hid != list(range(hid[0], len(sc.rows))):
        raise PageError('%s: the hidden rows are not the last rows of the card' % page)
    top = sum(r['h'] for r in sc.rows[:hid[0]])
    cut = sum(r['h'] for r in sc.rows[hid[0]:])
    wins = []
    for w in sc.windows:
        if w['y0'] >= top:
            raise PageError('%s: window %d lies inside the hidden rows' % (page, w['n']))
        wins.append(dict(w, y1=w['y1'] - cut) if w['y1'] >= top else w)
    if any(w['y1'] - w['y0'] + 1 < 2 * w['radius'] for w in wins):
        raise PageError('%s: the short card is lower than its rounded corners' % page)
    short = copy.copy(sc)
    short.rows, short.h, short.windows = sc.rows[:hid[0]], sc.h - cut, wins
    # the hidden rows cannot be folded here (window writes only): a low margin lets them push the card in a little
    slack = max(data['position_step'], lay['margin'] // SHORT_SLACK)
    if lay['made']:                 # the lowest panels: 180 with the card at the bottom (STYLE.md "A panel of another size")
        slack = lay['margin']
    places, pos = box_places(data, lay, sc, orient, 0, short.h, lay['place'][page], slack)
    return dict(scene=short, wins=wins, places=places, pos=pos)


FOLD_SLACK = 2                     # a compact card may sit margin / 2 + one folded row further in than the margin: the
#                                    rows below the item fold to ROW_MIN_H lines each, not to none (180, the smallest panel profile)


def fold_slack(lay, step):
    """the most lines a compact card may sit further in than the margin (compact_fold)"""
    return max(step, lay['margin'] // FOLD_SLACK + D.ROW_MIN_H)


def box_places(data, lay, sc, orient, top, height, place, slack=None):
    """origins of the full map of scene @sc that put its box of rows @top .. @top + @height - 1 (the whole width) at
    every preset (D.PLACES order, card_short and card_compact): (places [(h, v)], viewer corner of the box at
    preset @place). slack = how much further in than the margin the box may sit at @place, default a position step"""
    scale, (vw, vh), step = lay['mode'][2], lay['viewer'], data['position_step']
    # where the short card's box lies inside the turned full map: the origin is that much before the short place
    box = turn_window(dict(x0=0, y0=top, x1=sc.w - 1, y1=top + height - 1, corners=''), orient, sc.w, sc.h,
                      sc.ctx['tile_w'])
    dx, dy = box['x0'] * scale, box['y0'] * scale
    w, h = sc.w * scale, height * scale
    places, at = [], {}
    for p in D.PLACES:
        _hx, py = D.place_origin(p, orient, w, h, vw, vh, lay['margin'], step)  # LayoutError: the card does not fit
        # the full map's h origin in steps: rounded down like place_origin, up when the short card would eat the
        # left margin (at 90 / 270 the hidden rows are not a whole step: the card sits up to a step off centre)
        px = D.view_to_panel(orient, *D.place_view(p, w, h, vw, vh, lay['margin']), w, h, vw, vh)[0]
        hx = (px - dx) // step
        if hx * step + dx < lay['margin'] <= px:
            hx += 1
        # at 180 / 270 the hidden rows lie before the short card: at a preset on that edge the full map would start
        # before the panel; the origin stops at 0 and the card sits that much more than the margin from the edge
        # [origin registers hold no negative value]. A compact card folds or cuts them (compact_fold, compact_cut); at its
        # own preset no card may sit more than @slack off (376 px with the rows unfolded)
        if p == place and max(-hx * step, dy - py) > (slack or step):
            raise PageError('card at %d, %s: the origin would be %d, %d' % (orient, p, hx * step, py - dy))
        hx, v = max(hx, 0), max(py - dy, 0)
        places.append((hx, v))
        at[p] = (hx * step + dx, v + dy)
    pw, ph = (h, w) if orient in (90, 270) else (w, h)
    x, y = at[place]
    return places, D.panel_to_view(orient, x, y, pw, ph, vw, vh)


def card_edit(data, page, lay, sc, orient, places, cell_h, index, image):
    """the edit record of the page's hidden row (card_short): `on` = the short card's windows and place, `off` =
    the full card's (the program as built); played by osd_page_edit, the row's cells by its value record"""
    short = card_short(data, lay, page, orient)
    if not short:
        return []
    menu = D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)
    row, label = min((n, r['label']) for n, r in enumerate(menu) if (page, r['label']) in HIDE_ROWS)
    lists = {}
    blank = image
    if label[:1] == '{':
        blank = sram_image(sram_rows(hide_scene(sc, label), orient, cell_h, data['limits']['max_row_height']), index)[0]
        if len(blank) != len(image):
            raise PageError('hiding %r changes the SRAM page size' % label)
    cut = word_runs([w for w in range(len(image) // WORD_BYTES)
                     if blank[w * WORD_BYTES:(w + 1) * WORD_BYTES] != image[w * WORD_BYTES:(w + 1) * WORD_BYTES]])
    for key, ws, other, im in (('on', short['wins'], sc.windows, blank), ('off', sc.windows, short['wins'], image)):
        lists[key] = [('sram', a, list(im[a * WORD_BYTES:b * WORD_BYTES])) for a, b in cut]
        for w, o in zip(ws, other):
            if w == o:
                continue
            tw = turn_window(w, orient, sc.w, sc.h, sc.ctx['tile_w'])
            lists[key].append(('winctrl', G.WINDOW_BASE + G.WINDOW_WORDS * w['n'],
                               G.pack_window_box(tw)))
            if w['radius']:
                lists[key].append(('winctrl_b0', round_word_addr(w['n']), [pack_round_word(tw)]))
    if row > 255 or not lists['on']:
        raise PageError('%s: no card height record' % page)
    return [dict(row=row, on=lists['on'], off=lists['off'], words=[], tiles=0, scene=short['scene'],
                 places_on=short['places'], places_off=places)]


PILL_WINDOW = 5                    # osd_design layout: the window of the selected row's pill
COMPACT_ROW = 0x80                 # OSD_PG_ROW_COMPACT: edit record row = menu row | this = the row's compact card


def is_spacer(row):
    """a spacer row of osd_design PageScene.spacer (one clear blank cell)"""
    return row['cells'] == [('b', D.BLANK_MIN, 0)]


def compact_scene(sc, label):
    """the compact card of picture item @label (USER Amendment 15): the scene with every row but the item's own
    rows clear blanks (map writes), the bottom line in the next row of text, the windows cut to the two + the
    card padding of the page above and below, every window that is not the card's off. @sc = the page with no row selected (STYLE.md "Highlight only in the menu", no pill
    outside a menu list; the look of the quick card, one look for both cards).
    Returns (scene, top, height): scene = the full map with the card's windows (the page a viewer sees), top /
    height = the card's box in viewer rows. [window and map writes only]"""
    item = sc.items[label]
    r0, r1 = item['rows']
    at = r1         # the first row of text below the item takes the bottom line, the line's own row its shape
    while is_spacer(sc.rows[at]):
        at += 1
    lead = 0
    while is_spacer(sc.rows[lead]):
        lead += 1
    trail = len(sc.rows)
    while is_spacer(sc.rows[trail - 1]):
        trail -= 1
    pad = sum(r['h'] for r in sc.rows[:lead])
    rtop = sum(r['h'] for r in sc.rows[:r0])
    # the padding of the page above the item and below the line; at 270 the map row behind the line starts there (compact_cut)
    foot = max(sum(r['h'] for r in sc.rows[trail:]), sc.rows[at]['h'] - sc.ctx['cell_h'] + REMAP_ROW_MIN)
    rh = sum(r['h'] for r in sc.rows[r0:at]) + sc.ctx['cell_h']
    top, height = rtop - pad, pad + rh + foot
    if top < 0 or top + height > sc.h:
        raise PageError('%r: the compact card does not lie inside the card' % label)
    tw = sc.ctx['tile_w']
    cur = copy.copy(sc)
    # a blanked row keeps the SRAM shape of its tile row (sram_rows splits it at 180 like the list page)
    def blank(x, like):
        return dict(x, cells=[('b', tw if c[0] == 't' else c[1], 0) for c in like['cells']],
                    tiles=any(c[0] == 't' for c in like['cells']))
    cur.rows = [x if r0 <= ri < r1 else blank(x, x) for ri, x in enumerate(sc.rows)]
    cur.rows[sc.hint_row] = blank(sc.rows[sc.hint_row], sc.rows[at])
    cur.rows[at] = dict(sc.rows[at], cells=list(sc.rows[sc.hint_row]['cells']))
    cur.like = sc
    cur.card_end = at + 1       # the scene row behind the card's last one
    wins = []
    for w in sc.windows:
        if w.get('over'):  # the item's own bar stays, every other bar is off
            wins.append(w if w['label'] == label else dict(w, off=True))
        elif w['y0'] <= rtop and w['y1'] >= rtop + rh - 1:
            # a window of the whole card keeps its distance to the card edges
            wins.append(dict(w, y0=w['y0'] + top, y1=w['y1'] - (sc.h - top - height)))
        else:
            wins.append(dict(w, off=True))
    if any(not w.get('off') and w['y1'] - w['y0'] + 1 < 2 * w['radius'] for w in wins):
        raise PageError('%r: the compact card is lower than its rounded corners' % label)
    cur.windows = wins
    return cur, top, height


def compact_fold(cur, label, top, height, cell_h):
    """the compact scene @cur of item @label with the hidden rows below the item folded to ROW_MIN_H lines each, for
    180: there the rows below the item come first in the plane, the origin holds no negative value, and the card would
    sit as far from the viewer's bottom edge as they are high. Every map row stays (the same SRAM
    words, only the heights in the row commands change); in viewer coordinates nothing above the fold moves, the scene
    gets lower and turn_window() puts the windows by its new height. 270: compact_cut."""
    r1 = cur.card_end
    out = copy.copy(cur)
    out.rows = [dict(r) for r in cur.rows]
    for r in out.rows[r1:]:
        if row_split(r, cell_h):
            r.update(h=2 * D.ROW_MIN_H, fold=(D.ROW_MIN_H, D.ROW_MIN_H))
        else:
            r['h'] = min(r['h'], D.ROW_MIN_H)
    out.y = sum(r['h'] for r in out.rows)
    out.h = out.y + cur.h - cur.y        # the spacer rows of sram_rows below the last row stay
    if out.h < top + height or out.h > cur.h:
        raise PageError('%r: the folded rows end at %d inside the card, which ends at %d' % (label, out.h, top + height))
    return out


def compact_cut(cur, label, top, height, cell_h):
    """the compact scene @cur of item @label for 270, where the rows below the item come first in the plane as at 180
    (compact_fold) but the remap draws no row as low as a folded one (REMAP_ROW_MIN): the remap walks the rows down to
    the item and one more, that one as high as the card's padding below the item, so the plane starts at the card's
    edge. The map rows behind it stay as they are, not walked. scene.walk = the row
    total (EDIT_FIELDS walk); the scene ends with the card, turn_window() puts the windows by that height."""
    r1 = cur.card_end
    pad = top + height - sum(r['h'] for r in cur.rows[:r1])
    if r1 >= len(cur.rows) or not REMAP_ROW_MIN <= pad <= cell_h:
        raise PageError('%r: no row of %d lines below the item for the card padding at 270' % (label, pad))
    out = copy.copy(cur)
    out.rows = [dict(r) for r in cur.rows]
    r = out.rows[r1]
    if row_split(r, cell_h):
        r.update(h=pad + r['h'] - cell_h, fold=(pad, r['h'] - cell_h))
    else:
        r['h'] = pad
    # a gap row below the item is one map row with the item's rest (joined)
    out.walk = map_rows(cur.rows[:r1], cell_h) + (0 if joined(cur.rows[r1 - 1], cur.rows[r1], cell_h) else 1)
    out.h = top + height
    out.y = out.h - (cur.h - cur.y)      # sram_rows: the same spacer rows behind the last row
    return out


def card_compact(data, page, lay, sc, pim, orient, image, index, places, vals, font, glyph_base, wpt):
    """compact records of the page's picture items (menu.tsv picture = yes, with a value record; USER Amendment 15): edit record
    row = menu row | COMPACT_ROW, `on` = the other rows' SRAM words as clear blanks + the windows of compact_scene, `off`
    = the list page's words and windows; pon = the origins of the card's box per preset (box_places; the service
    picks the quick-card preset), poff = the program's. The row's own cells are the player's (rows_draw: the look
    of a row not selected, at the value it shows); it draws every row again after `off`. The card of a load_row() uploads the tiles of every name too, so a change of
    the choice is map writes; its `off` uploads the list tiles of those slots again."""
    out = []
    row_max = data['limits']['max_row_height']
    cell_h = lay['mode'][1]
    own = {}  # @sc, @pim = the page with no row selected, @image = the page as built
    for v in vals:
        own[v['row']] = set(v['words'])
    for num, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)):
        if r.get('picture') != 'yes' or r['label'] not in sc.items or num not in own:
            continue  # a row without a value record shows its built value only: nothing to edit on a card
        if num >= COMPACT_ROW // 2:
            raise PageError('%r: menu row %d does not fit a compact record' % (r['label'], num))
        cur, top, height = compact_scene(sc, r['label'])
        if orient == 180:
            cur = compact_fold(cur, r['label'], top, height, cell_h)
        elif orient == 270:
            cur = compact_cut(cur, r['label'], top, height, cell_h)
        im = sram_image(sram_rows(cur, orient, cell_h, row_max), index)[0]
        if len(im) != len(image):
            raise PageError('the compact card of %r changes the SRAM page size' % r['label'])
        # The other rows' value cells are blanked whether the built value fills them or not: a longer value than the
        # built one (Orientation 180° over the built 0°) kept its first letters beside the card
        others = set().union(*(ws for n, ws in own.items() if n != num)) - own[num]
        words = [w for w in range(len(image) // WORD_BYTES)
                 if im[w * WORD_BYTES:(w + 1) * WORD_BYTES] != pim[w * WORD_BYTES:(w + 1) * WORD_BYTES] or w in others]
        if set(words) & (own[num] | row_words(sc, r['label'], orient, cell_h, row_max, index, pim)):
            raise PageError('the compact card of %r writes cells of its own row' % r['label'])
        keep = own[num] | row_words(sc, r['label'], orient, cell_h, row_max, index, pim)
        # the cells of the bottom line in a section of their own: the same bytes at another word on every card, stored once
        rows = sram_rows(cur, orient, cell_h, row_max)
        moved = {c[1]: (index[c[1]] + 1) % GLYPH_MAX for _h, cells in rows for c in cells
                 if c[0] == 't' and (c[1][1] if c[1][0] == 'turned' else c[1])[0] == D.LINE_TILE}
        other = sram_image(rows, collections.ChainMap(moved, index))[0]
        line = [w for w in range(len(im) // WORD_BYTES)
                if other[w * WORD_BYTES:(w + 1) * WORD_BYTES] != im[w * WORD_BYTES:(w + 1) * WORD_BYTES]]
        cells = word_runs([w for w in words if w not in line]), im, keep | set(line), word_runs(line)
        # `off` = the whole list page image: the same bytes as the program's own section, stored once (the bank 2
        # stream room); the player draws the rows after it, at their values and in their looks
        lists = {'on': [], 'off': [('sram', 0, image)]}
        load = next(v for v in vals if v['row'] == num).get('load')
        if load:
            sink = 'sram_turn' if orient == 180 else 'sram'
            one = {font[2][k]: k for k in load['card']}  # equal tiles share a slot
            lists['on'] += tile_secs(load['card'], font[2], list(one.values()), glyph_base, wpt, sink)
            lists['off'] += tile_secs(font[0], font[2], load['back'], glyph_base, wpt, sink)
        for w, o in zip(fixed_windows(cur), fixed_windows(sc)):
            if w == o and cur.h == sc.h:
                continue
            rw = {}
            for key, x, s in (('on', w, cur), ('off', o, sc)):
                lists[key].append(('winctrl', G.WINDOW_BASE + G.WINDOW_WORDS * x['n'], window_words(x, orient, s)))
                tw = None if x.get('off') else turn_window(x, orient, s.w, s.h, s.ctx['tile_w'])
                if x['radius'] and tw:
                    rw[key] = pack_round_word(tw)
            # the round byte only where `on` changes it (a window turned off keeps its byte; bank 2 room)
            if 'on' in rw and rw['on'] != rw.get('off'):
                for key in rw:
                    lists[key].append(('winctrl_b0', round_word_addr(w['n']), [rw[key]]))
        pon, pos = box_places(data, lay, cur, orient, top, height, data['style']['quick_position'],
                              fold_slack(lay, data['position_step']))
        bar = next(v for v in vals if v['row'] == num).get('rec')
        if bar and bar['bar']:  # the player draws the bar: its box across the track on the card
            rec = bar_record(cur, r['label'], orient)
            bar['bar'].update(k0=rec['c0'], k1=rec['c1'])
        out.append(dict(row=num | COMPACT_ROW, label=r['label'], on=lists['on'], off=lists['off'], words=words,
                        tiles=0, scene=cur, box=(top, height), pos=pos, places_on=pon, walk=getattr(cur, 'walk', 0),
                        places_off=places, cells=cells, line_word=line_word(rows, len(image) // WORD_BYTES - sum(len(c) for _h, c in rows))[0]))
    # the map words of the cards: a wide gap written too saves a section, but the cards then share fewer of them
    def cells_on(most):
        return [[('sram', a, im[a * WORD_BYTES:b * WORD_BYTES]) for a, b in join_runs(runs, im, keep, most) + line]
                for runs, im, keep, line in (e['cells'] for e in out)]

    def room(lists):
        return sum(map(len, {tuple(pack_sec(s, raw)[1]) for secs in lists for s, _a, raw in secs})) + \
            SEC_BYTES * sum(map(len, lists))
    for e, secs in zip(out, min(map(cells_on, (None, 0, 1, 2, 3, 4, 6, 8, 12, 16)), key=room)):
        e['on'] = secs + e['on']
        del e['cells']
    return out


def hide_rows(data, page, sc, orient, cell_h, index, image):
    """value records of the rows of HIDE_ROWS on the page: value 0 = every text cell of the row a blank of its width
    in the row's blank colour, value 1 = the page as built (the menu value). Built by diff like value_rows()."""
    out = []
    row_max = data['limits']['max_row_height']
    for num, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)):
        if (page, r['label']) not in HIDE_ROWS or r['kind'] == 'hint':
            continue  # a last line goes with the card's height
        cur = hide_scene(sc, r['label'])
        im = sram_image(sram_rows(cur, orient, cell_h, row_max), index)[0]
        if len(im) != len(image):
            raise PageError('hiding %r changes the SRAM page size' % r['label'])
        words = [w for w in range(len(image) // WORD_BYTES)
                 if im[w * WORD_BYTES:(w + 1) * WORD_BYTES] != image[w * WORD_BYTES:(w + 1) * WORD_BYTES]]
        if orient == 180:
            words.reverse()  # like value_rows: the turned page holds the cells in reverse order
        if not words or num > 255 or max(words) >> 8 > 255:
            raise PageError('hide record of %r does not fit' % r['label'])
        cells = [[b for w in words for b in x[w * WORD_BYTES:(w + 1) * WORD_BYTES]] for x in (im, image)]
        out.append(dict(row=num, label=r['label'], lo=0, step=1, values=[0, 1], default=1, words=words, cells=cells,
                        codes=index_codes(sc.ctx, cells)))
    return out


# enum rows a live page shows from the published input (spec/osd/info_fields.tsv polarity): one value record per row,
# value i = choice i of the menu.tsv choices column (every choice's tiles stay loaded, osd_design.place_value), the
# value after the last choice = a dash at the right end (no measured timing, like the digit runs). A choice narrower
# than the built one leaves blanks of the tile width at its left [map writes, no tile upload]
# The no signal card's line is one too (No signal | Reset): its label forms (osd_design.label_forms) change with
# the choice in the same record (spec/keys/README.md "Settings reset at power-on")
# setting rows (a value the menu changes, never unknown) and the fixed card texts: no dash value
def setting_rows(name):
    """the setting rows of one table of spec/osd/: every enum, confirm and action row of a menu page"""
    return tuple((r['page'], r['label'].split('|')[0]) for r in D.read_table(os.path.join(ROOT, 'spec', 'osd', name))
                 if r['vkind'] in D.ENUM_KINDS and r['page'] not in ('details', 'system') and
                 (r['page'] != D.LED_PAGE or D.LEDS))


ENUM_SETTINGS = setting_rows('menu.tsv') + (setting_rows(D.MEM_OVER) if D.MEM_OVER in D.OVERS else ())
SCAN_ROW = ('details', 'Scan')
ENUM_ROWS = (('details', 'Polarity'), SCAN_ROW, ('system', 'Panel ID')) + ENUM_SETTINGS
# rows an input variant (osd_design.INPUTS) or a board with a second HDMI connector adds to both: details Input names the shown
# input, never a dash, and menu / Input is the input select (Auto and the inputs, a setting the menu changes; spec/osd/README.md
# "Input rows in DP builds", "Input rows with a second HDMI connector")
AUDIO_ENUM_ROWS = setting_rows('menu_audio.tsv')
NAMED_ENUM_ROWS = (('menu', 'Input'), ('details', 'Input'), ('refused', 'HDMI'))
VGA_ENUM_ROWS = setting_rows('menu_vga.tsv')
INPUT_ENUM_ROWS = {'dp': NAMED_ENUM_ROWS + AUDIO_ENUM_ROWS, 'audio': AUDIO_ENUM_ROWS,
                   'vga': NAMED_ENUM_ROWS + AUDIO_ENUM_ROWS + VGA_ENUM_ROWS, 'vga_mute': NAMED_ENUM_ROWS + VGA_ENUM_ROWS,
                   'dp_vga': NAMED_ENUM_ROWS + AUDIO_ENUM_ROWS + VGA_ENUM_ROWS}
# the overlay files with those rows: the input names in the order of SVC_NAMED_* (svc/svc.h), each with its C name part
INPUT_NAMES = {'menu_dp.tsv': (('HDMI', 'HDMI'), ('USB-C', 'USB_C')),
               'menu_hdmi_vga.tsv': (('HDMI', 'HDMI'), ('VGA', 'VGA')),
               'menu_dp_vga.tsv': (('HDMI', 'HDMI'), ('USB-C', 'USB_C'), ('VGA', 'VGA')),
               D.HDMI2_OVER: (('HDMI', 'HDMI'), ('Mini HDMI', 'MINI_HDMI'))}
# rows of an input variant that show a fact, with a dash like ENUM_ROWS (README.md "Row VRR of the page Signal")
VRR_ROW = ('details', 'VRR')
INPUT_FACT_ROWS = {'audio': (VRR_ROW,)}


def input_names(data):
    """the INPUT_NAMES of the data's menu, () with one input"""
    path = data['menu_path']
    mine = [n for f, n in INPUT_NAMES.items() if not isinstance(path, str) and f in {os.path.basename(x) for x in path}]
    if len(mine) > 1:
        raise PageError('two overlay files name the inputs: %r' % (path,))
    return mine[0] if mine else ()


def input_enum_rows(data):
    """the enum rows that the inputs of the data's menu add"""
    return INPUT_ENUM_ROWS.get(data.get('inputs'), NAMED_ENUM_ROWS if input_names(data) else ())


def enum_rows_of(data):
    """ENUM_ROWS of the data's input variant"""
    return ENUM_ROWS + input_enum_rows(data) + INPUT_FACT_ROWS.get(data.get('inputs'), ())


def enum_settings_of(data):
    """ENUM_SETTINGS of the data's input variant"""
    return ENUM_SETTINGS + input_enum_rows(data)


# rows whose label is a choice (osd_design.label_choices: a live line's choices column) in a menu with input names, with the C
# name part of the row's value record: the signal card's label names the shown input, in the order of OSD_PG_INPUT_*
# (spec/osd/README.md "Input rows in DP builds"); the one-input header names it OSD_PG_ROW_ABSENT
INPUT_LABEL_ROWS = {('signal', 'HDMI'): 'SIGNAL_INPUT'}
# label choice rows of every variant: the refused card's range row (design:refusal-card), its label the refused fact in
# the order of OSD_PG_RANGE_* (range_names; svc/svc_osd_live.c picks it)
REFUSED_RANGE = ('refused', 'Accepts')
RANGE_FORMS = (('Timing', 'TIMING'), ('Accepts', 'LINE'), ('Accepts', 'REFRESH'), ('Size limits', 'SIZE'),
               ('Total limits', 'TOTAL'))


def label_rows_of(data, page):
    """[(row number, row, C name part)] of the label choice rows of @page; the spec and INPUT_LABEL_ROWS must agree"""
    names = [n for n, _ in input_names(data)]
    mine = INPUT_LABEL_ROWS if names else {}
    out = []
    for num, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)):
        if not D.label_choices(r) or 'label_forms' in r:
            continue  # an enum line's label forms go with its value record (enum_rows)
        if (page, r['label']) == REFUSED_RANGE:
            if D.label_choices(r) != [f for f, _ in RANGE_FORMS]:
                raise PageError('%s / %r label choices %r: the range names need %s' % (
                    page, r['label'], D.label_choices(r), '|'.join(f for f, _ in RANGE_FORMS)))
            out.append((num, r, 'REFUSED_RANGE'))
            continue
        if (page, r['label']) not in mine:
            raise PageError('%s / %r: label choices without an INPUT_LABEL_ROWS name' % (page, r['label']))
        if D.label_choices(r) != names:
            raise PageError('%s / %r label choices %r: the input names need %s' % (page, r['label'], D.label_choices(r),
                                                                                   '|'.join(names)))
        out.append((num, r, mine[(page, r['label'])]))
    return out


def label_scene(sc, label, choice):
    """the scene with the label @label showing the form @choice (rows copied, rest shared): the built label's tiles
    and the clear blanks after them (osd_design.place_label) become the form's tiles from the label's left edge, the
    cells left over clear blanks of the tile width"""
    tw, em = sc.ctx['tile_w'], sc.ctx['em']
    cur = copy.copy(sc)
    cur.rows = [dict(x, cells=list(x['cells'])) for x in sc.rows]
    seen = 0
    for x in cur.rows:
        cells = x['cells']
        at = [ci for ci, c in enumerate(cells) if c[0] == 't' and c[1][0] == 's' and c[1][1] == label and
              c[1][2] == em and c[1][3] == 'left']
        if not at:
            continue
        while at[-1] + 1 < len(cells) and cells[at[-1] + 1] == ('b', tw, 0):
            at.append(at[-1] + 1)  # the clear blanks after the label up to the widest form (place_label)
        seen += 1
        ramp = cells[at[0]][2]
        new = [('t', k, ramp) for k in sorted((k for k in sc.keys if k[0] == 's' and k[1] == choice and k[2] == em and
                                               k[3] == 'left'), key=lambda k: k[4])]
        if len(new) > len(at) or not new:
            raise PageError('label %r: form %r needs %d cells, the built label has %d' % (label, choice, len(new),
                                                                                      len(at)))
        new += [('b', tw, 0)] * (len(at) - len(new))
        for ci, c in zip(at, new):
            cells[ci] = c
    if seen != 1:
        raise PageError('the label %r is on the page %d times, not once' % (label, seen))
    return cur


def label_records(data, page, sc, orient, cell_h, index, image):
    """value records of the label choice rows of the page (value i = form i, label_rows_of); built by diff like
    enum_rows()"""
    out = []
    row_max = data['limits']['max_row_height']
    for num, r, _name in label_rows_of(data, page):
        forms = D.label_choices(r)
        imgs = []
        for f in forms:
            im = sram_image(sram_rows(label_scene(sc, r['label'], f), orient, cell_h, row_max), index)[0]
            if len(im) != len(image):
                raise PageError('a label form of %r changes the SRAM page size' % r['label'])
            imgs.append(im)
        words = [w for w in range(len(image) // WORD_BYTES) if any(im[w * WORD_BYTES:(w + 1) * WORD_BYTES] !=
                                                                    image[w * WORD_BYTES:(w + 1) * WORD_BYTES]
                                                                    for im in imgs)]
        if orient == 180:
            words.reverse()  # like value_rows: the turned page holds the cells in reverse order
        default = forms.index(r['label'])
        if imgs[default] != image or not words or num > 255 or max(words) >> 8 > 255:
            raise PageError('label record of %r does not fit' % r['label'])
        cells = [[b for w in words for b in im[w * WORD_BYTES:(w + 1) * WORD_BYTES]] for im in imgs]
        out.append(dict(row=num, label=r['label'], lo=0, step=1, values=list(range(len(forms))), default=default,
                        words=words, cells=cells, choices=forms, label_form=True,
                        codes=index_codes(sc.ctx, cells)))
    return out


def enum_scene(sc, label, value, choice):
    """the scene with enum row @label showing @choice (None = the dash) in place of the built @value (rows copied,
    rest shared): the built value's tiles become the choice's tiles right-aligned, the cells left over blanks of the
    tile width in the row's blank colour. Rows built with the same value text (Audio and Mute: Off) are told apart by
    the label's tiles"""
    tw, em = sc.ctx['tile_w'], sc.ctx['em']
    parts = D.choice_parts(sc.ctx, label, value, em)

    def value_cells(cells):
        return [ci for ci, c in enumerate(cells) if c[0] == 't' and
                (c[1] in drawn or (c[1][0] == 's' and c[1][1] in parts and c[1][2] == em))]

    def is_clear(c):
        return c == ('b', tw, 0) or (c[0] == 't' and c[1][0] == D.EMPTY_TILE)
    drawn = [k for t in parts for k in D.drawn_keys(t, em) if k[0] == 'p']
    cur = copy.copy(sc)
    cur.rows = [dict(x, cells=list(x['cells'])) for x in sc.rows]
    rows = [x for x in cur.rows if value_cells(x['cells'])]
    if len(rows) > 1:
        rows = [x for x in rows if any(c[0] == 't' and c[1][0] == 's' and c[1][1] == label for c in x['cells'])]
        if len(rows) != 1:
            raise PageError('%r: the built value %r is on several rows, %d of them with the label' % (label, value,
                                                                                                    len(rows)))
    for x in rows:
        cells = x['cells']
        at = value_cells(cells)
        while at[0] > 0 and is_clear(cells[at[0] - 1]):
            at.insert(0, at[0] - 1)  # the clear cells before the value (osd_design.place_value pads to the widest)
        ramp = next(cells[ci][2] for ci in at if cells[ci][0] == 't')
        colour = next(c[2] for c in cells if c[0] == 'b')
        if choice is None:
            new = [('t', ('d', D.DIGIT_DASH, em), ramp)]
        else:
            new = [('t', k, ramp) for t in D.choice_parts(sc.ctx, label, choice, em)
                   for k in D.drawn_keys(t, em) or
                   sorted((k for k in sc.keys | sc.load_keys
                           if k[0] == 's' and k[1] == t and k[2] == em and k[3] == 'right'), key=lambda k: k[4])]
        if len(new) > len(at) or not new:
            raise PageError('%r: choice %r needs %d cells, the built value has %d' % (label, choice, len(new), len(at)))
        new = [('b', tw, colour)] * (len(at) - len(new)) + new
        for ci, c in zip(at, new):
            cells[ci] = c
    if not rows:
        raise PageError('%r: the built value %r is not on the page' % (label, value))
    return cur


def load_row(data, page, sc, font, room):
    """the row of the page whose names are loaded one at a time (osd_design.LOAD_CHOICES), or None: its number and
    choices, slots = the glyph slots of the built value's cells left to right (as many as the widest name has: clear
    tiles before a shorter built name, osd_design.EMPTY_TILE),
    names = per choice the tile key of each slot (None = a clear tile), card = the glyph slot of every name's key on the
    row's compact card: slots that nothing on the card uses, side by side but for those it does, up to @room, the slots the
    memory has; back = the list keys of those slots, which the card's `off` list uploads again. They are the ones whose
    tiles need the fewest sections. The list page's slots belong to this row alone, so a load changes no other cell."""
    gidx, _runs, pidx = font
    rows = [(n, r) for n, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION))
            if (page, r['label']) in D.LOAD_CHOICES and r['label'] in sc.items]
    if not rows:
        return None
    if len(rows) != 1:
        raise PageError('%s: more than one row of LOAD_CHOICES' % page)
    num, r = rows[0]
    em = sc.ctx['em']
    choices = [c for c in r['choices'].split('|') if c]
    names = [sorted((k for k in sc.keys | sc.load_keys
                     if k[0] == 's' and k[1] == c and k[2] == em and k[3] == 'right'), key=lambda k: k[4])
             for c in choices]
    built = sorted(k for k in sc.keys if k[0] == D.EMPTY_TILE) + names[choices.index(r['value'])]
    if any(not ks or len(ks) > len(built) for ks in names):
        raise PageError('%r: a name is wider than its glyph slots' % r['label'])
    slots = [gidx[k] for k in built]
    if len(set(slots)) != len(slots) or any(gidx[k] in slots for k in sc.keys - set(built)):
        raise PageError('%r: another cell of the page uses a tile of the built name' % r['label'])
    need = sorted({pidx[k] for ks in names for k in ks})
    r0, r1 = sc.items[r['label']]['rows']
    # the bottom line has its text on the card too
    keep = set(slots) | set(range(sc.line.n if sc.line else 0)) | {gidx[c[1]] for x in sc.rows[r0:r1] for c in x['cells'] if c[0] == 't'}
    pool_of = {g: pidx[k] for k, g in gidx.items()}
    free = [g for g in range(room) if g not in keep]

    def sections(pairs):
        """the sections that write (slot, pool tile) @pairs (tile_secs)"""
        return sum(1 for i, (g, t) in enumerate(pairs) if i == 0 or (g - 1, t - 1) != pairs[i - 1])
    # a slot behind the page's last one has nothing to bring back
    runs = [(sections(list(zip(gs, need))) + sections([(g, pool_of[g]) for g in gs if g in pool_of]), gs)
            for gs in (free[a:a + len(need)] for a in range(len(free) + 1 - len(need)))]
    if not runs:
        raise PageError('%r: %d free glyph slots for its names on the compact card, they take %d' %
                        (r['label'], len(free), len(need)))
    at = min(runs)[1]
    card = {k: at[need.index(pidx[k])] for ks in names for k in ks}
    key_of = {g: k for k, g in sorted(gidx.items(), key=lambda x: D.key_text(x[0]))}
    return dict(row=num, label=r['label'], choices=choices, built=choices.index(r['value']), slots=slots,
                names=[[None] * (len(built) - len(ks)) + ks for ks in names], card=card,
                back=[key_of[g] for g in at if g in key_of])


def clear_secs(slots, glyph_base, wpt):
    """the sections that clear the glyph slots of the sorted list @slots"""
    return [('sram', glyph_base + a * wpt, [0] * ((b - a) * wpt * WORD_BYTES)) for a, b in word_runs(slots)]


def load_lists(load, font, glyph_base, wpt, sink):
    """the section list of every choice of load_row(): the name's tiles into the list page's slots, a clear tile into
    the slots a shorter name leaves"""
    _gidx, _runs, pidx = font
    out = []
    for ks in load['names']:
        slots = dict((k, g) for k, g in zip(ks, load['slots']) if k is not None)
        clear = sorted(g for k, g in zip(ks, load['slots']) if k is None)
        out.append(tile_secs(slots, pidx, list(slots), glyph_base, wpt, sink) +
                   clear_secs(clear, glyph_base, wpt))
    return out


def enum_rows(data, page, sc, orient, cell_h, index, image, labels=None, load=None):
    """value records of the rows of ENUM_ROWS on the page (value i = choice i, the last = the dash); built by diff
    like value_rows()"""
    out = []
    row_max = data['limits']['max_row_height']
    for num, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)):
        if r['kind'] == 'title' or (page, r['label']) not in enum_rows_of(data) or \
                (labels is not None and r['label'] not in labels):
            continue
        choices = [c for c in r['choices'].split('|') if c or r['vkind'] in D.IDLE_KINDS] + ([] if (page, r['label']) in enum_settings_of(data)
                                                               else [None])
        imgs = []
        mine = load if load is not None and load['row'] == num else None
        cells_at = GlyphIndex(index)
        if mine:
            # value i = name i from the compact card's glyph slots; one more value, the list page's own cells: what
            # they show is the name loaded into their slots (load_lists)
            turned = orient == 180
            cells_at.update((('turned', k) if turned else k, g) for k, g in mine['card'].items())
        for i, c in enumerate(choices):
            cur = enum_scene(sc, r['label'], r['value'], c)
            if 'label_forms' in r:
                cur = label_scene(cur, r['label'], r['label_forms'][i])
            im = sram_image(sram_rows(cur, orient, cell_h, row_max), cells_at)[0]
            if len(im) != len(image):
                raise PageError('a choice of %r changes the SRAM page size' % r['label'])
            imgs.append(im)
        if mine:
            imgs.append(image)
        nw = len(image) // WORD_BYTES
        words = [w for w in range(nw) if any(im[w * WORD_BYTES:(w + 1) * WORD_BYTES] !=
                                             image[w * WORD_BYTES:(w + 1) * WORD_BYTES] for im in imgs)]
        if orient == 180:
            words.reverse()  # like value_rows: the turned page holds the cells in reverse order
        default = len(choices) if mine else choices.index(r['value'])
        if imgs[default] != image or not words or num > 255 or max(words) >> 8 > 255:
            raise PageError('enum record of %r does not fit' % r['label'])
        cells = [[b for w in words for b in im[w * WORD_BYTES:(w + 1) * WORD_BYTES]] for im in imgs]
        out.append(dict(row=num, label=r['label'], lo=0, step=1, values=list(range(len(imgs))), default=default,
                        words=words, cells=cells, choices=choices, load=mine, codes=index_codes(sc.ctx, cells)))
    return out


def enum_row_name(page, label):
    """C name part <PAGE>_<LABEL> of an enum row"""
    return '%s_%s' % (page.upper(), re.sub(r'[^A-Z0-9]+', '_', label.upper()).strip('_'))


def nosig_defs(data):
    """the forms of the no signal card (the choices of its line): the input select on Auto (the one form of an image
    with one input), the settings reset card, and the menu row of its last line (OSD_PG_ROW_ABSENT: none)"""
    rows = D.load_menu(data['menu_path'], 'nosig', D.RELEASE_VERSION)
    forms = rows[0]['label_forms']
    hint = [n for n, r in enumerate(rows) if ('nosig', r['label']) in HIDE_ROWS]
    names = [n for n, _ in input_names(data)]  # an input chosen: its name; Auto: a text for all; the reset card
    if forms[-1] != 'Settings' or (forms[:-2] != names if names else forms[:-1] != ['HDMI']) or bool(hint) != bool(names):
        raise PageError('no signal card: forms %r, last line %r' % (forms, hint))
    return ['#define %-33s %du' % ('OSD_PG_NOSIG_AUTO', len(forms) - 2),
            '#define %-33s %du' % ('OSD_PG_NOSIG_RESET', len(forms) - 1),
            '#define %-33s %s' % ('OSD_PG_ROW_NOSIG_HINT', '%du' % hint[0] if hint else 'OSD_PG_ROW_ABSENT')]


def input_name_defs(data):
    """the input rows of the other input variants as OSD_PG_ROW_ABSENT (code tests them as constants: svc/
    svc_osd_live.c, svc/svc_osd.c), and in a variant with the details Input row the choice index of each
    input name (INPUT_NAMES; svc/svc_input.c and svc/svc_hdmi.c check them against SVC_NAMED_*)"""
    mine = enum_rows_of(data)
    out = ['#define %-33s 0xFFu /* a row of another input variant only */' % 'OSD_PG_ROW_ABSENT']
    seen = []
    for rows in (NAMED_ENUM_ROWS, (VRR_ROW,)):  # the rows code tests; no code asks for the rows of the page Audio
        for page, label in rows:
            name = enum_row_name(page, label)
            if (page, label) not in mine and name not in seen:
                seen.append(name)
                out.append('#define OSD_PG_ROW_%-22s OSD_PG_ROW_ABSENT' % name)
    inputs = input_names(data)
    for (page, label), name in INPUT_LABEL_ROWS.items():
        if inputs:
            num = [n for n, r, _ in label_rows_of(data, page) if r['label'] == label]
            if len(num) != 1:
                raise PageError('%s / %r: no label choice row in the menu' % (page, label))
            out.append('#define OSD_PG_ROW_%-22s %du' % (name, num[0]))
        else:
            out.append('#define OSD_PG_ROW_%-22s OSD_PG_ROW_ABSENT' % name)
    names = [(p, lb) for p, lb in mine if lb == 'Input' and p == 'details']
    if names:
        sets = set()
        for page, label in names:
            r = [x for x in D.load_menu(data['menu_path'], page, D.RELEASE_VERSION) if x['label'] == label]
            sets.add(tuple(c for c in r[0]['choices'].split('|') if c))
        if sets != {tuple(n for n, _ in inputs)}:
            raise PageError('details Input choices %r: the input names need %s' % (sorted(sets), '|'.join(n for n, _ in inputs)))
        out += ['#define %-33s %du' % ('OSD_PG_INPUT_' + c, v) for v, (_n, c) in enumerate(inputs)]
    return out


def enum_names(data):
    """C names of the ENUM_ROWS rows: OSD_PG_ROW_<PAGE>_<LABEL> and, for the polarity row, the value of each sign
    bit and of the dash (menu.tsv choice order H+ V+ | H+ V- | H- V+ | H- V-); input_name_defs after them"""
    out = []
    for page, label in enum_rows_of(data):
        for num, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)):
            if r['label'] != label or r['kind'] == 'title':
                continue
            out.append('#define OSD_PG_ROW_%-22s %du' % (enum_row_name(page, label), num))
            choices = [c for c in r['choices'].split('|') if c]
            if label == 'Polarity':
                if choices != ['H+ V+', 'H+ V-', 'H- V+', 'H- V-']:
                    raise PageError('Polarity choices %r: the sign bits need H+ V+|H+ V-|H- V+|H- V-' % choices)
                out += ['#define %-33s %du' % (n, v) for n, v in (('OSD_PG_POL_H_NEG', 2), ('OSD_PG_POL_V_NEG', 1),
                                                                   ('OSD_PG_POL_DASH', len(choices)))]
            if (page, label) == VRR_ROW and choices != ['Off', 'On']:
                raise PageError('VRR choices %r: the values need Off|On' % choices)
            if (page, label) == SCAN_ROW and choices != ['Progressive', 'Interlaced']:
                raise PageError('Scan choices %r: the values need Progressive|Interlaced' % choices)
    out += ['#define %-33s %du' % (n, v) for n, v in (('OSD_PG_VRR_OFF', 0), ('OSD_PG_VRR_ON', 1), ('OSD_PG_VRR_DASH', 2),
                                                       ('OSD_PG_SCAN_PROGRESSIVE', 0), ('OSD_PG_SCAN_INTERLACED', 1),
                                                       ('OSD_PG_SCAN_DASH', 2))]
    out += ['#define %-33s %du' % ('OSD_PG_RANGE_' + n, i) for i, (_, n) in enumerate(RANGE_FORMS)]
    return '\n'.join(out + input_name_defs(data) + nosig_defs(data))


def live_fit(name, span, runs):
    """the widest composed live row fits its span: every run at its full digit cells plus its strip cells
    (svc/svc_osd_live.c row_align has no cut; a row that does not fit fails the build here)"""
    need = sum(n + ns for n, ns in runs)
    if need > span:
        raise PageError('live row %s: %d digit and strip cells need more than its span of %d' % (name, need, span))


def live_row_name(page, label):
    """the end of the C names of a live row"""
    return '%s_%s' % (page.upper(), re.sub(r'[^A-Z0-9]+', '_', label.upper()).strip('_'))


def live_names(data, progs):
    """C names of the live rows (menu row number, span cells) and of each digit run (cell count, first strip code,
    strip cells), per live page: OSD_PG_ROW_<PAGE>_<LABEL>, OSD_PG_SPAN_<PAGE>_<LABEL>, OSD_PG_SLOTS_/STRIP_/NSTRIP_
    <PAGE>_<LABEL>_<run> (spec/osd/menu.tsv label + digits column; strips of the board's tiles, the same in every
    orientation or the build fails)"""
    out = []
    for page in D.LIVE_PAGES:
        span = {}
        for p in progs:
            for g in p['digits'] if p['page'] == page else ():
                got = (len(g['words']), g['strips'])
                if span.setdefault(g['label'], got) != got:
                    raise PageError('%s %r: span differs between orientations' % (page, g['label']))
        for num, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)):
            if r['vkind'] != 'live':
                continue
            name = live_row_name(page, r['label'])
            out.append('#define OSD_PG_ROW_%-22s %du' % (name, num))
            out.append('#define OSD_PG_SPAN_%-21s %du' % (name, span[r['label']][0]))
            live_fit(name, span[r['label']][0], [(int(n), span[r['label']][1][i][1])
                                                 for i, n in enumerate(r['digits'].split('|'))])
            slots = r['digits'].split('|')
            for i in range(len(span[r['label']][1])):  # the runs, then the other units (osd_design.unit_strips)
                run = '%s_%d' % (name, i)
                if i < len(slots):
                    out.append('#define OSD_PG_SLOTS_%-20s %du' % (run, int(slots[i])))
                out.append('#define OSD_PG_STRIP_%-20s %du' % (run, span[r['label']][1][i][0]))
                out.append('#define OSD_PG_NSTRIP_%-19s %du' % (run, span[r['label']][1][i][1]))
    return '\n'.join(out)


def digit_table(digs, put):
    """the digit table of one program (DIGIT_REC records); put() places a block in the stream"""
    t = [len(digs)]
    for g in digs:
        wo = put([b for w in g['words'] for b in (w >> 8, w & 0xFF)])[0]
        co = put(g['codes'])[0]
        t += put_fields(DIGIT_FIELDS, row=g['row'], cells=len(g['words']), words=wo, codes=co, ncodes=len(g['codes']))
    return put(t)[0]


def load_table(load, put, entries):
    """the load table of a load_row(): per choice the 16-bit stream offset of its section list; its record names the
    table in the field `bar`, which an index record has no other use for"""
    at = [put([len(x)] + entries(x))[0] for x in load['lists']]
    return [b for a in at for b in (a >> 8, a & 0xFF)]


def value_table(vals, put, load_at=0):
    """the value table of one program (VALUE_REC records); put() places a block in the stream, returns its offset;
    load_at = the load table of the page's load_row()"""
    t = [len(vals)]
    for v in vals:
        wo = put([b for w in v['words'] for b in (w >> 8, w & 0xFF)])[0]
        drawn = v.get('rec')
        role, codes = v['codes']
        co = put(codes)[0]
        t += put_fields(VALUE_FIELDS, row=v['row'], first=v['lo'], step=v['step'], last=len(v['values']) - 1,
                        cells=len(v['words']), menu=v['default'], words=wo, data=co,
                        track=drawn['track'] if drawn else 0, span=drawn['span'] if drawn else 0, role=role,
                        bar=put(put_fields(BAR_FIELDS, **drawn['bar']))[0] if drawn and drawn['bar'] else
                        load_at if v.get('load') else 0)
    return put(t)[0]


def value_scene(sc, label, v):
    """the scene with the cells of osd_design.value_change(sc, label, v) written in (rows copied, rest shared)"""
    cur = copy.copy(sc)
    cur.rows = [dict(r, cells=list(r['cells'])) for r in sc.rows]
    for ri, ci, cell in D.value_change(sc, label, v):
        cur.rows[ri]['cells'][ci] = cell
    cur.windows = D.value_windows(sc, label, v)
    return cur


def sec_max(progs):
    """most sections of one program (the directory holds that many entries)"""
    return max(len(p['secs']) for p in progs)


def list_max(progs):
    """most sections of one section list (edit record): the player reads a list's entries from
    the stream one at a time (ip/osd/osd.c list_load / sec_begin), so a list may be longer than a program"""
    lists = [e[k] for p in progs for e in p['edits'] for k in ('on', 'off')]
    lists += [x for p in progs if p['load'] for x in p['load']['lists']]
    return max([len(x) for x in lists] + [0])


def pad_rows(rows, like, tw):
    """rows of the value-edit page with the cell count of every row of the list page `like`: a shorter row gets its
    blanks, widest first, split into BLANK_MIN-pixel blanks of the same colour (the same pixels, spec/osd/page_hash.md
    v2; BLANK_MIN = the narrowest blank drawn as its width), the rest as clear blanks after its
    end (tw = tile width), so
    every map cell keeps its SRAM word in both states and the value tables of value_rows() serve both"""
    if [h for h, _ in rows] != [h for h, _ in like]:
        raise PageError('the value-edit page has other map rows than the list page')

    def row_w(cells):
        return sum(c[1] if c[0] == 'b' else tw for c in cells)

    wmax = max(row_w(cs) for _h, cs in like)
    out = []
    for (h, cells), (_, ref) in zip(rows, like):
        cells = list(cells)
        need = len(ref) - len(cells)
        if need < 0:
            raise PageError('a value-edit row has %d cells more than the list row' % -need)
        plan = {}
        for k in sorted((i for i, c in enumerate(cells) if c[0] == 'b'), key=lambda i: -cells[i][1]):
            plan[k] = min(need, cells[k][1] // D.BLANK_MIN - 1) if need > 0 else 0
            need -= max(plan[k], 0)
        for k in sorted((k for k in plan if plan[k] > 0), reverse=True):
            b, n = cells[k], plan[k]
            cells[k:k + 1] = [('b', b[1] - n * D.BLANK_MIN, b[2])] + [('b', D.BLANK_MIN, b[2])] * n
        # the rest: clear blanks after the row end, inside the widest row (a clear blank there draws nothing,
        # 6 / 12 px of colour 0 after the row = no cell)
        if need and row_w(cells) + need * D.BLANK_MIN > wmax:
            raise PageError('a value-edit row of %d cells has no room for %d more blanks' % (len(cells), need))
        cells += [('b', D.BLANK_MIN, 0)] * need
        out.append((h, cells))
    return out


def tile_secs(slots, pidx, keys, glyph_base, wpt, sink):
    """sections that write the tiles of `keys` into their glyph slots: one section per run of slots whose pool tiles
    follow each other in the pool"""
    order = sorted(keys, key=lambda k: slots[k])
    secs, i = [], 0
    while i < len(order):
        e = i
        while e + 1 < len(order) and slots[order[e + 1]] == slots[order[e]] + 1 and \
                pidx[order[e + 1]] == pidx[order[e]] + 1:
            e += 1
        secs.append((sink, glyph_base + slots[order[i]] * wpt, ('pool', pidx[order[i]], pidx[order[e]] + 1)))
        i = e + 1
    return secs


class GlyphIndex(dict):
    """the glyph slot of every tile key of a page; a cell of its bottom line has the slot of its number, whatever the text"""

    def __missing__(self, key):
        k = key[1] if key[0] == 'turned' else key
        if k[0] != D.LINE_TILE:
            raise KeyError(key)
        return k[1]


LINE_FIELDS = (('tiles', 1), ('nrows', 1), ('list', 1))
LINE_ROW_FIELDS = (('text', 1), ('card', 1))
LINE_ROW_BY = 0x80      # in card: the texts of the row's choices follow its own


def line_table(data, progs, store):
    """the bottom lines of the pages for ip/osd/osd_line.c: Lines(at, recs, cards, nkeys). Line set n - 1 = the nth page with a
    bottom line (its number in the program flags, FLAG_LINE_SHIFT), its record at at[n - 1] in recs: LINE_FIELDS (the cells of the
    line, its menu rows, the entry in cards of the page itself), then per menu row LINE_ROW_FIELDS: its text number (0 = none; those
    of its choices follow it with LINE_ROW_BY), and its compact card's entry in cards (0 = none): the SRAM word of the line's first
    cell per orientation. Text 1 = the keys that change a value, which take nkeys cells"""
    at, out, cards, nkeys = [], [], [[0] * len(D.ORIENTS)], 0
    for page in line_pages(progs):
        mine = [p for p in progs if p['page'] == page]
        sc = mine[0]['scene']
        key = next(iter(sorted(sc.hint_keys)))
        store.line(sc.line.keys, key[2], key[3])
        nkeys = sc.line.nkeys
        rows = []
        for num, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)):
            text, own = sc.line.rows.get(r['label'], ('', []))
            rec = dict(text=0, card=0)
            if text and r['kind'] == 'item':
                rec['text'] = store.line_run([text] + own, key[2], key[3]) if own else store.line(text, key[2], key[3])
                words = [e['line_word'] for p in mine for e in p['edits'] if e['row'] == num | COMPACT_ROW and 'line_word' in e]
                if words:
                    if words not in cards:
                        cards.append(words)
                    rec['card'] = cards.index(words) | (LINE_ROW_BY if own else 0)
                elif own:
                    rec['card'] = LINE_ROW_BY
            rows.append(rec)
        if any(p['line_word'][1] != sc.line.n for p in mine) or any(len(w) != len(D.ORIENTS) for w in cards):
            raise PageError('%s: the bottom line has other cells in another orientation' % page)
        at.append(len(out))
        words = [p['line_word'][0] for p in mine]
        if words not in cards:
            cards.append(words)
        out += put_fields(LINE_FIELDS, tiles=sc.line.n, nrows=len(rows), list=cards.index(words))
        for rec in rows:
            out += put_fields(LINE_ROW_FIELDS, **rec)
    if len(at) > FLAG_LINES or len(cards) * 3 > 256 or len(out) > 256:   # the place of a record is one byte
        raise PageError('bottom lines: %d pages, %d cards, %d bytes' % (len(at), len(cards), len(out)))
    quarter = sorted({w[1] for w in cards[1:]})
    first, step = quarter[0], functools.reduce(math.gcd, [q - quarter[0] for q in quarter]) or 1
    packed = [[0, 0, 0]] + [[w[0], w[2], (w[1] - first) // step] for w in cards[1:]]
    if any(w[1] != w[3] for w in cards) or max(max(p) for p in packed) > 0xFF:
        raise PageError('bottom lines: the cells do not fit the packed table: %s' % cards)
    return Lines(at, out, packed, nkeys, first, step)


Lines = collections.namedtuple('Lines', 'at recs cards nkeys first step')


def line_defs(store, progs):
    """the numbers of the bottom lines for ip/osd/osd_tiles.h"""
    lines, ctx = store.lines, next(p['scene'].ctx for p in progs if p['scene'].line)
    on, off = pack_cell_2bit(0, ctx['ramps']['hint']), pack_cell_blank(ctx['tile_w'], 0)
    ats = [('AT_' + k, v) for k, v in field_at(LINE_FIELDS).items()] + \
        [('ROW_AT_' + k, v) for k, v in field_at(LINE_ROW_FIELDS).items()]
    return dict(lns=len(lines.at), lnb=len(lines.recs), lnc=len(store.line_pack()[0]), lnw=len(lines.cards), lnt=len(store.line_texts),
                lntb=sum(map(len, store.line_pack()[1])), lnr7=LINE_ROW_BY, lnq=lines.first, lnqs=lines.step, lnk=lines.nkeys, lnl=LINE_LETTERS, lnh=sum(n for _, n in LINE_FIELDS),
                lnr=sum(n for _, n in LINE_ROW_FIELDS), lni0=on[0], lni2=on[2], lno0=off[0], lno1=off[1], lno2=off[2],
                lnat='\n'.join('#define OSD_LINE_%-10s %du' % (k.upper(), v) for k, v in ats))


def line_pages(progs):
    """the pages with a bottom line of its own slots, in stream order"""
    return list(dict.fromkeys(p['page'] for p in progs if p['scene'].line))


def row_words(sc, label, orient, cell_h, row_max, index, image):
    """the SRAM words of the glyph cells of item @label, among them those of its value: found by other colours in them"""
    cur = copy.copy(sc)
    cur.rows = [dict(r, cells=list(r['cells'])) for r in sc.rows]
    r0, r1 = sc.items[label]['rows']
    for r in cur.rows[r0:r1]:
        r['cells'] = [('t', c[1], sc.ctx['ramps']['off']) + tuple(c[3:]) if c[0] == 't' else c for c in r['cells']]
    im = sram_image(sram_rows(cur, orient, cell_h, row_max), index)[0]
    return {w for w in range(len(image) // WORD_BYTES)
            if im[w * WORD_BYTES:(w + 1) * WORD_BYTES] != image[w * WORD_BYTES:(w + 1) * WORD_BYTES]}


def draw_look(ctx, image, vals, rec, look, codes=None):
    """@image (words of the page with no row selected) with row record @rec drawn in look number @look, the player's
    rule (ip/osd/osd.c row_put): the colours of its runs, then every cell of its value record; @codes = the cell codes
    of the value shown, None = the menu value"""
    for word, n, role in rec['runs']:
        a, b = ink(ctx, look, role)
        for w in range(word, word + n):
            image[w * WORD_BYTES], image[w * WORD_BYTES + 2] = a, b
    v = next((v for v in vals if v['row'] == rec['row']), None)
    if v:
        for w, c in zip(v['words'], codes or value_codes(v, v['default'])):
            code, role = c if isinstance(c, tuple) else (c, v['codes'][0])
            image[w * WORD_BYTES:(w + 1) * WORD_BYTES] = code_cell(ctx, code, role, look)


def value_codes(v, i):
    """the cell codes ((code, role) pairs) of value index @i of a value record"""
    role, codes = v['codes']
    if not v.get('rec'):
        n = len(v['words'])
        return [(c, role) for c in codes[i * n:(i + 1) * n]]
    return compose_cells(v['rec'], [(c, 2 if k >= GLYPH_DIGITS else role) for k, c in enumerate(codes)], i)


def same_words(image, want, what):
    """PageError when two images of a page differ"""
    if image != want:
        bad = [w for w in range(len(image) // WORD_BYTES)
               if image[w * WORD_BYTES:(w + 1) * WORD_BYTES] != want[w * WORD_BYTES:(w + 1) * WORD_BYTES]] \
            if len(image) == len(want) else 'size'
        raise PageError('%s: the drawn cells differ from the layout at words %s' % (what, bad))


def look_values(v):
    """the value indices a look is proven on: every value is proven on the list page (value_rows, enum_rows)"""
    return sorted({0, v['default'], len(v['values']) - 1}) if v and not v.get('load') else [None]


def at_value(sc, v, i):
    """the scene @sc with value record @v at value index @i, None = as built"""
    if i is None:
        return sc
    if v.get('rec'):
        return value_scene(sc, v['label'], v['values'][i])
    return enum_scene(sc, v['label'], v['choices'][v['default']], v['choices'][i])


def edit_page(data, panel, page, lay, sc, image, orient, vals, sels, index):
    """the change state of the page's rows (osd_design layout_pages(edit=True); STYLE.md "States"): one record for all of
    them, EDIT_ANY, whose two section lists are empty: the player loads the row's text into the slots of the bottom line
    (line_table) and draws the rows (ip/osd/osd.c rows_draw): the other rows' labels dim, the row's cells go to the look of a
    row not selected, the pill goes, its handle comes. Proven for every row
    with a value record against a layout of its own, at its least, its menu and its greatest value. @sc, @image = the page with no row selected"""
    ctx = sc.ctx
    rows = [e for e in sels if e['pill'] and any(v['row'] == e['row'] for v in vals)]
    if page not in D.MENU_PAGES or not rows:
        return []
    cw, ch, _scale = lay['mode']
    row_max = data['limits']['max_row_height']
    states = []
    for e in rows:
        lay_e, sce = page_layout(data, panel, orient, page, edit=True, select={page: e['label']})
        if not sce.ctx['edit']:
            return []  # the board's key set never enters the state (spec/keys/hints.tsv '-')
        if lay_e['mode'] != lay['mode'] or lay_e['pos'][page] != lay['pos'][page] or (sce.w, sce.h) != (sc.w, sc.h):
            raise PageError('%s: %r in change has another cell mode, origin or card size' % (page, e['label']))
        v = next(v for v in vals if v['row'] == e['row'])
        for i in look_values(v):
            cur = at_value(sce, v, i)
            img = sram_image(pad_rows(sram_rows(cur, orient, ch, row_max), sram_rows(sc, orient, ch, row_max), cw),
                             index)[0]
            got = list(image)
            for x in sels:
                draw_look(ctx, got, vals, x, 0 if x is e else 2,
                          value_codes(v, i) if x is e and i is not None else None)
            same_words(got, img, '%s: %r in change' % (page, e['label']))
        wl = {w['n']: turn_window(w, orient, sc.w, sc.h, ctx['tile_w']) for w in fixed_windows(sc)}
        we = {w['n']: turn_window(w, orient, sce.w, sce.h, ctx['tile_w']) for w in fixed_windows(sce)}
        if wl != we:  # STYLE.md "Highlight only in the menu": no pill in the change state either
            raise PageError('%s: %r in change has other windows than the page with no row selected' % (page, e['label']))
        if v.get('rec') and v['rec']['bar']:
            for i in look_values(v):
                cur = at_value(sce, v, i)
                bar_check(cur, v['label'], orient, v['rec'], i)
                cols = {w['n']: w['colour'] for w in cur.windows if w.get('label') == v['label']}
                if cols != {v['rec']['bar']['win']: v['rec']['bar']['col'], D.HANDLE_WINDOW: v['rec']['bar']['hcol']}:
                    raise PageError('%r: the change state draws windows in the colours %s' % (v['label'], cols))
        states.append(dict(row=e['row'], label=e['label'], scene=sce, index=index))
    return [dict(row=EDIT_ANY, on=[], off=[], words=[], index=index, states=states, tiles=0)]


def join_runs(runs, image, keep, most=None):
    """@runs ((first, end) word runs of a list) with the gaps between them written too where that takes less room than
    a section entry: the words of a gap have the same bytes before and after the list. Never over a word of @keep (cells
    the player draws: they may show another value), nor a gap of more than @most words"""
    def size(a, b):
        return len(pack_sec('sram', image[a * WORD_BYTES:b * WORD_BYTES])[1])
    out = []
    for a, b in runs:
        if out:
            p, q = out[-1]
            if (most is None or a - q <= most) and keep.isdisjoint(range(q, a)) and \
                    size(p, b) < size(p, q) + size(a, b) + SEC_BYTES:
                out[-1] = (p, b)
                continue
        out.append((a, b))
    return out


def word_runs(words):
    """runs (first, end) of consecutive SRAM word addresses in the sorted list words"""
    runs, i = [], 0
    while i < len(words):
        e = i
        while e + 1 < len(words) and words[e + 1] == words[e] + 1:
            e += 1
        runs.append((words[i], words[e] + 1))
        i = e + 1
    return runs


def no_consumer():
    """(page, label) of the items no code takes a value from (spec/menu/consumers.tsv `-`): the firmware menu never
    selects them (tools/gen_keys.py fw_pages), so the stream holds no select record for them"""
    rows = D.read_table(os.path.join(ROOT, 'spec', 'menu', 'consumers.tsv'))
    return {(r['page'], r['label']) for r in rows if r['consumer'] == '-'}


def select_rows(data, panel, page, lay, sc, plain, pim, orient, index, recs):
    """select records of the page (SELECT_FIELDS; BL-185 item 3: the cursor reaches every item, not only the
    menu.tsv `selected` one): per row the runs of its glyph cells outside the value records and, of a row the menu can
    select (kind item, not disabled, with a consumer (no_consumer), on the page), the pill's corners. @plain, @pim = the
    page with no row selected. Proven for every row the menu can select against a layout of its own
    (osd_design.select_menu), at its least, its menu and its greatest value: the drawn row (draw_look) and the pill give it, its cell
    mode, origin, card size, map rows and tiles are the page's. Returns (built row or SELECT_NONE, records, the rows the
    menu can select first)."""
    menu = D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)
    built = [n for n, r in enumerate(menu) if r['state'] == 'selected']
    if not built:
        return SELECT_NONE, []
    dead = no_consumer()
    ctx = plain.ctx
    cw, ch, _scale = lay['mode']
    row_max = data['limits']['max_row_height']
    turned = orient == 180
    W = WORD_BYTES
    vwords = {w for v in recs for w in v['words']}
    corners = lambda s: {w['n']: turn_window(w, orient, s.w, s.h, s.ctx['tile_w']) for w in fixed_windows(s)}  # noqa: E731
    base_w, none_w = corners(sc), corners(plain)
    out = []
    for num, r in enumerate(menu):
        label = r['label']
        if r['kind'] not in ('item', 'line') or label not in plain.items:
            continue
        runs = []
        for w in sorted(row_words(plain, label, orient, ch, row_max, index, pim) - vwords):
            role = role_of(ctx, pim[w * W:(w + 1) * W])
            if role is None:
                continue  # the colours of a disabled row: the same in every look
            if runs and runs[-1][0] + runs[-1][1] == w and runs[-1][2] == role:
                runs[-1][1] += 1
            else:
                runs.append([w, 1, role])
        can = r['kind'] == 'item' and r['state'] != 'disabled' and (page, label) not in dead
        rec = dict(row=num, label=label, runs=runs, pill=None)
        out.append(rec)
        if not can:
            continue
        if num >= EDIT_ANY >> 1:
            raise PageError('%s: menu row %d of %r does not fit' % (page, num, label))
        la, sx = page_layout(data, panel, orient, page, select={page: label})
        if la['mode'] != lay['mode'] or la['pos'][page] != lay['pos'][page] or (sx.w, sx.h) != (sc.w, sc.h):
            raise PageError('%s: selecting %r gives another cell mode, origin or card size' % (page, label))
        if {(('turned', k) if turned else k) for k in sx.keys if k[0] != D.LINE_TILE} - set(index):
            raise PageError('%s: selecting %r needs a tile the page does not load' % (page, label))
        v = next((v for v in recs if v['row'] == num), None)
        for i in look_values(v):
            im = sram_image(sram_rows(at_value(sx, v, i), orient, ch, row_max), index)[0]
            got = list(pim)
            draw_look(ctx, got, recs, rec, 1, value_codes(v, i) if i is not None else None)
            same_words(got, im, '%s: %r selected' % (page, label))
        wins = corners(sx)
        if set(wins) != set(none_w) | {PILL_WINDOW} or any(wins[n] != w for n, w in none_w.items()):
            raise PageError('%s: selecting %r changes a window (only the pill may move)' % (page, label))
        pill = wins[PILL_WINDOW]
        # the corner byte is the page program's: the same pill on every row
        if pack_round_word(pill) != pack_round_word(base_w[PILL_WINDOW]):
            raise PageError('%s: the pill of %r has other corners than the page' % (page, label))
        box = G.pack_window_box(pill)
        if box[:W] != [0] * W or box[3 * W:] != G.pack_window_box(base_w[PILL_WINDOW])[3 * W:]:
            raise PageError('%s: the pill of %r has another colour than the page' % (page, label))
        rec['pill'] = box[W:3 * W]
        if v and v.get('rec') and v['rec']['bar']:
            cols = {w['n']: w['colour'] for w in sx.windows if w.get('label') == label}
            if cols != {v['rec']['bar']['win']: v['rec']['bar']['selcol']}:
                raise PageError('%s: the bar of %r selected has the colours %s' % (page, label, cols))
    if not any(e['pill'] and e['row'] == built[0] for e in out):
        raise PageError('%s: the built row cannot be selected' % page)
    if not any(e['pill'] and any(v['row'] == e['row'] for v in recs) for e in out):
        out = [e for e in out if e['pill']]  # no change state (edit_page): no other look for the other rows
    return built[0], sorted(out, key=lambda e: e['pill'] is None)


def gray_rank(mask):
    """position of mask in the reflected Gray code order (neighbours differ in one set: fewer font runs)"""
    n, r = mask, 0
    while n:
        r ^= n
        n >>= 1
    return r


CLASS_BLOCK = 6  # neighbour classes moved together by class_order [finds 3 runs, single classes stop at 4]


def class_order(masks):
    """the tile classes (one mask = the sets that use the tiles) in the order with the fewest font runs: first the
    most runs of one set (every directory of the stream has room for the longest program), then all runs. From the
    Gray code order, the best move of up to CLASS_BLOCK neighbours at a time until none helps (the same input gives the
    same order);
    class 0 (tiles of no set) stays first"""
    sets = [b for b in range(max(masks).bit_length()) if any(m >> b & 1 for m in masks)]

    def cost(seq):
        runs = [sum(1 for a, m in zip([0] + seq, seq) if m >> b & 1 and not a >> b & 1) for b in sets]
        return max(runs), sum(runs)

    seq = sorted((m for m in masks if m), key=gray_rank)
    best, moved = cost(seq), True
    while moved:
        moves = []
        for n in range(1, CLASS_BLOCK + 1):
            for at in range(len(seq) - n + 1):
                block, rest = seq[at:at + n], seq[:at] + seq[at + n:]
                for part in (block, block[::-1]):
                    moves += [(rest[:i] + part + rest[i:]) for i in range(len(rest) + 1)]
        got = min(moves, key=cost)
        moved = cost(got) < best
        if moved:
            best, seq = cost(got), got
    return [0] + seq


def nruns(idx):
    """runs of consecutive numbers in the sorted list idx"""
    return sum(1 for i, v in enumerate(idx) if i == 0 or v != idx[i - 1] + 1)


class Pool(list):
    """the distinct packed tiles: the first `stored` of them lie in the pool banks, the others are pieces of texts
    (names[i] = [((text, em, align), piece), ...]); base = the baseline rows a text is laid out with"""
    stored = 0
    names = ()
    base = {}


text_off = D.strip_off


def text_at(metrics, glyphs, cw, name):
    """[(character, first column)] of the letters of text @name = (text, em, align) in its strip of cells, placed like
    osd_mockup.TileSource: the pen from the metrics table, rounded per letter"""
    text, em, _align = name
    off, out, pen = text_off(metrics, cw, name), [], 0
    for c in text:
        if (em, c) in glyphs:
            out.append((c, D.rnd(pen * em / metrics['upm']) + glyphs[(em, c)][0] + off))
        pen += metrics['glyphs'][ord(c)][0]
    return out


text_tile = D.text_tile


TEXT_WIDER = 0x80   # bit of a letter of a text: the letter before it took one column more than its width
LINE_TEXTS_MAX = 128  # the bit above a text's number says that the keys stand before it (ip/osd/osd_line.c)
LINE_PAIR_LEAST = 4  # a pair takes two bytes, each place saves one
GLYPH_HALF = 0x80    # in a letter's count of byte columns: on a bottom line the pen goes one column more (D.line_step)
LINE_LETTERS = 40    # most letters of a bottom line (ip/osd/osd_line.h: the free end of the page directory)
TEXT_RUN = 8        # most pieces of one entry of a text section: 3 bits; 5 bits hold the first piece


GLYPH_AT_ADV = 3      # byte of a letter's record: the columns the pen goes on
GLYPH_LEN = 0x3F      # row count of a token of a letter's byte column
GLYPH_LITERAL = 0x40  # token: that many bytes follow; without this and the next bit: rows without ink
GLYPH_RUN = 0x80      # token: the byte that follows, in that many rows


@functools.lru_cache(maxsize=None)
def pack_glyph_col(col):
    """the shortest tokens of one plane of a letter's byte column (a tuple of its rows, all of them covered); of equal
    ones the first found, runs before literals"""
    best = [()] * (len(col) + 1)
    for i in range(len(col) - 1, -1, -1):
        cand = []
        for j in range(len(col), i, -1):
            n, part = j - i, col[i:j]
            if len(set(part)) == 1:
                cand.append(((n,) if not part[0] else (GLYPH_RUN | n, part[0])) + best[j])
            cand.append((GLYPH_LITERAL | n,) + part + best[j])
        best[i] = min(cand, key=len)
    return best[0]


class TextStore:
    """the letters and the texts in flash (ip/osd/osd_text.c): glyph record = byte columns, rows, first row in the cell,
    whole columns the pen goes on, first column from the pen (signed), then per byte column its rows of bit plane 0 and
    of plane 1 (leftmost pixel = bit 7), each packed by pack_glyph_col(); a space has no byte column; text record = column
    of the pen, letter count, then per letter its glyph number, with TEXT_WIDER where the rounded pen went on by one
    column more"""

    def __init__(self, data, glyphs, pool, cell):
        self.metrics, self.glyphs, self.pool, self.cell = data['metrics'], glyphs, pool, cell
        # text 0 is empty: no entry of a text section starts with a zero byte, so no zero run of its packed bytes
        # holds more than one byte and the player ends an entry before it takes the next one
        self.text_no, self.glyph_no, self.texts, self.gdata = {}, {}, [[0, 0]], []
        self.pieces = {}
        self.lines = None       # line_table
        self.line_no, self.line_texts, self.line_codes, self.line_runs, self.packed_lines = {}, [''], [[]], {}, None
        for i in range(pool.stored, len(pool)):
            for name, piece in pool.names[i]:
                self.pieces.setdefault(name, {})[piece] = i

    def number(self, name):
        if name not in self.text_no:
            letters = text_at(self.metrics, self.glyphs, self.cell[0], name)
            em = name[1]

            def drawn(base):  # every piece the pages use equals its tile of the tile file
                return all(pack_tile_2bit(text_tile(self.glyphs, self.cell, letters, em, base, p), *self.cell) ==
                           self.pool[i] for p, i in self.pieces[name].items())
            base = [b for b in sorted(self.pool.base[name]) if drawn(b)]
            if not base:
                raise PageError('text %r: its letters do not give the tiles of the tile file' % (name,))
            self.add(name, base[0])
        return self.text_no[name]

    def add(self, name, base):
        """the record of text @name, its letters on baseline row @base"""
        rec = [text_off(self.metrics, self.cell[0], name), len(name[0])] + self.letters(name, base)
        self.text_no[name] = len(self.texts)
        self.texts.append(rec)
        if len(self.texts) > 256:
            raise PageError('more than 256 texts')

    def letters(self, name, base):
        """the letters of text @name = (text, em, align) on baseline row @base as numbers, with TEXT_WIDER where the pen went on by one
        column more than the letter before says"""
        text, em, _align = name
        rec, pen, x0 = [], 0, 0
        for c in text:
            x = D.rnd(pen * em / self.metrics['upm'])
            more = x - x0 - (self.gdata[rec[-1] & ~TEXT_WIDER][GLYPH_AT_ADV] if rec else 0)
            if more not in (0, 1):
                raise PageError('text %r: letter %r stands %d columns off' % (name, c, more))
            rec.append(self.glyph(em, c, base) | (TEXT_WIDER if more else 0))
            pen, x0 = pen + self.metrics['glyphs'][ord(c)][0], x
        return rec

    def line(self, text, em, base):
        """the number of @text of a bottom line (osd_design.LINE_TILE), from 1 on: these texts are records of their own (line_pack), beside
        ip/osd/osd_line.c, whose tiles are put together from the letters in bank 3"""
        if text not in self.line_no:
            self.line_no[text] = len(self.line_texts)
            self.line_texts.append(text)
            self.line_codes.append([self.glyph(em, c, base) for c in text])
            if len(self.line_texts) > LINE_TEXTS_MAX or len(text) > LINE_LETTERS:
                raise PageError('bottom line %r: %d texts, %d letters' % (text, len(self.line_texts), len(text)))
        return self.line_no[text]

    def line_run(self, texts, em, base):
        """the number of the first of @texts, which get numbers one after another: a row's text, then those of its choices"""
        run = tuple(texts)
        if run not in self.line_runs:
            self.line_runs[run] = len(self.line_texts)
            for t in texts:
                self.line_no.pop(t, None)
                self.line(t, em, base)
        return self.line_runs[run]

    def line_pack(self):
        """(pairs, records): the texts of the bottom lines with a code from the count of letters up for a pair of codes that comes
        often, pairs[code - count] = the two; a record = its count of codes, the codes"""
        if self.packed_lines is None:
            seqs, pairs = [list(s) for s in self.line_codes], []
            while len(self.gdata) + len(pairs) < 256:
                got = collections.Counter()
                for s in seqs:
                    i = 0
                    while i < len(s) - 1:
                        got[(s[i], s[i + 1])] += 1
                        i += 2 if s[i:i + 3] == s[i:i + 1] * 3 else 1
                n, pair = max(((n, tuple(-c for c in p)) for p, n in got.items()), default=(0, None))
                if n < LINE_PAIR_LEAST:
                    break
                pair, code = [-c for c in pair], len(self.gdata) + len(pairs)
                pairs.append(pair)
                for s in seqs:
                    i = 0
                    while i < len(s) - 1:
                        if s[i:i + 2] == pair:
                            s[i:i + 2] = [code]
                        i += 1
            self.packed_lines = pairs, [[len(s)] + s for s in seqs]
        return self.packed_lines

    def glyph(self, em, c, base):
        if (em, c, base) not in self.glyph_no:
            left, top, rows = self.glyphs.get((em, c), (0, base, []))
            if not rows and c != ' ':
                raise PageError('no letter %r at size %d' % (c, em))
            cols = -(-len(rows[0]) // 8) if rows else 0
            if len(rows) > GLYPH_LEN or not -128 <= left < 128:
                raise PageError('letter %r: %d rows, first column %d' % (c, len(rows), left))
            more = GLYPH_HALF if D.line_step(self.metrics, c, em) > self.metrics['glyphs'][ord(c)][0] * em // self.metrics['upm'] else 0
            rec = [cols | more, len(rows), base - top, self.metrics['glyphs'][ord(c)][0] * em // self.metrics['upm'], left & 0xFF]
            for b in range(cols):
                for k in range(2):
                    rec += pack_glyph_col(tuple(sum((v >> k & 1) << 7 - x for x, v in enumerate(r[8 * b:8 * b + 8]))
                                                for r in rows))
            self.glyph_no[(em, c, base)] = len(self.gdata)
            self.gdata.append(rec)
            if len(self.gdata) > TEXT_WIDER:
                raise PageError('more than %d letters' % TEXT_WIDER)
        return self.glyph_no[(em, c, base)]

    def entries(self, idx):
        """the bytes of a text section that puts the pool tiles @idx into glyph slots one after another: per run of
        pieces of one text its number and first piece << 3 | pieces - 1"""
        out, i = [], 0
        while i < len(idx):
            best = None
            for name, p in self.pool.names[idx[i]]:
                n = 1
                while n < TEXT_RUN and i + n < len(idx) and (name, p + n) in self.pool.names[idx[i + n]]:
                    n += 1
                if best is None or n > best[0]:
                    best = (n, name, p)
            n, name, p = best
            if p > 31:
                raise PageError('text %r: more than 32 cells' % (name,))
            out += [self.number(name), p << 3 | n - 1]
            i += n
        return out

    def size(self):
        """flash bytes with the two offset tables and the bit-reverse table"""
        return sum(len(r) + 2 for r in self.texts + self.gdata) + len(bit_rev_table())


def tiles_of(pool, raw):
    """the pool tiles a tile section uploads: ('pool', first, end) or ('text', tile numbers)"""
    return [pool[i] for i in (raw[1] if raw[0] == 'text' else range(raw[1], raw[2]))]


def text_secs(secs, pool, wpt):
    """the pool sections of @secs whose tiles are pieces of texts become text sections: ('text', word address, ('text',
    pool tiles)), one for all tiles whose glyph slots follow each other"""
    out = []
    for sink, addr, raw in secs:
        if not isinstance(raw, tuple) or raw[2] <= pool.stored:
            out.append((sink, addr, raw))
            continue
        if raw[1] < pool.stored:
            out.append((sink, addr, (raw[0], raw[1], pool.stored)))
        i0 = max(raw[1], pool.stored)
        sink, addr = {'sram': 'text', 'sram_turn': 'text_turn'}[sink], addr + (i0 - raw[1]) * wpt
        idx = tuple(range(i0, raw[2]))
        if out and out[-1][0] == sink and out[-1][1] + len(out[-1][2][1]) * wpt == addr:
            out[-1] = (sink, out[-1][1], ('text', out[-1][2][1] + idx))
        else:
            out.append((sink, addr, ('text', idx)))
    return out


def tile_pool(data, panel, tiles, pages):
    """the tiles of every page set, each distinct tile once (no stored 180 sets, landscape and
    portrait sets share their equal tiles). Sets = (page, orientation 0 / 90 / 270); 180 plays the 0 set turned.
    The names a page does not show (scene.load_keys, load_row) are in the pool too, outside the set's runs. Returns pool (packed tiles), {(page, orient): (glyph index of each key, runs, pool index of each key and
    alt key)}."""
    sets, alts, packed = [], [], {}
    for page in pages:
        for o in (0, 90, 270):
            lay, sc = page_layout(data, panel, o, page)
            cw, ch = lay['mode'][:2]
            ks = sorted((k for k in sc.keys if k[0] != D.LINE_TILE), key=D.key_text)
            alt = sorted(sc.load_keys, key=D.key_text)
            drawn = tiles.layout(lay) if isinstance(tiles, (LetterTiles, NamedTiles)) else tiles
            for k in ks + alt:
                packed[(page, o, k)] = tuple(pack_tile_2bit(drawn[k], cw, ch))
            sets.append(((page, o), ks))
            alts.append(((page, o), alt))
    member = {}
    for si, ((page, o), ks) in enumerate(sets):
        for k in ks:
            member.setdefault(packed[(page, o, k)], 0)
            if k[0] != D.EMPTY_TILE:
                member[packed[(page, o, k)]] |= 1 << si
    for (page, o), ks in alts:  # a name not shown: in flash only, uploaded with the choice (load_row)
        for k in ks:
            member.setdefault(packed[(page, o, k)], 0)
    # tiles that are only a piece of a text are put together on the chip (text_secs): behind the stored ones, a text's
    # tiles in reading order, so a page's text tiles follow each other in its glyph slots
    names, base = {}, {}
    for page in pages:
        for o in (0, 90, 270):
            lay, sc = page_layout(data, panel, o, page)
            for k in sorted(sc.keys | sc.load_keys, key=D.key_text):
                if k[0] == D.LINE_TILE:
                    continue
                t = packed[(page, o, k)]
                names.setdefault(t, [])
                if k[0] != 's' or not any(t):  # a digit or slider tile; a clear tile is two bytes stored
                    names[t] = None
                    continue
                base.setdefault(k[1:4], set()).add(D.baseline_row(lay['mode'][1], k[2], data['metrics'], lay['chars']))
                if names[t] is not None and (k[1:4], k[4]) not in names[t]:
                    names[t].append((k[1:4], k[4]))
    stored = {t for t in member if not names[t]}
    rank = {m: i for i, m in enumerate(class_order({member[t] for t in stored}))}
    order = sorted(stored, key=lambda t: (rank[member[t]], t)) + sorted(set(member) - stored, key=lambda t: names[t][0])
    # the tiles of a name not shown have no set (mask 0, class 0): they sort before every set tile, so they never
    # split a set's run; checked: each set has the runs it has in the order without them
    plain = [t for t in order if member[t] and t in stored]
    for si in range(len(sets)):
        if nruns([i for i, t in enumerate(order) if member[t] >> si & 1 and t in stored]) != \
                nruns([i for i, t in enumerate(plain) if member[t] >> si & 1]):
            raise PageError('the tiles of a name split the font runs of set %r' % (sets[si][0],))
    pool = Pool(list(t) for t in order)
    pool.stored, pool.names, pool.base = len(stored), [names[t] for t in order], base
    font = {}
    load = [r for p, label in D.LOAD_CHOICES for r in D.load_menu(data['menu_path'], p, D.RELEASE_VERSION) if r['label'] == label]
    for si, ((page, o), ks) in enumerate(sets):
        mine = [i for i, t in enumerate(order) if member[t] >> si & 1]
        glyph = {order[i]: g for g, i in enumerate(mine)}
        runs, g = [], 0
        while g < len(mine):
            e = g
            while e + 1 < len(mine) and mine[e + 1] == mine[e] + 1:
                e += 1
            runs.append((g, mine[g], mine[e] + 1))
            g = e + 1
        pos = {t: i for i, t in enumerate(order)}
        allk = ks + dict(alts)[(page, o)]
        gidx = {k: glyph[packed[(page, o, k)]] for k in ks if k[0] != D.EMPTY_TILE}
        own = {glyph[packed[(page, o, k)]] for k in ks if k[0] == 's' and k[3] == 'right' and
               (page, k[1]) in [(r['page'], r['value']) for r in load]}
        for k in (k for k in ks if gidx.get(k) in own and not (k[3] == 'right' and (page, k[1]) in
                                                               [(r['page'], r['value']) for r in load])):
            gidx[k] = len(mine)
            runs.append((len(mine), pos[packed[(page, o, k)]], pos[packed[(page, o, k)]] + 1))
            mine.append(pos[packed[(page, o, k)]])
        for g, k in enumerate((k for k in ks if k[0] == D.EMPTY_TILE), len(mine)):
            gidx[k] = g  # equal tiles, but a name loaded later needs a slot for each; page_program clears them
        line = page_layout(data, panel, o, page)[1].line
        if line:        # the first slots of the page are the bottom line's
            gidx = {k: g + line.n for k, g in gidx.items()}
            runs = [(g + line.n, a, b) for g, a, b in runs]
        font[(page, o)] = (GlyphIndex(gidx), runs,
                           {k: pos[packed[(page, o, k)]] for k in allk})
    l0 = page_layout(data, panel, 0, pages[0])[1].keys
    l180 = page_layout(data, panel, 180, pages[0])[1].keys
    if {k for k in l0 if k[0] != D.LINE_TILE} != {k for k in l180 if k[0] != D.LINE_TILE}:
        raise PageError('the 180 page loads other tiles than the 0 page: the run-time turn needs the same set')
    for page in pages:
        font[(page, 180)] = font[(page, 0)]
    return pool, font


def spill_secs(progs, room, low, most=POOL_AT):
    """{packed bytes: (bank, offset inside its part)} of the sections of at least SPILL_MIN bytes that go behind the
    tiles of the pool banks: the largest first, each into the first bank with room (@room = {bank: (bytes used, bytes
    it holds)}), until LOW_ROOM bytes are free below POOL_AT in bank 2 (@low bytes with none out) and it holds @most
    bytes at the most"""
    used = {bank: u for bank, (u, _) in room.items()}
    big = set()
    for p in progs:
        lists = [p['secs']] + [e[k] for e in p['edits'] for k in ('on', 'off')]
        for secs in lists + (p['load']['lists'] if p['load'] else []):
            big |= {pack_sec(sink, raw)[1] for sink, _a, raw in secs if not isinstance(raw, tuple)}
    out = {}
    for z in sorted((z for z in big if len(z) >= SPILL_MIN), key=lambda z: (-len(z), z)):
        bank = next((b for b, (_, n) in room.items() if used[b] + len(z) <= min(n, PART_END)), None)
        if low > min(POOL_AT - LOW_ROOM, most) and bank is not None:
            out[z] = (bank, used[bank])
            used[bank] += len(z)
            low -= len(z)
    return out


def bank2_part(progs, tile_at, spill, store, dir_bytes):
    """(directories, blocks) of the stream's bank 2 part; tile_at = (bank, offset inside its part, bytes) of each stored
    tile, the packed sections of @spill lie in the pool banks, @store numbers the texts of the text sections"""
    off0, body = dir_bytes * len(progs), []
    where, dirs = {}, []

    def put(raw):
        """bytes into the body, each equal block once; (offset, length)"""
        key = tuple(raw)
        if key not in where:
            where[key] = (off0 + len(body), len(raw))
            body.extend(raw)
        return where[key]

    def entries(secs):
        out = []
        for sink, addr, raw in secs:
            if isinstance(raw, tuple) and raw[0] == 'pool':
                run = tile_at[raw[1]:raw[2]]
                bank, off, n = run[0][0], run[0][1], sum(t[2] for t in run)
            else:
                sink, z = pack_sec(sink, store.entries(raw[1]) if isinstance(raw, tuple) else raw)
                bank, (off, n) = (spill[z][0], (spill[z][1], len(z))) if z in spill else (STREAM_BANK, put(z))
            out += put_fields(SEC_FIELDS, what=SINKS.index(sink) | bank << SEC_BANK_SHIFT, addr=addr, off=off, len=n)
        return out

    for p in progs:
        d = []
        for v in (p['map_base'], p['glyph_base'], p['pos_h'], p['pos_v']):
            d += [v >> 8, v & 0xFF]
        d += [p['flags'], len(p['secs'])]
        vals = p['values'] + p['hides'] + p['enums']
        vt = value_table(vals, put, p['load'] and put(load_table(p['load'], put, entries))[0]) if vals else 0
        d += [vt >> 8, vt & 0xFF]
        et = 0
        if p['edits']:
            t = [len(p['edits'])]
            for e in p['edits']:
                on = put([len(e['on'])] + entries(e['on']))[0]
                off = put([len(e['off'])] + entries(e['off']))[0]
                pon, poff = (place_record(e[k], put) if e.get(k) else 0 for k in ('places_on', 'places_off'))
                t += put_fields(EDIT_FIELDS, row=e['row'], on=on, off=off, pon=pon, poff=poff, walk=e.get('walk', 0))
            et = put(t)[0]
        pt = place_record(p['places'], put)
        dt = digit_table(p['digits'], put) if p['digits'] else 0
        st = 0
        if p['selects']:
            t = [p['sel_built'], len(p['selects']), sum(e['pill'] is not None for e in p['selects'])]
            for e in p['selects']:
                runs = put([b for w, n, role in e['runs'] for b in put_fields(RUN_FIELDS, word=w, count=n, role=role)])[0]
                t += put_fields(SELECT_FIELDS, row=e['row'], nruns=len(e['runs']), runs=runs, pill=e['pill'] or [0] * 6)
            st = put(t)[0]
        d += [et >> 8, et & 0xFF, pt >> 8, pt & 0xFF, dt >> 8, dt & 0xFF, st >> 8, st & 0xFF] + entries(p['secs'])
        dirs += d + [0] * (dir_bytes - len(d))
    return dirs, body


def program_stream(data, pages=None):
    """the page stream (Stream): in bank 2 one directory per page x orientation (index = page x 4 + orientation / 90),
    then the other zero-run sections and tables (equal blocks stored once); from POOL_AT the pool banks: the tiles that
    are not pieces of a text (each distinct tile once, packed tile by tile so a run of tiles is a valid zero-run
    stream) and large sections. The letters and texts (stream.store) lie beside the first pool bank's part"""
    pages = pages or stream_pages(data)
    panel = board_profile(data)
    tiles, glyphs = tile_source(data, panel)
    pool, font = tile_pool(data, panel, tiles, pages)
    progs = [page_program(data, panel, o, page, font[(page, o)]) for page in pages for o in D.ORIENTS]
    wpt = len(pool[0]) // WORD_BYTES if pool else 1
    lists = [(p, 'secs') for p in progs] + [(e, k) for p in progs for e in p['edits'] for k in ('on', 'off')] + \
        [(p['load']['lists'], i) for p in progs if p['load'] for i in range(len(p['load']['lists']))]
    store = TextStore(data, glyphs, pool, progs[0]['mode'][:2])
    for at, k in lists:
        at[k] = text_secs(at[k], pool, wpt)
        for _s, _a, raw in at[k]:
            if isinstance(raw, tuple) and raw[0] == 'text':
                store.entries(raw[1])  # numbers its texts: the store is whole before the banks are filled
    store.lines = line_table(data, progs, store)
    for p in progs:
        if p['scene'].line:
            p['flags'] |= line_pages(progs).index(p['page']) + 1 << FLAG_LINE_SHIFT
    packed = [zr_pack(t) for t in pool[:pool.stored]]
    rooms = D.pool_rooms(banks=data['pool_banks'], inputs=data['inputs'])
    rooms[0] -= store.size()
    most = committed_sizes(data) if panel.get('made') and data['inputs'] not in D.VGA_INPUTS else None
    if most:                    # bank 7 has other tenants: what is sure to link is what the committed stream takes there
        rooms[-1] = min(rooms[-1], most[1])
    parts, banks = pool_parts([len(t) for t in packed], rooms, data['pool_banks'])
    for at, k in lists:
        at[k] = split_pool_secs(at[k], banks, wpt)
    dir_bytes = DIR_HEAD + SEC_BYTES * sec_max(progs)
    chunk, tile_at = {bank: [] for bank in data['pool_banks']}, []
    for t, bank in zip(packed, banks):
        tile_at.append((bank, len(chunk[bank]), len(t)))
        chunk[bank] += t
    spill = spill_secs(progs, {bank: (len(chunk[bank]), n) for bank, n in zip(data['pool_banks'], rooms)},
                       sum(len(x) for x in bank2_part(progs, tile_at, {}, store, dir_bytes)),
                       *(most[:1] if most else ()))
    for z, (bank, off) in spill.items():
        assert off == len(chunk[bank])
        chunk[bank] += z
    dirs, body = bank2_part(progs, tile_at, spill, store, dir_bytes)
    if len(dirs) + len(body) > POOL_AT:
        raise PageError('bank 2 part of the stream: %d bytes above POOL_AT' % (len(dirs) + len(body) - POOL_AT))
    if most and len(dirs) + len(body) > most[0]:
        raise PageError('bank 2 part of the stream: %d bytes, there is room for %d' % (len(dirs) + len(body), most[0]))
    st = Stream(dirs + body + [0xFF] * (POOL_AT - len(dirs) - len(body)))
    st.low, st.parts, st.store = len(dirs) + len(body), [], store
    for bank in data['pool_banks']:
        st.parts.append((bank, len(st), len(chunk[bank])))
        st += chunk[bank]
    st.pool = len(st) - POOL_AT
    return st, progs, dir_bytes, len(pool)


def committed_dir(data):
    """the folder of the committed stream with the menu of @data"""
    name = data['inputs'] or D.second_stream(data['keys'])
    return os.path.join(VARIANT_DIR, name, 'ip', 'osd') if name else os.path.join(ROOT, 'ip', 'osd')


def committed_sizes(data):
    """(bytes in bank 2, bytes in the last pool bank) of the committed stream with the same menu"""
    with open(os.path.join(committed_dir(data), 'osd_tiles.h'), encoding='utf-8') as f:
        have = {k: int(v) for k, v in re.findall(r'^#define (OSD_TILE_\w+)\s+(\d+)u', f.read(), re.M)}
    return have['OSD_TILE_PACKED_BYTES'], have['OSD_TILE_POOL%d_BYTES' % data['pool_banks'][-1]]


def gen_fitting_files(inputs):
    """gen_tile_files() of the panel. A panel no pages were drawn for has the largest text whose stream can be made and fits the code
    banks: one size smaller until it does"""
    profile = None
    while True:
        data = D.load_all(inputs=inputs)
        if profile:
            data['profile'] = profile
        try:
            return gen_tile_files(data)
        except PageError as e:      # no room, or two tiles that happen to be equal at this size
            profile = board_profile(data)
            if not profile.get('made'):
                raise
            em = profile['em_max'] - 1
            print('gen_osd_page: text of %d pixels: %s; one size smaller' % (em + 1, e), flush=True)
            try:
                profile = D.made_profile(data, profile['name'], profile['w'], profile['h'], profile['diag_in'], em)
            except D.LayoutError as e2:
                raise PageError('%s; and smaller text is too small to read: %s' % (e, e2)) from None


def gen_tile_files(data):
    stream, progs, dir_bytes, npool = program_stream(data)
    cw, ch, scale = progs[0]['mode']
    pages = stream_pages(data)
    qp = [p for p in progs if p['page'] == 'quick']
    if not qp or len(qp[0]['values']) != 1:
        raise PageError('the quick page must hold exactly one range item')
    qv = qp[0]['values'][0]
    tile_bytes = len(pack_tile_2bit([[0] * cw] * ch, cw, ch))
    step_out = G.driver_items()['page_step_bytes']   # driver.tsv: L6 step time measured in emu2 + flash fetches
    nsec = sec_max(progs)
    if DIR_HEAD + SEC_BYTES * nsec > dir_bytes or max(VALUE_REC, EDIT_REC, DIGIT_REC, SELECT_REC) > READ_BYTES:
        raise PageError('directory or value record larger than the player reads')
    first, nregs = regs_window()
    # unpacked bytes of the smallest program: a pool run is whole tiles, every other section its own bytes
    def out_bytes(raw):
        return tile_bytes * (raw[2] - raw[1] if raw[0] == 'pool' else len(raw[1])) if isinstance(raw, tuple) else len(raw)
    least = min(sum(out_bytes(raw) for _s, _a, raw in p['secs']) for p in progs)
    if (cw, ch) != BIG_CELL:
        raise PageError('ip/osd/osd_text.c puts text together in %d x %d cells only' % BIG_CELL)
    if tile_bytes > 255:
        raise PageError('tile of %d bytes: the turn buffer counter of ip/osd/osd.c is 8 bits' % tile_bytes)
    vcells = max([len(v['words']) for p in progs for v in p['values'] + p['hides'] + p['enums']] + [0])
    vrows = max(len(p['values'] + p['hides'] + p['enums']) for p in progs)
    if vcells * (2 * WORD_BYTES + VALUE_WORD_BYTES) + GLYPH_COUNT * WORD_BYTES > tile_bytes:
        raise PageError('a value change of %d cells and the glyph words: more than the tile buffer of the player '
                        'holds' % vcells)
    bars = [[v['rec']['bar'] and v['rec']['bar']['win'] for v in p['values']] for p in progs]
    if any(b[:sum(map(bool, b))] != list(D.BAR_WINDOWS[:sum(map(bool, b))]) for b in bars):
        raise PageError('the range items of a page are not its first value records with the bar windows in order')
    loads = {(p['load']['row'], len(p['load']['choices']), p['load']['built']) for p in progs if p['load']}
    if len(loads) != 1:
        raise PageError('the player has one row of loaded names, the stream has %s' % sorted(loads))
    lrow, lcnt, lbuilt = loads.pop()
    h = """/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Generated by tools/gen_osd_page.py --tiles from spec/osd/ (style.tsv, %(tf)s) for the board
 * panel profile %(pn)s, pages %(page)s, orientations 0 / 90 / 180 / 270; do not edit (make osd).
 * Code bank 2 = the OSD data bank (docs/banking.md "Bank 2"): read only through osd_tile_read; the tile
 * pool is in code bank 3 (ip/osd/osd_pool.c, docs/banking.md "Bank 3"), read only through osd_pool_read.
 *
 * The stream holds one page program per page and orientation (index = page x OSD_PG_ORIENTS +
 * orientation / 90): a directory of
 * OSD_PG_DIR_BYTES at index x OSD_PG_DIR_BYTES (map base, font base, origin h in position steps,
 * origin v in lines: 16 bits each, high byte first; flags; section count), then the sections
 * (sink, code bank, target address, offset in that bank's part, length; OSD_PG_SEC_BYTES each). A section is a
 * zero-run stream that the player of ip/osd/osd.c unpacks into its sink. 90 / 270 use the chip's
 * auto rotation of the map plane (map padded to the card box), 180 is laid out by this generator
 * (spec/osd/page_hash.md v2 generator rules) and plays the tiles of the 0 page through the sink
 * SRAM_TURN, which turns each tile while it is written (osd_tile_turn). The tile pool holds each
 * distinct tile of all pages and orientations once, but no text: the sinks TEXT and TEXT_TURN take
 * entries of two bytes (text number, never 0; first piece << OSD_PG_TEXT_FIRST_SHIFT | pieces
 * - 1; a piece = one tile of the text's strip), and osd_text_tile() puts each tile together from
 * single letters (osd_glyph, osd_text in code bank 3). The sink SRAM_MAP takes map words, each XORed
 * with the word before it, the first with 0 (map_xor).
 */
#ifndef SILMA_IP_OSD_OSD_TILES_H
#define SILMA_IP_OSD_OSD_TILES_H

#include "port/compiler.h"

/* page programs in the stream: pages x orientations */
#define OSD_PG_PAGES         %(np)du
#define OSD_PG_ORIENTS       4u
%(pnames)s
#define OSD_PG_DIR_BYTES     %(db)du
#define OSD_PG_DIR_HEAD      %(dh)du
#define OSD_PG_SEC_BYTES     %(sb)du
#define OSD_PG_SEC_MAX       %(smax)du /* most sections of one program */
#define OSD_PG_LIST_MAX      %(lmax)du /* most sections of one section list */
/* section entry byte offsets, WHAT = sink + code bank << 4 [gen_osd_page.py SEC_FIELDS] */
%(secat)s
#define OSD_PG_SEC_SINK_MASK 0x%(sinkm)02Xu
#define OSD_PG_SEC_BANK_SHIFT %(bankat)du
/* packed bytes read from code bank 2 per call: the player's buffer [READ_BYTES] */
#define OSD_PG_READ_BYTES    %(rb)du
/*
 * the only registers the register sink writes: corner profiles OSD_ROUND_PROF8 .. PROF32 of
 * spec/chip/%(chip)s/regs.tsv, back to back [regs_window]. The power-on values
 * equal the generator bytes and a first byte poked to 0 changes the D CRC
 */
#define OSD_PG_REGS_FIRST    %(rfn)s_REG /* chip_fields.h */
#define OSD_PG_REGS_BYTES    %(rn)du
/* directory byte offsets [gen_osd_page.py program_stream] */
#define OSD_PG_AT_MAP_BASE   0u
#define OSD_PG_AT_FONT_BASE  2u
#define OSD_PG_AT_POS_H      4u
#define OSD_PG_AT_POS_V      6u
#define OSD_PG_AT_FLAGS      8u
#define OSD_PG_AT_NSEC       9u
#define OSD_PG_AT_VALUES     10u
#define OSD_PG_AT_EDITS      12u
#define OSD_PG_AT_PLACES     14u
#define OSD_PG_AT_DIGITS     16u
#define OSD_PG_AT_SELECT     18u
/*
 * place record at OSD_PG_AT_PLACES (OSD_PG_PLACE_REC bytes): stream offset of a map of OSD_PG_PLACES
 * bytes (one per preset of spec/osd/STYLE.md "Position": h index << 4 | v index), then OSD_PG_PLACE_VALS
 * origin h values (position steps) and OSD_PG_PLACE_VALS origin v values (lines), 16 bits each, in the
 * panel frame of the program's orientation [gen_osd_page.py place_record, osd_design.py
 * place_origin; open OF-OSD-ROTATE at 90 / 270]
 */
#define OSD_PG_PLACES        %(npl)du
#define OSD_PG_PLACE_VALS    %(pv)du
#define OSD_PG_PLACE_REC     %(prec)du
#define OSD_PG_PLACE_AT_MAP  0u
#define OSD_PG_PLACE_AT_H    2u
#define OSD_PG_PLACE_AT_V    %(pav)du
#define OSD_PG_PLACE_VAL_BYTES 2u    /* one origin value, high byte first */
#define OSD_PG_PLACE_H_SHIFT 4u      /* map byte: h index in the high half */
#define OSD_PG_PLACE_V_MASK  0x0Fu   /* map byte: v index in the low half */
#define OSD_PG_PLACE_DEFAULT %(pdef)du /* style.tsv osd_position */
#define OSD_PG_PLACE_QUICK   %(pquick)du /* style.tsv quick_position */
#define OSD_PG_PLACE_CENTRE  %(pcentre)du /* the questions of the first start */
/*
 * compact card of a picture item (menu.tsv picture = yes, USER Amendment 15): its edit record has
 * the row number | OSD_PG_ROW_COMPACT
 * [gen_osd_page.py card_compact]
 */
#define OSD_PG_ROW_COMPACT   0x%(crow)02Xu
/*
 * quick card item: menu row, value count, menu value index, first value and step (value of index
 * i = FIRST + i x STEP, the unit osd_page_value takes) [values.tsv]
 */
#define OSD_PG_QUICK_ROW     %(qrow)du
#define OSD_PG_QUICK_COUNT   %(qcnt)du
#define OSD_PG_QUICK_MENU    %(qmenu)du
#define OSD_PG_QUICK_FIRST   %(qfirst)du
#define OSD_PG_QUICK_STEP    %(qstep)du
/*
 * value table at OSD_PG_AT_VALUES (0 = none): a count byte, then OSD_PG_VALUE_REC bytes per range
 * item (menu row number, first value, step, last value index, cell count, index of the menu value,
 * offset of the cells' SRAM words, data offset, track cells, max - min, role of the cells; offset of its
 * bar record). A cell is one byte, its glyph number, or OSD_PG_CELL_BLANK = a clear blank; its colours are those
 * of its role in the look the row shows (osd_cells). Track cells 0: an index
 * record, data = the cells of every value; its bar field is 0, or the offset of its load table (OSD_PG_LOAD_*). Else a drawn record (a number item): its words are the
 * track cells, then the digit cells; data = its glyphs: OSD_PG_GLYPH_DIGITS digit codes
 * (0-9, OSD_PG_GLYPH_BLANK), then the track cells OSD_PG_GLYPH_*: the left end empty and with its
 * round end filled, the middle, the right end empty and filled; the player composes a value's cells
 * [value_table, compose_cells]
 */
#define OSD_PG_VALUE_REC     %(vr)du
/* value record byte offsets [gen_osd_page.py VALUE_FIELDS] */
%(valat)s
/*
 * roles of glyph cells and looks of a row; ink number = look * OSD_PG_LOOK_INKS + role (osd_ink).
 * OSD_PG_ROLE_TWO: a record with labels and values, these with OSD_PG_CELL_VALUE in their cell byte; its
 * ink is that of a label
 * [gen_osd_page.py ROLES, LOOKS]
 */
%(roles)s
#define OSD_PG_ROLE_TWO       %(nroles)du
#define OSD_PG_LOOK_INKS      %(ninks)du
%(looks)s
#define OSD_PG_LOOKS          %(nlooks)du
#define OSD_PG_INK_BYTES      2u /* bytes 0 and 2 of a glyph cell */
#define OSD_PG_CELL_VALUE     0x%(cval)02Xu
#define OSD_PG_CELL_BLANK     0x%(cblank)02Xu
#define OSD_PG_VAL_WORD_BYTES %(vwb)du /* an SRAM word address of the words block, high byte first */
#define OSD_PG_VAL_MENU      0x%(vm)02Xu /* shown value = the menu value; above every value index */
#define OSD_PG_VALUE_ROWS    %(vn)du /* most range items (+ hidden rows) of one page */
/* value index of a hidden row's record (gen_osd_page.py HIDE_ROWS) [hide_rows] */
#define OSD_PG_ROW_OFF       0u /* every cell of the row a clear blank (short card) */
#define OSD_PG_ROW_ON        1u /* the row as built */
#define OSD_PG_VALUE_CELLS   %(vc)du /* most cells of one value change */
#define OSD_PG_GLYPH_DIGITS  %(gd)du
#define OSD_PG_GLYPH_WORDS   %(gw)du /* glyph words of a drawn record */
#define OSD_PG_GLYPH_BLANK   %(gb)du
%(spos)s
/*
 * the row whose names are loaded one at a time (load_row): the list page has glyph slots for one
 * name, OSD_PG_LOAD_BUILT after its page program. Load table: per choice the 16-bit offset of the
 * section list that puts its name's tiles there. Value index = the choice on the row's compact card,
 * which has every name; the menu index = the list page's cells [load_row, load_lists]
 */
#define OSD_PG_LOAD_ROW      %(lrow)du
#define OSD_PG_LOAD_COUNT    %(lcnt)du
#define OSD_PG_LOAD_BUILT    %(lbuilt)du
#define OSD_PG_LOAD_AT_BYTES 2u /* one offset of the load table, high byte first */
/*
 * bar record of a drawn record: the fill of its track between the round ends is window OSD_PG_BAR_AT_WIN
 * over the characters, one pixel fine, and the value-edit handle window OSD_PG_BAR_HANDLE. Axis: the fill
 * end moves along y (OSD_PG_BAR_VERTICAL), towards smaller coordinates (OSD_PG_BAR_DOWN). cap = pixels of a
 * round end, half = half the handle's width, base = the window coordinate of track pixel 0, width = the
 * track's pixels, c0 / c1 and h0 / h1 = first and end coordinate of bar and handle across the track, then
 * the bar's colour with its row not selected and selected, and the handle's. The drawn records are the
 * first value records of a page [bar_record, bar_words]
 */
#define OSD_PG_BARS          %(bars)du /* most drawn records of one page */
#define OSD_PG_BAR_HANDLE    %(hwin)du
#define OSD_PG_BAR_REC       %(barrec)du
#define OSD_PG_BAR_VERTICAL  %(bvert)du
#define OSD_PG_BAR_DOWN      %(bdown)du
/* bar record byte offsets [gen_osd_page.py BAR_FIELDS] */
%(barat)s
/* an ease step of a moving fill end: 1 / this of the way left [spec/osd/style.tsv] */
#define OSD_PG_GLIDE_DIV     %(gdiv)du
#define OSD_PG_GLIDE_MS %(gms)du /* ms per ease step [spec/osd/style.tsv] */
/* window-control word of window 0, words per window record [spec/osd/window_fields.tsv] */
#define OSD_PG_WIN_BASE      0x%(wbase)03Xu
#define OSD_PG_WIN_WORDS     %(wwords)du
#define OSD_PG_WINDOWS       %(nwin)du
#define OSD_PG_WIN_PILL      %(wpill)du /* the selected row's pill */
/* window record: a corner's high bits = x high << XHI_SHIFT | y high; ON* = its last byte */
#define OSD_PG_WIN_XHI_SHIFT %(wxhi)du
#define OSD_PG_WIN_ON        0x%(won)02Xu
#define OSD_PG_WIN_ON_BLEND  0x%(wonb)02Xu
/*
 * edit table at OSD_PG_AT_EDITS (0 = none): a count byte, then OSD_PG_EDIT_REC bytes per state (row:
 * OSD_PG_EDIT_ANY = the change state of any row, a row | OSD_PG_ROW_COMPACT = its card, a hidden row of a
 * two-height card; offset of the section list that enters the state, offset of the one that leaves it, place record
 * after `on` and after `off`, 0 = unchanged, map rows the 90 / 270 remap walks while the state is
 * on, 0 = every row); a section list = a count byte (at most
 * OSD_PG_LIST_MAX) + that many section entries [edit_page, card_compact, card_short]
 */
#define OSD_PG_EDIT_REC      %(er)du
#define OSD_PG_EDIT_ANY      0x%(eany)02Xu
/* edit record byte offsets [gen_osd_page.py EDIT_FIELDS] */
%(edat)s
/*
 * select table at OSD_PG_AT_SELECT (0 = none): OSD_PG_SELECT_HEAD bytes (the menu row the program
 * builds selected, OSD_PG_SELECT_NONE = none; record count; how many of them, the first ones, the menu can
 * select), then OSD_PG_SELECT_REC bytes per row (menu row number, count and offset of its runs, the pill's two corners as its window
 * record has them, 0 = none). A run = OSD_PG_RUN_REC bytes: SRAM word, count and role of glyph cells that follow
 * each other: a look writes their bytes 0 and 2 (osd_ink), the glyph numbers stay. The row's other cells are its
 * value record's [select_rows, BL-185 item 3]
 */
#define OSD_PG_SELECT_HEAD   %(sh)du
#define OSD_PG_SELECT_AT_BUILT 0u
#define OSD_PG_SELECT_AT_COUNT 1u
#define OSD_PG_SELECT_AT_CAN   2u
#define OSD_PG_SELECT_NONE   0x%(snone)02Xu
#define OSD_PG_SELECT_REC    %(sr)du
#define OSD_PG_SELECT_ROWS   %(sn)du /* most select records of one page */
#define OSD_PG_RUN_REC       %(rr)du
#define OSD_PG_RUNS          %(rn2)du /* most runs of one row */
%(runat)s
/* colour index of the pill, its corner bytes */
#define OSD_PG_PILL_COL      %(pcol)du
#define OSD_PG_PILL_DOWN_COL %(pdown)du /* the pill of a pressed row: the lighter tint `fill` */
#define OSD_PG_PILL_BYTES    6u
/* select record byte offsets [gen_osd_page.py SELECT_FIELDS] */
%(selat)s
/*
 * digit table at OSD_PG_AT_DIGITS (0 = none): a count byte, then OSD_PG_DIGIT_REC bytes per live row
 * (menu row number, span cell count, offset of the cells' SRAM words, offset of the cells of
 * the row's codes (a byte each, values: OSD_PG_ROLE_VALUE), code count: info_digits codes 0-9, blank, dash, the same with a dot from
 * OSD_PG_DIGIT_DOT, in a row with a mark 0-9 with it from OSD_PG_DIGIT_MARK, then the row's text
 * strip cells, OSD_PG_STRIP_*); the live refresh writes map words only [digit_rows]
 */
#define OSD_PG_DIGIT_REC     %(dr)du
#define OSD_PG_DIGIT_CODES   %(dc)du /* most codes of one live row */
#define OSD_PG_DIGIT_DOT     %(ddot)du
#define OSD_PG_DIGIT_MARK    %(dstrip)du /* the i of an interlaced picture */
#define OSD_PG_DIGIT_STRIP   %(dstrip)du /* a row without a mark */
#define OSD_PG_DIGIT_ROWS    %(dn)du /* most live rows of one page */
#define OSD_PG_DIGIT_CELLS   %(dcm)du /* most digit cells of one live row */
/* digit record byte offsets [gen_osd_page.py DIGIT_FIELDS] */
%(dgat)s
/* live rows: menu row number and the cell count of each digit run [spec/osd/menu.tsv] */
%(lnames)s
/* the board panel's active size, info page Panel row */
#define OSD_PG_PANEL_W %(panw)du /* [%(pf)s] */
#define OSD_PG_PANEL_H %(panh)du /* [%(pf)s] */
#define OSD_PG_FLAG_BIG 0x%(fb)02Xu /* 24 x 36 cells */
#define OSD_PG_FLAG_DOUBLE   0x%(fd)02Xu
/* the bits from here up: the page's bottom line set, 0 = none (osd_page_line) */
#define OSD_PG_FLAG_LINE_SHIFT %(fl)du
/* section sinks */
%(sinks)s
/* text section entry [gen_osd_page.py TextStore.entries] */
#define OSD_PG_TEXT_FIRST_SHIFT 3u
#define OSD_PG_TEXT_RUN_MASK    0x07u
/* distinct tiles of all pages, 2 bits per pixel, %(cw)d x %(ch)d [OF-OSD-MBITPACK OF-OSD-BIGCELL] */
#define OSD_TILE_COUNT       %(n)du
/* packed tile bytes, plane chunks (4 sub-glyphs x 2), turn pairing [pack_tile_2bit] */
#define OSD_TILE_BYTES       %(tb)du
#define OSD_TILE_CHUNKS      %(tch)du
#define OSD_TILE_CHUNK_BYTES %(tcb)du
#define OSD_TILE_TURN_XOR    %(txor)du
/* unpacked bytes per upload step [spec/osd/driver.tsv page_step_bytes] */
#define OSD_PG_STEP_BYTES    %(so)du
/* the section of a program that starts with the row commands, SRAM word 0 [page_program] */
#define OSD_PG_SEC_ROWS      %(srows)du
/* a load begins no step later in its handler call, ms [spec/osd/driver.tsv load_pass_ms] */
#define OSD_PG_LOAD_PASS_MS  %(st)du
/* ms of its pass before that call that are free [spec/osd/driver.tsv load_late_ms] */
#define OSD_PG_LOAD_LATE_MS  %(sl)du
/* unpacked bytes of the smallest page program [sum of its section lengths] */
#define OSD_PG_LEAST_BYTES   %(least)du
/* bytes of the stream in code bank 2 [directories + zero-run sections] */
#define OSD_TILE_PACKED_BYTES %(zb)du
/*
 * the tile pool, whole tiles filled bank after bank, behind them in the last bank the large map
 * images of the programs (spill_secs): code bank OSD_TILE_POOL_BANK (osd_tile_pool,
 * OSD_TILE_POOL_BYTES bytes), then code bank OSD_TILE_POOLN_BANK (osd_tile_poolN). Each section
 * entry names its code bank (OSD_PG_SEC_AT_WHAT: OSD_TILE_STREAM_BANK or a pool bank) and its offset
 * inside that bank's part; the player picks the reader by the bank
 * [docs/banking.md "Bank 3", "Bank 4"]
 */
#define OSD_TILE_STREAM_BANK %(stb)du
%(pooldefs)s
/* zero-run control byte: c >= this = c - 0x7F zeros, else c + 1 literals [zr_pack] */
#define OSD_TILE_ZR_RUN      0x%(zr)02Xu

/*
 * the page program stream; bank 2 constant, named only by bank 2 code (gate_xbank X3)
 */
extern const uint8_t CODE osd_tile_stream[OSD_TILE_PACKED_BYTES];
/* bit-reverse table of osd_tile_turn; bank 2 constant like the stream */
extern const uint8_t CODE osd_bit_rev[256];
/* colour bytes 0 and 2 of a glyph cell per ink number; bank 2 constant */
extern const uint8_t CODE osd_ink[OSD_PG_LOOKS * OSD_PG_LOOK_INKS][OSD_PG_INK_BYTES];

/**
 * osd_tile_read() - copy a run of the page program stream into XDATA
 * @off: offset in the stream
 * @dst: XDATA buffer of at least @n bytes
 * @n: bytes wanted
 *
 * Copies up to @n bytes from @off; returns the count copied (0 past the end). ip/osd/osd_tile_read.c, code
 * bank 2: callers reach it through the bank trampoline, which maps bank 2 for the call (docs/banking.md "Bank 2").
 * Context: main context only.
 */
uint8_t osd_tile_read(uint16_t off, uint8_t XDATA *dst, uint8_t n) BANKED;

%(pooldecls)s
/*
 * the letters of the texts, Derived Font Software of Inter (third_party/inter, OFL-1.1), each once per
 * text size; bank 3 constants, named only by bank 3 code (gate_xbank X3). Letter record at
 * osd_glyph_at[letter] in osd_glyph: byte columns (0 = a space), rows, first row in the cell,
 * columns the pen goes on, first column from the pen (signed), then per byte column
 * its rows of bit plane 0 and of bit plane 1 (leftmost pixel = bit 7), packed: tokens of n
 * rows (OSD_GLYPH_LEN) without ink, with n bytes behind it (OSD_GLYPH_LITERAL) or with one byte for
 * all n (OSD_GLYPH_RUN), until all rows are there. Text record at
 * osd_text_at[text] in osd_text: column of the pen in the strip, letter count, then per letter its
 * number, with OSD_TEXT_WIDER when the pen went on by one column more than the letter before says
 * (its rounding) [gen_osd_page.py TextStore]
 */
#define OSD_GLYPH_COUNT %(gln)du
#define OSD_GLYPH_BYTES %(glb)du
#define OSD_TEXT_COUNT  %(txn)du
#define OSD_TEXT_BYTES  %(txb)du
/* record byte offsets, bytes before the columns / letters, bytes of a letter in a text record */
#define OSD_GLYPH_AT_COLS 0u
#define OSD_GLYPH_AT_ROWS 1u
#define OSD_GLYPH_AT_TOP  2u
#define OSD_GLYPH_AT_ADV  %(gta)du
#define OSD_GLYPH_AT_LEFT 4u
/* in the byte of the columns: on a bottom line the pen goes one column more */
#define OSD_GLYPH_HALF 0x80u
#define OSD_GLYPH_HEAD    5u
/* the byte columns of a letter end at most this many columns right of the pen behind it */
#define OSD_GLYPH_OVER    %(gov)du
/* a token of a packed column: its row count, and the kinds above no ink */
#define OSD_GLYPH_LEN     0x%(gtl)02Xu
#define OSD_GLYPH_LITERAL 0x%(gtc)02Xu
#define OSD_GLYPH_RUN     0x%(gtr)02Xu
#define OSD_TEXT_AT_PEN   0u
#define OSD_TEXT_AT_COUNT 1u
#define OSD_TEXT_HEAD     2u
#define OSD_TEXT_WIDER    0x%(txw)02Xu
#define OSD_TEXT_TILE_W %(cw)du
#define OSD_TEXT_TILE_H %(ch)du
extern const uint16_t CODE osd_glyph_at[OSD_GLYPH_COUNT];
extern const uint8_t CODE osd_glyph[OSD_GLYPH_BYTES];
extern const uint16_t CODE osd_text_at[OSD_TEXT_COUNT];
extern const uint8_t CODE osd_text[OSD_TEXT_BYTES];
/*
 * the bottom lines of the menu pages (ip/osd/osd_linetab.c), read by ip/osd/osd_line.c in the same bank:
 * line set n (OSD_PG_FLAG_LINE_SHIFT) has its record at osd_line_at[n - 1] in osd_line: cells of the
 * line, count of menu rows, its entry in osd_line_card (the SRAM word of its first cell at 0 and at
 * 180, then at 90 and 270: OSD_LINE_QUARTER_FIRST and so many OSD_LINE_QUARTER_STEP), then per menu row the number of its text (0 = none) and the entry in osd_line_card for
 * its compact card (0 = it has none), with OSD_LINE_ROW_BY when the texts of its choices follow its
 * own. osd_line_text: the texts one after another from number 0 on, each its count of codes, then the
 * codes: a letter of osd_glyph, or from OSD_GLYPH_COUNT up the pair of codes osd_line_pair says. The pen
 * goes on by whole columns (OSD_GLYPH_HALF). Text OSD_LINE_TEXT_KEYS = the keys that change a value,
 * before the text then, in OSD_LINE_KEYS cells [gen_osd_page.py line_table]
 */
#define OSD_LINE_SETS       %(lns)du
#define OSD_LINE_BYTES      %(lnb)du
#define OSD_LINE_PAIRS      %(lnc)du
#define OSD_LINE_PAIR_FIRST %(gln)d /* = OSD_GLYPH_COUNT; without u: an assembler line has it */
#define OSD_LINE_CARDS      %(lnw)du
#define OSD_LINE_TEXTS      %(lnt)du
#define OSD_LINE_TEXT_BYTES %(lntb)du
#define OSD_LINE_TEXT_KEYS  1u
#define OSD_LINE_KEYS       %(lnk)du
#define OSD_LINE_LETTERS    %(lnl)du /* most letters of a text */
#define OSD_LINE_ROW_BY     0x%(lnr7)02Xu
#define OSD_LINE_CARD_BYTES 3u
#define OSD_LINE_CARD_QUARTER 2u
#define OSD_LINE_QUARTER_FIRST %(lnq)du
#define OSD_LINE_QUARTER_STEP %(lnqs)du
%(lnat)s
#define OSD_LINE_HEAD       %(lnh)du
#define OSD_LINE_ROW        %(lnr)du
/* bytes 0 and 2 of a cell of the line, there and not there [pack_cell_2bit] */
#define OSD_LINE_INK0       0x%(lni0)02Xu
#define OSD_LINE_INK2       0x%(lni2)02Xu
#define OSD_LINE_OFF0       0x%(lno0)02Xu
#define OSD_LINE_OFF1       0x%(lno1)02Xu
#define OSD_LINE_OFF2       0x%(lno2)02Xu
extern const uint8_t CODE osd_line_at[OSD_LINE_SETS];
extern const uint8_t CODE osd_line[OSD_LINE_BYTES];
extern const uint8_t CODE osd_line_pair[OSD_LINE_PAIRS][2];
extern const uint8_t CODE osd_line_card[OSD_LINE_CARDS * OSD_LINE_CARD_BYTES];
extern const uint8_t CODE osd_line_text[OSD_LINE_TEXT_BYTES];
/* entry b = b with its bit order reversed (osd_bit_rev, for bank 3 code) */
extern const uint8_t CODE osd_font_rev[256];

/**
 * osd_tile_turn() - the packed tile in osd_rd.tile (pack_tile_2bit order: 4 sub-glyphs x 2 bit
 * planes) to the data port, turned by 180 degrees; osd_rd.tile stays as it is
 *
 * Each plane's bit string reversed = its bytes in reverse order, each byte bit-reversed by the
 * generated table (tools/gen_osd_page.py turn_packed is the host model). Code bank 2, like
 * osd_tile_read. Context: main context only.
 */
void osd_tile_turn(void) BANKED;

/**
 * osd_cells() - cell words from cell bytes of the stream
 * @dst: XDATA buffer of @n x OSD_WORD_BYTES bytes
 * @at: stream offset of the cell bytes
 * @n: cells
 * @ink: look x OSD_PG_LOOK_INKS + role
 *
 * Code bank 2, beside the stream it reads. Context: main context only.
 */
void osd_cells(uint8_t XDATA *dst, uint16_t at, uint8_t n, uint8_t ink) BANKED;

/**
 * osd_value_cells() - the cells of one value of a range item, as the page shows them
 * @dst: XDATA buffer of the record's cell count x OSD_WORD_BYTES bytes
 * @rec: the value record (OSD_PG_VALUE_REC bytes, a copy in XDATA)
 * @how: OSD_BAR_CAP_* of the track's round ends (osd_bar_caps) + the row's look x OSD_BAR_LOOK
 * @idx: value index (value = first + idx x step), below the record's count
 *
 * An index record (track cells 0) has the cells of that value in its cells block. A drawn
 * record (a number item) composes them from its glyphs: the track's ends by @how and its empty
 * middles (the fill is the record's bar window, ip/osd/osd_bar.h), the digits right-aligned with leading
 * blanks. tools/gen_osd_page.py compose_cells is the model the generator proves on every value
 * (value_rows). Code bank 2, beside the stream it reads. Context: main context only.
 */
void osd_value_cells(uint8_t XDATA *dst, const uint8_t XDATA *rec, uint8_t how,
		     uint8_t idx) BANKED;

/**
 * osd_row_runs() - the runs of a select record with the colours of a look
 * @dst: XDATA buffer: per run OSD_RUN_OUT bytes (SRAM word high, low, count, colour bytes 0 and 2)
 * @at: stream offset of the runs
 * @n: runs
 * @look: OSD_PG_LOOK_*
 *
 * Code bank 2, beside the stream it reads. Context: main context only.
 */
#define OSD_RUN_OUT 5u /* */
void osd_row_runs(uint8_t XDATA *dst, uint16_t at, uint8_t n, uint8_t look) BANKED;

#endif
""" % dict(pn=board_profile(data)['name'], chip=G.CHIP, page=' / '.join(pages),
           tf=D.LETTER_FILE if of_letters(data, board_profile(data)) else os.path.basename(TILE_FILE) % (
               board_profile(data)['name'], data['style']['default_variant']),
           pf=os.path.relpath(G.PANEL, ROOT) if board_profile(data).get('made') else 'spec/osd/panel_profiles.tsv',
           db=dir_bytes, dh=DIR_HEAD, sb=SEC_BYTES, fb=FLAG_BIG, fd=FLAG_DOUBLE, fl=FLAG_LINE_SHIFT, **line_defs(stream.store, progs), cw=cw, ch=ch, np=len(pages),
           npl=len(D.PLACES), pv=PLACE_VALS, prec=2 + 4 * PLACE_VALS, pav=2 + 2 * PLACE_VALS, pdef=D.PLACES.index(data['style']['osd_position']),
           pquick=D.PLACES.index(data['style']['quick_position']), pcentre=D.PLACES.index('centre'),
           lrow=lrow, lcnt=lcnt, lbuilt=lbuilt, crow=COMPACT_ROW,
           qrow=qv['row'], qcnt=len(qv['values']), qmenu=qv['default'],
           qfirst=qv['values'][0], qstep=qv['values'][1] - qv['values'][0],
           pnames='\n'.join('#define OSD_PG_PAGE_%-12s %du' % (p.upper(), i) for i, p in enumerate(pages)),
           tb=tile_bytes, tch=TURN_CHUNKS, tcb=tile_bytes // TURN_CHUNKS, txor=TURN_XOR,
           sinks='\n'.join('#define OSD_PG_SINK_%-10s %du' % (s.upper(), i) for i, s in enumerate(SINKS)),
           vr=VALUE_REC, vn=max(vrows, 1), vc=vcells, gd=GLYPH_DIGITS, gb=GLYPH_BLANK, gw=GLYPH_COUNT, bars=BAR_MAX,
           hwin=D.HANDLE_WINDOW, barrec=BAR_REC, bvert=BAR_VERTICAL, bdown=BAR_DOWN, wbase=G.WINDOW_BASE,
           nwin=G.WINDOWS, wwords=G.WINDOW_WORDS, wpill=PILL_WINDOW, wxhi=G.WIN['x_start_hi'][2],
           won=G.pack_window_record(0, 0, 0, 0, 0)[-1], wonb=G.pack_window_record(0, 0, 0, 0, 0, 1)[-1], gdiv=int(data['style']['slider_glide_div']),
           gms=int(data['style']['slider_glide_ms']),
           barat='\n'.join('#define OSD_PG_BAR_AT_%-8s %du' % (k.upper(), v) for k, v in field_at(BAR_FIELDS).items()),
           spos='\n'.join('#define OSD_PG_GLYPH_%-6s %du' % (p + '01'[a], GLYPH_DIGITS + i)
                          for i, (p, a) in enumerate(D.SLIDER_TILES)), n=npool, so=step_out, st=G.driver_items()['load_pass_ms'], sl=G.driver_items()['load_late_ms'], srows=SEC_ROWS, smax=nsec, lmax=list_max(progs),
           sinkm=(1 << SEC_BANK_SHIFT) - 1, bankat=SEC_BANK_SHIFT,
           secat='\n'.join('#define OSD_PG_SEC_AT_%-8s %du' % (k.upper(), v) for k, v in field_at(SEC_FIELDS).items()),
           valat='\n'.join('#define OSD_PG_VAL_AT_%-8s %du' % (k.upper(), v) for k, v in field_at(VALUE_FIELDS).items()),
           er=EDIT_REC, lnames=live_names(data, progs) + '\n' + enum_names(data), panw=board_profile(data)['w'],
           panh=board_profile(data)['h'], dr=DIGIT_REC, dc=max([len(g['codes']) for p in progs for g in p['digits']] + [DIGIT_CODES]),
           ddot=D.DIGIT_DOT, dstrip=D.DIGIT_STRIP, dn=max([len(p['digits']) for p in progs] + [1]),
           dcm=max([len(g['words']) for p in progs for g in p['digits']] + [1]),
           dgat='\n'.join('#define OSD_PG_DIG_AT_%-8s %du' % (k.upper(), v) for k, v in field_at(DIGIT_FIELDS).items()),
           edat='\n'.join('#define OSD_PG_EDIT_AT_%-7s %du' % (k.upper(), v) for k, v in field_at(EDIT_FIELDS).items()),
           selat='\n'.join('#define OSD_PG_SEL_AT_%-8s %du' % (k.upper(), v) for k, v in field_at(SELECT_FIELDS).items()),
           sh=SELECT_HEAD, snone=SELECT_NONE, sr=SELECT_REC, sn=max([len(p['selects']) for p in progs] + [1]),
           rr=RUN_REC, rn2=max([len(e['runs']) for p in progs for e in p['selects']] + [1]), eany=EDIT_ANY,
           runat='\n'.join('#define OSD_PG_RUN_AT_%-8s %du' % (k.upper(), v) for k, v in field_at(RUN_FIELDS).items()),
           pcol=pill_colour(progs), pdown=[e[3] for e in data['palette']].index('fill'), cval=CELL_VALUE, cblank=CELL_BLANK, nroles=len(ROLES), ninks=len(ROLES) + 1, nlooks=len(LOOKS),
           roles='\n'.join('#define OSD_PG_ROLE_%-10s %du' % (k.upper(), i) for i, k in enumerate(ROLES)),
           looks='\n'.join('#define OSD_PG_LOOK_%-10s %du' % (k.upper(), i) for i, (k, _) in enumerate(LOOKS)),
           rb=READ_BYTES, rf=first, rfn=REGS_FIRST, rn=nregs, least=least, vwb=VALUE_WORD_BYTES, vm=VALUE_MENU, zb=stream.low, zr=ZR_RUN, gtl=GLYPH_LEN, gtc=GLYPH_LITERAL, gtr=GLYPH_RUN,
           gta=GLYPH_AT_ADV, gov=max(0, max((g[4] ^ 0x80) - 0x80 + 8 * (g[0] & ~GLYPH_HALF) - g[GLYPH_AT_ADV] for g in stream.store.gdata)), gln=len(stream.store.gdata), glb=sum(map(len, stream.store.gdata)), txn=len(stream.store.texts),
           txb=sum(map(len, stream.store.texts)), txw=TEXT_WIDER,
           stb=STREAM_BANK, pooldefs=pool_defs(stream.parts), pooldecls=pool_decls(stream.parts))
    inks_of = lambda p: [ink(p['scene'].ctx, k, r) for k in range(len(LOOKS)) for r in (*range(len(ROLES)), 0)]  # noqa: E731
    inks = inks_of(progs[0])
    if any(inks_of(p) != inks for p in progs):
        raise PageError('a page with other colours of the roles')

    def c_rows(b):
        return '\n'.join('\t' + ' '.join('0x%02X,' % v for v in b[k:k + 16]) for k in range(0, len(b), 16))
    rows = [c_rows(stream[:stream.low])]
    c = """// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Generated by tools/gen_osd_page.py --tiles; do not edit (make osd). Code bank 2 (Makefile BANK2_SRCS).
 */

#include "ip/osd/osd_tiles.h"

const uint8_t CODE osd_tile_stream[OSD_TILE_PACKED_BYTES] = {
%s
};

/* entry b = b with its bit order reversed, for osd_tile_turn [bit_rev_table] */
const uint8_t CODE osd_bit_rev[256] = {
%s
};

/* bytes 0 and 2 of a glyph cell: look x OSD_PG_LOOK_INKS + role [LOOKS, pack_cell_2bit] */
const uint8_t CODE osd_ink[OSD_PG_LOOKS * OSD_PG_LOOK_INKS][OSD_PG_INK_BYTES] = {
	%s
};
""" % ('\n'.join(rows), '\n'.join('\t' + ' '.join('0x%02X,' % v for v in bit_rev_table()[k:k + 16])
                                     for k in range(0, 256, 16)),
       ' '.join('{0x%02Xu, 0x%02Xu},' % i for i in inks))
    out = {'osd_tiles.h': h, 'osd_tiles.c': c}
    for bank, at, n in stream.parts:
        sx = pool_sfx(bank)
        out['osd_pool%s.c' % sx] = """// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Generated by tools/gen_osd_page.py --tiles; do not edit (make osd). Code bank %d (Makefile BANK%d_SRCS):
 * the tile pool from stream offset 0x%04X, Derived Font Software of Inter (third_party/inter, OFL-1.1)
 * like bank 2.
 */

#include "ip/osd/osd_tiles.h"

const uint8_t CODE osd_tile_pool%s[OSD_TILE_POOL%s_SIZE] = {
%s
};
""" % (bank, bank, at, sx, sx, c_rows(stream[at:at + n] or [0xFF]))
    def at_rows(recs):
        at = [sum(map(len, recs[:i])) for i in range(len(recs))]
        return '\n'.join('\t' + ' '.join('%du,' % v for v in at[k:k + 12]) for k in range(0, len(at), 12))
    store = stream.store
    out['osd_letters.c'] = """// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Generated by tools/gen_osd_page.py --tiles; do not edit (make osd). Code bank %d (Makefile BANK%d_SRCS):
 * the letters and texts of the page stream (ip/osd/osd_tiles.h osd_glyph, osd_text; read by
 * ip/osd/osd_text.c). Derived Font Software of Inter (third_party/inter, OFL-1.1).
 */

#include "ip/osd/osd_tiles.h"

const uint16_t CODE osd_glyph_at[OSD_GLYPH_COUNT] = {
%s
};

const uint8_t CODE osd_glyph[OSD_GLYPH_BYTES] = {
%s
};

const uint16_t CODE osd_text_at[OSD_TEXT_COUNT] = {
%s
};

const uint8_t CODE osd_text[OSD_TEXT_BYTES] = {
%s
};

/* entry b = b with its bit order reversed, for a tile turned by 180 degrees [bit_rev_table] */
const uint8_t CODE osd_font_rev[256] = {
%s
};
""" % (D.POOL_BANKS[0], D.POOL_BANKS[0], at_rows(store.gdata), c_rows(sum(store.gdata, [])), at_rows(store.texts),
       c_rows(sum(store.texts, [])), c_rows(bit_rev_table()))
    lines = store.lines
    out['osd_linetab.c'] = """// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Generated by tools/gen_osd_page.py --tiles; do not edit (make osd). HICODE: the texts of the bottom lines of the menu pages
 * (spec/osd/lines.tsv, ip/osd/osd_tiles.h osd_line; read by ip/osd/osd_line.c).
 */

#include "ip/osd/osd_tiles.h"

const uint8_t CODE osd_line_at[OSD_LINE_SETS] = {
%s
};

const uint8_t CODE osd_line[OSD_LINE_BYTES] = {
%s
};

const uint8_t CODE osd_line_pair[OSD_LINE_PAIRS][2] = {
%s
};

const uint8_t CODE osd_line_card[OSD_LINE_CARDS * OSD_LINE_CARD_BYTES] = {
%s
};

const uint8_t CODE osd_line_text[OSD_LINE_TEXT_BYTES] = {
%s
};
""" % (c_rows(lines.at), c_rows(lines.recs), '\n'.join('\t{%s},' % ', '.join('%du' % c for c in x) for x in store.line_pack()[0]),
       c_rows(sum(lines.cards, [])), c_rows(sum(store.line_pack()[1], [])))
    if data.get('inputs'):  # an input variant (osd_design.INPUTS): its files name the option that wrote them
        out = {k: t.replace('gen_osd_page.py --tiles', 'gen_osd_page.py --tiles --inputs %s' % data['inputs'], 1)
               for k, t in out.items()}
    second = D.second_stream(data['keys'])
    if second:  # and those of a second board name the board
        out = {k: t.replace('gen_osd_page.py --tiles', 'gen_osd_page.py --tiles with SILMA_BOARD=%s' % second, 1)
               for k, t in out.items()}
    return out, stream.low + stream.pool


def pill_colour(progs):
    """the colour index of the pill window, one for every page"""
    have = {w['colour'] for p in progs for w in p['scene'].windows if w['n'] == PILL_WINDOW}
    if len(have) != 1:
        raise PageError('pill windows in the colours %s' % sorted(have))
    return have.pop()


def pool_sfx(bank):
    """name suffix of a pool bank: '' for the first (osd_tile_pool, osd_pool_read), else the bank number"""
    return '' if bank == D.POOL_BANKS[0] else str(bank)


def absent_banks(parts):
    """the pool banks of another input variant (D.INPUTS) that this stream has no part in"""
    have = {bank for bank, _, _ in parts}
    return sorted({b for _, banks, _ in D.INPUTS.values() for b in banks} - have)


def pool_defs(parts):
    """the bank / size defines of each pool bank; _SIZE = array size (1 for an empty bank: a C array is never
    empty), _BYTES = pool bytes the bank holds. A pool bank of another input variant only (absent_banks) gets
    _BANK 0 and _BYTES 0: the player's test of that bank is a constant-false condition, so one player source
    serves every variant and its reader is never called nor linked"""
    out = []
    for bank, at, n in parts:
        sx = pool_sfx(bank)
        out += ['#define OSD_TILE_POOL%s_BANK  %du' % (sx, bank),
                '#define OSD_TILE_POOL%s_BYTES %du' % (sx, n),
                '#define OSD_TILE_POOL%s_SIZE  %du' % (sx, max(n, 1))]
    for bank in absent_banks(parts):
        sx = pool_sfx(bank)
        out += ['/* no pool part in code bank %d in this stream (osd_design.INPUTS): bank 0 = none */' % bank,
                '#define OSD_TILE_POOL%s_BANK  0u' % sx, '#define OSD_TILE_POOL%s_BYTES 0u' % sx]
    return '\n'.join(out)


def pool_decls(parts):
    """the array and the reader of each pool bank, the read request the readers share"""
    out = ["""/*
 * the player's read of packed bytes: a request to the pool readers and what came. One object for
 * all of them in place of arguments, which SDCC keeps in XDATA of their own per function
 */
struct osd_rd {
	uint16_t off;                   /* stream offset of the next packed byte */
	uint8_t n;                      /* bytes wanted; after a read the bytes in buf */
	uint8_t buf[OSD_PG_READ_BYTES]; /* packed bytes, also table records of bank 2 */
	uint8_t text;                   /* text number of the tile to put together (osd_text_tile) */
	uint8_t piece;                  /* the tile of the text's strip, 0 = the first */
	uint8_t shut;                   /* 1 = window writes go nowhere (osd_page_shut) */
	uint8_t orient;                 /* enum osd_orient of the opened program */
	uint8_t tile[OSD_TILE_BYTES];   /* the tile being made; a cursor move's lists */
};

/* ip/osd/osd.c */
extern struct osd_rd XDATA osd_rd;
"""]
    for bank, _, _ in parts:
        sx = pool_sfx(bank)
        out.append("""/*
 * the tile pool part of code bank %(b)d; bank %(b)d constant, named only by bank %(b)d code (gate_xbank X3)
 */
extern const uint8_t CODE osd_tile_pool%(sx)s[OSD_TILE_POOL%(sx)s_SIZE];

/**
 * osd_pool%(sx)s_read() - copy a run of the bank %(b)d part of the tile pool: osd_rd.n bytes from
 * offset osd_rd.off of that part into osd_rd.buf
 *
 * Return: bytes copied, fewer at the end of the part, 0 past it. Like osd_tile_read for the bank
 * %(b)d part of the stream; ip/osd/osd_pool%(sx)s_read.c, code bank %(b)d (docs/banking.md). Context:
 * main context only.
 */
uint8_t osd_pool%(sx)s_read(void) BANKED;
""" % dict(b=bank, sx=sx))
    for bank in absent_banks(parts):
        sx = pool_sfx(bank)
        out.append("""/**
 * osd_pool%(sx)s_read() - the bank %(b)d pool reader of another input variant
 *
 * Declared for the player's constant-false test (OSD_TILE_POOL%(sx)s_BANK 0): this stream has no bank %(b)d
 * part, the call is never made and ip/osd/osd_pool%(sx)s_read.c is not linked. Context: main context only.
 */
uint8_t osd_pool%(sx)s_read(void) BANKED;
""" % dict(b=bank, sx=sx))
    return '\n'.join(out)


def names_header(data):
    """osd_tiles.h of an image with the analog input for a host test (seconds; the stream itself takes a minute): the committed header
    of the variant beside it, with the page numbers, rows and choices of this one. The sizes and tables in it are the other's"""
    pages = stream_pages(data)
    mine = ['#define OSD_PG_PAGE_%s %du' % (p.upper(), i) for i, p in enumerate(pages)] + ['#define OSD_PG_PAGES %du' % len(pages)]
    mine += ['#define OSD_PG_ROW_%s %du' % (live_row_name(p, r['label']), i) for p in D.LIVE_PAGES
             for i, r in enumerate(D.load_menu(data['menu_path'], p, D.RELEASE_VERSION)) if r['vkind'] == 'live']
    mine += ['#define OSD_PG_LOAD_ROW %du' % i for p, label in D.LOAD_CHOICES
             for i, r in enumerate(D.load_menu(data['menu_path'], p, D.RELEASE_VERSION)) if r['label'] == label]
    new = {ln.split()[1]: ln for ln in mine + enum_names(data).split('\n') if ln.startswith('#define ')}
    with open(os.path.join(VARIANT_DIR, 'dp' if data['inputs'] == 'dp_vga' else 'audio', 'ip', 'osd', 'osd_tiles.h')) as f:
        out = [new.pop(ln.split()[1], ln) if ln.startswith('#define ') else ln for ln in f.read().split('\n')]
    end = max(i for i, ln in enumerate(out) if ln == '#endif')
    return '\n'.join(out[:end] + sorted(new.values()) + out[end:])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--budget', action='store_true', help='flash / SRAM budget of every profile x orientation')
    ap.add_argument('--tiles', action='store_true', help='write ip/osd/osd_tiles.[ch] (code bank 2) and osd_pool*.c (pool banks) for the board')
    ap.add_argument('--check', action='store_true', help='with --tiles: fail if the committed files are stale')
    ap.add_argument('--inputs', choices=[k for k in D.INPUTS if k],
                    help='with --tiles: the input variant (osd_design.INPUTS), written to VARIANT_DIR/<name>/ip/osd')
    ap.add_argument('--names', action='store_true', help='with --inputs of an image with the analog input and --out: only a header for host tests')
    ap.add_argument('--out', help="with --tiles: output directory (default ip/osd, or that of the input variant or the second "
                    'board)')
    a = ap.parse_args()
    data = D.load_all(inputs=a.inputs)
    second = D.second_stream(data['keys'])
    if a.out is None:
        if a.inputs in D.VGA_INPUTS:
            G.die('--inputs %s: no such stream is committed, name a folder: --out (the build does, tools/gen_pair.py osd)' % a.inputs)
        a.out = committed_dir(data)
    if a.names:
        if a.inputs not in D.VGA_INPUTS:
            G.die('--names: for %s' % ', '.join(D.VGA_INPUTS))
        os.makedirs(a.out, exist_ok=True)
        with open(os.path.join(a.out, 'osd_tiles.h'), 'w') as f:
            f.write(names_header(data))
        return
    if a.inputs and not a.tiles:
        G.die('--inputs takes --tiles')
    if a.inputs and second and a.inputs not in D.VGA_INPUTS:
        G.die('--inputs: only the first board has the input variants dp and audio (spec/osd/README.md "Page stream of a second board")')
    if a.tiles:
        files, nb = gen_fitting_files(a.inputs)
        files = cfmt.format_generated(files, 'gen_osd_page')
        if a.check:
            bad = [k for k, t in files.items() if not os.path.exists(os.path.join(a.out, k)) or
                   cfmt.squash(open(os.path.join(a.out, k)).read()) != cfmt.squash(t)]
            if bad:
                G.die('stale: %s (run: make osd)' % ', '.join(bad))
            print('gen_osd_page: %d tile stream bytes: fresh' % nb)
            return
        os.makedirs(a.out, exist_ok=True)
        for k, t in files.items():
            with open(os.path.join(a.out, k), 'w') as f:
                f.write(t)
        print('gen_osd_page: wrote %s (%d tile stream bytes)' % (', '.join(files), nb))
        return

    def tiles_for(p):
        f = TILE_FILE % (p['name'], data['style']['default_variant'])
        return D.read_tile_file(f) if os.path.exists(f) else None

    if a.budget:
        print('profile\torient\tpages\tmode\tem\ttiles\tsram_words\tflash_raw\tflash_zr')
        for r in budget(data, tiles_for):
            print('\t'.join(str(x) for x in r))


if __name__ == '__main__':
    main()
