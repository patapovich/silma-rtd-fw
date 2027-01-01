#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: tools/fwpkg.py, the update package of spec/update/package.md.

  * LZSS round trip: empty, one byte, a run (overlapping matches), random bytes, code-like bytes, a match of exactly
    the longest length, a match at the window's far end; the decoder refuses a distance before the record start and
    a match past the raw length
  * deflate round trip of the same bytes, a match 32 KB back; the decoder refuses a stream cut short, one with a byte behind it and
    another raw length; the coder of a board follows its oldest loader (UP.P.DEFLATE)
  * pack / parse / unpack round trip; every refusal: a bank outside the live slot, the home bank not first, code past
    a bank's code end (0xFDFF in layout L1b, bank 5 whole; lower in a bank a live slot ends inside), more than the
    largest number of banks, a package larger than the smaller staging slot, a broken magic, CRC, length, record
    bank, trailing bytes
  * the image header's id is the CRC of its bytes; the package carries it whole
"""
import os
import random
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import fwpkg  # noqa: E402

F = fwpkg.F
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def refused(call):
    try:
        call()
    except ValueError as e:
        return str(e)
    return None


def meta():
    return {'board': 1, 'chip': 1, 'variant': 0, 'version': [1, 2, 3, 4], 'build_id': b'\xde\xad\xbe\xef',
            'settings': 7}


def area(rng, n, size):
    return bytes(rng.randrange(256) if rng.random() < 0.3 else 0x24 for _ in range(n)).ljust(size, b'\xff')


def main():
    rng = random.Random(5)
    lay = fwpkg.layout()
    cases = {
        'empty': b'',
        'one': b'\x7f',
        'run': b'\xaa' * 5000,
        'random': bytes(rng.randrange(256) for _ in range(3000)),
        'code': bytes(rng.choice(b'\x90\x12\x34\xe4\xf0\x22') for _ in range(20000)),
        'longest': b'ABCDEFGHIJKLMNOPQR' * 3,
        'far': bytes(rng.randrange(256) for _ in range(F['lz_window'])) * 2,
    }
    for name, data in cases.items():
        enc = fwpkg.lzss_encode(data)
        dec, used = fwpkg.lzss_decode(enc, len(data))
        check(dec == data and used == len(enc), 'LZSS round trip %s' % name)
    enc = fwpkg.lzss_encode(cases['far'])
    check(len(enc) < len(cases['far']) * 0.7, 'a match at the window end is found (%d bytes)' % len(enc))
    check(refused(lambda: fwpkg.lzss_decode(bytes([0x00, 0x00, 0x10]), 3)), 'distance before the record start')
    check(refused(lambda: fwpkg.lzss_decode(bytes([0x01, 0x41, 0x00, 0x0F]), 4)),
          'match past the raw length')

    cases['far32'] = bytes(rng.randrange(256) for _ in range(32000)) * 2
    for name, data in cases.items():
        enc = fwpkg.deflate_encode(data)
        check(fwpkg.deflate_decode(enc, len(data)) == (data, len(enc)), 'deflate round trip %s' % name)
        check(refused(lambda: fwpkg.deflate_decode(enc[:-1], len(data))), 'deflate %s: a stream cut short' % name)
        check(fwpkg.deflate_decode(enc + b'\0', len(data))[1] == len(enc), 'deflate %s: a byte behind the stream' % name)
        check(refused(lambda: fwpkg.deflate_decode(enc, len(data) + 1)), 'deflate %s: raw length too high' % name)
        check(not data or refused(lambda: fwpkg.deflate_decode(enc, len(data) - 1)), 'deflate %s: raw length too low' % name)
    check(len(fwpkg.deflate_encode(cases['far32'])) < 33000, 'a match 32000 bytes back is found')
    check([fwpkg.coder_of(dict(lay, board_loader=v)) for v in (1, 2, 3, 4)] == ['lzss', 'lzss', 'deflate', 'deflate'], 'coder of a board')
    check(fwpkg.coder_of(fwpkg.layout('rtd2556t_97')) == 'lzss', 'the boards with a loader 1 get packages it can unpack')

    # the variant byte: the panel's number above the variant; an image of panel 0 has the byte it always had
    check([fwpkg.variant_byte(v, 0) for v in range(4)] == [0, 1, 2, 3] and fwpkg.variant_byte(3, 1) == 0x13, 'variant byte')
    check(all(fwpkg.split_variant(fwpkg.variant_byte(v, p)) == {'variant': v, 'panel': p} for v in range(16) for p in range(16)),
          'variant byte: there and back')
    check(refused(lambda: fwpkg.variant_byte(16, 0)) and refused(lambda: fwpkg.variant_byte(0, 16)), 'variant or panel too large')

    common = area(rng, 9000, F['common_size'])
    banks = [(1, area(rng, 5000, fwpkg.code_end(lay, 1) + 1 - F['code_start'])),
             (5, area(rng, 3000, fwpkg.code_end(lay, 5) + 1 - F['code_start'])),
             (6, area(rng, 100, fwpkg.code_end(lay, 6) + 1 - F['code_start']))]
    p = fwpkg.pack(meta(), common, banks, lay, coder='lzss')
    info = fwpkg.parse(p, lay)
    img = info['image']
    check(img['n'] == 3 and [r['bank'] for r in img['rows']] == [1, 5, 6], 'bank rows')
    check(img['rows'][1]['end'] == 0xFDFF and img['rows'][0]['end'] == 0xFDFF, 'code ends (bank 5 whole)')
    h = p[F['pk_off_image']:F['pk_off_image'] + img['size']]
    check(img['id'] == fwpkg.crc32(h[:-4]), 'image id = header CRC')
    live = fwpkg.unpack(p, lay)
    check(sorted(live) == [1, 5, 6], 'unpacked banks')
    check(live[5][:F['common_size']] == common and live[5][F['code_start']:F['code_top']] == banks[1][1],
          'unpack bank 5')
    check(live[1][F['hdr_at']:F['hdr_at'] + img['size']] == h and live[5][F['hdr_at']:0x8000] == b'\xff' * 0x1000,
          'header in the home bank only')
    stored = fwpkg.pack(meta(), common, banks, lay, coder='stored')
    check(fwpkg.unpack(stored, lay) == live and len(stored) > len(p), 'stored records give the same bytes')

    z = fwpkg.pack(meta(), common, banks, lay, coder='deflate')
    zi = fwpkg.parse(z, lay)
    check(fwpkg.unpack(z, lay) == live and len(z) < len(p), 'deflate records give the same bytes in fewer (%d, %d)' % (len(z), len(p)))
    check(zi['min_loader'] == F['loader_deflate'] and fwpkg.parse(stored, lay)['min_loader'] == 1, 'only deflate records need loader 3')
    check(zi['image']['id'] == img['id'], 'the coder does not change the image id')
    check({r['method'] for r in zi['records']} <= {F['method_deflate'], F['method_stored']}, 'record methods')
    check(fwpkg.pack(meta(), common, banks, lay) == (z if fwpkg.coder_of(lay) == 'deflate' else p), 'the coder is the board\'s when none is named')

    # a code area from 0x7000 (UP.P.LOW): only behind the home bank, and a package that needs loader 2
    low = banks[1][1]
    low = [banks[0], (5, area(rng, 33000, len(low) + 0x1000), F['code_low']), banks[2]]
    q = fwpkg.pack(meta(), common, low, lay, coder='lzss')
    qi = fwpkg.parse(q, lay)
    check([r['start'] for r in qi['image']['rows']] == [0x8000, 0x7000, 0x8000] and qi['records'][2]['addr'] == 0x7000,
          'code area from 0x7000: row and record')
    check((qi['min_loader'], info['min_loader']) == (F['loader_low'], 1), 'only such a package needs the newer loader')
    qb = fwpkg.unpack(q, lay)[5]
    check(qb[0x7000:F['code_top']] == low[1][1] and qb[:0x7000] == common and fwpkg.code_from(qb) == 0x7000
          and fwpkg.code_from(live[5]) == 0x8000, 'unpack of a code area from 0x7000')
    check(refused(lambda: fwpkg.pack(meta(), common, [(1, low[1][1], 0x7000)], lay)), 'the home bank from 0x7000')
    check(refused(lambda: fwpkg.pack(meta(), common, [banks[0], (5, low[1][1], 0x6000)], lay)), 'code from 0x6000')
    check([h[F['ih_off_rows'] + 8 * k + F['row_off_start']] for k in range(3)] == [0xFF] * 3, 'other rows as before')

    check(refused(lambda: fwpkg.pack(meta(), common, [(1, banks[0][1]), (9, banks[2][1])], lay)), 'bank 9')
    check(refused(lambda: fwpkg.pack(meta(), common, [(5, banks[1][1]), (1, banks[0][1])], lay)), 'home not first')
    check(refused(lambda: fwpkg.pack(meta(), common, [(1, banks[0][1]), (5, banks[1][1] + b'\xff' * 0x100)], lay)),
          'bank 5 code past 0xFDFF')
    # a live slot that ends inside its last bank (not the board's: the general rule of code_end)
    short = dict(lay, live_size=lay['live_size'] - lay['sector'])
    check(fwpkg.code_end(short, 8) == 0xEFFF and fwpkg.code_end(short, 7) == 0xFDFF, 'code end of a cut bank')
    check(refused(lambda: fwpkg.pack(meta(), common, [(1, banks[0][1]), (8, banks[1][1])], short)),
          'code past the end of a cut bank')
    many = [(b, area(rng, 10, fwpkg.code_end(lay, b) + 1 - F['code_start'])) for b in range(1, 9)]
    check(not refused(lambda: fwpkg.pack(meta(), common, many, lay)), '8 banks')
    check(refused(lambda: fwpkg.image_header(meta(), common, many + many[:1])), '9 bank rows')
    noise = [(b, bytes(rng.randrange(256) for _ in range(fwpkg.code_end(lay, b) + 1 - F['code_start'])))
             for b in (1, 2, 3, 4, 6, 7)]
    check(refused(lambda: fwpkg.pack(meta(), common, noise, lay)), 'package larger than the smaller slot')

    def broken(off, xor):
        b = bytearray(p)
        b[off] ^= xor
        return bytes(b)

    check(refused(lambda: fwpkg.parse(broken(0, 1), lay)), 'magic')
    check(refused(lambda: fwpkg.parse(broken(len(p) // 2, 4), lay)), 'package CRC')
    check(refused(lambda: fwpkg.parse(broken(F['pk_off_len'] + 3, 1), lay)), 'length')
    check(refused(lambda: fwpkg.parse(p + b'\x00\x00', lay)) is None, 'bytes after the package (slot rest) ignored')
    # a record for another bank, with every CRC made right again
    b = bytearray(p[:-4])
    at = F['pk_off_image'] + img['size']
    b[at + F['rec_off_bank']] = 2
    b += fwpkg.crc32(bytes(b)).to_bytes(4, 'big')
    check(refused(lambda: fwpkg.parse(bytes(b), lay)), 'record for another bank')
    # trailing bytes inside the length
    b = bytearray(p[:-4]) + b'\x00'
    b[F['pk_off_len']:F['pk_off_len'] + 4] = (len(b) + 4).to_bytes(4, 'big')
    b += fwpkg.crc32(bytes(b)).to_bytes(4, 'big')
    check(refused(lambda: fwpkg.parse(bytes(b), lay)), 'trailing bytes after the last record')

    print('%s: test_fwpkg (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
