#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Wire data of the style v2 OSD pages (tools/gen_osd_page.py): zero-run packer against its unpacker model, the
2-bit and blank cell formats field by field (char_cmd.tsv), the shared colour bit rule, rounded window bytes and
corner profiles, and the bench info page (counts pinned, so a change of the scene shows here)."""
import itertools
import copy
import os
import random
import re
import shutil
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_osd as G  # noqa: E402
import gen_osd_page as P  # noqa: E402
import osd_design as D  # noqa: E402

PANEL = 'lp097qx1'


_STREAMS = {}


def stream_of(inputs=None):
    """(D.load_all(inputs) as program_stream left it, P.program_stream of it), built once per input set: the build
    takes a minute or more and most tests read the same stream (before 2026-12-17 each built its own: 14-42 min per
    run). Each caller gets its own deep copy, so a test that changes what it got changes nothing for the next."""
    if inputs not in _STREAMS:
        data = D.load_all(inputs=inputs)
        _STREAMS[inputs] = (data, P.program_stream(data))
    return copy.deepcopy(_STREAMS[inputs])


def raises(fn, *args):
    try:
        fn(*args)
    except P.PageError:
        return True
    return False


def fields(layout, b):
    """a record of the stream decoded with the generator's layout (SEC_FIELDS / VALUE_FIELDS), the player's offsets"""
    at = P.field_at(layout)
    return {k: b[at[k]] << 8 | b[at[k] + 1] if n == 2 else b[at[k]] for k, n in layout}


def section_entries(built):
    """the section entries of the page programs of a built stream (stream_of)"""
    stream, progs, db, _ = built
    for i in range(len(progs)):
        d = stream[i * db:(i + 1) * db]
        for k in range(d[9]):
            yield fields(P.SEC_FIELDS, d[P.DIR_HEAD + k * P.SEC_BYTES:P.DIR_HEAD + (k + 1) * P.SEC_BYTES])


def test_zero_run():
    rnd = random.Random(7)
    for n in (0, 1, 2, 127, 128, 129, 300, 1000):
        for zero_share in (0.0, 0.5, 0.95, 1.0):
            data = [0 if rnd.random() < zero_share else rnd.randrange(1, 256) for _ in range(n)]
            packed = P.zr_pack(data)
            assert P.zr_unpack(packed) == data, (n, zero_share)
            assert all(0 <= b <= 255 for b in packed)
    assert P.zr_pack([0] * 128) == [P.ZR_RUN + 127]
    assert P.zr_pack([5, 0, 6]) == [2, 5, 0, 6]  # a lone zero stays inside the literal run


def test_map_xor():
    # the sink SRAM_MAP: words XORed with the word before them come back whole, and a section of whole words is stored
    # in the shorter of its two forms (a row of cells that repeat: the XOR form); other sinks and parts of
    # words are stored as they are
    rnd = random.Random(9)
    for n in (0, 1, 2, 50):
        raw = [rnd.randrange(256) for _ in range(n * P.WORD_BYTES)]
        assert P.map_words(P.map_xor(raw)) == raw, n
    assert P.map_xor([1, 2, 3, 1, 2, 7]) == [1, 2, 3, 0, 0, 4]
    row = [b for k in range(1, 40) for b in (0x81, 1 + k // 4, 0x35)]
    sink, z = P.pack_sec('sram', row)
    assert sink == 'sram_map' and P.map_words(P.zr_unpack(z)) == row and len(z) < len(P.zr_pack(row))
    assert P.pack_sec('winctrl', row) == ('winctrl', tuple(P.zr_pack(row)))
    assert P.pack_sec('sram', row[:-1]) == ('sram', tuple(P.zr_pack(row[:-1])))
    assert P.pack_sec('sram', [0] * 30) == ('sram', tuple(P.zr_pack([0] * 30)))  # no shorter: as it is
    assert 'sram_map' in {P.sec_what(f['what'])[0] for f in section_entries(stream_of()[1])}


def test_join_runs():
    # word runs of a list joined over a gap where the gap costs less than a section entry; never over a cell the
    # player draws, nor over a gap longer than asked for
    image = [b for k in range(60) for b in (0x81, k, 0x35)]
    assert P.join_runs([(0, 2), (4, 6), (40, 41)], image, set())[0][0] == 0
    assert P.join_runs([(0, 2), (4, 6)], image, set()) == [(0, 6)]
    assert P.join_runs([(0, 2), (4, 6)], image, {3}) == [(0, 2), (4, 6)]
    assert P.join_runs([(0, 2), (4, 6)], image, set(), 1) == [(0, 2), (4, 6)]
    assert P.join_runs([(0, 2), (3, 6)], image, set(), 1) == [(0, 6)]
    rnd = random.Random(3)
    noise = [rnd.randrange(1, 256) for _ in range(60 * P.WORD_BYTES)]
    assert P.join_runs([(0, 2), (30, 32)], noise, set()) == [(0, 2), (30, 32)]
    # in the stream: no list of a card or of a cursor move writes a word of a value record, the live digits of an
    # information row among them (they may show another value than the built one), but the other rows' on a card
    for inputs in (None, 'dp'):
        for prog in stream_of(inputs)[1][1]:
            drawn = {v['row']: set(v['words']) for v in prog['values'] + prog['enums'] + prog['hides']}
            live = {w for g in prog['digits'] for w in g['words']}
            for e in prog['selects'] + [e for e in prog['edits'] if e['row'] & P.COMPACT_ROW]:
                num = e['row'] & ~P.COMPACT_ROW
                keep = drawn.get(num, set()) if e['row'] & P.COMPACT_ROW else set().union(live, *drawn.values())
                for k in ('on',) if e['row'] & P.COMPACT_ROW else ('on', 'off'):
                    for sink, a, raw in e[k]:
                        if sink == 'sram' and not isinstance(raw, tuple) and a < prog['glyph_base']:
                            assert keep.isdisjoint(range(a, a + len(raw) // P.WORD_BYTES)), (prog['page'], e['label'])


def test_tile_2bit():
    pix = [[(x + y) & 3 for x in range(24)] for y in range(36)]
    b = P.pack_tile_2bit(pix, 24, 36)
    assert len(b) == 72 * P.WORD_BYTES  # limits.tsv words per 2-bit 24x36 glyph
    # words (D CRC equal
    # to blank-cell pictures):
    # level 1 in the left 6 px of rows 0-1 = word 0 bytes C0 0F FC; in the right 6 px of the top-left sub-glyph =
    # 3F F0 03; level 2 there = the same in word 9 (plane 1 of the sub-glyph); top-right sub-glyph from word 18
    for lv, x0, at in ((1, 0, 0), (1, 6, 0), (2, 0, 9), (1, 12, 18), (2, 18, 27)):
        q = [[0] * 24 for _ in range(36)]
        for y in (0, 1):
            for x in range(x0, x0 + 6):
                q[y][x] = lv
        w = P.pack_tile_2bit(q, 24, 36)
        want = [0xC0, 0x0F, 0xFC] if x0 % 12 == 0 else [0x3F, 0xF0, 0x03]
        assert w[at * 3:at * 3 + 3] == want, (lv, x0, at)
        assert not any(w[:at * 3]) and not any(w[at * 3 + 3:]), (lv, x0, at)
    assert P.pack_tile_2bit([[3] * 24 for _ in range(36)], 24, 36) == [0xFF] * 216
    assert b[:3] == [0xAA, 0x5A, 0x55]  # rows 0-1 plane 0: V = 0x555 << 12 | 0xAAA, byte 0 = V bits 7:0
    assert raises(P.pack_tile_2bit, pix[:-1], 24, 36)


def test_cell_2bit():
    # entries 0 / 3 share bit 3, 1 / 2 share bit 3: (0, 12, 13, 4) = the card text ramp of the style palette
    w = P.pack_cell_2bit(0x5A, (0, 12, 13, 4))
    assert w[0] >> 6 == 2 and w[1] == 0x5A
    assert (w[0] >> 4 & 1) == 1 and (w[0] >> 5 & 1) == 0          # hi12, hi03
    assert (w[0] >> 1 & 7) == 4 and (w[2] & 7) == 12 & 7 and (w[2] >> 3 & 7) == 13 & 7
    assert raises(P.pack_cell_2bit, 1, (0, 12, 5, 4))              # 1 and 2 differ in bit 3
    assert raises(P.pack_cell_2bit, 1, (8, 1, 1, 4))               # 0 and 3 differ in bit 3
    assert raises(P.pack_cell_2bit, 1, (8, 1, 2, 9))               # entry 8 as colour 0 shows as clear
    assert P.pack_cell_2bit(1, (9, 8, 8, 8))                       # entry 8 at the other levels is drawn


def test_cell_blank():
    w = P.pack_cell_blank(255, 63)
    assert w[0] >> 6 == 0 and w[1] == 255 and w[2] == 63


def test_round():
    assert P.pack_round_word({'x0': 0, 'y0': 0, 'x1': 63, 'y1': 63, 'n': 0, 'radius': 32, 'corners': 'tl tr bl br'}) == 0x7D
    assert P.pack_round_word({'x0': 0, 'y0': 0, 'x1': 63, 'y1': 63, 'n': 5, 'radius': 8, 'corners': 'tr br'}) == 0x19
    assert P.pack_round_word({'n': 1, 'radius': 0, 'corners': ''}) == 0
    assert raises(P.pack_round_word, {'x0': 0, 'y0': 0, 'x1': 63, 'y1': 63, 'n': 1, 'radius': 8, 'corners': 'tl'})
    assert raises(P.pack_round_word, {'x0': 0, 'y0': 0, 'x1': 63, 'y1': 63, 'n': 0, 'radius': 12, 'corners': 'tl'})
    # a rounded window under 2 x size is refused (size 32 under 64 lines cuts below the corner)
    assert raises(P.pack_round_word, {'x0': 0, 'y0': 0, 'x1': 63, 'y1': 62, 'n': 0, 'radius': 32, 'corners': 'tl'})
    assert raises(P.pack_round_word, {'x0': 0, 'y0': 0, 'x1': 14, 'y1': 63, 'n': 5, 'radius': 8, 'corners': 'tl'})
    prof = P.pack_profiles()
    assert len(prof) == 4 + 8 + 32
    assert all(c <= s for s in P.ROUND_SIZES for c in P.corner_profile(s))
    # register = size - 1 - cut: size 8 cuts 5, 3 on lines 0, 1 -> 2 | 4 << 4; size 32 line 0 cut 26 -> 5
    assert prof[0] == 0x42 and prof[12] == 31 - P.corner_profile(32)[0] == 5


def test_bench_menu_page():
    data = D.load_all()
    tiles = D.read_tile_file(os.path.join(ROOT, 'spec', 'osd', 'tiles_%s_A.txt' % PANEL))
    panel = next(p for p in data['panels'] if p['name'] == PANEL)
    for o in D.ORIENTS:
        d = P.build_page(data, panel, o, 'menu', tiles)
        assert d['mode'] == (24, 36, 1) and len(d['glyphs']) == 63 and d['rows'] == 13 and d['ncells'] == 100
        assert d['sram_words'] <= int(data['style']['sram_words'])
        assert all(P.zr_unpack(P.zr_pack(g)) == g for g in d['glyphs'])
        print('bench menu %3d: %d tiles, map %d words, SRAM %d words, flash %d B raw / %d B zero-run' %
              (o, len(d['glyphs']), d['map_words'], d['sram_words'], d['flash_raw'], d['flash_zr']))
    print('map rewrite of 16 cells (slider + number): %.0f us' % P.map_write_us(16))


def test_turn_packed():
    # the firmware's 180 turn (bytes reversed per plane + bit-reverse table) equals packing the turned tile
    table = P.bit_rev_table()
    assert table[0x01] == 0x80 and table[0xF0] == 0x0F and sorted(table) == list(range(256))
    tiles = D.read_tile_file(os.path.join(ROOT, 'spec', 'osd', 'tiles_%s_A.txt' % PANEL))
    for k in sorted(tiles, key=D.key_text):
        t = tiles[k]
        assert P.turn_packed(P.pack_tile_2bit(t, 24, 36), table) == P.pack_tile_2bit(P.turn_180(t), 24, 36), k


def letter_planes(packed, planes, rows):
    """the bytes of a letter's planes, one after another, from its tokens (a second reader of ip/osd/osd_text.c)"""
    out, i = [], 0
    for _ in range(planes):
        col = []
        while len(col) < rows:
            kind, n = packed[i] & 0xC0, packed[i] & 0x3F
            assert n and kind != 0xC0, packed[i]
            if kind == 0:
                part, i = [0] * n, i + 1
            elif kind == 0x40:
                part, i = packed[i + 1:i + 1 + n], i + 1 + n
            else:
                part, i = [packed[i + 1]] * n, i + 2
            assert len(part) == n
            col += part
        assert len(col) == rows, 'a token goes over the end of a column'
        out += col
    assert i == len(packed), 'bytes behind the last column'
    return out


