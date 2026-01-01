#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Expected results of tests/host/test_osd_player.c: for every page program of the stream (page x orientation) the
CRC-32 of the OSD SRAM, the window-control words, the colour table and the corner profile registers after the C
player has played it, made from the generator's own sections BEFORE zero-run packing (tile pool tiles, turned by
turn_packed at 180), the SRAM after value changes made from the scene (value_scene + sram_image), and for every
row with a change state the SRAM and window words after entering the state, after a value change in it and after leaving it,
made from the edit layout (edit_page: its glyph slots and padded map), not from its sections, and for every program
the origin (h, v) of each of the nine presets (osd_design page_places, STYLE.md "Position") that osd_page_move must
write, for every range item a walk over every value (list page and value-edit state, chained SRAM CRC-32s), and for
every select record of a program but the built row's the SRAM and window words of a fresh layout with that row selected
(osd_design.select_menu via page_layout select=) and, for a range item, the SRAM after its last value in that look,
and for every choice of the row with loaded names (gen_osd_page.py load_row) the SRAM of the list page with its name and
of the row's compact card at it.
usage: gen_osd_player_expect.py OUT.h"""
import os
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_osd_page as P  # noqa: E402
import osd_design as D  # noqa: E402

W = P.WORD_BYTES
LUT_BYTES = 64 * 3  # OSD_LUT_ADDR_INDEX 6 bits, R, G, B (the player's LUT_BYTES)


def windows_of(win, scene, o, like):
    """the window-control words once the player shows @scene (a state of page scene @like, whose program left @win):
    every window its record, its round byte when it is shown; a window of @like the state does not have is off (its
    record zero, its enable bit too, its round byte as it was)"""
    w = bytearray(win)
    size = P.G.WINDOW_WORDS * W
    rec = {x['n']: [0] * size for x in like.windows}
    for x in scene.windows:
        rec[x['n']] = P.window_words(x, o, scene)
        if x['radius'] and not x.get('off'):
            w[P.round_word_addr(x['n']) * W] = P.pack_round_word(P.turn_window(x, o, scene.w, scene.h,
                                                                              scene.ctx['tile_w']))
    for n, r in rec.items():
        assert len(r) == size, n
        w[(P.G.WINDOW_BASE + P.G.WINDOW_WORDS * n) * W:(P.G.WINDOW_BASE + P.G.WINDOW_WORDS * (n + 1)) * W] = bytes(r)
    return w


def turned_tile(t, o):
    """the glyph bytes of the levels @t of a tile as the font library holds them after its turn to @o = 90 or 270 degrees
    (spec/osd/README.md "Turned glyphs"): every sub-glyph (upper left, upper right, lower left, lower
    right), of each its low bit plane, then its high one, as one run of bits, the most significant of a word (its byte 2) first: 12 rows of 18 pixels, a row = a pixel
    column of the upright sub-glyph, at 90 the last column first, top to bottom; at 270 the tile upside down first, its
    sub-glyphs from the last to the first"""
    out = []
    if o == 270:
        t = [r[::-1] for r in t[::-1]]
    for sub in ((3, 2, 1, 0) if o == 270 else (0, 1, 2, 3)):
        for plane in (0, 1):
            x0, y0 = 12 * (sub & 1), 18 * (sub >> 1)
            bits = [t[y0 + y][x0 + x] >> plane & 1 for x in range(11, -1, -1) for y in range(18)]
            run = [sum(b << (7 - i) for i, b in enumerate(bits[k:k + 8])) for k in range(0, len(bits), 8)]
            out += [run[k + 2 - i] for k in range(0, len(run), 3) for i in range(3)]
    return out


def line_expect(data, p, tiles, o, pi):
    """rows of exp_line: every text of the bottom line of program @p, on the list page (edit 0), in the change state (1) and on the
    compact card (2) of each menu row, with the CRC-32 of its glyph slots and of its cells in the map"""
    sc, out = p['scene'], []
    if not sc.line:
        return out
    cw, ch = p['mode'][:2]
    rmax, n = data['limits']['max_row_height'], sc.line.n

    def one(scene, row, edit, label, choice):
        cur = P.line_on(scene, label, edit > 0, choice)
        slots = {}
        for r in cur.rows:
            for c in r['cells']:
                if c[0] == 't' and c[1][0] == D.LINE_TILE:
                    t = D.line_tile(data['metrics'], tiles, (cw, ch), c[1])
                    up = P.pack_tile_2bit(t, cw, ch)
                    slots[c[1][1]] = turned_tile(t, o) if o in (90, 270) else P.turn_packed(up) if o == 180 else up
        assert sorted(slots) == list(range(n)), (p['page'], label)
        rows = P.sram_rows(cur, o, ch, rmax)
        if edit == 1:
            rows = P.pad_rows(rows, P.sram_rows(p['scene'], o, ch, rmax), cw)
        img, map_base = P.sram_image(rows, p['index'])
        word = P.line_word(rows, map_base)[0]
        cells = bytes(img[word * W:(word + n) * W])
        out.append('\t{%du, %du, %du, %du, %du, %du, 0x%08Xu, 0x%08Xu},' % (
            pi, row, edit, choice, word, n, zlib.crc32(bytes(b for i in range(n) for b in slots[i])), zlib.crc32(cells)))

    menu = D.load_menu(data['menu_path'], p['page'], D.RELEASE_VERSION)
    for num, r in enumerate(menu):
        if r['label'] not in sc.line.rows or r['kind'] != 'item':
            continue
        one(sc, num, 0, r['label'], 0)
        by = range(max(1, len(sc.line.rows[r['label']][1])))
        states = [x for e in p['edits'] if e['row'] == P.EDIT_ANY for x in e['states'] if x['row'] == num]
        states += [e for e in p['edits'] if e['row'] == num | P.COMPACT_ROW]
        for e in states:
            for choice in by:
                one(e['scene'], num, 2 if e['row'] & P.COMPACT_ROW else 1, r['label'], choice)
    return out


def edited(p, e):
    """(last value of the item edit record @e edits, scene -> that scene with the item at it): a range item, else a
    choice row (its value = the choice index)"""
    v = next((v for v in p['values'] if v['row'] == e['row']), None)
    if v:
        return v['values'][-1], lambda scene: P.value_scene(scene, v['label'], v['values'][-1])
    v = next(v for v in p['enums'] if v['row'] == e['row'])
    if v.get('load'):
        return 0, lambda scene: scene  # its cells stay, the name is their tiles (load_crcs)
    built, last = v['choices'][v['default']], len(v['choices']) - 1
    return last, lambda scene: P.enum_scene(scene, v['label'], built, v['choices'][last])


def edit_crcs(data, p, e, o, base, win, tiles):
    """CRC-32 of SRAM / window words: value-edit on (menu values), then the edited item at its last value,
    then back to the list page (that value kept)"""
    ch, rmax = p['mode'][1], data['limits']['max_row_height']
    sram = bytearray(base)

    def image(scene, index, like=None):
        rows = P.sram_rows(scene, o, ch, rmax)
        if like is not None:
            rows = P.pad_rows(rows, P.sram_rows(like, o, ch, rmax), p['mode'][0])
        return P.sram_image(rows, index)[0]

    def windows(scene):
        return windows_of(win, scene, o, p['scene'])

    img = image(e['scene'], e['index'], p['scene'])
    sram[:len(img)] = bytes(img)
    out = [zlib.crc32(sram), zlib.crc32(windows(e['scene']))]
    at_last = edited(p, e)[1]
    last = at_last(e['scene'])
    img = image(last, e['index'], p['scene'])
    sram[:len(img)] = bytes(img)
    out += [zlib.crc32(sram), zlib.crc32(windows(last))]
    off = bytearray(base)
    last = at_last(p['scene'])
    img = image(last, p['index'])
    off[:len(img)] = bytes(img)
    return out + [zlib.crc32(off), zlib.crc32(windows(last))]


def compact_crcs(data, p, e, o, base, win, tiles):
    """CRC-32 of SRAM / window words with compact card @e on (menu values): its scene (gen_osd_page.py compact_scene:
    the item's row in the not-selected look, the pill off, STYLE.md "Highlight only in the menu")"""
    sram = bytearray(base)
    img = P.sram_image(P.sram_rows(e['scene'], o, p['mode'][1], data['limits']['max_row_height']), p['index'])[0]
    sram[:len(img)] = bytes(img)
    return zlib.crc32(sram), zlib.crc32(windows_of(win, e['scene'], o, p['scene']))


def tile_put(sram, p, pool, pidx, turned, key, g):
    """the tile of @key (None = a clear one) in glyph slot @g of the SRAM"""
    wpt = len(pool[0]) // W
    t = [0] * (wpt * W) if key is None else P.turn_packed(pool[pidx[key]]) if turned else pool[pidx[key]]
    sram[(p['glyph_base'] + g * wpt) * W:(p['glyph_base'] + (g + 1) * wpt) * W] = bytes(t)


def load_crcs(data, p, e, o, base, pool, pidx, i, tiles):
    """CRC-32 of the SRAM with choice @i of the loaded row: the list page (its name's tiles in the row's glyph slots) and
    the row's compact card @e over it (every name's tiles in the card's slots, the scene with choice @i)"""
    load, turned = p['load'], o == 180
    sram = bytearray(base)
    for key, g in zip(load['names'][i], load['slots']):
        tile_put(sram, p, pool, pidx, turned, key, g)
    lst = zlib.crc32(sram)
    for key, g in load['card'].items():
        tile_put(sram, p, pool, pidx, turned, key, g)
    cur = P.enum_scene(e['scene'], load['label'], load['choices'][load['built']], load['choices'][i])
    index = P.GlyphIndex(p['index'])
    index.update((('turned', k) if turned else k, g) for k, g in load['card'].items())
    img = P.sram_image(P.sram_rows(cur, o, p['mode'][1], data['limits']['max_row_height']), index)[0]
    sram[:len(img)] = bytes(img)
    return lst, zlib.crc32(sram)


def walk(n, default):
    """value indices of a walk over every value: up, down, far jumps, back to the default"""
    return list(range(n)) + list(range(n - 1, -1, -1)) + [n - 1, n // 2, 1, default]


def chain(crcs):
    """CRC-32 of the little-endian CRC-32s of every step (test_osd_player.c test_walk)"""
    return zlib.crc32(b''.join(c.to_bytes(4, 'little') for c in crcs))


def walk_crcs(data, p, o, base, win, tiles, v, e):
    """chained SRAM and window CRC-32s of a walk over every value of range item v (drawn record): in the list page (the other
    items at their menu values), and with edit record e in value-edit state (0 when the item has none), the walk
    starting at the item's last value (test_edit leaves it there)"""
    ch, rmax = p['mode'][1], data['limits']['max_row_height']
    sram = bytearray(base)
    out = []
    for i in walk(len(v['values']), v['default']):
        cur = P.value_scene(p['scene'], v['label'], v['values'][i])
        img = P.sram_image(P.sram_rows(cur, o, ch, rmax), p['index'])[0]
        sram[:len(img)] = bytes(img)
        out += [zlib.crc32(sram), zlib.crc32(windows_of(win, cur, o, p['scene']))]
    lst = chain(out)
    if e is None:
        return lst, 0
    sram = bytearray(base)
    out = []
    for i in walk(len(v['values']), v['default']):
        cur = P.value_scene(e['scene'], v['label'], v['values'][i])
        rows = P.pad_rows(P.sram_rows(cur, o, ch, rmax),
                          P.sram_rows(p['scene'], o, ch, rmax), p['mode'][0])
        img = P.sram_image(rows, e['index'])[0]
        sram[:len(img)] = bytes(img)
        out += [zlib.crc32(sram), zlib.crc32(windows_of(win, cur, o, p['scene']))]
    return lst, chain(out)


def select_crcs(data, panel, p, o, page, base, win, e):
    """CRC-32 of SRAM / window words of the page laid out with row e selected (the built row unselected), then the
    SRAM with the row's range item (if any) at its last value; value 0xFF = no range item"""
    ch, rmax = p['mode'][1], data['limits']['max_row_height']
    _lay, sx = P.page_layout(data, panel, o, page, select={page: e['label']})
    sram = bytearray(base)
    img = P.sram_image(P.sram_rows(sx, o, ch, rmax), p['index'])[0]
    sram[:len(img)] = bytes(img)
    out = [zlib.crc32(sram), zlib.crc32(windows_of(win, sx, o, p['scene']))]
    v = next((v for v in p['values'] if v['row'] == e['row']), None)
    if v is None:
        return 0xFF, out + [0, 0]
    last = P.value_scene(sx, v['label'], v['values'][-1])
    img = P.sram_image(P.sram_rows(last, o, ch, rmax), p['index'])[0]
    sram[:len(img)] = bytes(img)
    return v['values'][-1], out + [zlib.crc32(sram), zlib.crc32(windows_of(win, last, o, p['scene']))]


def main():
    data = D.load_all()
    stream, progs, db, npool = P.program_stream(data)
    panel = P.board_profile(data)
    tiles = D.read_tile_file(P.TILE_FILE % (panel['name'], data['style']['default_variant']))
    pool, font = P.tile_pool(data, panel, tiles, P.PAGES)
    first, nregs = P.regs_window()
    win_words = max(P.G.WINDOW_BASE + P.G.WINDOW_WORDS * (D.HANDLE_WINDOW + 1), max(a + (len(r) + W - 1) // W for p in progs for s, a, r in p['secs'] if s.startswith('winctrl')))
    letters = D.read_glyph_file(P.GLYPH_FILE % (panel['name'], data['style']['default_variant']))
    rows, vals, edits, places, walks, sels, comps, loads, lines = [], [], [], [], [], [], [], [], []
    for pi, p in enumerate(progs):
        page, o = pi // len(D.ORIENTS), D.ORIENTS[pi % len(D.ORIENTS)]
        sram, win, lut, regs = bytearray(P.G.SRAM_WORDS * W), bytearray(win_words * W), bytearray(LUT_BYTES), \
            bytearray(nregs)
        for sink, addr, raw in p['secs']:
            if isinstance(raw, tuple):
                raw = [b for t in P.tiles_of(pool, raw) for b in (P.turn_packed(t) if sink.endswith('_turn') else t)]
            if sink in ('sram', 'sram_turn', 'text', 'text_turn'):
                sram[addr * W:addr * W + len(raw)] = bytes(raw)
            elif sink == 'winctrl':
                win[addr * W:addr * W + len(raw)] = bytes(raw)
            elif sink == 'winctrl_b0':
                for k, b in enumerate(raw):
                    win[(addr + k) * W] = b
            elif sink == 'lut':
                lut[addr * 3:addr * 3 + len(raw)] = bytes(raw)
            else:
                regs[addr - first:addr - first + len(raw)] = bytes(raw)
        # the program's own sections hold every window of the scene
        assert win == windows_of(win, p['scene'], o, p['scene']), (page, o)
        win = windows_of(win, p['scene'], o, p['scene'])
        rows.append('\t{%du, %du, 0x%08Xu, 0x%08Xu, 0x%08Xu, 0x%08Xu},' % (
            page, pi % len(D.ORIENTS), zlib.crc32(sram), zlib.crc32(win), zlib.crc32(lut), zlib.crc32(regs)))
        lines += line_expect(data, p, letters, o, pi)
        places.append('\t{%s},' % ', '.join('{%du, %du}' % hv for hv in p['places']))
        base = bytearray(sram)
        for e in p['selects']:
            if e['row'] == p['sel_built'] or not e['pill']:
                continue
            val, crcs = select_crcs(data, panel, p, o, P.PAGES[page], base, win, e)
            sels.append('\t{%du, %du, %du, %du, 0x%08Xu, 0x%08Xu, 0x%08Xu, 0x%08Xu},' % (
                (pi, e['row'], p['sel_built'], val) + tuple(crcs)))
        scene = p['scene']
        # the change state of every row (gen_osd_page.py edit_page: one record, a layout of its own per row)
        states = [x for e in p['edits'] if e['row'] == P.EDIT_ANY for x in e['states']]
        for v in p['values']:
            for x in (v['values'][-1], v['values'][0], v['values'][v['default']]):
                scene = P.value_scene(scene, v['label'], x)
                img = P.sram_image(P.sram_rows(scene, o, p['mode'][1], data['limits']['max_row_height']),
                                   p['index'])[0]
                sram[:len(img)] = bytes(img)
                vals.append('\t{%du, %du, %du, 0x%08Xu, 0x%08Xu},' % (
                    pi, v['row'], x, zlib.crc32(sram), zlib.crc32(windows_of(win, scene, o, p['scene']))))
        for v in p['values']:
            e = next((x for x in states if x['row'] == v['row']), None)
            crcs = walk_crcs(data, p, o, base, win, tiles, v, e)
            walks.append('\t{%du, %du, %du, %du, %du, %du, 0x%08Xu, 0x%08Xu},' % (
                pi, v['row'], v['lo'], v['step'], v['default'], len(v['values']), crcs[0], crcs[1]))
        for e in p['edits']:
            if e['row'] & P.COMPACT_ROW:
                # the row total of the 90 / 270 remap (0x3A3E): the rows of the walk, else every row of the map
                total = (e['walk'] or p['map_base'] - 1) if o in (90, 270) else 0
                crcs = compact_crcs(data, p, e, o, base, win, tiles)
                if p['load'] and p['load']['row'] == e['row'] & ~P.COMPACT_ROW:
                    pidx = font[(P.PAGES[page], o % 180)][2]
                    every = [load_crcs(data, p, e, o, base, pool, pidx, i, tiles)
                             for i in range(len(p['load']['choices']))]
                    assert every[p['load']['built']][0] == zlib.crc32(base), 'the page is built with the built name'
                    end = p['glyph_base'] + p['nglyphs'] * (len(pool[0]) // W)
                    loads += ['\t{%du, %du, %du, 0x%08Xu, 0x%08Xu},' % ((pi, i, end) + c) for i, c in enumerate(every)]
                    crcs = (every[p['load']['built']][1], crcs[1])
                comps.append('\t{%du, %du, %du, %du, 0x%08Xu, 0x%08Xu},' % (
                    (pi, e['row'] & ~P.COMPACT_ROW, total, p['map_base'] - 1 if total else 0) + crcs))
        # (a two-height card's record, card_short: window lists, test_gen_osd_page test_card_short)
        for e in states:
            edits.append('\t{%du, %du, %du, %s},' % (pi, e['row'], edited(p, e)[0], ', '.join(
                '0x%08Xu' % c for c in edit_crcs(data, p, e, o, base, win, tiles))))
    out = ['/* Generated by tests/host/gen_osd_player_expect.py; do not edit. */',
           '#define EXP_SRAM_BYTES %du' % (P.G.SRAM_WORDS * W), '#define EXP_WIN_BYTES %du' % (win_words * W),
           '#define EXP_LUT_BYTES %du' % LUT_BYTES,
           'static const struct exp_prog { uint8_t page, orient; uint32_t sram, win, lut, regs; } exp_prog[] = {']
    out += rows + ['};', 'static const struct exp_val { uint8_t prog, row, value; uint32_t sram, win; } exp_val[] = {']
    out += vals + ['};', 'static const struct exp_edit { uint8_t prog, row, value; uint32_t sram_on, win_on, sram_val, '
                       'win_val, sram_off, win_off; } exp_edit[] = {']
    out += edits + ['};', 'static const uint16_t exp_place[][%d][2] = {' % len(D.PLACES)]
    out += places + ['};', 'static const struct exp_walk { uint8_t prog, row, first, step, menu; uint16_t count; uint32_t list, '
                     'edit; } exp_walk[] = {']
    out += walks + ['};', 'static const struct exp_sel { uint8_t prog, row, built, value; uint32_t sram, win, sram_val, win_val; '
                     '} exp_sel[] = {']
    out += sels + ['};', 'static const struct exp_comp { uint8_t prog, row, total, all; uint32_t sram, win; } exp_comp[] = {']
    out += comps + ['};', 'static const struct exp_load { uint8_t prog, choice; uint16_t end; uint32_t list, card; } exp_load[] = {']
    out += loads + ['};', '/* edit: 0 = the list page, 1 = the change state, 2 = the compact card of the row */',
                    'static const struct exp_line { uint8_t prog, row, edit, choice; uint16_t word; uint8_t n; uint32_t slots, '
                    'cells; } exp_line[] = {']
    out += lines + ['};', '']
    with open(sys.argv[1], 'w') as f:
        f.write('\n'.join(out))


if __name__ == '__main__':
    main()
