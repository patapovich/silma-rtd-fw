#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""ldr_pack.py - the loader's bank 0 image from its linked Intel HEX (spec/update/boot.md, layout L1).

Writes OUT (64 KB, erased bytes 0xFF) with the boot marker 55 AA at 0x7000 (spec/image.md BM1), or without one for a
chip that starts without (boot_marker none in spec/chip/<chip>/boot.tsv), and checks: nothing linked at 0x7000-0x7FFF
(the marker sector, left free on every chip) or at 0xFE00-0xFFFF; a jump at the reset vector; the hand-over routine at 0x0078 holds the
bytes every image of the live slot holds there (UP.B.HAND: MOVX @DPTR,A and seven NOPs).

usage: ldr_pack.py LOADER.ihx OUT.bin      (the chip is that of the board SILMA_BOARD, tools/target.py)
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import board_spec  # noqa: E402
import target  # noqa: E402

BANK = 0x10000
MARKER_AT = 0x7000
MARKER = b'\x55\xAA'
MARKER_SECTOR = (0x7000, 0x8000)
TOP_FREE = 0xFE00
HAND_AT = 0x0078
OP_LJMP = 0x02
HAND = bytes([0xF0] + [0x00] * 7)   # MOVX @DPTR,A; NOP x 7 (UP.B.HAND)


def read_ihx(path):
    img = bytearray(b'\xFF' * BANK)
    used = bytearray(BANK)
    with open(path) as f:
        for ln, line in enumerate(f, 1):
            line = line.strip()
            if not line:
                continue
            if line[0] != ':':
                sys.exit('%s:%d: not an Intel HEX record' % (path, ln))
            raw = bytes.fromhex(line[1:])
            if sum(raw) & 0xFF:
                sys.exit('%s:%d: checksum' % (path, ln))
            n, addr, kind = raw[0], raw[1] << 8 | raw[2], raw[3]
            if kind == 1:
                break
            if kind != 0:
                sys.exit('%s:%d: record type %d (the loader is one 64 KB bank)' % (path, ln, kind))
            for i, b in enumerate(raw[4:4 + n]):
                img[addr + i] = b
                used[addr + i] = 1
    return img, used


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    img, used = read_ihx(sys.argv[1])
    bad = [a for a in range(*MARKER_SECTOR) if used[a]] + [a for a in range(TOP_FREE, BANK) if used[a]]
    if bad:
        sys.exit('ldr_pack: linked bytes at 0x%04X (marker sector or 0xFE00-0xFFFF)' % bad[0])
    if bytes(img[HAND_AT:HAND_AT + len(HAND)]) != HAND:
        sys.exit('ldr_pack: the hand-over routine at 0x%04X is not %s' % (HAND_AT, HAND.hex()))
    if not used[0] or img[0] != OP_LJMP:
        sys.exit('ldr_pack: no jump at the reset vector')
    chip = target.load().chip
    boot = board_spec.boot(target.ROOT, chip)
    mark = boot['marker_addr'] is not None
    if mark and (boot['marker_addr'], boot['marker_bytes']) != (MARKER_AT, MARKER):
        sys.exit('ldr_pack: %s has another boot marker than %s at 0x%04X' % (chip, MARKER.hex(), MARKER_AT))
    if mark:
        img[MARKER_AT:MARKER_AT + 2] = MARKER
    with open(sys.argv[2], 'wb') as f:
        f.write(img)
    top = max(a for a in range(BANK) if used[a])
    print('ldr_pack: %s: %d bytes linked, highest 0x%04X, %s' % (
        sys.argv[2], sum(used), top, 'marker at 0x%04X' % MARKER_AT if mark else 'no marker (%s)' % chip))


if __name__ == '__main__':
    main()