def text_tiles(store, z):
    """the packed tiles a text section (its packed bytes @z) puts into the OSD memory, from the letter and text records
    alone, as ip/osd/osd_text.c reads them: a second reader of the records beside the generator's own check"""
    raw, out = P.zr_unpack(z), []
    assert len(raw) % 2 == 0 and all(raw[::2]), raw  # text 0 is never named: a zero run is one byte
    for t, b in zip(raw[::2], raw[1::2]):
        rec = store.texts[t]
        for piece in range(b >> 3, (b >> 3) + (b & 7) + 1):
            px, x = [[0] * 24 for _ in range(36)], -P.TEXT_LEAD
            for g, dx in zip(rec[2::2], rec[3::2]):
                x += dx
                cols, rows, top, *packed = store.gdata[g]
                bits = letter_planes(packed, 2 * cols, rows)
                assert len(rec) == 2 + 2 * rec[1] and len(bits) == 2 * cols * rows
                for i, v in enumerate(bits):
                    c, plane, y = i // (2 * rows), i // rows % 2, i % rows
                    for k in range(8):
                        col = x + 8 * c + k - 24 * piece
                        if v >> 7 - k & 1 and 0 <= col < 24:
                            px[rec[0] - top + y][col] |= 1 << plane
            out.append(P.pack_tile_2bit(px, 24, 36))
    return out


def test_glyph_col():
    # each kind of token, the shortest mix, and every column comes back whole
    for col, want in (((0,) * 9, (9,)), ((7,) * 5, (0x85, 7)), ((1, 2, 3), (0x43, 1, 2, 3)),
                      ((0, 0, 5, 6, 0, 0), (2, 0x42, 5, 6, 2)), ((1, 2, 9, 9, 9, 9), (0x42, 1, 2, 0x84, 9)),
                      ((0,) * 63, (63,))):
        assert P.pack_glyph_col(col) == want, (col, P.pack_glyph_col(col))
        assert letter_planes(list(want), 1, len(col)) == list(col)


def test_text_store():
    # README "Text from single letters": in all three streams every text section gives the tiles of the tile file, no
    # text tile is stored, and the letters and texts fit beside the first pool bank's part
    for inputs in (None, 'dp', 'audio'):
        data, (stream, progs, _db, npool) = stream_of(inputs)
        store = stream.store
        pool, n = store.pool, 0
        assert len(pool) == npool and pool.stored < npool // 4, (pool.stored, npool)
        assert len(store.texts) <= 256 and len(store.gdata) <= 256
        lists = [p['secs'] for p in progs] + [e[k] for p in progs for e in p['edits'] for k in ('on', 'off')] + \
            [lst for p in progs if p['load'] for lst in p['load']['lists']]
        for raw in {raw for secs in lists for _s, _a, raw in secs if isinstance(raw, tuple) and raw[0] == 'text'}:
            assert text_tiles(store, P.zr_pack(store.entries(raw[1]))) == P.tiles_of(pool, raw), (inputs, raw)
            n += len(raw[1])
        assert all(raw[2] <= pool.stored for secs in lists for _s, _a, raw in secs
                   if isinstance(raw, tuple) and raw[0] == 'pool')
        room = D.pool_rooms(banks=data['pool_banks'], inputs=inputs)[0]
        assert store.size() + stream.parts[0][2] <= room, (inputs, store.size(), stream.parts, room)
        print('%s: %d tiles from letters in %d texts, %d letters, %d B, %d B free in bank %d' % (
            inputs, n, len(store.texts), len(store.gdata), store.size(), room - store.size() - stream.parts[0][2],
            stream.parts[0][0]))


def test_spill():
    """large sections leave bank 2 for the first pool bank with room, the largest first, until LOW_ROOM is free"""
    big = [[k] * 1 + list(range(1, 256)) * 2 + [k] * n for k, n in ((1, 90), (2, 60), (3, 30))]
    progs = [dict(secs=[('sram', 0, b) for b in big] + [('sram', 0, [7] * 50)], edits=[], selects=[], load=None)]
    packed = [P.pack_sec('sram', b)[1] for b in big]
    size = [len(z) for z in packed]
    assert min(size) >= P.SPILL_MIN and size == sorted(size, reverse=True), size
    room = {3: (100, 100 + size[0] - 1), 4: (0, size[0] + size[2]), 7: (9, 5000)}
    got = P.spill_secs(progs, room, P.POOL_AT)
    assert [got[z] for z in packed] == [(4, 0), (3, 100), (4, size[0])], got
    assert P.spill_secs(progs, room, P.POOL_AT - P.LOW_ROOM) == {}
    assert len(P.spill_secs(progs, room, P.POOL_AT - P.LOW_ROOM + 1)) == 1


