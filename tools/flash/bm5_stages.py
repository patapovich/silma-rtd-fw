#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""bm5_stages.py READBACK BANK0 OUTDIR [--start ADDR] [--marker 0x7000=55AA]

The bank-0 write order of spec/image.md rule BM5 as three sector sets. READBACK is a fresh read of the board (bank 0
or the whole flash; --start gives the flash address of its first byte, default 0), BANK0 the built
silma-<variant>-bank0.bin (or any bank 0 to restore, with the marker). The boot ROM runs bank 0 only with the marker,
so the sets are written in this order and each one is verified before the next:

  set1-unmark  sector 0x07000 = what the board holds, with 0xFF 0xFF at the marker: from here no code runs and the
               ISP slave 0x4A answers (empty if the board's bank 0 has no marker)
  set2-body    every bank-0 sector that differs = BANK0 with 0xFF 0xFF at the marker
  set3-mark    sector 0x07000 = BANK0 (only the marker bytes change)

An interrupted write therefore leaves a bank 0 without the marker, never the marker over a mixed image. Each set is
a folder of pairs sector_<addr>_orig.bin (what the flash holds before the set) and sector_<addr>_new.bin (what the
set writes), 4 KB each, for the sectors that differ; OUTDIR also gets the three stage images and SHA256SUMS.
Only bank 0 (0x00000-0x0FFFF) is ever in a set. If sector 0x07000 holds bytes other than the marker, set3 erases and
programs a sector with code in it: a write cut in that sector can leave the marker over a partly programmed sector
(spec/QUESTIONS.md Q27): the tool refuses such a BANK0 (Silma's sector 0x07000 holds only the marker, spec/image.md
BM1) unless --allow-sector-code is given (restoring a bank 0 that is not Silma's, such as the stock firmware).
The flash is the one of the board SILMA_BOARD (size and ID: the line flash of its flash table; without the variable the first board of
hw/tested.conf): --jedec HEX (the ID the reader got, e.g. 5E6014) refuses any other; a readback longer than bank 0 must have its size. Without --jedec the JEDEC
check is the writer's (review point 19).
"""
import argparse, hashlib, os, sys

BANK = 0x10000
# flash size and JEDEC id: the 'SPI flash' row of spec/board/<board>.md, read by --board
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import board_spec  # noqa: E402
import target  # noqa: E402
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
FLASH_SIZE, FLASH_JEDEC = board_spec.flash(ROOT, target.board())
SECTOR = 0x1000


def sha(b):
    return hashlib.sha256(b).hexdigest()


def write_set(outdir, name, cur, new, sums):
    d = os.path.join(outdir, name)
    os.makedirs(d)
    n = 0
    for s in range(0, BANK, SECTOR):
        if cur[s:s + SECTOR] != new[s:s + SECTOR]:
            for kind, data in (('orig', cur), ('new', new)):
                fn = 'sector_%05x_%s.bin' % (s, kind)
                open(os.path.join(d, fn), 'wb').write(data[s:s + SECTOR])
                sums.append('%s  %s/%s' % (sha(data[s:s + SECTOR]), name, fn))
            n += 1
    return n


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('readback')
    ap.add_argument('bank0')
    ap.add_argument('outdir')
    ap.add_argument('--start', type=lambda x: int(x, 0), default=0)
    ap.add_argument('--marker', default='0x7000=55AA')
    ap.add_argument('--jedec', help='JEDEC ID read from the flash (hex, e.g. 5E6014): any other flash is refused')
    ap.add_argument('--allow-sector-code', action='store_true',
                    help='accept a BANK0 with code in the marker sector (restoring a bank 0 that is not Silma\'s)')
    a = ap.parse_args()
    maddr, mb = int(a.marker.split('=')[0], 0), bytes.fromhex(a.marker.split('=')[1])
    msec = maddr - maddr % SECTOR
    rb = open(a.readback, 'rb').read()
    built = open(a.bank0, 'rb').read()
    if len(built) != BANK:
        sys.exit('bm5_stages: %s is %d bytes, expected a 64 KB bank 0' % (a.bank0, len(built)))
    if built[maddr:maddr + len(mb)] != mb:
        sys.exit('bm5_stages: %s has %s at 0x%04X, not the boot marker %s: it would not boot; nothing written' % (
            a.bank0, built[maddr:maddr + len(mb)].hex(' ').upper(), maddr, mb.hex(' ').upper()))
    rest = sum(1 for i in range(msec, msec + SECTOR) if built[i] != 0xFF and not (maddr <= i < maddr + len(mb)))
    if rest and not a.allow_sector_code:
        sys.exit('bm5_stages: %s holds %d bytes besides the marker in sector 0x%05X: the Silma marker sector holds only '
                 'the marker (spec/image.md BM1); --allow-sector-code to restore a bank 0 that is not Silma\'s; '
                 'nothing written' % (a.bank0, rest, msec))
    if a.jedec is not None and a.jedec.replace(' ', '').upper() != FLASH_JEDEC:
        sys.exit('bm5_stages: flash JEDEC ID %s is not %s, the one of %s: this layout is not that board\'s; '
                 'nothing written' % (a.jedec, FLASH_JEDEC, target.board()))
    if len(rb) > BANK and len(rb) != FLASH_SIZE:
        sys.exit('bm5_stages: the readback is %d bytes: neither bank 0 nor the flash of %s (%d bytes); nothing written'
                 % (len(rb), target.board(), FLASH_SIZE))
    if a.start != 0 or len(rb) < BANK:
        sys.exit('bm5_stages: the readback must start at flash 0x00000 and cover bank 0 (64 KB or more)')
    if os.path.exists(a.outdir) and os.listdir(a.outdir):
        sys.exit('bm5_stages: %s is not empty' % a.outdir)
    cur = bytearray(rb[:BANK])
    stage1 = bytearray(cur)
    stage1[maddr:maddr + len(mb)] = b'\xff' * len(mb)
    stage2 = bytearray(built)
    stage2[maddr:maddr + len(mb)] = b'\xff' * len(mb)
    stage3 = bytearray(built)
    os.makedirs(a.outdir, exist_ok=True)
    sums = []
    for fn, data in (('stage1-bank0.bin', stage1), ('stage2-bank0.bin', stage2), ('stage3-bank0.bin', stage3)):
        open(os.path.join(a.outdir, fn), 'wb').write(data)
        sums.append('%s  %s' % (sha(data), fn))
    n1 = write_set(a.outdir, 'set1-unmark', cur, stage1, sums)
    n2 = write_set(a.outdir, 'set2-body', stage1, stage2, sums)
    n3 = write_set(a.outdir, 'set3-mark', stage2, stage3, sums)
    open(os.path.join(a.outdir, 'SHA256SUMS'), 'w').write('\n'.join(sums) + '\n')
    print('bm5_stages: set1-unmark %d sector(s), set2-body %d, set3-mark %d; board marker now %s' % (
        n1, n2, n3, cur[maddr:maddr + len(mb)].hex(' ').upper()))
    if rest:
        print('bm5_stages: WARNING (--allow-sector-code) sector 0x%05X holds %d bytes besides the marker: set3 '
              'rewrites a sector with code in it (spec/QUESTIONS.md Q27)' % (msec, rest))


if __name__ == '__main__':
    main()
