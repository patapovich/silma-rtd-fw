#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""first_pack.py FIRST_DIR BOARD CHIP BUILD_ID - the files of a first image from its link (spec/first.md)

FIRST_DIR/first.ihx -> first-bank0.bin (64 KB, FF where nothing is linked), first-sectors.tsv (flash address, length,
sha256 of every sector, in the order they are to be written) and manifest.json. The boot layout comes from
spec/chip/<chip>/boot.tsv. The last sector of the order is the one that lets the image start:
  - a chip with a boot marker: the marker is written here, its sector goes last (spec/image.md BM5);
  - a chip without one: sector 0 with the reset vector goes last.
Refused: a linked byte outside bank 0 or in the marker's sector or above it, no jump at the reset vector, a build id in the image that is not BUILD_ID.
"""
import hashlib
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import board_spec  # noqa: E402
import ldr_pack  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CODE_END = 0x7000            # every first image ends below the marker sector of the RL6492, on any chip
OP_LJMP = 0x02


def sha(b):
    return hashlib.sha256(bytes(b)).hexdigest()


def pack(ihx, boot):
    """-> (the bank, the sector addresses in write order, the number of linked bytes, the highest linked address)"""
    img, used = ldr_pack.read_ihx(ihx)
    top = max((a for a in range(len(used)) if used[a]), default=-1)
    if boot['bank_size'] != len(img) or boot['boot_bank'] != 0:
        raise SystemExit('first_pack: the chip does not start from one 64 KB bank 0')
    if top >= CODE_END:
        raise SystemExit('first_pack: a linked byte at 0x%04X, the image ends below 0x%04X' % (top, CODE_END))
    if not used[0] or img[0] != OP_LJMP:
        raise SystemExit('first_pack: no jump at the reset vector')
    size = boot['sector_size']
    last = 0
    if boot['marker_addr'] is not None:
        at, mark = boot['marker_addr'], boot['marker_bytes']
        if at < CODE_END:
            raise SystemExit('first_pack: the boot marker at 0x%04X is inside the code area' % at)
        img[at:at + len(mark)] = mark
        last = at - at % size
    order = [s for s in range(0, len(img), size) if s != last] + [last]
    return img, order, sum(used), top


def id_in(img, noi):
    """the build id that the image holds (kernel/bootrec.c silma_build_id, four bytes, high byte first)"""
    with open(noi) as fh:
        m = re.search(r'^DEF _silma_build_id 0x([0-9A-Fa-f]+)$', fh.read(), re.M)
    if not m:
        raise SystemExit('first_pack: no silma_build_id in %s' % noi)
    at = int(m.group(1), 16)
    return int.from_bytes(bytes(img[at:at + 4]), 'big')


def main(argv):
    if len(argv) != 5:
        print(__doc__)
        return 2
    d, board, chip, build_id = argv[1:]
    boot = board_spec.boot(ROOT, chip)
    size = boot['sector_size']
    img, order, n, top = pack(os.path.join(d, 'first.ihx'), boot)
    held = id_in(img, os.path.join(d, 'first.noi'))
    if held != int(build_id.rstrip('uU'), 16):
        raise SystemExit('first_pack: the image holds build id 0x%08X, not %s' % (held, build_id))
    with open(os.path.join(d, 'first-bank0.bin'), 'wb') as fh:
        fh.write(img)
    with open(os.path.join(d, 'first-sectors.tsv'), 'w') as fh:
        fh.write('# flash_addr\tlength\tsha256 (first image, bank 0; nothing else is written)\n'
                 '# in write order: the last sector is the one that lets the image start (tools/first_pack.py)\n')
        for s in order:
            fh.write('0x%05X\t0x%04X\t%s\n' % (s, size, sha(img[s:s + size])))
    man = {
        'name': 'first-' + board,
        'kind': 'first image (spec/first.md): start-up, watchdog, EDID, debug slave 0x35; no picture, no flash writes',
        'board': board, 'chip': chip, 'build_id': build_id.rstrip('uU'),
        'code_bytes': n, 'code_top': '0x%04X' % top,
        'bank0': {'file': 'first-bank0.bin', 'sha256': sha(img)},
        'boot_marker': None if boot['marker_addr'] is None else '0x%04X' % boot['marker_addr'],
        'sectors': {'file': 'first-sectors.tsv', 'count': len(order), 'size': size, 'last': '0x%05X' % order[-1]},
    }
    with open(os.path.join(d, 'manifest.json'), 'w') as fh:
        json.dump(man, fh, indent=1)
        fh.write('\n')
    print('first_pack: %s: %d bytes linked, top 0x%04X, bank0 %s, last sector 0x%05X' % (
        man['name'], n, top, man['bank0']['sha256'][:12], order[-1]))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