def test_stream_pool():
    # every program's font runs give its set's tiles in glyph order; the 180 program turns the 0 set at upload
    data, (stream, progs, db, npool) = stream_of()
    tiles = D.read_tile_file(os.path.join(ROOT, 'spec', 'osd', 'tiles_%s_A.txt' % PANEL))
    for oi, prog in enumerate(progs):   # every page x orientation (info and picture, 0 / 90 / 180 / 270)
        o = D.ORIENTS[oi % len(D.ORIENTS)]
        d = stream[oi * db:(oi + 1) * db]
        fb, nsec = d[2] << 8 | d[3], d[9]
        font = {}
        for s in range(nsec):
            e = fields(P.SEC_FIELDS, d[P.DIR_HEAD + P.SEC_BYTES * s:P.DIR_HEAD + P.SEC_BYTES * (s + 1)])
            sink, bank = P.sec_what(e['what'])
            if sink in ('sram', 'sram_turn', 'text', 'text_turn') and e['addr'] >= fb:
                at = P.stream_at(stream, bank, e['off'])
                raw = P.zr_unpack(stream[at:at + e['len']])
                if sink.startswith('text'):
                    raw = sum(text_tiles(stream.store, stream[at:at + e['len']]), [])
                assert sink.endswith('_turn') == (o == 180) or not any(raw), (oi, sink)  # clear tiles need no turn
                for k in range(0, len(raw), 216):
                    t = raw[k:k + 216]
                    font[e['addr'] + k // 3] = P.turn_packed(t) if o == 180 else t
        sc = prog['scene']
        want = {tuple(P.pack_tile_2bit(P.turn_180(tiles[k]) if o == 180 else tiles[k], 24, 36)) for k in sc.keys}
        assert {tuple(t) for t in font.values()} == want, (oi, o)
    first = [progs[pi * len(D.ORIENTS)]['scene'] for pi in range(len(P.PAGES))]
    assert npool < 2 * sum(len(sc.keys) for sc in first)   # landscape and portrait share their equal tiles
    print('stream %d B, %d distinct tiles' % (len(stream), npool))


def test_pool_parts():
    """the tile pool fills its banks in D.POOL_BANKS order with whole tiles; every section entry names its code bank and
    an offset inside that bank's part (docs/banking.md "Bank 4": before the bank byte a section crossing 0xFFFF wrapped
    to bank 2 bytes in the player, 2026-12-14)"""
    data, (stream, progs, db, _) = stream_of()
    assert sum(n for _, _, n in stream.parts) == stream.pool
    assert stream.parts[0][1] == P.POOL_AT
    for (_, at, n), (_, nxt, _) in zip(stream.parts, stream.parts[1:]):
        assert at + n == nxt
    parts = {bank: (at, n) for bank, at, n in stream.parts}
    fa = P.field_at(P.SEC_FIELDS)
    nprog = len(P.PAGES) * len(D.ORIENTS)
    for i in range(nprog):
        d = stream[i * db:(i + 1) * db]
        for k in range(d[9]):  # directory: four 16-bit words, flags, section count (DIR_HEAD)
            e = d[P.DIR_HEAD + k * P.SEC_BYTES:P.DIR_HEAD + (k + 1) * P.SEC_BYTES]
            bank, off = P.sec_what(e[fa['what']])[1], e[fa['off']] << 8 | e[fa['off'] + 1]
            n = e[fa['len']] << 8 | e[fa['len'] + 1]
            if bank == P.STREAM_BANK:
                assert off + n <= stream.low
            else:
                assert off + n <= parts[bank][1], (i, k, bank, off, n)
    parts, banks = P.pool_parts([3, 3, 3], [7, 100])
    assert [n for _, _, n in parts] == [6, 3] and banks == list(D.POOL_BANKS[:1]) * 2 + [D.POOL_BANKS[1]]
    assert [n for _, _, n in P.pool_parts([3], [4, 100])[0]] == [3, 0]
    try:
        P.pool_parts([3, 3, 3], [4, 4])
        raise AssertionError('no error for a pool past its banks')
    except P.PageError as e:
        assert 'do not fit' in str(e), e
    secs = P.split_pool_secs([('sram', 100, ('pool', 0, 3))], [3, 3, 4], 72)
    assert secs == [('sram', 100, ('pool', 0, 2)), ('sram', 244, ('pool', 2, 3))]


def test_place_record():
    """place_record round trip (map byte -> (h, v) == the preset's origin) for every program; the stream is split at
    POOL_AT: bank 2 bytes below, the tile pool above"""
    data, (stream, progs, db, npool) = stream_of()
    assert stream.low <= P.POOL_AT and len(stream) == P.POOL_AT + stream.pool
    for prog in progs:
        out = []

        def put(b):
            out.append(list(b))
            return (len(out) - 1,)
        rec = out[P.place_record(prog['places'], put)]
        mp = out[rec[0] << 8 | rec[1]]
        val = [rec[2 + 2 * k] << 8 | rec[3 + 2 * k] for k in range(2 * P.PLACE_VALS)]
        assert len(mp) == len(D.PLACES)
        for b, hv in zip(mp, prog['places']):
            assert (val[b >> 4], val[P.PLACE_VALS + (b & 0x0F)]) == tuple(hv)
    try:
        P.place_record([(k, k) for k in range(len(D.PLACES))], lambda b: (0,))
    except P.PageError:
        pass
    else:
        raise AssertionError('more than PLACE_VALS origins per axis accepted')


def test_value_table():
    # the value table of every program, read from the stream as the player reads it (a number item's cells composed
    # from its glyph words, gen_osd_page.compose_cells = ip/osd osd_value_cells): a change writes only the cells
    # whose old and new bytes differ, and those are exactly osd_design.value_change()'s cells; the image after any
    # walk of values equals the SRAM image made from the scene at those values
    data, (stream, progs, db, npool) = stream_of()
    W = P.WORD_BYTES
    seen = 0
    for pi, prog in enumerate(progs):
        d = stream[pi * db:(pi + 1) * db]
        at = d[10] << 8 | d[11]
        if not prog['values'] + prog['hides'] + prog['enums']:
            assert at == 0, pi
            continue
        if not prog['values']:
            continue
        o = D.ORIENTS[pi % len(D.ORIENTS)]
        image = list(prog['image'])
        scene = P.value_scene(prog['scene'], prog['values'][0]['label'],
                              prog['values'][0]['values'][prog['values'][0]['default']])  # a copy of the rows
        recs = []
        for r in range(stream[at]):
            e = stream[at + 1 + r * P.VALUE_REC:at + 1 + (r + 1) * P.VALUE_REC]
            f = fields(P.VALUE_FIELDS, e)
            recs.append(dict(row=f['row'], lo=f['first'], step=f['step'], n=f['last'] + 1, nc=f['cells'], cur=f['menu'],
                             wo=f['words'], co=f['data'], f=f))
        assert [r['row'] for r in recs] == [v['row'] for v in prog['values'] + prog['hides'] + prog['enums']]
        nglyph = P.GLYPH_DIGITS + len(D.SLIDER_TILES)
        assert nglyph == P.GLYPH_COUNT
        for rec, val in zip(recs, prog['values']):
            words = [stream[rec['wo'] + 2 * k] << 8 | stream[rec['wo'] + 2 * k + 1] for k in range(rec['nc'])]
            assert rec['nc'] * (2 * W + P.VALUE_WORD_BYTES) + P.GLYPH_COUNT * W <= 216  # the tile buffer
            # a number item is a drawn record: its cells come from its glyph words (the player's compose rule)
            plain = val['rec']['bar'] is None  # digits alone: a number without a slider (menu.tsv vkind plain)
            assert (rec['f']['track'] == 0) == plain and rec['f']['track'] < rec['nc'], rec['f']
            assert rec['f']['span'] == val['values'][-1] - rec['lo'] > 0, rec['f']
            nglyph = P.GLYPH_DIGITS + (0 if plain else len(D.SLIDER_TILES))
            glyphs = [list(stream[rec['co'] + g * W:rec['co'] + (g + 1) * W]) for g in range(nglyph)]
            # its bar record in the stream: the window of every value (bar_words, the rule of ip/osd/osd_bar.c) is the
            # window of a fresh layout at that value, turned to the panel
            assert (rec['f']['bar'] == 0) == plain, rec['f']
            rec['f']['bar'] = None if plain else fields(P.BAR_FIELDS, stream[rec['f']['bar']:][:P.BAR_REC])
            assert rec['f']['bar'] == val['rec']['bar'], (pi, rec['f']['bar'])
            walk = list(range(rec['n'])) + list(range(rec['n'] - 1, -1, -1)) + [0, rec['n'] - 1, rec['cur']]
            for idx in walk:
                v = rec['lo'] + idx * rec['step']
                want = D.value_change(scene, val['label'], v)
                for ri, ci, cell in want:
                    scene.rows[ri]['cells'][ci] = cell
                box = [w for w in D.value_windows(scene, val['label'], v) if w.get('label') == val['label']]
                if plain:
                    assert not box, (pi, box)
                else:
                    px = D.bar_px(idx * rec['step'], rec['f']['bar']['width'], rec['f']['span'], rec['f']['bar']['cap'])
                    assert [w['n'] for w in box] == [rec['f']['bar']['win']], (pi, box)
                    assert P.bar_words(rec['f']['bar'], px, rec['f']['bar']['col']) == \
                        P.window_words(box[0], o, scene), (o, val['label'], v)
                old = [b for c in P.compose_cells(rec['f'], glyphs, rec['cur']) for b in c]
                new = [b for c in P.compose_cells(rec['f'], glyphs, idx) for b in c]
                wrote = 0
                for k in range(rec['nc']):
                    if old[k * W:(k + 1) * W] != new[k * W:(k + 1) * W]:
                        image[words[k] * W:(words[k] + 1) * W] = new[k * W:(k + 1) * W]
                        wrote += 1
                rec['cur'] = idx
                rows = P.sram_rows(scene, o, prog['mode'][1], data['limits']['max_row_height'])
                fresh = P.sram_image(rows, prog['index'])[0]
                assert image == fresh, (o, val['label'], v)
                assert wrote == len(want), (o, val['label'], v, wrote, len(want))
                seen += 1
    assert seen
    print('value tables: %d changes checked' % seen)


def play_list(stream, at, image, wins):
    """a section list of the stream (count byte + SEC_FIELDS entries) played as the player plays it: sections of
    any bank's part unpacked into the SRAM image (sram) or the window-control words (winctrl, winctrl_b0 = byte 0 of a
    word)"""
    W = P.WORD_BYTES
    for k in range(stream[at]):
        f = fields(P.SEC_FIELDS, stream[at + 1 + k * P.SEC_BYTES:][:P.SEC_BYTES])
        sink, bank = P.sec_what(f['what'])
        at_ = P.stream_at(stream, bank, f['off'])
        raw = P.zr_unpack(stream[at_:at_ + f['len']])
        if sink == 'sram_map':
            sink, raw = 'sram', P.map_words(raw)
        if sink == 'sram':
            image[f['addr'] * W:f['addr'] * W + len(raw)] = raw
        elif sink == 'winctrl':
            for j in range(len(raw) // W):
                wins[f['addr'] + j] = list(raw[j * W:(j + 1) * W])
        else:
            assert sink == 'winctrl_b0' and len(raw) == 1, (sink, raw)
            wins.setdefault(f['addr'], [0] * W)[0] = raw[0]


def test_select_table():
    # BL-185 item 3: the select table of every program read as the player reads it. Every item the menu can select
    # (not disabled, with a consumer: tools/gen_keys.py fw_pages) has a record and no other row has one; a cursor
    # move from the built row B to row R (B.off, R.on, then the value records of both rows redrawn at their menu value in their look: alt while the row's selection differs from the built one) gives the
    # SRAM image and the pill window of a fresh layout with R selected, every value of R's records drawn in that
    # look gives the fresh image at that value, and the move back to B gives the built page again
    data, (stream, progs, db, npool) = stream_of()
    W = P.WORD_BYTES
    cons = D.read_table(os.path.join(ROOT, 'spec', 'menu', 'consumers.tsv'))
    menus = {}
    panel = P.board_profile(data)
    nglyph = P.GLYPH_COUNT
    seen = 0
    for pi, prog in enumerate(progs):
        d = stream[pi * db:(pi + 1) * db]
        st = d[18] << 8 | d[19]
        page = prog['page']
        if page not in menus:
            menus[page] = D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)
        menu = menus[page]
        if not any(r['state'] == 'selected' for r in menu):
            assert st == 0, (pi, page)
            continue
        none = {r['label'] for r in cons if r['page'] == page and r['consumer'] == '-'}
        want_rows = [n for n, r in enumerate(menu)
                     if r['kind'] == 'item' and r['state'] != 'disabled' and r['label'] not in none]
        o = D.ORIENTS[pi % len(D.ORIENTS)]
        built, n = stream[st], stream[st + 1]
        assert menu[built]['state'] == 'selected', built
        recs = [fields(P.SELECT_FIELDS, stream[st + P.SELECT_HEAD + k * P.SELECT_REC:][:P.SELECT_REC])
                for k in range(n)]
        assert [r['row'] for r in recs] == want_rows, (pi, recs)
        at = d[10] << 8 | d[11]
        vals = [fields(P.VALUE_FIELDS, stream[at + 1 + k * P.VALUE_REC:][:P.VALUE_REC]) for k in range(stream[at])]
        mine = {r['row']: r for r in recs}

        def draw(image, v, idx, alt):
            words = [stream[v['words'] + 2 * k] << 8 | stream[v['words'] + 2 * k + 1] for k in range(v['cells'])]
            blk = v['alt'] if alt else v['data']
            assert blk, v
            if v['span']:
                glyphs = [list(stream[blk + g * W:blk + (g + 1) * W]) for g in range(nglyph)]
                bar = fields(P.BAR_FIELDS, stream[v['bar']:][:P.BAR_REC]) if v['bar'] else None
                cells = P.compose_cells(dict(v, bar=bar), glyphs, idx)
            else:
                cells = [list(stream[blk + (idx * v['cells'] + k) * W:][:W]) for k in range(v['cells'])]
            for w, c in zip(words, cells):
                image[w * W:(w + 1) * W] = c

        def move(image, wins, old, new):
            play_list(stream, mine[old]['off'], image, wins)
            play_list(stream, mine[new]['on'], image, wins)
            for v in vals:
                if v['row'] in (old, new):
                    assert v['alt'], (pi, v)
                    draw(image, v, v['menu'], (v['row'] == new) != (v['row'] == built))

        pill = P.G.WINDOW_BASE + P.G.WINDOW_WORDS * P.PILL_WINDOW
        for r in recs:
            label = menu[r['row']]['label']
            lay, sx = P.page_layout(data, panel, o, page, select={page: label})
            rows = P.sram_rows(sx, o, prog['mode'][1], data['limits']['max_row_height'])
            image, wins = list(prog['image']), {}
            move(image, wins, built, r['row'])
            assert image == list(P.sram_image(rows, prog['index'])[0]), (o, label)
            box = next(w for w in sx.windows if w['n'] == P.PILL_WINDOW)
            tw = P.turn_window(box, o, sx.w, sx.h, sx.ctx['tile_w'])
            got = [b for j in range(P.G.WINDOW_WORDS) for b in wins.get(pill + j, [])]
            assert got[:len(P.G.pack_window_box(tw))] == P.G.pack_window_box(tw) or r['row'] == built, (o, label)
            for v in vals:
                if v['row'] != r['row']:
                    continue
                for idx in sorted({0, v['last'] // 2, v['last'], v['menu']}):
                    if v['span']:
                        val = v['first'] + idx * v['step']
                        sv = P.value_scene(sx, label, val)
                    else:
                        choices = [c for c in menu[r['row']]['choices'].split('|') if c]
                        if prog['load'] and prog['load']['row'] == r['row']:
                            # the choices stand on the row's card (test_load_row); the list page's cells = the last
                            # index, in both looks: the page itself, clear tiles before a short built name
                            if idx != v['menu']:
                                continue
                            assert idx == len(choices), idx
                            sv = sx
                        else:
                            sv = P.enum_scene(sx, label, menu[r['row']]['value'], (choices + [None])[idx])
                    im = list(image)
                    draw(im, v, idx, r['row'] != built)
                    want = P.sram_image(P.sram_rows(sv, o, prog['mode'][1], data['limits']['max_row_height']),
                                        prog['index'])[0]
                    assert im == list(want), (o, label, idx)
                    seen += 1
            move(image, wins, r['row'], built)
            assert image == list(prog['image']), (o, label)
            seen += 1
    assert seen
    print('select tables: %d moves and values checked' % seen)


def test_select_cap():
    # osd3 p4b: OSD_PG_SELECT_CAP = the most bytes the player reads ahead for one cursor move: `off` of one record
    # + `on` of another record of the same program, SELECT_CAP_HEAD bytes per section; a section over 255 bytes
    # (one count byte) is refused
    sec = lambda n: ('sram', 0, [0] * n)  # noqa: E731
    progs = [dict(page='a', selects=[dict(row=1, on=[sec(10)], off=[sec(9), sec(1)]),
                                     dict(row=2, on=[sec(30)], off=[sec(29)])]),
             dict(page='b', selects=[dict(row=1, on=[sec(50)], off=[sec(50)])])]
    h = P.SELECT_CAP_HEAD
    # program a: off(1) + on(2) = 3 heads + 10 + 30 bytes; off(2) + on(1) = 2 heads + 39; program b's one record
    # (50 + 50) is never a move
    assert P.select_cap(progs) == max(3 * h + 10 + 30, 2 * h + 29 + 10)
    progs[0]['selects'][0]['on'] = [sec(256)]
    assert raises(P.select_cap, progs)
    data, (stream, progs, db, npool) = stream_of()
    hdr = open(os.path.join(ROOT, 'ip', 'osd', 'osd_tiles.h')).read()
    assert re.search(r'#define OSD_PG_SELECT_CAP\s+%du' % P.select_cap(progs), hdr)


def test_select_menu():
    # osd_design.select_menu: the built `selected` row turns normal, the named item selected; None = none; a
    # disabled or missing item is refused
    data = D.load_all()
    lines = D.load_menu(data['menu_path'], 'picture', D.RELEASE_VERSION)
    moved = D.select_menu(lines, 'Colour')
    assert [r['label'] for r in moved if r['state'] == 'selected'] == ['Colour']
    assert not [r for r in D.select_menu(lines, None) if r['state'] == 'selected']
    assert [r['state'] for r in lines if r['label'] == 'Brightness'] == ['selected']  # the caller's rows unchanged
    for bad in ('Input', 'Nothing', 'Picture'):
        try:
            D.select_menu(lines, bad)
        except D.LayoutError:
            continue
        raise AssertionError(bad)


def test_edit_slots():
    # value-edit slot use (edit_rows): list keys a b h1 h2 (hint line h), edit keys a b e1 e2 e3; e3 has the tile of
    # a (shared glyph), h1 and h2 share one tile, so the list page frees 2 slots
    gidx = dict(a=0, b=1, h1=2, h2=2, x=3)
    pidx = dict(a=10, b=11, h1=12, h2=12, x=13, e1=14, e2=15, e3=10)
    slots, new, replaced = P.edit_slots(gidx, pidx, {'a', 'b', 'h1', 'h2', 'x'}, {'a', 'b', 'e1', 'e3'})
    assert slots['e3'] == 0 and slots['e1'] in (2, 3) and new == ['e1'], (slots, new)
    sram = {g: pidx[k] for k, g in gidx.items()}         # the list page loaded
    sram.update((slots[k], pidx[k]) for k in new)          # on
    assert all(sram[slots[k]] == pidx[k] for k in ('a', 'b', 'e1', 'e3'))
    assert len(replaced) == 1 and gidx[replaced[0]] == slots['e1'], replaced   # only the overwritten slot goes back
    sram.update((gidx[k], pidx[k]) for k in replaced)      # off
    assert all(sram[gidx[k]] == pidx[k] for k in gidx)
    # two new tiles, two free slots: both overwritten and both restored; three new tiles: the third takes the slot
    # after the list page's glyphs, nothing to restore there; refused past the cap
    slots, new, replaced = P.edit_slots(gidx, pidx, set(gidx), {'a', 'b', 'e1', 'e2'})
    assert sorted(slots[k] for k in new) == [2, 3] and sorted(gidx[k] for k in replaced) == [2, 3]
    more = dict(pidx, e3=16)
    slots, new, replaced = P.edit_slots(gidx, more, set(gidx), {'a', 'b', 'e1', 'e2', 'e3'})
    assert sorted(slots[k] for k in new) == [2, 3, 4] and sorted(gidx[k] for k in replaced) == [2, 3]
    assert P.edit_slots(gidx, more, set(gidx), {'a', 'b', 'e1', 'e2', 'e3'}, 5)[0] == slots
    assert raises(P.edit_slots, gidx, more, set(gidx), {'a', 'b', 'e1', 'e2', 'e3'}, 4)
    # every edit table of the stream: the same both-way check inside edit_rows passed for each program
    data, (_stream, progs, _db, _npool) = stream_of()
    assert sum(len(p['edits']) for p in progs), 'no program has an edit record'
    print('edit slots: %d edit records' % sum(len(p['edits']) for p in progs))


def test_digit_table():
    # the digit table of every program, read from the stream as the player reads it: the example value's codes give
    # the page image; code 8 (and dash) in every live cell gives the SRAM image of the scene with that tile in those
    # cells (turned at 180); only the live pages hold a table
    data, (stream, progs, db, npool) = stream_of()
    W, F = P.WORD_BYTES, P.field_at(P.DIGIT_FIELDS)
    row_max = data['limits']['max_row_height']
    seen = 0
    for pi, prog in enumerate(progs):
        d = stream[pi * db:(pi + 1) * db]
        at = d[16] << 8 | d[17]
        if prog['page'] not in D.LIVE_PAGES or prog['page'] == 'nosig':  # the no signal card: fixed texts
            assert at == 0, pi
            continue
        o = D.ORIENTS[pi % len(D.ORIENTS)]
        sc, ch = prog['scene'], prog['mode'][1]
        menu = D.load_menu(data['menu_path'], prog['page'], D.RELEASE_VERSION)
        assert stream[at] == len(prog['digits']) > 0, pi
        for r in range(stream[at]):
            rec = stream[at + 1 + r * P.DIGIT_REC:at + 1 + (r + 1) * P.DIGIT_REC]
            n = rec[F['cells']]
            wo, co = rec[F['words']] << 8 | rec[F['words'] + 1], rec[F['codes']] << 8 | rec[F['codes'] + 1]
            words = [stream[wo + 2 * i] << 8 | stream[wo + 2 * i + 1] for i in range(n)]
            row = menu[rec[F['row']]]
            table = D.span_codes(sc.ctx, row, sc.ctx['em'])
            assert rec[F['ncodes']] == len(table), (pi, row['label'])
            codes = [stream[co + W * c:co + W * (c + 1)] for c in range(len(table))]
            want = [table.index(k) for k in D.span_keys(sc.ctx, row, sc.ctx['em'])]
            assert len(want) == n, (pi, row['label'])

            def put(image, cs):
                image = list(image)
                for w, c in zip(words, cs):
                    image[w * W:(w + 1) * W] = codes[c]
                return image
            assert put(prog['image'], want) == list(prog['image']), (pi, row['label'])
            for c, ch_ in ((8, '8'), (11, D.DIGIT_DASH)):
                rows = [dict(x, cells=list(x['cells'])) for x in sc.rows]
                for ri, ci in sc.live[row['label']]['digits']:
                    ramp = next(x[2] for x in sc.rows[ri]['cells'] if x[0] == 't' and len(x) > 3)
                    rows[ri]['cells'][ci] = ('t', ('d', ch_, sc.ctx['em']), ramp)
                mark = copy.copy(sc)
                mark.rows = rows
                image = P.sram_image(P.sram_rows(mark, o, ch, row_max), prog['index'])[0]
                assert put(prog['image'], [c] * n) == list(image), (pi, row['label'], c)
            seen += 1
    assert seen, 'no live row'


def test_hide_table():
    # a hidden row's record (gen_osd_page HIDE_ROWS), read as the player reads it: OSD_PG_ROW_OFF turns every text
    # cell of the row into a blank of its width and no digit cell; OSD_PG_ROW_ON gives the built page back
    data, (stream, progs, db, npool) = stream_of()
    W = P.WORD_BYTES
    seen = 0
    for pi, prog in enumerate(progs):
        if not prog['hides']:
            continue
        d = stream[pi * db:(pi + 1) * db]
        at = d[10] << 8 | d[11]
        o = D.ORIENTS[pi % len(D.ORIENTS)]
        sc, ch = prog['scene'], prog['mode'][1]
        for j, hid in enumerate(prog['hides']):
            e = stream[at + 1 + (len(prog['values']) + j) * P.VALUE_REC:][:P.VALUE_REC]
            f = fields(P.VALUE_FIELDS, e)
            assert (f['row'], f['first'], f['step'], f['last'], f['menu']) == (hid['row'], 0, 1, 1, 1), pi
            words = [stream[f['words'] + 2 * k] << 8 | stream[f['words'] + 2 * k + 1] for k in range(f['cells'])]
            digits = set(sc.live[hid['label']]['digits'])
            hidden = copy.copy(sc)
            hidden.rows = [dict(x, cells=list(x['cells'])) for x in sc.rows]
            for ri in {a for a, _ in digits}:
                cells = hidden.rows[ri]['cells']
                colour = next(c[2] for c in cells if c[0] == 'b')
                n = 0
                for ci, c in enumerate(cells):
                    if c[0] == 't' and (ri, ci) not in digits:
                        cells[ci] = ('b', sc.ctx['tile_w'], colour)
                        n += 1
                assert n == f['cells'], (pi, n, f['cells'])
            want = {0: P.sram_image(P.sram_rows(hidden, o, ch, data['limits']['max_row_height']), prog['index'])[0],
                    1: list(prog['image'])}
            image, cur = list(prog['image']), f['menu']
            for idx in (0, 1, 0, 0, 1):
                old = stream[f['data'] + cur * f['cells'] * W:][:f['cells'] * W]
                new = stream[f['data'] + idx * f['cells'] * W:][:f['cells'] * W]
                for k in range(f['cells']):
                    if old[k * W:(k + 1) * W] != new[k * W:(k + 1) * W]:
                        image[words[k] * W:(words[k] + 1) * W] = new[k * W:(k + 1) * W]
                cur = idx
                assert image == list(want[idx]), (pi, idx)
            seen += 1
    assert seen, 'no hidden row'



def test_compact_fold():
    # the fold for 180 on every item, also those without a card now: the map keeps its rows (the same cells per
    # row), only the rows below the item change, and the plane still covers the card
    data = D.load_all()
    rmax = data['limits']['max_row_height']
    for o in (180,):
        lay, sc = P.page_layout(data, P.board_profile(data), o, 'picture')
        plain = P.page_layout(data, P.board_profile(data), o, 'picture', select={'picture': None})[1]
        ch = lay['mode'][1]
        for label in sc.items:
            cur, top, height = P.compact_scene(sc, label, plain)
            out = P.compact_fold(cur, label, top, height, ch)
            a, b = P.sram_rows(cur, o, ch, rmax), P.sram_rows(out, o, ch, rmax)
            assert [c for _, c in a] == [c for _, c in b], (o, label)
            assert min(h for h, _ in b) >= D.ROW_MIN_H and sum(h for h, _ in b) == out.h, (o, label)
            assert top + height <= out.h <= sc.h, (o, label, out.h, top + height)
            r1 = sc.items[label]['rows'][1]
            assert out.rows[:r1] == cur.rows[:r1], (o, label)
    print('compact fold: ok')


def test_compact_cut():
    # 270: the remap walks the item's rows and one padding row (0x3A3E), and no walked row is as low as a folded one
    # (below 10 lines no character draws)
    data = D.load_all()
    rmax = data['limits']['max_row_height']
    lay, sc = P.page_layout(data, P.board_profile(data), 270, 'picture')
    plain = P.page_layout(data, P.board_profile(data), 270, 'picture', select={'picture': None})[1]
    ch = lay['mode'][1]
    white = [P.page_layout(data, P.board_profile(data), 270, 'white', select=s)[1] for s in (None, {'white': None})]
    for label in ('Brightness', 'Contrast', 'Aspect', 'Red gain', 'Blue offset'):
        if label == 'Red gain':
            sc, plain = white
        cur, top, height = P.compact_scene(sc, label, plain)
        out = P.compact_cut(cur, label, top, height, ch)
        a, b = P.sram_rows(cur, 270, ch, rmax), P.sram_rows(out, 270, ch, rmax)
        assert [c for _, c in a] == [c for _, c in b], label
        assert [k for k in range(len(a)) if a[k][0] != b[k][0]] == [out.walk - 1], label
        walked = [h for h, _ in b[:out.walk]]
        assert sum(walked) == top + height == out.h and min(walked) >= P.REMAP_ROW_MIN == 10, (label, walked)
        # the last tile row of the item lies inside the walk, above its rest and the padding row; before a gap row
        # (Blue offset) those two are one map row
        r1 = sc.items[label]['rows'][1]
        last = out.walk - (2 if P.joined(out.rows[r1 - 1], out.rows[r1], ch) else 3)
        assert (last == out.walk - 2) == (label == 'Blue offset') and any(c[0] == 't' for c in b[last][1]), label
        assert all(c == ('b', sc.ctx['tile_w'], 0) for c in b[out.walk - 1][1]), label
    low = P.compact_scene(sc, 'Red gain', plain)
    try:
        P.sram_rows(P.compact_fold(low[0], 'Red gain', low[1], low[2], ch), 270, ch, rmax)
        assert False, 'folded rows under the remap are not refused'
    except P.PageError:
        pass
    print('compact cut: ok')


def test_card_compact():
    # the compact card of every picture item of every page (menu.tsv picture = yes, USER Amendment 15), read as the player reads
    # it: edit record row = menu row | COMPACT_ROW, `on` = SRAM words that blank the other rows + the card's windows,
    # `off` = the list page image once + the windows back, pon = origins at the quick-card preset, poff = the
    # program's; no cells (data 0), so the item's value record goes on working
    data, (stream, progs, db, npool) = stream_of()
    W = P.WORD_BYTES
    want_rows = {page: [n for n, r in enumerate(D.load_menu(data['menu_path'], page, D.RELEASE_VERSION))
                        if r.get('picture') == 'yes'] for page in ('picture', 'colour', 'white')}
    assert want_rows == dict(picture=[1, 2, 3, 4, 5], colour=[1, 2, 3, 4], white=[1, 2, 3, 4, 5, 6, 7]), want_rows
    seen = {}
    for pi, prog in enumerate(progs):
        comp = [e for e in prog['edits'] if e['row'] & P.COMPACT_ROW]
        if not comp:
            continue
        assert sorted(e['row'] & ~P.COMPACT_ROW for e in comp) == want_rows[prog['page']], pi
        o = D.ORIENTS[pi % len(D.ORIENTS)]
        d = stream[pi * db:(pi + 1) * db]
        at = d[12] << 8 | d[13]
        recs = [fields(P.EDIT_FIELDS, stream[at + 1 + k * P.EDIT_REC:][:P.EDIT_REC]) for k in range(stream[at])]
        for e in comp:
            f = next(r for r in recs if r['row'] == e['row'])
            assert f['pon'] and f['poff'], (pi, f)
            # only 270 ends the remap's walk at the card; the player writes 0x3A3E from it (osd_orientation)
            assert f['walk'] == e['walk'] and (f['walk'] != 0) == (o == 270), (pi, f)
            assert e['places_on'] != e['places_off'], (pi, e['label'])
            # `on` applied to the list image = the compact scene's image; its words never touch the item's own row
            image = list(prog['image'])
            load = prog['load'] if prog['load'] and prog['load']['row'] == e['row'] & ~P.COMPACT_ROW else None
            for sink, a, b in e['on']:
                if sink == 'sram' and not isinstance(b, tuple):
                    image[a * W:a * W + len(b)] = b
                else:  # tiles: the card of the loaded row only
                    assert load or sink in ('winctrl', 'winctrl_b0'), (pi, e['label'], sink)
            want = P.sram_image(P.sram_rows(e['scene'], o, prog['mode'][1], data['limits']['max_row_height']),
                                prog['index'])[0]
            # the item's own value cells are not in the lists: the player redraws them in the not-selected look
            # (STYLE.md "Highlight only in the menu"; ip/osd vrec_look), the value record's alt block
            # (alt for the row built selected, its own data block for every other row: no row shows selected)
            v = next(x for x in prog['values'] + prog['enums'] if x['row'] == e['row'] & ~P.COMPACT_ROW)
            look = v['alt'] if v['row'] == prog['sel_built'] else v['glyphs' if v.get('rec') else 'cells']
            if v.get('rec'):
                cells = P.compose_cells(v['rec'], look, v['default'])
            else:
                flat = look[v['default']]  # an enum record: per choice the bytes of all its words
                cells = [flat[k * W:(k + 1) * W] for k in range(len(v['words']))]
            assert len(cells) == len(v['words']), (pi, e['label'])
            for w, c in zip(v['words'], cells):
                image[w * W:(w + 1) * W] = list(c)
            assert image == list(want), (pi, e['label'])
            # whatever values the other rows show, `on` leaves nothing of them ("18" of the
            # Orientation row's 180° stood beside the card, the built value is 0°)
            full = list(prog['image'])
            for x in prog['values'] + prog['enums']:
                if x['row'] != v['row']:
                    for w in x['words']:
                        full[w * W:(w + 1) * W] = [0xEE] * W
            for sink, a, b in e['on']:
                if sink == 'sram' and not isinstance(b, tuple):
                    full[a * W:a * W + len(b)] = b
            for w, c in zip(v['words'], cells):
                full[w * W:(w + 1) * W] = list(c)
            assert full == list(want), (pi, e['label'], 'a value of another row stays')
            # the card keeps the margin of the quick card's preset at every orientation, at most a step off (USER
            # 2026-12-19: 376 px off at 180 / 270); in the panel frame, from the origin and window 0
            lay = P.page_layout(data, P.board_profile(data), o, prog['page'])[0]
            (vw, vh), step = lay['viewer'], data['position_step']
            assert data['style']['quick_position'] == 'bottom'
            h, vv = e['places_on'][D.PLACES.index('bottom')]
            box = P.turn_window(next(x for x in e['scene'].windows if x['n'] == 0), o, e['scene'].w, e['scene'].h,
                                e['scene'].ctx['tile_w'])
            gap = {0: vh - 1 - vv - box['y1'], 180: vv + box['y0'], 270: h * step + box['x0'],
                   90: vh - 1 - h * step - box['x1']}[o]
            assert 0 <= gap - lay['margin'] < step, (pi, e['label'], o, gap, lay['margin'])
            # the player draws the item's bar at the box the card's scene has
            if v.get('rec') and v['rec']['bar']:
                b = v['rec']['bar']
                P.bar_check(e['scene'], e['label'], o, dict(v['rec'], bar=dict(b, c0=b['k0'], c1=b['k1'])), v['default'])
                assert (b['k0'] != b['c0']) == (o in (180, 270)), (pi, e['label'], o)
            assert not any(e['scene'].windows[k].get('off') is not True
                           for k, x in enumerate(e['scene'].windows) if x['n'] == P.PILL_WINDOW), (pi, e['label'])
            assert e['off'][0] == ('sram', 0, prog['image']), (pi, e['label'])
            # the card box: the item's rows, inside the page
            top, height = e['box']
            assert 0 <= top and 0 < height < prog['scene'].h, (pi, e['label'], e['box'])
            for key in ('on', 'off'):
                lst = stream[f[key]:]
                assert lst[0] == len(e[key]), (pi, key)
                assert all(P.sec_what(lst[1 + k * P.SEC_BYTES])[0] in ('sram', 'sram_map', 'winctrl', 'winctrl_b0') +
                           (('sram_turn', 'text', 'text_turn') if load else ()) for k in range(lst[0])), (pi, key)
            seen[o] = seen.get(o, 0) + 1
    # every orientation: at 90 / 270 svc_osd plays the lists with the font library turned back (page_program)
    assert sorted(seen) == [0, 90, 180, 270] and set(seen.values()) == {sum(map(len, want_rows.values()))}, seen
    print('compact cards: %s' % seen)


def test_load_row():
    # README "Loaded names": the picture page's Colour row, read as the player reads it at every orientation, for both
    # input variants. The row's index record has a load table (bar); choice i's list puts the tiles of its name, right
    # aligned, clear tiles left of a shorter one, into the slots the row's list cells name and nothing else on the page;
    # the record's value i = the same tiles from the card's slots, uploaded by the card's `on`, the last value = the
    # list cells; `off` uploads every slot of the card again as the page program left it
    for inputs in (None, 'dp', 'audio'):
        data, (stream, progs, db, npool) = stream_of(inputs)
        W, panel = P.WORD_BYTES, P.board_profile(data)
        tiles = D.read_tile_file(P.TILE_FILE % (panel['name'], data['style']['default_variant']))
        pool, font = P.tile_pool(data, panel, tiles, P.stream_pages(data))
        seen = 0
        for pi, prog in enumerate(progs):
            load = prog['load']
            assert (load is not None) == (prog['page'] == 'picture'), (inputs, pi)
            if not load:
                continue
            o = D.ORIENTS[pi % len(D.ORIENTS)]
            row = D.load_menu(data['menu_path'], 'picture', D.RELEASE_VERSION)[load['row']]
            assert load['choices'] == row['choices'].split('|') == \
                ['Native', 'Neutral', 'Warm', 'Cool', 'sRGB', 'User', 'Calibrated']
            assert D.key_choices(row) == load['choices']  # every name a choice of a key
            assert load['choices'][load['built']] == row['value'] == 'Neutral'
            assert None in load['names'][load['built']] and None not in load['names'][-1]  # slots for the widest name
            wpt, pidx = len(pool[0]) // W, font[('picture', o % 180)][2]

            def upload(secs):
                got = {}
                for sink, a, b in secs:
                    if a < prog['glyph_base'] or sink not in ('sram', 'sram_turn', 'text', 'text_turn'):
                        continue
                    ts = P.tiles_of(pool, b) if isinstance(b, tuple) else \
                        [b[k:k + wpt * W] for k in range(0, len(b), wpt * W)]
                    assert sink.endswith('_turn') == (isinstance(b, tuple) and o == 180), (pi, sink)
                    for k, t in enumerate(ts):
                        got[(a - prog['glyph_base']) // wpt + k] = \
                            list(P.turn_packed(t) if sink.endswith('_turn') else t)
                return got
            page = upload(prog['secs'])
            turned = lambda k: list(P.turn_packed(pool[pidx[k]]) if o == 180 else pool[pidx[k]])  # noqa: E731
            d = stream[pi * db:(pi + 1) * db]
            at = d[10] << 8 | d[11]
            recs = [fields(P.VALUE_FIELDS, stream[at + 1 + k * P.VALUE_REC:][:P.VALUE_REC]) for k in range(stream[at])]
            assert [r['row'] for r in recs if not r['span'] and r['bar']] == [load['row']], (inputs, pi)
            f = next(r for r in recs if r['row'] == load['row'])
            assert (f['last'], f['menu']) == (len(load['choices']), len(load['choices'])), f
            card = next(e for e in prog['edits'] if e['row'] == load['row'] | P.COMPACT_ROW)
            on, off = upload(card['on']), upload(card['off'])
            assert set(on) == set(off) and not set(on) & set(load['slots']), (inputs, pi)
            assert all(off[g] == page.get(g) for g in off), (inputs, pi, 'off = the page again')
            en = next(x for x in prog['enums'] if x['row'] == load['row'])
            for i, c in enumerate(load['choices']):
                lat = stream[f['bar'] + 2 * i] << 8 | stream[f['bar'] + 2 * i + 1]
                assert stream[lat] == len(load['lists'][i]) <= P.list_max(progs), (inputs, pi, c)
                got = upload(load['lists'][i])
                assert sorted(got) == sorted(load['slots']), (inputs, pi, c)
                keys = sorted((k for k in pidx if k[0] == 's' and k[1] == c and k[2] == prog['scene'].ctx['em'] and
                               k[3] == 'right'), key=lambda k: k[4])
                want = [None] * (len(load['slots']) - len(keys)) + keys
                for g, k in zip(load['slots'], want):
                    assert got[g] == (turned(k) if k else [0] * (wpt * W)), (inputs, pi, c)
                # the card's cells of the choice, left to right (180: the words run the other way)
                cur = P.enum_scene(card['scene'], load['label'], 'Neutral', c)
                idx = {(('turned', k) if o == 180 else k): g for k, g in load['card'].items()}
                img = P.sram_image(P.sram_rows(cur, o, prog['mode'][1], data['limits']['max_row_height']),
                                   {**prog['index'], **idx})[0]
                look = en['alt'] if en['row'] == prog['sel_built'] else en['cells']
                assert look[i] == [b for w in en['words'] for b in img[w * W:(w + 1) * W]], (inputs, pi, c)
                for k in keys:
                    assert on[load['card'][k]] == turned(k), (inputs, pi, c)
            assert en['cells'][-1] == [b for w in en['words'] for b in prog['image'][w * W:(w + 1) * W]], (inputs, pi)
            assert load['lists'][load['built']] and all(page[g] == t for g, t in
                                                        upload(load['lists'][load['built']]).items()), (inputs, pi)
            seen += 1
        assert seen == len(D.ORIENTS), (inputs, seen)
    print('loaded names: ok')


def test_grid_rotated():
    """90 / 270 maps are grids for the chip's remap: every row the same word count, each word
    one tile or a blank of tile width, no all-zero word; the value-edit and compact records are there (svc_osd plays
    them with the font library turned back) and a list changes row heights only, for the remap walks the rows"""
    data = D.load_all()
    panel = P.board_profile(data)
    tiles = D.read_tile_file(P.TILE_FILE % (panel['name'], data['style']['default_variant']))
    pool, font = P.tile_pool(data, panel, tiles, P.PAGES)
    for page in P.PAGES:
        for o in (90, 270):
            prog = P.page_program(data, panel, o, page, font[(page, o)])
            sc, tw = prog['scene'], prog['mode'][0]
            rows = P.sram_rows(sc, o, prog['mode'][1], data['limits']['max_row_height'])
            ncol = -(-sc.w // tw)
            for h, cells in rows:
                assert len(cells) == ncol, (page, o, h, len(cells))
                assert all(c[0] in ('t', 'z') or (c[0] == 'b' and c[1] == tw) for c in cells), (page, o, cells)
                kinds = ''.join('z' if c[0] == 'z' else 'w' for c in cells)
                assert 'zw' not in kinds, (page, o, kinds)
            assert all(c[0] != 'z' for c in rows[0][1]), (page, o, 'row 0 sets the band heights: no zero word')
            assert prog['map_base'] == len(rows) + 1, (page, o)
            for e in prog['edits']:
                for key in ('on', 'off'):
                    for sec in e[key]:
                        if sec[0] == 'sram' and not isinstance(sec[2], tuple) and sec[1] < prog['map_base']:
                            n = min(len(sec[2]), (prog['map_base'] - sec[1]) * P.WORD_BYTES)
                            at = sec[1] * P.WORD_BYTES
                            # row heights only (compact_fold): the remap walks the row total of the program
                            assert P.row_counts(sec[2][:n]) == P.row_counts(prog['image'][at:at + n]), \
                                (page, o, e['row'], key)
            if page == 'picture':
                kinds = {bool(e['row'] & P.COMPACT_ROW) for e in prog['edits']}
                assert kinds == {False, True}, (page, o, 'value-edit and compact records')
    print('90 / 270 grids: ok')


def test_windows_all():
    """every page program writes all window records 0-9 in one section, the windows it does not draw with enable 0,
    so a page shown after another one keeps none of that page's windows (silma_osd_pswitch)"""
    data = D.load_all()
    panel = P.board_profile(data)
    tiles = D.read_tile_file(P.TILE_FILE % (panel['name'], data['style']['default_variant']))
    pool, font = P.tile_pool(data, panel, tiles, P.PAGES)
    n = G.WINDOW_WORDS * P.WORD_BYTES
    card = G.style_blend()[1]
    for page in P.PAGES:
        for o in (0, 90, 180, 270):
            prog = P.page_program(data, panel, o, page, font[(page, o)])
            wins = [r for s, a, r in prog['secs'] if s == 'winctrl']
            assert len(wins) == 1 and len(wins[0]) == G.WINDOWS * n, (page, o)
            drawn = {w['n'] for w in prog['scene'].windows}
            for k in range(G.WINDOWS):
                assert any(wins[0][k * n:(k + 1) * n]) == (k in drawn), (page, o, k)
            # the blend bit on exactly the panel-colour windows
            byte, bit, _lo = G.WIN['blend']
            for w in prog['scene'].windows:
                rec = wins[0][w['n'] * n:(w['n'] + 1) * n]
                assert bool(rec[byte] >> bit & 1) == (w['colour'] == card), (page, o, w['n'])
    print('window records 0-9 in every program: ok')


def test_grid_edges():
    """grid_cells / turn_window / the row limit on synthetic rows: W not a multiple of the tile width, a row of
    blanks only, a tile past the last column, the 90 lattice width"""
    t = ('t', 7)
    # W 50, tw 24: three columns; the tile at x 30 snaps to column 1, the rest are blanks of the colour below
    row = P.grid_cells([('b', 30, 3), t, ('b', 0, 0)], 50, 24)
    assert row == [('b', 24, 3), t, ('b', 24, 0)], row
    assert P.grid_cells([('b', 50, 0)], 50, 24) == [('b', 24, 0)] * 3
    try:
        P.grid_cells([('b', 60, 0), t], 50, 24)
        assert False, 'a tile past the last column must raise'
    except P.PageError:
        pass
    # at 90 the viewer width is the lattice width (72 for W 50): viewer x 0 lands at panel y 71
    w = P.turn_window(dict(x0=0, y0=0, x1=0, y1=0, corners=''), 90, 50, 100, 24)
    assert (w['x0'], w['y0']) == (0, 71), w
    w = P.turn_window(dict(x0=0, y0=0, x1=0, y1=0, corners=''), 270, 50, 100, 24)
    assert (w['x0'], w['y0']) == (99, 0), w
    assert P.REMAP_ROWS_MAX == 0xFF
    print('90 / 270 grid edges: ok')


def test_place_of_the_drawn_card():
    # the card's window box as the program draws it, at each of the nine origins, turned back to the viewer: the
    # margin on the sides the preset names, centred on the others. Before, the menu pages and the quick card were
    # 6 px off at 90 (the window starts behind the unused part of the last band, turn_window)
    data, (_stream, progs, _db, _npool) = stream_of()
    step, seen = data['position_step'], 0
    for pi, prog in enumerate(progs):
        o = D.ORIENTS[pi % len(D.ORIENTS)]
        lay, sc = P.page_layout(data, P.board_profile(data), o, prog['page'])
        scale, (vw, vh) = lay['mode'][2], lay['viewer']
        box = P.turn_window(next(w for w in sc.windows if w['n'] == 0), o, sc.w, sc.h, sc.ctx['tile_w'])
        pw, ph = (box['x1'] - box['x0'] + 1) * scale, (box['y1'] - box['y0'] + 1) * scale
        w, h = (ph, pw) if o in (90, 270) else (pw, ph)
        for preset, (hx, v) in zip(D.PLACES, prog['places']):
            at = D.panel_to_view(o, hx * step + box['x0'] * scale, v + box['y0'] * scale, pw, ph, vw, vh)
            want = D.place_view(preset, w, h, vw, vh, lay['margin'])
            across = 0 if o in (0, 180) else 1  # the step rounding is on the panel's horizontal axis only
            assert abs(at[across] - want[across]) < step and at[1 - across] == want[1 - across], \
                (prog['page'], o, preset, at, want)
            seen += 1
    print('drawn card: %d places' % seen)


def test_gap_row_joined():
    """90 / 270 (README.md "Rotation"): a gap row is one map row with the rest of the text row above it, so on the bench
    panel no page and no card has a row of tiles whose row before it in the walk (90: the one above, 270: the one
    below) is under D.REMAP_TEXT_GAP lines; the lines and the count of map_rows() stay those of the scene"""
    n = 0
    for inputs, o in itertools.product((None, 'dp', 'audio'), (90, 270)):
        data = D.load_all(ROOT, inputs=inputs)
        prof = P.board_profile(data)
        lay = D.layout_pages(data, prof, o, data['style']['default_variant'])
        scenes = dict(lay['scenes'])
        for page in ('quick', 'signal', 'nosig', 'refused'):
            scenes[page] = P.page_layout(data, prof, o, page)[0]['scenes'][page]
        for page, sc in scenes.items():
            ch = sc.ctx['cell_h']
            rows = P.sram_rows(sc, o, ch, data['limits']['max_row_height'])
            assert sum(h for h, _ in rows) == sc.h, (inputs, o, page)
            assert len(rows) - P.map_rows(sc.rows, ch) == (sc.h > sc.y), (inputs, o, page)
            walk = rows if o == 90 else rows[::-1]
            for (h, _), (_, cells) in zip(walk, walk[1:]):
                if any(c[0] == 't' for c in cells):
                    n += 1
                    assert h >= D.REMAP_TEXT_GAP, (inputs, o, page, [x for x, _ in rows])
    assert n > 200, n


def test_card_compact_places():
    # the setting "Quick card" At menu puts the compact card at any preset (STYLE.md "Quick card"), on every panel
    # profile and orientation: within a step of the preset; only at the top at 0 / 90, where the rows above the item
    # come first in the plane and the origin holds no negative value, it may stand lower: never lower than its own row
    # in the menu page at that preset. Never closer to an edge than the margin
    data, seen, low = D.load_all(), 0, set()
    step = data['position_step']
    for prof, page in itertools.product(data['panels'], ('picture', 'colour', 'white')):
        items = [r['label'] for r in D.load_menu(data['menu_path'], page, D.RELEASE_VERSION) if r.get('picture') == 'yes']
        for o in D.ORIENTS:
            lay, sc = P.page_layout(data, prof, o, page)
            plain = P.page_layout(data, prof, o, page, select={page: None})[1]
            cell_h, scale, (vw, vh) = lay['mode'][1], lay['mode'][2], lay['viewer']
            for label in items:
                cur, top, height = P.compact_scene(sc, label, plain)
                if o in (180, 270):
                    cur = (P.compact_fold if o == 180 else P.compact_cut)(cur, label, top, height, cell_h)
                places = P.box_places(data, lay, cur, o, top, height, data['style']['quick_position'], P.fold_slack(lay, step))[0]
                near = P.fold_slack(lay, step) if o == 180 else step  # the folded rows lie before the card there
                box = P.turn_window(dict(x0=0, y0=top, x1=cur.w - 1, y1=top + height - 1, corners=''), o, cur.w, cur.h,
                                    cur.ctx['tile_w'])
                w, h = cur.w * scale, height * scale
                for preset, (hx, v) in zip(D.PLACES, places):
                    x, y = D.panel_to_view(o, hx * step + box['x0'] * scale, v + box['y0'] * scale,
                                           *((h, w) if o in (90, 270) else (w, h)), vw, vh)
                    wx, wy = D.place_view(preset, w, h, vw, vh, lay['margin'])
                    row = D.place_view(preset, sc.w * scale, sc.h * scale, vw, vh, lay['margin'])[1] + top * scale
                    at = (prof['name'], o, label, preset, x - wx, y - wy)
                    assert abs(x - wx) <= step and min(x, y, vw - x - w, vh - y - h) >= lay['margin'], at
                    if abs(y - wy) > near:
                        low.add((o, preset))
                        assert wy < y <= row, at
                    seen += 1
    assert low == {(o, p) for o in (0, 90) for p in ('top_left', 'top', 'top_right')}, low
    print('compact cards: %d places' % seen)


def test_card_short_every_panel():
    # the short signal card has a place on every panel profile at every orientation (180 was refused on the 13.3 inch
    # 1920 x 1080 panel, whose hidden row is 5 lines higher than the margin)
    data = D.load_all()
    for prof in data['panels']:
        for o in (180, 270):
            lay = P.page_layout(data, prof, o, 'signal')[0]
            short = P.card_short(data, lay, 'signal', o)
            at = short['places'][D.PLACES.index(lay['place']['signal'])]
            off = {180: at[1], 270: at[0] * data['position_step']}[o] + \
                sum(r['h'] for r in lay['scenes']['signal'].rows[len(short['scene'].rows):]) * lay['mode'][2] - lay['margin']
            assert 0 <= off <= max(lay['margin'] // P.SHORT_SLACK, data['position_step']), (prof['name'], o, off, lay['margin'])


def test_card_short():
    # the two heights of a card with a hidden row (gen_osd_page card_short), read as the player reads them: the
    # hidden row's edit record, `on` = the short card's windows and place record, `off` = the card as built
    data, (stream, progs, db, npool) = stream_of()
    seen = 0
    for pi, prog in enumerate(progs):
        cards = [e for e in prog['edits'] if e.get('places_on') and not e['row'] & P.COMPACT_ROW]
        if not cards:
            continue
        o = D.ORIENTS[pi % len(D.ORIENTS)]
        lay, sc = P.page_layout(data, P.board_profile(data), o, prog['page'])
        short = P.card_short(data, lay, prog['page'], o)
        # every row above the hidden ones keeps its offset; the card is one row lower, windows end that much higher
        assert short['scene'].rows == sc.rows[:len(short['scene'].rows)], pi
        cut = sc.h - short['scene'].h
        assert cut == sum(r['h'] for r in sc.rows[len(short['scene'].rows):]) > 0, pi
        for w, t in zip(short['wins'], sc.windows):
            assert (w['y0'], w['y1']) == (t['y0'], t['y1'] - cut), (pi, w, t)
        assert all(h >= 0 and v >= 0 for h, v in short['places']), (pi, short['places'])
        d = stream[pi * db:(pi + 1) * db]
        at = d[12] << 8 | d[13]
        n = stream[at]
        recs = [fields(P.EDIT_FIELDS, stream[at + 1 + k * P.EDIT_REC:][:P.EDIT_REC]) for k in range(n)]
        f = next(r for r in recs if r['row'] == cards[0]['row'])
        assert f['pon'] and f['poff'], (pi, f)
        for key, want in (('pon', short['places']), ('poff', [lay['places'][prog['page']][p] for p in D.PLACES])):
            rec = stream[f[key]:f[key] + 2 + 4 * P.PLACE_VALS]
            m = rec[0] << 8 | rec[1]
            vals = [rec[2 + 2 * k] << 8 | rec[3 + 2 * k] for k in range(2 * P.PLACE_VALS)]
            got = [(vals[stream[m + k] >> 4], vals[P.PLACE_VALS + (stream[m + k] & 0xF)]) for k in range(9)]
            assert got == list(want), (pi, key, got, want)
        for key in ('on', 'off'):
            lst = stream[f[key]:]
            assert lst[0] == len(cards[0][key]) and all(P.sec_what(lst[1 + k * P.SEC_BYTES])[0] in ('winctrl', 'winctrl_b0')
                                                         for k in range(lst[0])), (pi, key)
        seen += 1
    assert seen, 'no card of two heights'
    print('card heights: %d programs' % seen)


def test_enum_table():
    # an enum row's record (gen_osd_page ENUM_ROWS), read as the player reads it: value i gives the page with choice
    # i of the row (enum_scene: right-aligned, blanks of the tile width on the left), the last value the dash; a walk
    # over every value and back writes only cells that differ and ends at the built page
    data, (stream, progs, db, _npool) = stream_of()
    check_enum_table(data, stream, progs, db)


def test_fw_enum_rows_have_records():
    # osd3 orient-label (F3): every enum row the firmware menu lets the user change (tools/gen_keys.py fw_pages:
    # enabled, with a consumer) has a value record in every program of its page, at every orientation, in both input
    # variants; without one svc_osd_redraw_value() gets E_ARG and the row shows its built text whatever the choice
    # (spec/osd/STYLE.md "No silent choice"; before: picture / Orientation said 0° at 90 / 180 / 270)
    import gen_keys as K
    keep = K.MENU_INPUTS
    try:
        for inputs in (None, 'dp', 'audio'):
            K.MENU_INPUTS = inputs
            fw, _info = K.fw_pages(K.menu_pages(), K.consumers(), K.stream_pages())
            want = {(n, d['label']) for n, _t, r in fw for d in r
                    if d['kind'] == 'ENUM' and not d['disabled'] and not d.get('fw_off')}
            assert ('osd', 'Rotation') in want and ('osd', 'Position') in want, (inputs, want)
            data, (_stream, progs, _db, _npool) = stream_of(inputs)
            assert want <= set(P.enum_settings_of(data)), (inputs, want - set(P.enum_settings_of(data)))
            for page, label in want:
                mine = [p for p in progs if p['page'] == page]
                assert len({D.ORIENTS[progs.index(p) % len(D.ORIENTS)] for p in mine}) == len(D.ORIENTS), page
                for p in mine:
                    assert [e for e in p['enums'] if e['label'] == label], (inputs, page, label, progs.index(p))
    finally:
        K.MENU_INPUTS = keep
    print('fw enum rows with records: ok')


def check_enum_table(data, stream, progs, db):
    """test_enum_table on the program stream of @data (one input variant)"""
    W = P.WORD_BYTES
    seen = 0
    for pi, prog in enumerate(progs):
        if not prog['enums']:
            continue
        d = stream[pi * db:(pi + 1) * db]
        at = d[10] << 8 | d[11]
        o = D.ORIENTS[pi % len(D.ORIENTS)]
        sc, ch = prog['scene'], prog['mode'][1]
        for j, en in enumerate(prog['enums']):
            e = stream[at + 1 + (len(prog['values']) + len(prog['hides']) + j) * P.VALUE_REC:][:P.VALUE_REC]
            f = fields(P.VALUE_FIELDS, e)
            n = len(en['choices'])
            if en.get('load'):
                assert (f['row'], f['first'], f['step'], f['last'], f['menu']) == (en['row'], 0, 1, n, n), pi
                continue  # names loaded one at a time: test_load_row
            assert not f['bar'], pi
            assert (f['row'], f['first'], f['step'], f['last']) == (en['row'], 0, 1, n - 1), pi
            assert not [e for e in prog['enums'] if e is not en and e['row'] != en['row'] and
                        set(e['words']) & set(en['words'])], (pi, en['label'], 'cells of another row')
            # m4-23: a label choice record (gen_osd_page label_records: the label's forms, no dash, label_scene)
            lab = en.get('label_form', False)
            dash = not lab and (prog['page'], en['label']) not in P.enum_settings_of(data)
            row = [x for x in D.load_menu(data['menu_path'], prog['page'], D.RELEASE_VERSION)
                   if x['label'] == en['label'] and x['kind'] != 'title'][0]
            # built with the value of menu.tsv (a label record: the row's own label)
            assert en['choices'][f['menu']] == (en['label'] if lab else row['value']), (pi, en['label'])
            assert (en['choices'][-1] is None) == dash, pi
            if lab:
                # the DP signal card's input name, or the refused card's range label (design:refusal-card)
                assert en['choices'] == ([f for f, _ in P.RANGE_FORMS] if prog['page'] == 'refused' else
                                         ['HDMI', 'USB-C']), (pi, en['choices'])
            elif not dash:
                assert en['choices'] == row['choices'].split('|') and n > 1, (pi, en['choices'])
            words = [stream[f['words'] + 2 * k] << 8 | stream[f['words'] + 2 * k + 1] for k in range(f['cells'])]
            built = row['value']

            def scene_of(i, c):
                if lab:
                    return P.label_scene(sc, en['label'], c)
                cur = P.enum_scene(sc, en['label'], built, c)
                # bl-165d: an enum line's label forms change with its choice (the no signal card's reset form)
                return P.label_scene(cur, en['label'], row['label_forms'][i]) if 'label_forms' in row else cur
            want = [P.sram_image(P.sram_rows(scene_of(i, c), o, ch, data['limits']['max_row_height']),
                                 prog['index'])[0] for i, c in enumerate(en['choices'])]
            assert want[f['menu']] == list(prog['image']), pi
            image, cur = list(prog['image']), f['menu']
            for idx in list(range(n)) + list(range(n - 1, -1, -1)) + [n - 1, f['menu']]:
                old = stream[f['data'] + cur * f['cells'] * W:][:f['cells'] * W]
                new = stream[f['data'] + idx * f['cells'] * W:][:f['cells'] * W]
                for k in range(f['cells']):
                    if old[k * W:(k + 1) * W] != new[k * W:(k + 1) * W]:
                        image[words[k] * W:(words[k] + 1) * W] = new[k * W:(k + 1) * W]
                cur = idx
                assert image == list(want[idx]), (pi, idx)
            seen += 1
    assert seen, 'no enum row'


def test_class_order():
    """the tile classes: the same classes in another order, never more font runs than the Gray code order"""
    def worst(seq, b):
        return P.nruns([i for i, m in enumerate(seq) if m >> b & 1])
    rnd = random.Random(5)
    for _ in range(12):
        masks = set(rnd.sample(range(1, 64), 9))
        seq, gray = P.class_order(masks | {0}), sorted(masks, key=P.gray_rank)
        assert seq[0] == 0 and sorted(seq[1:]) == sorted(masks), seq
        assert max(worst(seq, b) for b in range(6)) <= max(worst(gray, b) for b in range(6)), (seq, gray)
        assert seq == P.class_order(masks), seq


def without_hdr(rows):
    """@rows of the page Colour settings without the row HDR, which the images with the audio output have below Input range"""
    i = rows.index(('item', 'HDR'))
    assert (rows[i - 1], rows[i + 1]) == (('item', 'Input range'), ('item', 'Gamma')), rows
    return rows[:i] + rows[i + 1:]


def test_dp_variant():
    """the DP input variant (osd_design.INPUTS 'dp', spec/osd/menu_dp.tsv, menu_audio.tsv): the rows of menu.tsv in the
    same order (an overlay row replaces its row in place), the input select and the page row Audio on the first page above
    LED, its pool in banks 3, 4,
    7 within each bank's room, every section inside its bank's part, details Input as enum records without a
    dash (HDMI | USB-C, built HDMI) walked like test_enum_table; an overlay row that is not one menu.tsv row fails"""
    base, data = D.load_all(), D.load_all(inputs='dp')
    assert data['pool_banks'] == (3, 4, 7) and base['pool_banks'] == D.POOL_BANKS
    for page in D.PAGES + D.LIVE_PAGES:
        rows = [(r['kind'], r['label']) for r in D.load_menu(data['menu_path'], page, D.RELEASE_VERSION)]
        if page == 'menu':
            i = rows.index(('item', 'Input'))
            assert rows[i + 1:i + 3] == [('item', 'Audio'), ('item', 'LED')], rows
            rows = rows[:i] + rows[i + 2:]
        if page == 'colour':
            rows = without_hdr(rows)
        assert rows == [(r['kind'], r['label']) for r in D.load_menu(base['menu_path'], page, D.RELEASE_VERSION)]
    pic = [r for r in D.load_menu(data['menu_path'], 'menu', D.RELEASE_VERSION) if r['label'] == 'Input'][0]
    assert (pic['value'], pic['choices'], pic['state']) == ('Auto', 'Auto|HDMI|USB-C', 'normal')
    # the page Audio is the one of the other images
    assert D.load_menu(data['menu_path'], 'audio', D.RELEASE_VERSION) == D.load_menu(
        D.load_all(inputs='audio')['menu_path'], 'audio', D.RELEASE_VERSION)
    data, (stream, progs, db, npool) = stream_of('dp')
    rooms = D.pool_rooms(banks=data['pool_banks'])
    assert [b for b, _, _ in stream.parts] == [3, 4, 7]
    # a bank may be empty (its array then holds one 0xFF byte no section names)
    assert all(0 <= n <= room for (_, _, n), room in zip(stream.parts, rooms)), (stream.parts, rooms)
    assert stream.parts[0][2] > 0, stream.parts
    parts = {bank: n for bank, _, n in stream.parts}
    fa = P.field_at(P.SEC_FIELDS)
    for i in range(len(progs)):
        d = stream[i * db:(i + 1) * db]
        for k in range(d[9]):
            e = d[P.DIR_HEAD + k * P.SEC_BYTES:P.DIR_HEAD + (k + 1) * P.SEC_BYTES]
            bank, off = P.sec_what(e[fa['what']])[1], e[fa['off']] << 8 | e[fa['off'] + 1]
            n = e[fa['len']] << 8 | e[fa['len'] + 1]
            assert off + n <= (stream.low if bank == P.STREAM_BANK else parts[bank]), (i, k, bank, off, n)
    got = {(p['page'], en['label']): en['choices'] for p in progs for en in p['enums']}
    assert got[('details', 'Input')] == ['HDMI', 'USB-C'], got
    assert got[('menu', 'Input')] == ['Auto', 'HDMI', 'USB-C'], got  # the select: a setting, no dash
    # m4-23: the signal card's label names the shown input (osd_design.label_choices), built HDMI, no dash
    assert got[('signal', 'HDMI')] == ['HDMI', 'USB-C'], got
    sig = [en for p in progs for en in p['enums'] if (p['page'], en['label']) == ('signal', 'HDMI')]
    assert sig and all(en['row'] == 0 and en['default'] == 0 for en in sig), sig
    assert not [en for p in stream_of()[1][1] for en in p['enums'] if p['page'] == 'signal']
    check_enum_table(data, stream, progs, db)
    with tempfile.TemporaryDirectory() as tmp:
        over = os.path.join(tmp, 'menu_dp.tsv')
        with open(data['menu_path'][1]) as f:
            text = f.read().replace('details\tline\tInput', 'details\tline\tInputs')
        with open(over, 'w') as f:
            f.write(text)
        try:
            D.read_menu((data['menu_path'][0], over))
            raise AssertionError('no error for an overlay row that is not a menu.tsv row')
        except D.LayoutError as e:
            assert 'is not one row' in str(e), e
    print('dp variant: pool %s, %d tiles' % ('/'.join('%d:%d' % (b, n) for b, _, n in stream.parts), npool))


def test_audio_variant():
    """the input variant of the one-input images with the audio output (osd_design.INPUTS 'audio', spec/osd/menu_audio.tsv): the
    menu.tsv rows of every page plus one page row above LED, the page Audio after the setting pages (the page codes
    before it stay), every select record and value of the page, the pool within each bank's room (bank 7 with the
    variant's own code reserve), and a `before` that names no row fails"""
    base, data = D.load_all(), D.load_all(inputs='audio')
    labels = lambda d, page: [(r['kind'], r['label']) for r in D.load_menu(d['menu_path'], page, D.RELEASE_VERSION)]
    for page in D.PAGES + D.LIVE_PAGES:
        rows, was = labels(data, page), labels(base, page)
        if page == 'menu':
            i = rows.index(('item', 'Audio'))
            assert rows[i + 1] == ('item', 'LED'), rows
            rows = rows[:i] + rows[i + 1:]
        if page == 'colour':
            rows = without_hdr(rows)
        assert rows == was, (page, rows, was)
    assert labels(data, 'audio') == [('title', 'Audio'), ('item', 'Audio'), ('item', 'Volume'), ('item', 'Mute'),
                                     ('item', 'Back'), ('hint', '{keys}')], labels(data, 'audio')
    pages = P.stream_pages(data)
    assert 'audio' in pages and 'audio' not in P.stream_pages(base)
    data, (stream, progs, db, npool) = stream_of('audio')
    rooms = D.pool_rooms(banks=data['pool_banks'], inputs='audio')
    assert rooms[-1] < D.pool_rooms(banks=data['pool_banks'])[-1]
    assert all(0 <= n <= room for (_, _, n), room in zip(stream.parts, rooms)), (stream.parts, rooms)
    hdr = [en for p in progs if p['page'] == 'colour' for en in p['enums'] if en['label'] == 'HDR']
    assert len(hdr) == len(D.ORIENTS) and all((en['row'], en['choices'], en['default']) == (2, ['Off', 'On'], 0) for en in hdr), hdr
    mine = [p for p in progs if p['page'] == 'audio']
    assert len(mine) == len(D.ORIENTS)
    for p in mine:
        assert [e['label'] for e in p['enums']] == ['Audio', 'Mute'], p['enums']
        assert len(p['values']) == 1 and len(p['selects']) == 4, (p['values'], len(p['selects']))
        # both rows are built as Off: each record writes the cells of its own row only (before: Audio On showed Mute On)
        assert not set(p['enums'][0]['words']) & set(p['enums'][1]['words']), [e['words'] for e in p['enums']]
        # the page's one edit state (Volume, menu row 2 with the title) has its record: no pill, the handle
        assert [e['row'] for e in p['edits']] == [p['values'][0]['row']] == [2], p['edits']
    check_enum_table(data, stream, progs, db)
    with tempfile.TemporaryDirectory() as tmp:
        over = os.path.join(tmp, 'menu_audio.tsv')
        with open(data['menu_path'][1]) as f:
            lines = f.read().split('\n')
        at = [i for i, ln in enumerate(lines) if ln.startswith('menu\titem\tAudio')]
        assert len(at) == 1, at
        lines[at[0]] = lines[at[0]].replace('\tLED\t', '\tQuit\t')
        with open(over, 'w') as f:
            f.write('\n'.join(lines))
        try:
            D.read_menu((data['menu_path'][0], over))
            raise AssertionError('no error for a new row before a row that is not there')
        except D.LayoutError as e:
            assert 'Quit' in str(e), e
    print('audio variant: pool %s, %d tiles' % ('/'.join('%d:%d' % (b, n) for b, _, n in stream.parts), npool))


def test_input_name_defs():
    # m4-22d: the one-input header names the DP variant's input rows OSD_PG_ROW_ABSENT (constant-false code in svc/
    # svc_osd_live.c, svc/svc_osd.c); the DP header has the rows and the input names' choice indices
    one = P.input_name_defs(D.load_all())
    dp = P.input_name_defs(D.load_all(inputs='dp'))
    assert one[0] == dp[0] and '0xFFu' in one[0]
    for name in ('MENU_INPUT', 'DETAILS_INPUT'):
        assert any(re.match(r'#define OSD_PG_ROW_%s\s+OSD_PG_ROW_ABSENT$' % name, ln) for ln in one), one
        assert not any('OSD_PG_ROW_%s ' % name in ln for ln in dp), dp
    assert not any('OSD_PG_INPUT_' in ln for ln in one), one
    # m4-23: the signal card's label row (a label choice row, INPUT_LABEL_ROWS) the same way
    assert any(re.match(r'#define OSD_PG_ROW_SIGNAL_INPUT\s+OSD_PG_ROW_ABSENT$', ln) for ln in one), one
    assert [ln.split()[1:] for ln in dp[1:]] == [['OSD_PG_ROW_SIGNAL_INPUT', '0u'], ['OSD_PG_INPUT_HDMI', '0u'],
                                                 ['OSD_PG_INPUT_USB_C', '1u']], dp
    print('input name defs: one-input %d lines, dp %d lines' % (len(one), len(dp)))


def test_live_fit():
    # the widest live row fits its span or the build fails (svc_osd_live.c row_align has no cut)
    P.live_fit('DETAILS_RESOLUTION', 10, [(4, 2), (4, 0)])
    assert raises(P.live_fit, 'DETAILS_RESOLUTION', 9, [(4, 2), (4, 0)])


def test_osd_live_table():
    # svc/svc_osd_live.c osd_live[] = the generated live runs (spec/osd/menu.tsv vkind live) in the same order, each
    # entry's page / row / span / slots / strip names of one run
    data, (_stream, progs, _db, _npool) = stream_of()
    want = [w for w in re.findall(r'#define OSD_PG_SLOTS_(\w+)', P.live_names(data, progs))
            if not w.startswith('REFUSED_H_FREQUENCY_')]  # the range row: composed by refused_row(), not a table run
    src = open(os.path.join(ROOT, 'svc', 'svc_osd_live.c')).read()
    table = src[src.index('osd_live[] = {'):]
    table = table[:table.index('};')]
    got = []
    for e in re.findall(r'\{([^{}]*)\}', table):
        f = [x.strip() for x in e.split(',')]
        assert len(f) == 8, f
        run = f[4][len('OSD_PG_SLOTS_'):]
        row = run.rsplit('_', 1)[0]
        assert f[0] == 'OSD_PG_PAGE_' + row.split('_')[0], f
        assert (f[1], f[2]) == ('OSD_PG_ROW_' + row, 'OSD_PG_SPAN_' + row), f
        assert (f[6], f[7]) == ('OSD_PG_STRIP_' + run, 'OSD_PG_NSTRIP_' + run), f
        got.append(run)
    assert got == want, (got, want)
    print('osd_live: %d runs as generated' % len(got))


def test_compact_default():
    # the "Picture edit" build default: Compact -> 1, Full -> 0, another value or no row: the build fails
    data = D.load_all()
    assert P.compact_default(data) in (0, 1)
    text = open(data['menu_path']).read()
    with tempfile.TemporaryDirectory() as tmp:
        # menu.tsv reads its neighbour tables: a copy of its directory
        tmp = os.path.join(tmp, 'spec')
        shutil.copytree(os.path.dirname(data['menu_path']), tmp)
        for value, want in (('Compact', 1), ('Full', 0), ('Half', None)):
            path = os.path.join(tmp, os.path.basename(data['menu_path']))
            lines = [ln.replace('\tCompact\t', '\t%s\t' % value, 1) if '\tPicture edit\t' in ln else ln
                     for ln in text.split('\n')]
            open(path, 'w').write('\n'.join(lines))
            d = dict(data, menu_path=path)
            if want is None:
                assert raises(P.compact_default, d)
            else:
                assert P.compact_default(d) == want, value


def test_compact_mockups():
    # smoke test of tools/osd_mockup.py compact_mockups (FreeType: runs where freetype-py is installed, the
    # tools/osd-fontenv of the workspace; the plain host test has no FreeType)
    try:
        import osd_mockup as M
    except ImportError:
        print('compact_mockups: no freetype-py here, not run (tools/osd-fontenv runs it)')
        return
    if not os.path.isfile(M.FONT):
        print('compact_mockups: SILMA_INTER_TTF names no font file, not run (third_party/inter/README.md)')
        return
    with tempfile.TemporaryDirectory() as tmp:
        M.compact_mockups(tmp)
        out = sorted(os.listdir(tmp))
    assert 'sheet_A_compact.png' in out and len([f for f in out if f.startswith('A_compact_')]) == 4, out


def main():
    for name, fn in sorted(globals().items()):
        if name.startswith('test_') and callable(fn):
            fn()
    print('test_gen_osd_page: ok')


if __name__ == '__main__':
    main()
