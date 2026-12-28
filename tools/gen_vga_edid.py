#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_vga_edid.py - the EDID of the analog input (spec/vga/README.md "DDC and EDID").

Reads spec/vga/edid.tsv over the board's HDMI description (tools/edid_values.py) and the timings of spec/vga/modes.tsv,
and writes the bytes and vga_edid.h, the table that ip/ddc/ddc_vga.c includes: for a board with an analog input in its file
(hw/boards/<board>.conf) spec/board/<board>_vga_edid.hex and board/<board>/vga_edid.h, else spec/vga/edid.hex and the table of the
test description. A timing above the converter's limit or outside the range limits of the EDID itself is an error.

The list of timings is drawn up for one size of panel, so the files belong to one pair of board and panel: the board's own pair for a
board with an analog input, that of the first board for the test description. A build for another board or panel changes nothing in them.
--check compares the committed files of the test description with a fresh generation; every build does that, whatever its panel.
--check --with vga is for an image that has the input: it checks the files of its board, and that they are right for the panel of the
build too, else there is no such image.
"""
import argparse
import csv
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import edid_values as ev  # noqa: E402
import gen_board  # noqa: E402
import gen_edid  # noqa: E402
import gen_vga_modes  # noqa: E402
import target  # noqa: E402
from style import cfmt  # noqa: E402

SPEC = 'spec/vga/edid.tsv'
STAND_IN = ('spec/vga/edid.hex', 'tests/host/boards/vga_emu/vga_edid.h')        # for a board without the port
OWN = ('spec/board/%s_vga_edid.hex', 'board/%s/vga_edid.h')
ROW = 16                                       # bytes a line of the hex file
TABLE_ROW = 8                                  # bytes a line of the table
KHZ_PER_10MHZ = 10000
# established timing -> (byte, bit), aspect code of a standard timing (1.3), DTD sync bits
ESTABLISHED = {'640x480_60': (0, 5), '800x600_56': (0, 1), '800x600_60': (0, 0), '1024x768_60': (1, 3)}
ASPECT = {(16, 10): 0, (4, 3): 1, (5, 4): 2, (16, 9): 3}
DIGITAL_SEPARATE, V_POSITIVE, H_POSITIVE = 0x18, 0x04, 0x02


def die(msg):
    sys.exit('gen_vga_edid: ' + msg)


def detailed(m, mm):
    """the members of a detailed timing of the EDID description from a row of the mode table"""
    return {'pclk_10khz': m['pixel_khz'] // 10, 'h_active': m['width'], 'h_blank': m['h_total'] - m['width'],
            'v_active': m['height'], 'v_blank': m['v_total'] - m['height'],
            'h_front': m['h_total'] - m['h_start'] - m['width'], 'h_sync': m['h_sync'],
            'v_front': m['v_total'] - m['v_start'] - m['height'], 'v_sync': m['v_sync'], 'h_mm': mm[0], 'v_mm': mm[1],
            'flags': DIGITAL_SEPARATE | (H_POSITIVE if m['polarity'][0] == '+' else 0) |
            (V_POSITIVE if m['polarity'][1] == '+' else 0)}


def standard(key, m):
    codes = [c for (w, h), c in ASPECT.items() if m['width'] * h == m['height'] * w]
    if not codes:
        die('%s has no aspect of a standard timing' % key)
    return {'h_active': m['width'], 'aspect': codes[0], 'refresh': (m['vf'] + 5) // 10}


def description(t):
    """the values of tools/edid_values.py for the 128 bytes of the pair t (tools/target.py)"""
    with open(os.path.join(ROOT, gen_edid.HEADER)) as f:
        macros = dict(gen_edid.header_macros(f.read()), EDID_ILACE_ON=0)
    v = ev.values(ROOT, macros, t)
    modes, used = {m['key']: m for m in gen_vga_modes.rows()}, []
    with open(os.path.join(ROOT, SPEC), newline='') as f:
        rows = list(csv.DictReader((ln for ln in f if not ln.startswith('#')), delimiter='\t'))
    sourced = any(r['source'] for r in rows)    # a table without this column's texts is complete too
    for r in rows:
        path, val = r['path'], r['value']
        if (sourced and not r['source']) or not r['meaning']:
            die('%s: a source and a meaning' % path)
        if val.startswith('str:'):
            v[path] = val[len('str:'):]
            continue
        if not val.startswith('mode:'):
            v[path] = int(val, 0)
            continue
        keys = val[len('mode:'):].split()
        if [k for k in keys if k not in modes]:
            die('%s: no such timing in %s: %s' % (path, gen_vga_modes.SPEC, val))
        used += keys
        if path == 'established':
            v.update({'established.%d' % i: 0 for i in range(3)})
            for k in keys:
                byte, bit = ESTABLISHED.get(k) or die('%s is no established timing' % k)
                v['established.%d' % byte] |= 1 << bit
            continue
        kind = path.split('.')[0]
        made = standard(keys[0], modes[keys[0]]) if kind == 'std' else \
            detailed(modes[keys[0]], (v['img_h_mm'], v['img_v_mm'])) if kind == 'dtd' else die('%s: mode: not here' % path)
        v.update({'%s.%s' % (path, k): n for k, n in made.items()})
    v['range_pclk_10mhz'] = gen_vga_modes.CLOCK_MAX_KHZ // KHZ_PER_10MHZ
    for k in used:
        m = modes[k]
        if not (v['range_h_min'] * 10 <= m['hf'] <= v['range_h_max'] * 10 and
                v['range_v_min'] * 10 <= m['vf'] <= v['range_v_max'] * 10):
            die('%s of %s lies outside the range limits of %s with the panel %s' % (k, SPEC, t.board, t.panel))
    return v


def hex_text(data):
    head = ['# The EDID of the analog input, 128 bytes. Generated by tools/gen_vga_edid.py from %s (make vgaedid)' % SPEC,
            '# offset: 16 bytes']
    return '\n'.join(head + ['%02X: %s' % (o, ' '.join('%02X' % b for b in data[o:o + ROW]))
                             for o in range(0, len(data), ROW)] + [''])


def table(data):
    out = ['/* SPDX-License-Identifier: GPL-2.0-or-later */', '/* Copyright (C) 2026 The Silma authors */', '/*',
           ' * Generated by tools/gen_vga_edid.py from %s: do not edit (make vgaedid).' % SPEC,
           ' * The EDID of the analog input as the image serves it on the DDC channel of the port; included by',
           ' * ip/ddc/ddc_vga.c alone. It names the panel and the timings, no pin of a board.', ' */',
           '#ifndef BOARD_VGA_EDID_H', '#define BOARD_VGA_EDID_H', '',
           '#define VGA_EDID_SIZE %du /* bytes of the base block below */' % len(data), '',
           'static const uint8_t CODE vga_edid[VGA_EDID_SIZE] = {']
    out += ['\t%s /* %02X */' % (' '.join('0x%02X,' % b for b in data[o:o + TABLE_ROW]), o)
            for o in range(0, len(data), TABLE_ROW)]
    return '\n'.join(out + ['};', '', '#endif /* BOARD_VGA_EDID_H */', ''])


def home(own):
    """the pair the files are made for: the board's own one (own), or that of the first board for the test description"""
    return target.load(ROOT, target.board() if own else target.first(ROOT)[0])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if a committed file is stale')
    ap.add_argument('--with', dest='inputs', choices=('vga',), help='with --check: for an image that has the input')
    a = ap.parse_args()
    board = target.board()
    own = gen_board.vga_port(ROOT, board) and (a.inputs == 'vga' or not a.check)
    out_hex, out = (p % board for p in OWN) if own else STAND_IN
    t = home(own)
    data = ev.base_block(description(t))
    files = {out_hex: hex_text(data), out: table(data)}
    if a.check:
        for rel, text in files.items():
            p = os.path.join(ROOT, rel)
            if not os.path.exists(p) or cfmt.squash(open(p).read()) != cfmt.squash(text):
                die('stale: %s (run: make vgaedid)' % rel)
        now = target.load(ROOT)
        if a.inputs and (now.board, now.panel) != (t.board, t.panel) and ev.base_block(description(now)) != data:
            die('no image with an analog input for %s with the panel %s: %s is made for the panel %s (spec/vga/README.md "DDC and EDID")' %
                (now.board, now.panel, out, t.panel))
        print('gen_vga_edid: %s fresh' % ', '.join(files))
        return
    files[out] = cfmt.format_generated({out: files[out]}, 'gen_vga_edid')[out]
    for rel, text in files.items():
        with open(os.path.join(ROOT, rel), 'w') as f:
            f.write(text)
        print('gen_vga_edid: wrote %s' % rel)


if __name__ == '__main__':
    main()
