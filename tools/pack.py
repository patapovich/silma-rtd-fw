#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""pack.py --ihx FILE --out DIR --name NAME --build-id ID --chip CHIP --board BOARD [--variant k=v]...
           [--code-limit 0xFE00] [--marker ADDR=HEX] [--spec-root DIR] [--common-end ADDR] [--lock FILE] [--base IMAGE_1MB] [--extra FILE]... [--extra-dir SUBDIR FILE...]

Image layout (design:memory-map, M0-M2): one 64 KB image in flash bank 0 (flash 0x00000-0x0FFFF); the MCU starts at
address 0 of bank 0 (FFFF = 0 after reset). Silma owns only the bank-0 sectors; the rest of the flash keeps
what the board holds (other code banks, the settings sectors, the board's HDCP keys), so the writer is given a
sector list, never a whole-flash erase.

Boot marker (--marker 0x7000=55AA; spec/image.md, rules BM1-BM3, BM5): the boot ROM runs bank 0 only with 0x55 0xAA
at 0x7000. The link keeps 0x7000-0x7001 free (kernel/bootmark.s); the packer writes the marker there. If the linked
image itself holds bytes there, they must be the marker (kept); anything else - code or data the linker put there,
0xFF 0xFF included - is a build error and nothing is written: the packer never writes over linked bytes.

Outputs in DIR:
  NAME-bank0.bin     65536 bytes, unused bytes 0xFF, the boot marker in place
  NAME-bank0-unmarked.bin
                     the same bank 0 with 0xFF 0xFF at the marker: the middle stage of the write order (BM5), which
                     writes every bank-0 sector without the marker first and the marker sector last
  NAME-bank1.bin     only when the image holds code bank 1 bytes (linked at 0x10000 up, docs/banking.md): 65536
                     bytes = bank 0 0x0000..--common-end copied byte for byte (the common area), the BANK1 bytes,
                     0xFF elsewhere; the sector list then names the sixteen bank-1 sectors 0x10000-0x1F000 too, and
                     they belong to stage 2 of the write order (before the marker sector)
  NAME-bank2.bin     the same for code bank 2, the OSD data bank (linked at 0x20000 up, docs/banking.md "Bank 2"):
                     the common area copy, the BANK2 bytes, 0xFF elsewhere; sectors 0x20000-0x2F000, stage 2
  NAME-bank3.bin     the same for code bank 3, the second OSD data bank (linked at 0x30000 up, "Bank 3"): the common
                     area copy, the BANK3 bytes, 0xFF elsewhere; sectors 0x30000-0x3F000, stage 2
  NAME-bank4.bin     the same for code bank 4, the third OSD data bank (the tail of the tile pool, linked at 0x40000
                     up, "Bank 4"): the common area copy, the BANK4 bytes, 0xFF elsewhere; sectors 0x40000-0x4F000,
                     stage 2 (it ends at 0x4FFFF, so the sector 0x5F000 stays untouched)
  NAME-bank5.bin     the same for code bank 5 (area BANK5 linked at 0x58000, "Bank 5"), but only as far as the board's flash
                     map lets an image write bank 5 (board_spec.bank_len): on a board whose HDCP key sector is 0x5F000
                     the file is 60 KB (0x50000-0x5EFFF) and its sectors are 0x50000-0x5E000, stage 2; no byte of it
                     lands on 0x5F000, neither in the sector list nor in the 1 MB image (which keeps 0xFF / the base
                     bytes there)
  NAME-1mb.bin       1 MB image: bank 0 = Silma, the rest 0xFF, or the bytes of --base (env SILMA_BASE_IMAGE)
                     when given (a readback of the board, kept outside this repository), its hdcp_key ranges 0xFF
                     (no build output holds a key byte, design:hdcp)
  NAME-sectors.tsv   the 4 KB sectors Silma writes: flash address, length, SHA-256 (all sixteen bank-0 sectors, the
                     marker sector 0x07000 included). These are the only sectors a writer may program; NAME-1mb.bin
                     without --base is 0xFF outside bank 0 and must never be written whole (it would erase the other
                     banks, the settings and the board's HDCP data)
  NAME-writeplan.txt the write order of BM5 with the SHA-256 of the marker sector in each stage
                     (tools/flash/bm5_stages.py makes the three sector sets from a readback of the board)
  manifest.json      build id, variant, sizes, SHA-256 of every output, toolchain lock
  OFL.txt            with a bank 2, 3 or 4 (the OSD tiles are Derived Font Software of Inter): the licence text
                     third_party/inter/OFL.txt next to the flash files (OFL condition 2, third_party/inter/README.md)
  --extra files      copied as they are (the linker's .noi and .map for the emulator and the bench tools);
  --extra-dir        files copied into OUT/SUBDIR (the relocated .rst listings)
The image never holds data at or above --code-limit (the top of bank 0 stays free).

Spec-driven layout (tools/board_spec.py; the protected ranges are board facts, the boot layout chip facts):
  --chip CHIP        (required) spec/chip/CHIP/boot.tsv gives the code limit and the boot marker; a --code-limit or
                     --marker given as well must equal it (else nothing is written)
  --board BOARD      (required) spec/board/BOARD_flash.tsv gives the flash size and the protected ranges (HDCP key, settings):
                     a sector list that touches one is refused before any file is written, a base image must be
                     the board's flash size, and manifest.json carries the map ('flash')
  --spec-root DIR    where spec/ lies (default: this repository; host tests point it at a changed copy)"""
import argparse, hashlib, json, os, pathlib, sys

TOOLS = pathlib.Path(__file__).resolve().parent
sys.path[:0] = [str(TOOLS)]
import board_spec  # noqa: E402

BANK = 0x10000
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OFL = os.path.join(ROOT, 'third_party', 'inter', 'OFL.txt')   # licence of the OSD tiles in banks 2 to 4
BANKS = (1, 2, 3, 4, 5)     # code banks above bank 0 (docs/banking.md): 1 = cold code, 2 to 4 = OSD data banks, 5
#                             = up to the board's protected sector (bank_len)
FLASH = 0x100000
SECTOR = 0x1000


def read_ihx(path):
    mem = {}
    base = 0
    for n, line in enumerate(open(path), 1):
        line = line.strip()
        if not line:
            continue
        if not line.startswith(':'):
            sys.exit('%s:%d: not an Intel HEX record' % (path, n))
        b = bytes.fromhex(line[1:])
        if (sum(b) & 0xFF) != 0:
            sys.exit('%s:%d: checksum error' % (path, n))
        cnt, addr, typ = b[0], (b[1] << 8) | b[2], b[3]
        if typ == 0:
            for i in range(cnt):
                a = base + addr + i
                if a in mem:
                    sys.exit('%s:%d: address 0x%05X written twice' % (path, n, a))
                mem[a] = b[4 + i]
        elif typ == 1:
            break
        elif typ == 4:
            base = ((b[4] << 8) | b[5]) << 16
        else:
            sys.exit('%s:%d: record type %d not expected' % (path, n, typ))
    return mem


def sha(b):
    return hashlib.sha256(b).hexdigest()


def parse_marker(text):
    """'0x7000=55AA' -> (0x7000, b'\x55\xaa')"""
    addr, hx = text.split('=', 1)
    addr, mb = int(addr, 0), bytes.fromhex(hx)
    if not mb or addr < 0 or addr + len(mb) > BANK or (addr // SECTOR) != ((addr + len(mb) - 1) // SECTOR):
        sys.exit('pack: marker %s must lie inside one sector of bank 0' % text)
    return addr, mb


def place_marker(mem, bank0, addr, mb):
    """BM2: write the marker into bank0 where the linked image left the bytes free; keep it where the linker put the
    marker itself. Returns 'packer' or 'linker'; exits (nothing written yet) on any other linked byte there."""
    linked = [mem.get(addr + i) for i in range(len(mb))]
    if all(x is None for x in linked):
        bank0[addr:addr + len(mb)] = mb
        return 'packer'
    if None not in linked and bytes(linked) == mb:
        return 'linker'
    sys.exit('pack: bank 0 0x%04X-0x%04X holds %s from the linked image: neither free nor the boot marker %s. '
             'The linker put code or data there (spec/image.md BM1/BM2); nothing written' % (
                 addr, addr + len(mb) - 1, ' '.join('--' if x is None else '%02X' % x for x in linked), mb.hex(' ').upper()))


def clear_marker_sector(mem, bank0, addr, mb):
    """B1 (spec/image.md BM1): the marker's sector holds only the marker. Exits (nothing written yet) when the linked
    image holds any other byte in it; otherwise the sector is 0xFF apart from the marker."""
    lo = addr - addr % SECTOR
    other = sorted(x for x in mem if lo <= x < lo + SECTOR and not addr <= x < addr + len(mb))
    if other:
        sys.exit('pack: the linked image holds %d byte(s) in the marker sector 0x%05X-0x%05X (first at 0x%05X): the '
                 'sector holds only the boot marker (spec/image.md BM1); nothing written' % (
                     len(other), lo, lo + SECTOR - 1, other[0]))
    bank0[lo:lo + SECTOR] = b'\xff' * SECTOR
    for x in range(addr, addr + len(mb)):      # a marker the linker placed itself stays (place_marker checks it)
        if x in mem:
            bank0[x] = mem[x]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ihx', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--name', required=True)
    ap.add_argument('--build-id', required=True)
    ap.add_argument('--variant', action='append', default=[])
    ap.add_argument('--code-limit', type=lambda x: int(x, 0), default=None)
    ap.add_argument('--marker', help='ADDR=HEX: boot marker bytes at this bank-0 address (spec/image.md BM2)')
    ap.add_argument('--chip', required=True, help='read the code limit and the boot marker from spec/chip/CHIP/boot.tsv')
    ap.add_argument('--board', required=True,
                    help='read the flash size and protected ranges from spec/board/BOARD_flash.tsv')
    ap.add_argument('--spec-root', default=ROOT)
    ap.add_argument('--common-end', type=lambda x: int(x, 0), default=None,
                    help='last address of the common area copied into bank 1 (the main area end)')
    ap.add_argument('--lock')
    ap.add_argument('--base', default=os.environ.get('SILMA_BASE_IMAGE'))
    ap.add_argument('--extra', action='append', default=[])
    ap.add_argument('--extra-dir', nargs='+', default=None)
    a = ap.parse_args()
    bt = board_spec.boot(a.spec_root, a.chip)
    if (bt['bank_size'], bt['sector_size']) != (BANK, SECTOR):
        sys.exit('pack: %s boot.tsv bank 0x%X / sector 0x%X: this packer lays 64 KB banks of 4 KB sectors' % (
            a.chip, bt['bank_size'], bt['sector_size']))
    smark = '0x%04X=%s' % (bt['marker_addr'], bt['marker_bytes'].hex().upper())
    if a.code_limit is not None and a.code_limit != bt['code_limit']:
        sys.exit('pack: --code-limit 0x%04X differs from %s boot.tsv 0x%04X; nothing written' % (
            a.code_limit, a.chip, bt['code_limit']))
    if a.marker is not None and parse_marker(a.marker) != parse_marker(smark):
        sys.exit('pack: --marker %s differs from %s boot.tsv %s; nothing written' % (a.marker, a.chip, smark))
    a.code_limit, a.marker = bt['code_limit'], smark
    fmap = board_spec.flash_map(a.spec_root, a.board)
    if fmap['size'] != FLASH:
        sys.exit('pack: board %s flash is %d bytes: the 1 MB comparison image assumes %d' % (a.board, fmap['size'], FLASH))

    mem = read_ihx(a.ihx)
    if not mem:
        sys.exit('pack: empty image')
    marker = parse_marker(a.marker) if a.marker else None
    mk = set(range(marker[0], marker[0] + len(marker[1]))) if marker else set()
    code = [x for x in mem if x not in mk and x < BANK]
    hi = {n: {x - n * BANK: v for x, v in mem.items() if n * BANK <= x < (n + 1) * BANK} for n in BANKS}
    past = [x for x in mem if x >= (BANKS[-1] + 1) * BANK]
    if past:
        sys.exit('pack: image bytes at 0x%05X, above the last code bank %d' % (min(past), BANKS[-1]))
    if not code:
        sys.exit('pack: empty image')
    top = max(code)
    if top >= a.code_limit:
        sys.exit('pack: image reaches 0x%05X, limit 0x%04X' % (top, a.code_limit))
    bank0 = bytearray(b'\xff' * BANK)
    for addr, v in mem.items():
        if addr < BANK:
            bank0[addr] = v
    banks = {}                  # bank number -> image of that bank (only banks the link fills)
    blen = {n: board_spec.bank_len(fmap, n, BANK) for n in BANKS}   # bytes of bank n an image may hold (board map)
    for n in BANKS:
        bn = hi[n]
        if not bn:
            continue
        if a.common_end is None:
            sys.exit('pack: the image holds bank %d bytes but no --common-end was given' % n)
        if min(bn) <= a.common_end or max(bn) >= a.code_limit:
            sys.exit('pack: bank %d bytes 0x%04X-0x%04X overlap the common area (to 0x%04X) or reach 0x%04X' % (
                n, min(bn), max(bn), a.common_end, a.code_limit))
        if max(bn) >= blen[n]:
            sys.exit('pack: bank %d bytes reach 0x%05X, but board %s lets an image hold %s of bank %d (a '
                     'protected range follows: %s, spec/board/%s_flash.tsv); nothing written' % (
                         n, n * BANK + max(bn), a.board,
                         'no byte (no room: the range is not the tail of the bank)' if not blen[n] else
                         'only %d bytes' % blen[n], n, ', '.join(
                             '0x%05X+0x%X %s' % (h[0], h[1], h[2]) for h in board_spec.protected_hits(fmap, n * BANK, BANK)),
                         a.board))
        banks[n] = bytearray(b'\xff' * blen[n])
        for addr, v in bn.items():
            banks[n][addr] = v
    unmarked = None
    if marker:
        maddr, mb = marker
        clear_marker_sector(mem, bank0, maddr, mb)
        mk_src = place_marker(mem, bank0, maddr, mb)
        unmarked = bytearray(bank0)
        unmarked[maddr:maddr + len(mb)] = b'\xff' * len(mb)
        msec = maddr - maddr % SECTOR
    if a.base:
        img = bytearray(open(a.base, 'rb').read())
        if len(img) != FLASH:
            sys.exit('pack: base image %s is %d bytes, expected %d' % (a.base, len(img), FLASH))
        base_sha = sha(img)
        # the board's HDCP key never leaves its readback (design:hdcp, spec/hdcp/README.md S5): every hdcp_key range
        # of the board map is 0xFF in the 1 MB image, so no build output holds a key byte
        for start, size, reason, _writer in fmap['protect']:
            if reason == 'hdcp_key':
                img[start:start + size] = b'\xff' * size
        base_note = 'base image sha256 %s, its hdcp_key ranges blanked to 0xFF' % base_sha
    else:
        img = bytearray(b'\xff' * FLASH)
        base_note = 'no base image: bytes outside bank 0 are 0xFF (not written by the sector list)'
    img[0:BANK] = bank0
    for n, bk in banks.items():
        bk[0:a.common_end + 1] = bank0[0:a.common_end + 1]   # the common area, byte for byte (docs/banking.md)
        img[n * BANK:n * BANK + len(bk)] = bk               # a short bank (5) leaves 0xFF / the base bytes after it
    # no sector of the list may touch a protected range of the board (spec/board/<board>_flash.tsv; its HDCP key
    # above all: a write could destroy the board's only copy); checked before any file is written
    wsec = list(range(0, BANK, SECTOR)) + [n * BANK + s for n in sorted(banks) for s in range(0, len(banks[n]), SECTOR)]
    hit = sorted({h for s in wsec for h in board_spec.protected_hits(fmap, s, SECTOR)})
    if hit:
        sys.exit('pack: the sector list would write the protected range(s) %s of board %s (%s); nothing written' % (
            ', '.join('0x%05X+0x%X %s' % (h[0], h[1], h[2]) for h in hit), a.board,
            'spec/board/%s_flash.tsv' % a.board))

    os.makedirs(a.out, exist_ok=True)
    p_bank0 = os.path.join(a.out, a.name + '-bank0.bin')
    p_unm = os.path.join(a.out, a.name + '-bank0-unmarked.bin')
    p_1mb = os.path.join(a.out, a.name + '-1mb.bin')
    p_sec = os.path.join(a.out, a.name + '-sectors.tsv')
    p_plan = os.path.join(a.out, a.name + '-writeplan.txt')
    p_bank = {n: os.path.join(a.out, '%s-bank%d.bin' % (a.name, n)) for n in BANKS}
    open(p_bank0, 'wb').write(bank0)
    for n in BANKS:
        if n in banks:
            open(p_bank[n], 'wb').write(banks[n])
        elif os.path.exists(p_bank[n]):
            os.remove(p_bank[n])
    if unmarked is not None:
        open(p_unm, 'wb').write(unmarked)
    open(p_1mb, 'wb').write(img)
    with open(p_sec, 'w') as fh:
        fh.write('# flash_addr\tlength\tsha256 (Silma bank 0 sectors; nothing else is written)\n')
        fh.write('# write only these sectors; %s-1mb.bin is %s\n' % (
            a.name, 'built on a base image' if a.base else '0xFF outside bank 0: never write it whole'))
        if marker:
            fh.write('# boot marker %s at 0x%05X (sector 0x%05X): write order of spec/image.md BM5, the marker sector '
                     'last (%s)\n' % (mb.hex().upper(), maddr, msec, os.path.basename(p_plan)))
        for s in range(0, BANK, SECTOR):
            fh.write('0x%05X\t0x%04X\t%s\n' % (s, SECTOR, sha(bytes(bank0[s:s + SECTOR]))))
        for n, bk in sorted(banks.items()):
            fh.write('# code bank %d sectors (%s): stage 2 of the write order, before the marker sector\n' % (
                n, os.path.basename(p_bank[n])))
            for s in range(0, len(bk), SECTOR):
                fh.write('0x%05X\t0x%04X\t%s\n' % (n * BANK + s, SECTOR, sha(bytes(bk[s:s + SECTOR]))))
    if marker:
        with open(p_plan, 'w') as fh:
            fh.write('# %s: bank-0 write order (spec/image.md BM5). An interrupted write must leave a bank 0 without the\n'
                     '# boot marker (no code runs, the ISP slave 0x4A answers), never the marker over a mixed image.\n' % a.name)
            fh.write('# Make the three sector sets with tools/flash/bm5_stages.py from a readback of the board\'s bank 0.\n')
            fh.write('marker\t0x%05X\t%s\n' % (maddr, mb.hex().upper()))
            fh.write('stage\t1\tsector 0x%05X = the board\'s current content with %s at the marker\t(from the readback)\n' % (
                msec, ' '.join(['FF'] * len(mb))))
            fh.write('stage\t2\tevery bank-0 sector = %s\tsha256 %s\n' % (os.path.basename(p_unm), sha(bytes(unmarked))))
            for n, bk in sorted(banks.items()):
                fh.write('stage\t2\tevery bank-%d sector = %s\tsha256 %s\n' % (n, os.path.basename(p_bank[n]), sha(bytes(bk))))
            fh.write('stage\t3\tsector 0x%05X = %s\tsha256 %s\n' % (msec, os.path.basename(p_bank0), sha(bytes(bank0))))
            fh.write('sector\t0x%05X\tunmarked\t%s\n' % (msec, sha(bytes(unmarked[msec:msec + SECTOR]))))
            fh.write('sector\t0x%05X\tmarked\t%s\n' % (msec, sha(bytes(bank0[msec:msec + SECTOR]))))
    lock = open(a.lock).read().strip().splitlines() if a.lock and os.path.exists(a.lock) else []
    extras = {}
    for src in a.extra:
        b = open(src, 'rb').read()
        open(os.path.join(a.out, os.path.basename(src)), 'wb').write(b)
        extras[os.path.basename(src)] = sha(b)
    licences = {}
    p_ofl = os.path.join(a.out, os.path.basename(OFL))
    if 2 in banks or 3 in banks or 4 in banks:   # banks 2 to 4 carry the OSD tiles: the font licence ships with them (OFL-1.1 condition 2); bank 5 holds no tiles
        b = open(OFL, 'rb').read()
        open(p_ofl, 'wb').write(b)
        licences[os.path.basename(OFL)] = {'sha256': sha(b), 'covers': 'bank2 to bank4 OSD tiles (Inter, OFL-1.1)'}
    elif os.path.exists(p_ofl):
        os.remove(p_ofl)
    if a.extra_dir:
        sub = a.extra_dir[0]
        os.makedirs(os.path.join(a.out, sub), exist_ok=True)
        for src in a.extra_dir[1:]:
            b = open(src, 'rb').read()
            rel = os.path.join(sub, os.path.basename(src))
            open(os.path.join(a.out, rel), 'wb').write(b)
            extras[rel] = sha(b)
    man = {
        'name': a.name,
        'build_id': a.build_id.rstrip('uU'),
        'variant': dict(v.split('=', 1) for v in a.variant),
        'code_bytes': len(code),
        'code_top': '0x%04X' % top,
        'code_limit': '0x%04X' % a.code_limit,
        'bank0': {'file': os.path.basename(p_bank0), 'sha256': sha(bytes(bank0))},
        'boot_marker': None if not marker else {
            'addr': '0x%04X' % maddr, 'bytes': mb.hex().upper(), 'written_by': mk_src, 'sector': '0x%05X' % msec,
            'bank0_unmarked': {'file': os.path.basename(p_unm), 'sha256': sha(bytes(unmarked))},
            'writeplan': os.path.basename(p_plan)},
        'image_1mb': {'file': os.path.basename(p_1mb), 'sha256': sha(bytes(img)), 'note': base_note},
        'sectors': {'file': os.path.basename(p_sec), 'first': '0x00000',
                    'count': len(wsec), 'size': SECTOR,
                    'banks': [0] + sorted(banks)},
        'flash': {
            'board': a.board, 'jedec': fmap['jedec'], 'size': '0x%X' % fmap['size'],
            'protect': [{'start': '0x%05X' % s, 'size': '0x%X' % n, 'reason': r, 'writer': w}
                        for s, n, r, w in fmap['protect']]},
        'boot_layout': {'chip': a.chip, 'code_limit': '0x%04X' % a.code_limit},
        'extras': extras,
        'licences': licences,
        'toolchain_lock': lock,
    }
    for n in BANKS:             # 'bank1' .. 'bank5': None when the link holds no bytes of that bank
        man['bank%d' % n] = None if n not in banks else {
            'file': os.path.basename(p_bank[n]), 'sha256': sha(bytes(banks[n])), 'bank%d_bytes' % n: len(hi[n]),
            'common_end': '0x%04X' % a.common_end}
    with open(os.path.join(a.out, 'manifest.json'), 'w') as fh:
        json.dump(man, fh, indent=1)
        fh.write('\n')
    print('pack: %s: %d code bytes, top 0x%04X, bank0 %s, 1mb %s%s' % (
        a.name, len(code), top, man['bank0']['sha256'][:12], man['image_1mb']['sha256'][:12],
        ', boot marker %s at 0x%04X (%s)' % (mb.hex().upper(), maddr, mk_src) if marker else ''))


if __name__ == '__main__':
    main()
