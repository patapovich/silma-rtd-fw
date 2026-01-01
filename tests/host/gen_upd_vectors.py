#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Test vectors of tests/host/test_upd.c: update packages made by tools/fwpkg.py from synthetic images, and the
live slot bytes fwpkg.unpack() says the installer must leave (the C installer and LZSS decoder are compared with
them byte for byte).

  old.slmp / old.live     image "old": banks 1, 2, 5, 6
  new.slmp / new.live     image "new": banks 1, 2, 3, 5, 7 (other code, other bank set); its bank 5 code reaches
                          into the old key place 0x5F000 (layout L1b: the installer's key guard runs)
  corrupt.slmp            new with one record byte flipped (package CRC fails)
  board2.slmp             new packed for the other board (id 2, or 1 on rtd2556t_97; valid CRCs, wrong board)
  newldr.slmp             new needing a loader newer than the tree's
  stored.slmp             new without LZSS (every record stored)

A .live file is per bank row: the bank number (1 byte) and the 64 KB the bank must hold.

usage: gen_upd_vectors.py OUT_DIR
"""
import os
import random
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import fwpkg  # noqa: E402

F = fwpkg.F


def code_like(rng, n, vocab=48):
    """bytes with the repeats of 8051 code: tokens of 2-9 bytes from a small vocabulary, some literal noise"""
    words = [bytes(rng.randrange(256) for _ in range(rng.randrange(2, 10))) for _ in range(vocab)]
    out = bytearray()
    while len(out) < n:
        out += words[rng.randrange(vocab)] if rng.random() < 0.8 else bytes([rng.randrange(256)])
    return bytes(out[:n])


def image(seed, banks, used, low=()):
    """(common, bank entries); the banks of @low have their code from 0x7000 (package.md UP.P.LOW)"""
    rng = random.Random(seed)
    lay = fwpkg.layout()
    common = code_like(rng, used[0]).ljust(F['common_size'], b'\xff')
    rows = []
    for bank, n in zip(banks, used[1:]):
        start = F['code_low'] if bank in low else F['code_start']
        size = fwpkg.code_end(lay, bank) + 1 - start
        rows.append((bank, code_like(rng, min(n, size)).ljust(size, b'\xff'), start))
    return common, rows


def meta(board=None, variant=0, version=(0, 4, 0, 1), build=b'\x33\x57\xd3\xb0'):
    lay = fwpkg.layout()
    return {'board': board or lay['board_id'], 'chip': lay['chip_id'], 'variant': variant, 'version': list(version), 'build_id': build, 'settings': 1}


def mended(p, at, value):
    """package @p with byte @at changed and every CRC made right again (header, package)"""
    b = bytearray(p)
    b[at] = value
    h, n = F['pk_off_image'], fwpkg.header_size(b[F['pk_off_image'] + F['ih_off_nbanks']]) - 4
    b[h + n:h + n + 4] = fwpkg.crc32(bytes(b[h:h + n])).to_bytes(4, 'big')
    b[-4:] = fwpkg.crc32(bytes(b[:-4])).to_bytes(4, 'big')
    return bytes(b)


def live(p, lay):
    out = bytearray()
    for bank, b in fwpkg.unpack(p, lay).items():
        out += bytes([bank]) + b
    return bytes(out)


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    lay = fwpkg.layout()
    old = image(1, [1, 2, 5, 6], [20000, 9000, 4000, 6000, 3000])
    new = image(2, [1, 2, 3, 5, 7], [21000, 9500, 3000, 2000, 31000, 1500], low=(2, 5))
    files = {
        'old': fwpkg.pack(meta(version=(0, 4, 0, 1)), *old, lay),
        'new': fwpkg.pack(meta(version=(0, 5, 0, 2)), *new, lay),
        'board2': fwpkg.pack(meta(board=3 - lay['board_id'], version=(0, 5, 0, 2)), *new, lay),
        'newldr': fwpkg.pack(meta(version=(0, 5, 0, 2)), *new, lay, min_loader=F['loader_version'] + 1),
        'stored': fwpkg.pack(meta(version=(0, 5, 0, 3)), *new, lay, lz=False),
    }
    row = F['pk_off_image'] + F['ih_off_rows'] + F['row_off_start']     # the start byte of the home bank's row
    files.update({
        'lowhome': mended(files['old'], row, F['code_low'] >> 8),
        'lowodd': mended(files['new'], row + F['row_size'], 0x60),
        'lowrec': mended(files['new'], row + F['row_size'], 0xFF),      # its record still goes to 0x7000
    })
    c = bytearray(files['new'])
    c[len(c) // 2] ^= 0x40
    files['corrupt'] = bytes(c)
    for name, p in files.items():
        with open(os.path.join(out, name + '.slmp'), 'wb') as f:
            f.write(p)
    for name in ('old', 'new', 'stored'):
        with open(os.path.join(out, name + '.live'), 'wb') as f:
            f.write(live(files[name], lay))
    print('gen_upd_vectors: %s: %s' % (out, ', '.join('%s %d B' % (n, len(p)) for n, p in sorted(files.items()))))


if __name__ == '__main__':
    main()
