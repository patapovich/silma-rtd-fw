#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Expected results of tests/host/test_osd_player.c: for every page program of the stream (page x orientation) the
CRC-32 of the OSD SRAM, the window-control words, the colour table and the corner profile registers after the C
player has played it, made from the generator's own sections BEFORE zero-run packing (tile pool tiles, turned by
turn_packed at 180), the SRAM after value changes made from the scene (value_scene + sram_image), and for every
value-edit record the SRAM and window words after entering the state, after a value change in it and after leaving it,
made from the edit layout (edit_rows: its glyph slots and padded map), not from its sections, and for every program
the origin (h, v) of each of the nine presets (osd_design page_places, STYLE.md "Position") that osd_page_move must
write, for every range item a walk over every value (list page and value-edit state, chained SRAM CRC-32s), and for
every select record of a program but the built row's the SRAM and window words of a fresh layout with that row selected
(osd_design.select_menu via page_layout select=) and, for a range item, the SRAM after its last value in that look.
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


def edit_crcs(data, p, e, o, base, win, pool, pidx):
    """CRC-32 of SRAM / window words: value-edit on (menu values), then the first range item at its last value,
    then back to the list page (that value kept)"""
    ch, rmax, gb = p['mode'][1], data['limits']['max_row_height'], p['glyph_base']
    wpt = len(pool[0]) // W
    sram = bytearray(base)
    for key, g in e['index'].items():
        k = key[1] if o == 180 else key
        t = P.turn_packed(pool[pidx[k]]) if o == 180 else pool[pidx[k]]
        sram[(gb + g * wpt) * W:(gb + g * wpt) * W + len(t)] = bytes(t)

    def image(scene, index, like=None):
        rows = P.sram_rows(scene, o, ch, rmax)
        if like is not None:
            rows = P.pad_rows(rows, P.sram_rows(like, o, ch, rmax), p['mode'][0])
        return P.sram_image(rows, index)[0]

    def windows(scene):
        w = bytearray(win)
        # a window the state turns off (the pill in value-edit state, STYLE.md "Highlight only in the menu"): its
        # box zero, its round byte as it was
        have = {x['n'] for x in scene.windows if not x.get('off')}
        for x in p['scene'].windows:
            if x['n'] not in have:
                a = P.G.WINDOW_BASE + P.G.WINDOW_WORDS * x['n']
                w[a * W:(a + P.G.WINDOW_WORDS) * W] = bytes(P.G.WINDOW_WORDS * W)
        for x in scene.windows:
            if x.get('off'):
                continue
            t = P.turn_window(x, o, scene.w, scene.h, scene.ctx['tile_w'])
            a = P.G.WINDOW_BASE + P.G.WINDOW_WORDS * x['n']
            r = P.G.pack_window_box(t)
            w[a * W:a * W + len(r)] = bytes(r)
            if x['radius']:
                w[P.round_word_addr(x['n']) * W] = P.pack_round_word(t)
        return w

    img = image(e['scene'], e['index'], p['scene'])
    sram[:len(img)] = bytes(img)
    out = [zlib.crc32(sram), zlib.crc32(windows(e['scene']))]
    v = p['values'][0]
    img = image(P.value_scene(e['scene'], v['label'], v['values'][-1]), e['index'], p['scene'])
    sram[:len(img)] = bytes(img)
    out.append(zlib.crc32(sram))
    off = bytearray(base)
    img = image(P.value_scene(p['scene'], v['label'], v['values'][-1]), p['index'])
    off[:len(img)] = bytes(img)
    return out + [zlib.crc32(off), zlib.crc32(windows(p['scene']))]


def compact_crcs(data, p, e, o, base, win):
    """CRC-32 of SRAM / window words with compact card @e on (menu values): its scene (gen_osd_page.py compact_scene:
    the item's row in the not-selected look, the pill off, STYLE.md "Highlight only in the menu")"""
    sram = bytearray(base)
    img = P.sram_image(P.sram_rows(e['scene'], o, p['mode'][1], data['limits']['max_row_height']), p['index'])[0]
    sram[:len(img)] = bytes(img)
    w = bytearray(win)
    sc = e['scene']
    for x in sc.windows:
        a = P.G.WINDOW_BASE + P.G.WINDOW_WORDS * x['n']
        if x.get('off'):  # box zero, round byte as it was
            w[a * W:(a + P.G.WINDOW_WORDS) * W] = bytes(P.G.WINDOW_WORDS * W)
            continue
        t = P.turn_window(x, o, sc.w, sc.h, sc.ctx['tile_w'])
        r = P.G.pack_window_box(t)
        w[a * W:a * W + len(r)] = bytes(r)
        if x['radius']:
            w[P.round_word_addr(x['n']) * W] = P.pack_round_word(t)
    return zlib.crc32(sram), zlib.crc32(w)


