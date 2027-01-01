#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Test vectors of tests/host/test_upd.c: update packages made by tools/fwpkg.py from synthetic images, and the
live slot bytes fwpkg.unpack() says the installer must leave (the C installer and its decoders are compared with them
byte for byte). The coder is named here, not the board's: both boards test both.

  old.slmp / old.live     image "old": banks 1, 2, 5, 6; LZSS
  new.slmp / new.live     image "new": banks 1, 2, 3, 5, 7 (other code, other bank set); its bank 5 code reaches
                          into the old key place 0x5F000 (layout L1b: the installer's key guard runs); deflate
  newlz.slmp              new with LZSS records
  kinds.slmp              new with every kind of deflate block (stored, fixed, dynamic, empty ones between)
  bad_*.slmp              new, every CRC right, but the last record's stream is no whole deflate stream: another block type,
                          a distance before the record start, cut short, a byte behind its end, a raw length one lower or higher,
                          a table with too many codes, a repeat of a length with none before, no code for the end
  corrupt.slmp            new with one record byte flipped (package CRC fails)
  board2.slmp             new packed for the other board (id 2, or 1 on rtd2556t_97; valid CRCs, wrong board)
  newldr.slmp             new needing a loader newer than the tree's
  stored.slmp             new with every record stored

A .live file is per bank row: the bank number (1 byte) and the 64 KB the bank must hold.

usage: gen_upd_vectors.py OUT_DIR
"""
import os
import random
import sys
import zlib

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


def kinds(raw):
    """a deflate stream of @raw with every kind of block, empty stored blocks in between"""
    out, cuts = b'', [0, len(raw) // 5, len(raw) // 3, len(raw) // 2, len(raw)]
    for k, (a, b) in enumerate(zip(cuts, cuts[1:])):
        level, strategy = ((9, zlib.Z_DEFAULT_STRATEGY), (9, zlib.Z_FIXED), (0, zlib.Z_DEFAULT_STRATEGY), (9, zlib.Z_HUFFMAN_ONLY))[k]
        # each piece may look back into the ones before it
        c = zlib.compressobj(level, zlib.DEFLATED, -15, 9, strategy, raw[:a][-32768:]) if a else \
            zlib.compressobj(level, zlib.DEFLATED, -15, 9, strategy)
        out += c.compress(raw[a:b]) + c.flush(zlib.Z_FINISH if b == len(raw) else zlib.Z_SYNC_FLUSH)
    return out


def bits(*fields):
    """a stream of (value, bits) fields, least significant bit first"""
    v = n = 0
    for x, k in fields:
        v |= x << n
        n += k
    return v.to_bytes((n + 7) // 8, 'little')


def dyn(lengths, more=()):
    """the head of a last dynamic block: 257 literal / length codes, 1 distance code; @lengths of the code length codes in
    the order of the format"""
    return bits((1, 1), (2, 2), (0, 5), (0, 5), (15, 4), *[(x, 3) for x in lengths], *more)


def with_last(p, stream, raw=None):
    """package @p with the last record's data replaced, every CRC and length right"""
    r = fwpkg.parse(p)['records'][-1]
    b = bytearray(p[:r['data']]) + stream
    head = r['data'] - F['rec_hdr_size']
    b[head + F['rec_off_stored']:head + F['rec_off_stored'] + 2] = len(stream).to_bytes(2, 'big')
    if raw is not None:
        b[head + F['rec_off_raw']:head + F['rec_off_raw'] + 2] = raw.to_bytes(2, 'big')
    b[F['pk_off_len']:F['pk_off_len'] + 4] = (len(b) + 4).to_bytes(4, 'big')
    return bytes(b) + fwpkg.crc32(bytes(b)).to_bytes(4, 'big')


def bad_streams(p):
    r = fwpkg.parse(p)['records'][-1]
    good = p[r['data']:r['data'] + r['stored']]
    none = [0] * 19
    return {
        'type': with_last(p, bits((1, 1), (3, 2)) + good),
        # fixed code: length symbol 257 (3 bytes), distance symbol 0: one byte back from the start
        'dist': with_last(p, bits((1, 1), (1, 2), (0b1000000, 7), (0, 5)) + good),
        'short': with_last(p, good[:-2]),
        'behind': with_last(p, good + b'\0'),
        'less': with_last(p, good, r['raw'] - 1),
        'more': with_last(p, good, r['raw'] + 1),
        'codes': with_last(p, dyn([1, 1, 1] + none[3:]) + good),
        # code length codes 16 and 0 of one bit each (0: code 0, 16: code 1), the first one a repeat
        'repeat': with_last(p, dyn([1, 0, 0, 1] + none[4:], [(1, 1), (0, 2)]) + good),
        # code length codes 18 and 1: two lengths 1, then zeros only: the end (256) has no code
        'noend': with_last(p, dyn([0, 0, 1] + none[3:17] + [1, 0], [(0, 1), (0, 1), (1, 1), (127, 7), (1, 1), (107, 7)]) + good),
    }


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
    fwpkg.CODERS['kinds'] = ('method_deflate', kinds)
    new = image(2, [1, 2, 3, 5, 7], [21000, 9500, 3000, 2000, 31000, 1500], low=(2, 5))
    files = {
        'old': fwpkg.pack(meta(version=(0, 4, 0, 1)), *old, lay, coder='lzss'),
        'new': fwpkg.pack(meta(version=(0, 5, 0, 2)), *new, lay, coder='deflate'),
        'newlz': fwpkg.pack(meta(version=(0, 5, 0, 2)), *new, lay, coder='lzss'),
        'kinds': fwpkg.pack(meta(version=(0, 5, 0, 2)), *new, lay, coder='kinds'),
        'board2': fwpkg.pack(meta(board=3 - lay['board_id'], version=(0, 5, 0, 2)), *new, lay),
        'newldr': fwpkg.pack(meta(version=(0, 5, 0, 2)), *new, lay, min_loader=F['loader_version'] + 1),
        'stored': fwpkg.pack(meta(version=(0, 5, 0, 3)), *new, lay, coder='stored'),
    }
    row = F['pk_off_image'] + F['ih_off_rows'] + F['row_off_start']     # the start byte of the home bank's row
    files.update({
        'lowhome': mended(files['old'], row, F['code_low'] >> 8),
        'lowodd': mended(files['new'], row + F['row_size'], 0x60),
        'lowrec': mended(files['new'], row + F['row_size'], 0xFF),      # its record still goes to 0x7000
    })
    files.update({'bad_' + k: p for k, p in bad_streams(files['new']).items()})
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
