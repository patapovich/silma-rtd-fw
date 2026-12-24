#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gen_osd.py: the chip-format pack helpers on known wire values (the reference trace rows named in
spec/osd/char_cmd.tsv, row_cmd.tsv and window_fields.tsv), their range errors, and the --check path."""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_osd as G  # noqa: E402

GEN = os.path.join(ROOT, 'tools', 'gen_osd.py')


def raises(fn, *args):
    try:
        fn(*args)
    except G.FormatError:
        return True
    return False


def test_split_value():
    assert G.split_value(0x3FFF, 4, 8, 2) == [0xF, 0xFF, 0x3]      # 14-bit font base: lo, mid, top
    assert G.split_value(0x129, 4, 8, 2) == [0x9, 0x12, 0x0]
    assert G.split_value(0xFFF, 8, 4) == [0xFF, 0xF]               # 12-bit map base / corner
    assert G.split_value(0x7FF, 3, 8) == [0x7, 0xFF]               # 11-bit vertical position
    assert raises(G.split_value, 0x4000, 4, 8, 2)
    assert raises(G.split_value, 0x1000, 8, 4)


def test_cell_1bit():
    # map fill of the reference build: 4C 00 10 (char_cmd.tsv)
    assert G.pack_cell_1bit(0, 1, 0, 12) == [0x4C, 0x00, 0x10]
    # glyph index 256 and up: glyph_b8 in byte 0 (menu text 6C gg 10)
    assert G.pack_cell_1bit(0x100 + 0x2A, 1, 0, 12) == [0x6C, 0x2A, 0x10]
    assert G.pack_cell_1bit(0x1FF, 15, 15, 31) == [0x7F, 0xFF, 0xFF]
    assert G.cell_glyph_b8() == 0x20
    assert raises(G.pack_cell_1bit, 0x200, 1, 0, 12)    # 9-bit index
    assert raises(G.pack_cell_1bit, 0, 16, 0, 12)       # 4-bit colours
    assert raises(G.pack_cell_1bit, 0, 0, 0, 32)        # 5-bit width


def test_row_cmd():
    # 80 11 24: a row of 36 cells, 18 lines (row_cmd.tsv); end word 00
    assert G.pack_row_cmd(18, 36) == [0x80, 0x11, 0x24]
    assert G.row_end() == 0x00
    assert raises(G.pack_row_cmd, 0, 1)                 # height 0 -> height_m1 -1
    assert raises(G.pack_row_cmd, 18, 256)


def test_window_record():
    # window 1 of the reference build: end 0x90, 0x90, colour 4 (window_fields.tsv)
    assert G.pack_window_record(0, 0, 0x90, 0x90, 4) == [0, 0, 0, 0, 0, 0, 0, 0x90, 0x90, 0, 4, 0x01]
    rec = G.pack_window_record(0x123, 0x456, 0xABC, 0x7DE, 0x24)
    assert rec[3:9] == [0x14, 0x23, 0x56, 0xA7, 0xBC, 0xDE]       # x/y high nibbles, then the low bytes
    assert rec[9:12] == [0x20, 0x04, 0x01]                         # colour bit 5, colour 4:0, enable
    assert G.window_enable_byte() == 11 and rec[G.window_enable_byte()] == 0x01
    assert raises(G.pack_window_record, 4096, 0, 0, 0, 0)
    assert raises(G.pack_window_record, 0, 0, 0, 0, 64)
    assert G.pack_window_box({'x0': 0, 'y0': 0, 'x1': 0x8F, 'y1': 0x8F, 'colour': 4}) == G.pack_window_record(0, 0, 0x90, 0x90, 4)
    # the panel colour's windows carry the blend bit (byte 11 bit 7), the others do not
    levels, card = G.style_blend()
    byte, bit, _lo = G.WIN['blend']
    en_byte, en_bit, _lo = G.WIN['enable']
    on = 1 << en_bit
    assert byte == en_byte
    # style.tsv blend_opacity 0.85 (Transparency High), blend_opacity_low 0.92 (Low)
    assert levels == [round((1 - o) * G.BLEND_STEPS) for o in (0.85, 0.92)] == [38, 20]
    assert G.pack_window_record(0, 0, 0x90, 0x90, 4, 1)[byte] == on | 1 << bit
    box = {'x0': 0, 'y0': 0, 'x1': 0x8F, 'y1': 0x8F, 'colour': card}
    assert G.pack_window_box(box)[byte] == on | 1 << bit
    assert G.pack_window_box(dict(box, colour=card + 1))[byte] == on


def test_fields_from_spec():
    assert G.CHAR['glyph'] == (1, 7, 0) and G.CHAR['glyph_b8'] == (0, 5, 5)
    assert G.WIN['enable'] == (11, 0, 0) and 'round_on' not in G.WIN      # ext rows are not record bytes
    assert G.spec_value(G.CHAR_TSV, 'glyphs_1bit') == 1 and G.spec_value(G.ROW_TSV, 'row_opts') == 0
    assert raises(G.spec_value, G.CHAR_TSV, 'glyph')                       # no single value
    # two fields on one bit: form (7:6) and not_1bit (7)
    assert raises(G.pack_fields, G.CHAR, 1, [('form', 1), ('not_1bit', 0)])


def test_check_path():
    ok = subprocess.run([sys.executable, GEN, '--check'], capture_output=True, text=True)
    assert ok.returncode == 0 and 'fresh' in ok.stdout, ok.stderr
    tmp = tempfile.mkdtemp(prefix='test_gen_osd_')
    try:
        bad = subprocess.run([sys.executable, GEN, '--check', '--out', tmp], capture_output=True, text=True)
        assert bad.returncode != 0 and 'stale' in bad.stderr
        shutil.copy(os.path.join(ROOT, 'ip', 'osd', 'osd_tables.h'), tmp)
        with open(os.path.join(tmp, 'osd_tables.h'), 'a') as f:
            f.write('#define OSD_CHANGED 1u\n')
        bad = subprocess.run([sys.executable, GEN, '--check', '--out', tmp], capture_output=True, text=True)
        assert bad.returncode != 0 and 'osd_tables.h' in bad.stderr
    finally:
        shutil.rmtree(tmp)


def main():
    for name, fn in sorted(globals().items()):
        if name.startswith('test_') and callable(fn):
            fn()
    print('test_gen_osd: ok')


if __name__ == '__main__':
    main()