def walk(n, default):
    """value indices of a walk over every value: up, down, far jumps, back to the default"""
    return list(range(n)) + list(range(n - 1, -1, -1)) + [n - 1, n // 2, 1, default]


def chain(crcs):
    """CRC-32 of the little-endian CRC-32s of every step (test_osd_player.c test_walk)"""
    return zlib.crc32(b''.join(c.to_bytes(4, 'little') for c in crcs))


def walk_crcs(data, p, o, base, pool, pidx, v, e):
    """chained SRAM CRC-32s of a walk over every value of range item v (drawn record): in the list page (the other
    items at their menu values), and with edit record e in value-edit state (0 when the item has none), the walk
    starting at the item's last value (test_edit leaves it there)"""
    ch, rmax, gb = p['mode'][1], data['limits']['max_row_height'], p['glyph_base']
    sram = bytearray(base)
    out = []
    for i in walk(len(v['values']), v['default']):
        img = P.sram_image(P.sram_rows(P.value_scene(p['scene'], v['label'], v['values'][i]), o, ch, rmax),
                           p['index'])[0]
        sram[:len(img)] = bytes(img)
        out.append(zlib.crc32(sram))
    lst = chain(out)
    if e is None:
        return lst, 0
    wpt = len(pool[0]) // W
    sram = bytearray(base)
    for key, g in e['index'].items():
        k = key[1] if o == 180 else key
        t = P.turn_packed(pool[pidx[k]]) if o == 180 else pool[pidx[k]]
        sram[(gb + g * wpt) * W:(gb + g * wpt) * W + len(t)] = bytes(t)
    out = []
    for i in walk(len(v['values']), v['default']):
        rows = P.pad_rows(P.sram_rows(P.value_scene(e['scene'], v['label'], v['values'][i]), o, ch, rmax),
                          P.sram_rows(p['scene'], o, ch, rmax), p['mode'][0])
        img = P.sram_image(rows, e['index'])[0]
        sram[:len(img)] = bytes(img)
        out.append(zlib.crc32(sram))
    return lst, chain(out)


def select_crcs(data, panel, p, o, page, base, win, e):
    """CRC-32 of SRAM / window words of the page laid out with row e selected (the built row unselected), then the
    SRAM with the row's range item (if any) at its last value; value 0xFF = no range item"""
    ch, rmax = p['mode'][1], data['limits']['max_row_height']
    _lay, sx = P.page_layout(data, panel, o, page, select={page: e['label']})
    sram = bytearray(base)
    img = P.sram_image(P.sram_rows(sx, o, ch, rmax), p['index'])[0]
    sram[:len(img)] = bytes(img)
    w = bytearray(win)
    for x in sx.windows:
        t = P.turn_window(x, o, sx.w, sx.h, sx.ctx['tile_w'])
        a = P.G.WINDOW_BASE + P.G.WINDOW_WORDS * x['n']
        r = P.G.pack_window_box(t)
        w[a * W:a * W + len(r)] = bytes(r)
        if x['radius']:
            w[P.round_word_addr(x['n']) * W] = P.pack_round_word(t)
    out = [zlib.crc32(sram), zlib.crc32(w)]
    v = next((v for v in p['values'] if v['row'] == e['row']), None)
    if v is None:
        return 0xFF, out + [0]
    img = P.sram_image(P.sram_rows(P.value_scene(sx, v['label'], v['values'][-1]), o, ch, rmax), p['index'])[0]
    sram[:len(img)] = bytes(img)
    return v['values'][-1], out + [zlib.crc32(sram)]


def main():
    data = D.load_all()
    stream, progs, db, npool = P.program_stream(data)
    panel = P.board_profile(data)
    tiles = D.read_tile_file(P.TILE_FILE % (panel['name'], data['style']['default_variant']))
    pool, font = P.tile_pool(data, panel, tiles, P.PAGES)
    first, nregs = P.regs_window()
    win_words = max(a + (len(r) + W - 1) // W for p in progs for s, a, r in p['secs'] if s.startswith('winctrl'))
    rows, vals, edits, places, walks, sels, comps = [], [], [], [], [], [], []
    for pi, p in enumerate(progs):
        page, o = pi // len(D.ORIENTS), D.ORIENTS[pi % len(D.ORIENTS)]
        sram, win, lut, regs = bytearray(P.G.SRAM_WORDS * W), bytearray(win_words * W), bytearray(LUT_BYTES), \
            bytearray(nregs)
        for sink, addr, raw in p['secs']:
            if isinstance(raw, tuple):
                raw = [b for t in pool[raw[1]:raw[2]] for b in (P.turn_packed(t) if sink == 'sram_turn' else t)]
            if sink in ('sram', 'sram_turn'):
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
        rows.append('\t{%du, %du, 0x%08Xu, 0x%08Xu, 0x%08Xu, 0x%08Xu},' % (
            page, pi % len(D.ORIENTS), zlib.crc32(sram), zlib.crc32(win), zlib.crc32(lut), zlib.crc32(regs)))
        places.append('\t{%s},' % ', '.join('{%du, %du}' % hv for hv in p['places']))
        base = bytearray(sram)
        for e in p['selects']:
            if e['row'] == p['sel_built']:
                continue
            val, crcs = select_crcs(data, panel, p, o, P.PAGES[page], base, win, e)
            sels.append('\t{%du, %du, %du, %du, 0x%08Xu, 0x%08Xu, 0x%08Xu},' % (
                pi, e['row'], p['sel_built'], val, crcs[0], crcs[1], crcs[2]))
        scene = p['scene']
        for v in p['values']:
            for x in (v['values'][-1], v['values'][0], v['values'][v['default']]):
                scene = P.value_scene(scene, v['label'], x)
                img = P.sram_image(P.sram_rows(scene, o, p['mode'][1], data['limits']['max_row_height']),
                                   p['index'])[0]
                sram[:len(img)] = bytes(img)
                vals.append('\t{%du, %du, %du, 0x%08Xu},' % (pi, v['row'], x, zlib.crc32(sram)))
        for v in p['values']:
            e = next((x for x in p['edits'] if x['row'] == v['row'] and x['cells']), None)
            crcs = walk_crcs(data, p, o, base, pool, font[(P.PAGES[page], o % 180)][2], v, e)
            walks.append('\t{%du, %du, %du, %du, %du, %du, 0x%08Xu, 0x%08Xu},' % (
                pi, v['row'], v['lo'], v['step'], len(v['values']), v['default'], crcs[0], crcs[1]))
        for e in p['edits']:
            if e['row'] & P.COMPACT_ROW:
                comps.append('\t{%du, %du, 0x%08Xu, 0x%08Xu},' % ((pi, e['row'] & ~P.COMPACT_ROW) +
                                                                  compact_crcs(data, p, e, o, base, win)))
            if e.get('places_on'):
                continue  # a two-height card's record (card_short): window lists, test_gen_osd_page test_card_short
            edits.append('\t{%du, %du, %du, %s},' % (pi, e['row'], p['values'][0]['values'][-1], ', '.join(
                '0x%08Xu' % c for c in edit_crcs(data, p, e, o, base, win, pool, font[(P.PAGES[page], o % 180)][2]))))
    out = ['/* Generated by tests/host/gen_osd_player_expect.py; do not edit. */',
           '#define EXP_SRAM_BYTES %du' % (P.G.SRAM_WORDS * W), '#define EXP_WIN_BYTES %du' % (win_words * W),
           '#define EXP_LUT_BYTES %du' % LUT_BYTES,
           'static const struct exp_prog { uint8_t page, orient; uint32_t sram, win, lut, regs; } exp_prog[] = {']
    out += rows + ['};', 'static const struct exp_val { uint8_t prog, row, value; uint32_t sram; } exp_val[] = {']
    out += vals + ['};', 'static const struct exp_edit { uint8_t prog, row, value; uint32_t sram_on, win_on, sram_val, '
                       'sram_off, win_off; } exp_edit[] = {']
    out += edits + ['};', 'static const uint16_t exp_place[][%d][2] = {' % len(D.PLACES)]
    out += places + ['};', 'static const struct exp_walk { uint8_t prog, row, first, step, count, menu; uint32_t list, '
                     'edit; } exp_walk[] = {']
    out += walks + ['};', 'static const struct exp_sel { uint8_t prog, row, built, value; uint32_t sram, win, sram_val; '
                     '} exp_sel[] = {']
    out += sels + ['};', 'static const struct exp_comp { uint8_t prog, row; uint32_t sram, win; } exp_comp[] = {']
    out += comps + ['};', '']
    with open(sys.argv[1], 'w') as f:
        f.write('\n'.join(out))


if __name__ == '__main__':
    main()
