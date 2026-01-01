#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""pack.py --ihx FILE --out DIR --name NAME --build-id ID --chip CHIP --board BOARD [--variant k=v]...
           [--code-limit 0xFE00] [--marker ADDR=HEX] [--spec-root DIR] [--common-end ADDR] [--lock FILE] [--base IMAGE_1MB] [--extra FILE]... [--extra-dir SUBDIR FILE...]
           [--layout l0|l1b] [--loader BANK0_BIN] [--image-version A.B.C.D] [--settings-layout N]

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
  NAME-bank6.bin     the same for code bank 6, the M3 bank (settings, DDC/CI, flash engine; linked at 0x60000 up,
                     "Bank 6"): the common area copy, the BANK6 bytes, 0xFF elsewhere; sectors 0x60000-0x6F000, stage
                     2
  NAME-bank7.bin     the same for code bank 7, the growth bank (audio; linked at 0x70000 up, "Bank 7"): the common area
                     copy, the BANK7 bytes, 0xFF elsewhere; sectors 0x70000-0x7F000, stage 2
  NAME-1mb.bin       1 MB image: bank 0 = Silma, the rest 0xFF, or the bytes of --base (env SILMA_BASE_IMAGE)
                     when given (a readback of the board, kept outside this repository), its hdcp_key ranges 0xFF
                     (no build output holds a key byte, design:hdcp)
  NAME-sectors.tsv   the 4 KB sectors Silma writes: flash address, length, SHA-256 (all sixteen bank-0 sectors, the
                     marker sector 0x07000 included). These are the only sectors a writer may program; NAME-1mb.bin
                     without --base is 0xFF outside bank 0 and must never be written whole (it would erase the other
                     banks, the settings and the board's HDCP data)
  NAME-writeplan.txt the write order of BM5 with the SHA-256 of the marker sector in each stage
                     (tools/flash/bm5_stages.py makes the three sector sets from a readback of the board)
  manifest.json      build id, variant, sizes, SHA-256 of every output, toolchain lock; dbg_args = the highest argument
                     values the debug commands take (spec/debug_cmds.tsv rows *_MAX*; empty in a release image, which
                     serves no command), so that a host tool knows them without the source tree
  OFL.txt            with a bank 2, 3 or 4 (the OSD tiles are Derived Font Software of Inter): the licence text
                     third_party/inter/OFL.txt next to the flash files (OFL condition 2, third_party/inter/README.md)
  --extra files      copied as they are (the linker's .noi and .map for the emulator and the bench tools);
  --extra-dir        files copied into OUT/SUBDIR (the relocated .rst listings)
The image never holds data at or above --code-limit (the top of bank 0 stays free).

Spec-driven layout (tools/board_spec.py; the protected ranges are board facts, the boot layout chip facts):
  --chip CHIP        (required) spec/chip/CHIP/boot.tsv gives the code limit and the boot marker; a --code-limit or
                     --marker given as well must equal it (else nothing is written)
  --board BOARD      (required) hw/boards/BOARD.conf gives the flash size and, with spec/flash/, the protected ranges (HDCP key, settings):
                     a sector list that touches one is refused before any file is written, a base image must be
                     the board's flash size, and manifest.json carries the map ('flash')
  Both also give manifest.json its 'target': what a flash tool reads before it writes (tools/target_id.py)
  --panel PANEL      the panel the image is made for (tools/target.py): 'panel' of manifest.json and trial.json, and its number in the
                     image header of layout L1b, which an update package repeats (spec/update/package.md)
  --spec-root DIR    where hw/ and spec/ lie (default: this repository; host tests point it at a changed copy)

Layout L1b (--layout l1b; spec/update/layout.md UP.R.PACK, the link of `make LAYOUT=l1b`): bank 0 belongs to the fixed
loader and the image's home bank is 1. The link holds the main area at 0x0000-0x6FFF (the common area of every bank),
HICODE at 0x18000-0x1FDFF and code bank N at bank N + 1 (0x28000 up to 0x78000); the board map is
that of the layout (the HDCP key sector after the key move), every bank is whole.
  NAME-bank1.bin     the home bank: the main area, the image header (spec/update/package.md, tools/fwpkg.image_header,
                     one row per bank, every code area 0x8000-0xFDFF) at 0x7000, 0xFF to 0x7FFF, HICODE from 0x8000
  NAME-bank2.bin .. NAME-bank7.bin
                     code banks 1 to 6 as in layout L0 (the common area copy, the code, 0xFF elsewhere), one bank up
  no boot marker in the image; without --loader no bank-0 file and no bank-0 sector in the list (a board with the
                     loader keeps it). --loader FILE (64 KB, tools/ldr_pack.py) becomes NAME-bank0.bin with
                     NAME-bank0-unmarked.bin, its marker checked against boot.tsv and its hand-over bytes at 0x0078 equal
                     to the image's (UP.B.HAND)
  NAME-writeplan.txt the image header sector 0x17000 erased first and written last (a cut leaves no valid header over a
                     mixed image: the loader starts nothing, UP.B.DEC), with --loader the marker sector 0x07000 last of all
  --base             both key places (L0 0x5F000 and the L1b one) are 0xFF in the 1 MB image
  manifest.json      also 'layout', 'home_bank', 'image_header' (address, size, id = its CRC, rows) and 'loader'

Trial image (--trial; docs/porting-guide.md "The trial image"): the full firmware of a board that borrows files from another
board or has blocks without a driver. --stand-in FILES names them; with any, only a trial image is packed. The same checks
as in layout L0, a chip without a boot marker included, but nothing that a writer takes: no bank file, no sector list, no
write plan, no manifest.json.
  NAME-emulator.bin  the 1 MB flash image for the emulator
  NAME.slmp          layout l1b: the image as an update package (tools/fwpkg.py); bank 0 of the image is then the loader
  trial.json         build id, variant, SHA-256, the stand-ins, the gates that were skipped with their reasons (--skipped)"""
import argparse, hashlib, json, os, pathlib, sys

TOOLS = pathlib.Path(__file__).resolve().parent
sys.path[:0] = [str(TOOLS)]
import board_spec  # noqa: E402
import dbg_cmds  # noqa: E402
import target  # noqa: E402
import target_id  # noqa: E402

BANK = 0x10000
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OFL = os.path.join(ROOT, 'third_party', 'inter', 'OFL.txt')   # licence of the OSD tiles in banks 2 to 4
BANKS = (1, 2, 3, 4, 5, 6, 7)  # code banks above bank 0 (docs/banking.md): 1 = cold code, 2 to 4 = OSD data banks, 5
#                             = up to the board's protected sector (bank_len), 6 = M3, 7 = growth (audio)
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


L1B_HOME = 1                    # the image's home bank in layout L1b (UP.L1B.MAP)
L1B_BANKS = (2, 3, 4, 5, 6, 7, 8)  # flash banks of code banks 1 to 7 (UP.R.LINK: code bank N at bank N + 1)


def write_extras(a, extras):
    """--extra and --extra-dir files copied into --out; their SHA-256 into extras"""
    for src in a.extra:
        b = open(src, 'rb').read()
        open(os.path.join(a.out, os.path.basename(src)), 'wb').write(b)
        extras[os.path.basename(src)] = sha(b)
    if a.extra_dir:
        sub = a.extra_dir[0]
        os.makedirs(os.path.join(a.out, sub), exist_ok=True)
        for src in a.extra_dir[1:]:
            b = open(src, 'rb').read()
            rel = os.path.join(sub, os.path.basename(src))
            open(os.path.join(a.out, rel), 'wb').write(b)
            extras[rel] = sha(b)


def dbg_args(a):
    """manifest dbg_args: {NAME: value} of the argument limits of this source tree (tools/dbg_cmds.py)"""
    v = dict(x.split('=', 1) for x in a.variant)
    return {k: n for k, n in sorted(dbg_cmds.ARGS.items()) if '_MAX' in k} if v.get('debug') == '1' else {}


def panel_number(a):
    """the panel in the image header (spec/panel/panels.tsv; a panel without a row: target.OWN_FILE); an image
    packed without --panel has 0, the first panel"""
    if not a.panel:
        return 0
    if not os.path.exists(os.path.join(a.spec_root, 'hw', 'panels', a.panel + '.conf')):
        sys.exit('pack: no panel file hw/panels/%s.conf; nothing written' % a.panel)
    return target.number(a.spec_root, a.panel)


def l1b_variant(a):
    """variant id of the image header (spec/update/format.tsv VARIANT_*) from the --variant k=v pairs"""
    v = dict(x.split('=', 1) for x in a.variant)
    key = 'variant_dp' if v.get('dp') == '1' and v.get('debug') == '1' else 'variant_release_dp' if v.get('dp') == '1' else \
        'variant_lab' if v.get('lab') == '1' else \
        'variant_debug' if v.get('debug') == '1' else 'variant_release'
    import fwpkg
    return fwpkg.F[key]


def pack_l1b(a, bt):
    """--layout l1b (UP.R.PACK): home bank 1 = main area + image header + HICODE, code bank N at bank N + 1, no boot
    marker in the image, the loader as bank 0 when given. Every check runs before a file is written."""
    import fwpkg
    fm = fwpkg.F
    fmap = board_spec.flash_map(a.spec_root, a.board, 'l1b')
    if fmap['size'] != FLASH:
        sys.exit('pack: board %s flash is %d bytes: the 1 MB comparison image assumes %d' % (a.board, fmap['size'], FLASH))
    if a.common_end is None or a.common_end + 1 != fm['common_size']:
        sys.exit('pack: l1b needs --common-end 0x%04X (the common area of the image header, spec/update/package.md)' %
                 (fm['common_size'] - 1))
    lay = fwpkg.layout(a.board)
    mem = read_ihx(a.ihx)
    low = sorted(x for x in mem if x < BANK)
    if not low:
        sys.exit('pack: empty image')
    if low[-1] > a.common_end:
        sys.exit('pack: the link holds bytes at 0x%04X of bank 0: in layout L1b the main area ends at 0x%04X and HICODE '
                 'lies at 0x%05X (bank 0 is the loader\'s, UP.R.LINK); nothing written' % (
                     low[-1], a.common_end, L1B_HOME * BANK + fm['code_start']))
    nbank = (L1B_HOME,) + L1B_BANKS
    past = [x for x in mem if x >= BANK and x // BANK not in nbank]
    if past:
        sys.exit('pack: image bytes at 0x%05X, in bank %d, which is no bank of layout L1b (home %d, code banks %d-%d)' % (
            min(past), min(past) // BANK, L1B_HOME, L1B_BANKS[0], L1B_BANKS[-1]))
    banks = {}
    for n in nbank:
        bn = {x - n * BANK: v for x, v in mem.items() if n * BANK <= x < (n + 1) * BANK}
        blen = board_spec.bank_len(fmap, n, BANK)
        first = fm['code_start'] if n == L1B_HOME else fm['code_low']      # UP.P.LOW
        if bn and (min(bn) < first or max(bn) >= a.code_limit):
            sys.exit('pack: bank %d bytes 0x%04X-0x%04X: a code area lies at 0x%04X-0x%04X (the common area and the '
                     'header sector stay out of it); nothing written' % (
                         n, min(bn), max(bn), first, a.code_limit - 1))
        if blen != BANK:
            sys.exit('pack: board %s lets an image hold only %d bytes of bank %d (%s, hw/boards/%s.conf): every '
                     'bank of layout L1b is whole; nothing written' % (a.board, blen, n, ', '.join(
                         '0x%05X+0x%X %s' % (h[0], h[1], h[2]) for h in board_spec.protected_hits(fmap, n * BANK, BANK)),
                         a.board))
        if not bn and n != L1B_HOME:
            continue
        bk = bytearray(b'\xff' * BANK)
        for x in low:
            bk[x] = mem[x]              # the common area, byte for byte in every bank (docs/banking.md)
        for x, v in bn.items():
            bk[x] = v
        banks[n] = bk
    home = banks[L1B_HOME]
    try:
        ver = [int(x) for x in a.image_version.split('.')]
        if len(ver) != 4 or not all(0 <= x <= 255 for x in ver):
            raise ValueError
    except ValueError:
        sys.exit('pack: --image-version %r is not A.B.C.D (bytes)' % a.image_version)
    meta = {'board': lay['board_id'], 'chip': lay['chip_id'], 'variant': l1b_variant(a), 'panel': panel_number(a), 'version': ver,
            'build_id': int(a.build_id.rstrip('uU'), 0).to_bytes(4, 'big'), 'settings': a.settings_layout}
    rows = []
    for n in sorted(banks, key=lambda k: (k != L1B_HOME, k)):
        start = fm['code_start'] if n == L1B_HOME else fwpkg.code_from(banks[n])
        rows.append((n, bytes(banks[n][start:fm['code_top']]), start))
    hdr = fwpkg.image_header(meta, bytes(home[:fm['common_size']]), rows)
    if len(hdr) > SECTOR:
        sys.exit('pack: image header %d bytes, more than its sector' % len(hdr))
    home[fm['hdr_at']:fm['hdr_at'] + len(hdr)] = hdr
    info = fwpkg.parse_header(home, fm['hdr_at'])
    hsec = L1B_HOME * BANK + fm['hdr_at'] - fm['hdr_at'] % SECTOR
    loader = unmarked = None
    if a.loader:
        loader = bytearray(open(a.loader, 'rb').read())
        # a chip without a marker: only a trial image comes here (main()), its loader is checked for its length alone
        maddr, mb = (0, b'') if bt['marker_addr'] is None else (bt['marker_addr'], bt['marker_bytes'])
        if len(loader) != BANK or bytes(loader[maddr:maddr + len(mb)]) != mb:
            sys.exit('pack: loader %s: %d bytes, 0x%04X = %s; expected %d bytes with the boot marker %s; nothing written' % (
                a.loader, len(loader), maddr, loader[maddr:maddr + len(mb)].hex(' ').upper(), BANK, mb.hex(' ').upper()))
        hand = slice(0x0078, 0x0080)
        if loader[hand] != home[hand]:
            sys.exit('pack: hand-over bytes 0x0078-0x007F differ: loader %s, image %s (UP.B.HAND: the image goes on at '
                     'the instruction after the loader\'s bank write); nothing written' % (
                         loader[hand].hex(' ').upper(), home[hand].hex(' ').upper()))
        unmarked = bytearray(loader)
        unmarked[maddr:maddr + len(mb)] = b'\xff' * len(mb)
        msec = maddr - maddr % SECTOR
    img = bytearray(b'\xff' * FLASH)
    base_note = 'no base image: bytes outside the image banks are 0xFF (not written by the sector list)'
    if a.base:
        img = bytearray(open(a.base, 'rb').read())
        if len(img) != FLASH:
            sys.exit('pack: base image %s is %d bytes, expected %d' % (a.base, len(img), FLASH))
        base_sha = sha(img)
        for m in (board_spec.flash_map(a.spec_root, a.board), fmap):   # both key places (before / after the key move)
            for start, size, reason, _writer in m['protect']:
                if reason == 'hdcp_key':
                    img[start:start + size] = b'\xff' * size
        base_note = 'base image sha256 %s, the hdcp_key ranges of both layouts blanked to 0xFF' % base_sha
    if loader is not None:
        img[0:BANK] = loader
    for n, bk in banks.items():
        img[n * BANK:(n + 1) * BANK] = bk
    wsec = ([s for s in range(0, BANK, SECTOR)] if loader is not None else []) + \
        [n * BANK + s for n in sorted(banks) for s in range(0, BANK, SECTOR)]
    hit = sorted({h for s in wsec for h in board_spec.protected_hits(fmap, s, SECTOR)})
    if hit:
        sys.exit('pack: the sector list would write the protected range(s) %s of board %s (hw/boards/%s.conf, layout l1b); '
                 'nothing written' % (', '.join('0x%05X+0x%X %s' % (h[0], h[1], h[2]) for h in hit), a.board, a.board))

    if a.trial:
        pkg = fwpkg.pack(meta, bytes(home[:fm['common_size']]), rows, lay)
        if fwpkg.parse(pkg, lay)['image']['id'] != info['id']:
            sys.exit('pack: the package names another image than the header; nothing written')
        more = {'layout': 'l1b', 'home_bank': L1B_HOME, 'slmp_id': '%08X' % info['id'], 'loader_sha256': sha(bytes(loader))}
        return write_trial(a, img, banks, max(x & (BANK - 1) for x in mem), pkg, more)

    os.makedirs(a.out, exist_ok=True)
    p = {k: os.path.join(a.out, a.name + k) for k in ('-bank0.bin', '-bank0-unmarked.bin', '-1mb.bin', '-sectors.tsv',
                                                       '-writeplan.txt')}
    for n in range(0, L1B_BANKS[-1] + 1):
        f = os.path.join(a.out, '%s-bank%d.bin' % (a.name, n))
        if n in banks:
            open(f, 'wb').write(banks[n])
        elif os.path.exists(f) and not (n == 0 and loader is not None):
            os.remove(f)
    if loader is not None:
        open(p['-bank0.bin'], 'wb').write(loader)
        open(p['-bank0-unmarked.bin'], 'wb').write(unmarked)
    elif os.path.exists(p['-bank0-unmarked.bin']):
        os.remove(p['-bank0-unmarked.bin'])
    open(p['-1mb.bin'], 'wb').write(img)
    with open(p['-sectors.tsv'], 'w') as fh:
        fh.write('# flash_addr\tlength\tsha256 (Silma layout L1b sectors; nothing else is written)\n')
        fh.write('# write only these sectors in the order of %s; %s-1mb.bin is %s\n' % (
            os.path.basename(p['-writeplan.txt']), a.name, 'built on a base image' if a.base else
            '0xFF outside the image banks: never write it whole'))
        fh.write('# a board takes this image only with its HDCP key sector at the L1b place (spec/update/keys.md, '
                 'UP.L1B.ORDER)\n')
        if loader is not None:
            fh.write('# bank 0 = the loader (%s), boot marker sector 0x%05X last\n' % (os.path.basename(a.loader), msec))
            for s in range(0, BANK, SECTOR):
                fh.write('0x%05X\t0x%04X\t%s\n' % (s, SECTOR, sha(bytes(loader[s:s + SECTOR]))))
        for n in sorted(banks):
            fh.write('# bank %d (%s)%s\n' % (n, os.path.basename(a.name + '-bank%d.bin' % n),
                                            ': the home bank, image header sector 0x%05X' % hsec if n == L1B_HOME else
                                            ': code bank %d' % (n - 1)))
            for s in range(0, BANK, SECTOR):
                fh.write('0x%05X\t0x%04X\t%s\n' % (n * BANK + s, SECTOR, sha(bytes(banks[n][s:s + SECTOR]))))
    with open(p['-writeplan.txt'], 'w') as fh:
        fh.write('# %s: layout L1b write order (spec/update/layout.md UP.R.PACK). A cut leaves the live slot without a\n'
                 '# valid image header (the loader starts nothing, the ISP slave 0x4A answers), never a header over a\n'
                 '# mixed image.\n' % a.name)
        fh.write('header\t0x%05X\t%08X\n' % (hsec + fm['hdr_at'] % SECTOR, info['id']))
        if loader is not None:
            fh.write('marker\t0x%05X\t%s\n' % (maddr, mb.hex().upper()))
            fh.write('stage\t1\tsector 0x%05X = the board\'s current content with %s at the marker\t(from the readback)\n' % (
                msec, ' '.join(['FF'] * len(mb))))
        fh.write('stage\t1\tsector 0x%05X erased (no image header)\n' % hsec)
        if loader is not None:
            fh.write('stage\t2\tevery bank-0 sector = %s\tsha256 %s\n' % (os.path.basename(p['-bank0-unmarked.bin']),
                                                                         sha(bytes(unmarked))))
        for n in sorted(banks):
            fh.write('stage\t2\tevery bank-%d sector%s = %s\tsha256 %s\n' % (
                n, ' but 0x%05X' % hsec if n == L1B_HOME else '', os.path.basename(a.name + '-bank%d.bin' % n),
                sha(bytes(banks[n]))))
        fh.write('stage\t3\tsector 0x%05X = %s 0x%04X-0x%04X\tsha256 %s\n' % (
            hsec, os.path.basename(a.name + '-bank%d.bin' % L1B_HOME), hsec % BANK, hsec % BANK + SECTOR - 1,
            sha(bytes(home[hsec % BANK:hsec % BANK + SECTOR]))))
        if loader is not None:
            fh.write('stage\t4\tsector 0x%05X = %s\tsha256 %s\n' % (msec, os.path.basename(p['-bank0.bin']), sha(bytes(loader))))
            fh.write('sector\t0x%05X\tunmarked\t%s\n' % (msec, sha(bytes(unmarked[msec:msec + SECTOR]))))
            fh.write('sector\t0x%05X\tmarked\t%s\n' % (msec, sha(bytes(loader[msec:msec + SECTOR]))))
    lock = open(a.lock).read().strip().splitlines() if a.lock and os.path.exists(a.lock) else []
    extras = {}
    write_extras(a, extras)
    licences = {}
    p_ofl = os.path.join(a.out, os.path.basename(OFL))
    if any(n in banks for n in (3, 4, 5)):      # code banks 2 to 4 (flash banks 3 to 5) carry the OSD tiles (OFL-1.1)
        b = open(OFL, 'rb').read()
        open(p_ofl, 'wb').write(b)
        licences[os.path.basename(OFL)] = {'sha256': sha(b), 'covers': 'bank3 to bank5 OSD tiles (Inter, OFL-1.1)'}
    elif os.path.exists(p_ofl):
        os.remove(p_ofl)
    code = sum(1 for x in mem)
    man = {
        'name': a.name,
        'build_id': a.build_id.rstrip('uU'),
        'variant': dict(v.split('=', 1) for v in a.variant), 'panel': a.panel,
        'dbg_args': dbg_args(a),
        'layout': 'l1b',
        'home_bank': L1B_HOME,
        'code_bytes': code,
        'code_top': '0x%04X' % low[-1],
        'code_limit': '0x%04X' % a.code_limit,
        'bank0': None if loader is None else {'file': os.path.basename(p['-bank0.bin']), 'sha256': sha(bytes(loader))},
        'loader': None if loader is None else {'source': os.path.basename(a.loader), 'sha256': sha(bytes(loader)),
                                               'hand_over': home[0x0078:0x0080].hex().upper()},
        'boot_marker': None if loader is None else {
            'addr': '0x%04X' % maddr, 'bytes': mb.hex().upper(), 'written_by': 'loader', 'sector': '0x%05X' % msec,
            'bank0_unmarked': {'file': os.path.basename(p['-bank0-unmarked.bin']), 'sha256': sha(bytes(unmarked))},
            'writeplan': os.path.basename(p['-writeplan.txt'])},
        'image_header': {'addr': '0x%05X' % (L1B_HOME * BANK + fm['hdr_at']), 'size': info['size'],
                         'id': '%08X' % info['id'], 'variant': info['variant'], 'panel': info['panel'],
                         'version': '.'.join(map(str, info['version'])), 'common_crc': '%08X' % info['common_crc'],
                         'rows': [{'bank': r['bank'], 'end': '0x%04X' % r['end'], 'crc': '%08X' % r['crc']}
                                  for r in info['rows']]},
        'image_1mb': {'file': os.path.basename(p['-1mb.bin']), 'sha256': sha(bytes(img)), 'note': base_note},
        'sectors': {'file': os.path.basename(p['-sectors.tsv']), 'first': '0x%05X' % wsec[0], 'count': len(wsec),
                    'size': SECTOR, 'banks': ([0] if loader is not None else []) + sorted(banks)},
        'writeplan': os.path.basename(p['-writeplan.txt']),
        'flash': {
            'board': a.board, 'jedec': fmap['jedec'], 'parts': fmap['parts'], 'size': '0x%X' % fmap['size'], 'layout': 'l1b',
            'protect': [{'start': '0x%05X' % s, 'size': '0x%X' % n, 'reason': r, 'writer': w}
                        for s, n, r, w in fmap['protect']]},
        'boot_layout': {'chip': a.chip, 'code_limit': '0x%04X' % a.code_limit},
        'target': target_id.expected(a.spec_root, a.chip, a.board, fmap),
        'extras': extras,
        'licences': licences,
        'toolchain_lock': lock,
    }
    for n in range(1, L1B_BANKS[-1] + 1):
        man['bank%d' % n] = None if n not in banks else {
            'file': os.path.basename(a.name + '-bank%d.bin' % n), 'sha256': sha(bytes(banks[n])),
            'common_end': '0x%04X' % a.common_end}
    with open(os.path.join(a.out, 'manifest.json'), 'w') as fh:
        json.dump(man, fh, indent=1)
        fh.write('\n')
    print('pack: %s: layout l1b, %d bytes linked, banks %s, image id %08X%s' % (
        a.name, code, ' '.join(str(n) for n in sorted(banks)), info['id'],
        ', loader as bank 0 (marker %s)' % mb.hex().upper() if loader is not None else ', no loader'))


def write_trial(a, img, banks, top, pkg=None, more=None):
    """--trial: the emulator's flash image, trial.json and the extras, nothing else; layout l1b: the update package too"""
    os.makedirs(a.out, exist_ok=True)
    f = a.name + '-emulator.bin'
    with open(os.path.join(a.out, f), 'wb') as fh:
        fh.write(img)
    extras, licences, skipped = {}, {}, {}
    write_extras(a, extras)
    up = L1B_HOME if pkg else 0                 # layout l1b: code bank N is flash bank N + 1
    if pkg:
        more['package'] = {'file': a.name + '.slmp', 'sha256': sha(pkg), 'bytes': len(pkg)}
        with open(os.path.join(a.out, a.name + '.slmp'), 'wb') as fh:
            fh.write(pkg)
    if {2 + up, 3 + up, 4 + up} & set(banks):                  # the OSD tiles: their licence goes with them, as in an image (OFL-1.1)
        with open(OFL, 'rb') as fh:
            b = fh.read()
        with open(os.path.join(a.out, os.path.basename(OFL)), 'wb') as fh:
            fh.write(b)
        licences[os.path.basename(OFL)] = {'sha256': sha(b), 'covers': 'bank2 to bank4 OSD tiles (Inter, OFL-1.1)'}
    if a.skipped:
        with open(a.skipped, encoding='utf-8') as fh:
            skipped = dict(ln.rstrip('\n').split('\t', 1) for ln in fh)
    lock = []
    if a.lock:
        with open(a.lock, encoding='utf-8') as fh:
            lock = fh.read().strip().splitlines()
    with open(os.path.join(a.out, 'trial.json'), 'w', encoding='utf-8') as fh:
        json.dump({'name': a.name, 'note': 'for the emulator only: never write it to a board',
                   'build_id': a.build_id.rstrip('uU'), 'variant': dict(v.split('=', 1) for v in a.variant), 'panel': a.panel,
                   'dbg_args': dbg_args(a), 'chip': a.chip, 'board': a.board, 'code_top': '0x%04X' % top,
                   'banks': [0] + sorted(banks), 'emulator': {'file': f, 'sha256': sha(bytes(img))},
                   'stand_ins': sorted(a.stand_in), 'gates_skipped': skipped, 'extras': extras, 'licences': licences,
                   'toolchain_lock': lock, **(more or {})}, fh, indent=1)
        fh.write('\n')
    print('pack: %s: trial image for the emulator, banks %s, %d stand-in files, %d gates skipped' % (
        a.name, ' '.join(map(str, [0] + sorted(banks))), len(a.stand_in), len(skipped)))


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
                    help='read the flash size and protected ranges from hw/boards/BOARD.conf')
    ap.add_argument('--spec-root', default=ROOT)
    ap.add_argument('--common-end', type=lambda x: int(x, 0), default=None,
                    help='last address of the common area copied into bank 1 (the main area end)')
    ap.add_argument('--lock')
    ap.add_argument('--base', default=os.environ.get('SILMA_BASE_IMAGE'))
    ap.add_argument('--extra', action='append', default=[])
    ap.add_argument('--extra-dir', nargs='+', default=None)
    ap.add_argument('--layout', default='l0', choices=('l0', 'l1b'), help='flash layout (spec/update/layout.md)')
    ap.add_argument('--loader', help='l1b: the loader bank (64 KB) to add as bank 0')
    ap.add_argument('--image-version', default='0.0.0.0', help='l1b image header: major.minor.patch.build')
    ap.add_argument('--settings-layout', type=int, default=0, help='l1b image header: settings record layout')
    ap.add_argument('--trial', action='store_true', help='a trial image: one file for the emulator, nothing for a writer')
    ap.add_argument('--panel', help='the panel the image is made for (tools/target.py): the manifest names it, and the header of layout l1b')
    ap.add_argument('--stand-in', nargs='*', default=[], help='files of the build that stand in for ones of the board or '
                    'the chip: with any, only --trial packs')
    ap.add_argument('--skipped', help='--trial: the gates run_gates.sh skipped (NAME<tab>reason lines), for trial.json')
    a = ap.parse_args()
    if a.stand_in and not a.trial:
        sys.exit('pack: the build holds %d stand-in file(s) (%s): only a trial image for the emulator is packed from it '
                 '(--trial); nothing written' % (len(a.stand_in), ', '.join(sorted(a.stand_in)[:4])))
    if a.trial and a.base:
        sys.exit('pack: a trial image has no base image; nothing written')
    if a.trial and a.layout == 'l1b' and not a.loader:
        sys.exit('pack: a trial image of layout l1b starts from its loader (--loader); nothing written')
    if a.layout == 'l0' and a.loader:
        sys.exit('pack: --loader belongs to --layout l1b (bank 0 is the image in layout L0); nothing written')
    bt = board_spec.boot(a.spec_root, a.chip)
    if (bt['bank_size'], bt['sector_size']) != (BANK, SECTOR):
        sys.exit('pack: %s boot.tsv bank 0x%X / sector 0x%X: this packer lays 64 KB banks of 4 KB sectors' % (
            a.chip, bt['bank_size'], bt['sector_size']))
    if bt['marker_addr'] is None and not a.trial:
        # the write order of BM5 stands on the marker; the order for a chip without one is not written yet
        sys.exit('pack: %s starts without a boot marker: only a first image (tools/first_pack.py) and a trial image '
                 '(--trial) are built for it; nothing written' % a.chip)
    smark = None if bt['marker_addr'] is None else '0x%04X=%s' % (bt['marker_addr'], bt['marker_bytes'].hex().upper())
    if smark is None and a.marker not in (None, 'none'):
        sys.exit('pack: --marker %s, but %s starts without one; nothing written' % (a.marker, a.chip))
    if smark is None:
        a.marker = None
    if a.code_limit is not None and a.code_limit != bt['code_limit']:
        sys.exit('pack: --code-limit 0x%04X differs from %s boot.tsv 0x%04X; nothing written' % (
            a.code_limit, a.chip, bt['code_limit']))
    if a.marker is not None and parse_marker(a.marker) != parse_marker(smark):
        sys.exit('pack: --marker %s differs from %s boot.tsv %s; nothing written' % (a.marker, a.chip, smark))
    a.code_limit, a.marker = bt['code_limit'], smark
    if a.layout == 'l1b':
        return pack_l1b(a, bt)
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
    gap = [x for x in mem if x >= BANK and x // BANK not in BANKS]
    if gap:
        sys.exit('pack: image bytes at 0x%05X, in bank %d, which is not a code bank' % (min(gap), min(gap) // BANK))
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
                     'protected range follows: %s, hw/boards/%s.conf); nothing written' % (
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
    # no sector of the list may touch a protected range of the board (tools/board_spec.py; its HDCP key
    # above all: a write could destroy the board's only copy); checked before any file is written
    wsec = list(range(0, BANK, SECTOR)) + [n * BANK + s for n in sorted(banks) for s in range(0, len(banks[n]), SECTOR)]
    hit = sorted({h for s in wsec for h in board_spec.protected_hits(fmap, s, SECTOR)})
    if hit:
        sys.exit('pack: the sector list would write the protected range(s) %s of board %s (%s); nothing written' % (
            ', '.join('0x%05X+0x%X %s' % (h[0], h[1], h[2]) for h in hit), a.board,
            'hw/boards/%s.conf' % a.board))
    if a.trial:
        return write_trial(a, img, banks, top)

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
        'variant': dict(v.split('=', 1) for v in a.variant), 'panel': a.panel,
        'dbg_args': dbg_args(a),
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
            'board': a.board, 'jedec': fmap['jedec'], 'parts': fmap['parts'], 'size': '0x%X' % fmap['size'],
            'protect': [{'start': '0x%05X' % s, 'size': '0x%X' % n, 'reason': r, 'writer': w}
                        for s, n, r, w in fmap['protect']]},
        'boot_layout': {'chip': a.chip, 'code_limit': '0x%04X' % a.code_limit},
        'target': target_id.expected(a.spec_root, a.chip, a.board, fmap),
        'extras': extras,
        'licences': licences,
        'toolchain_lock': lock,
    }
    for n in BANKS:             # 'bank1' .. 'bank7': None when the link holds no bytes of that bank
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
