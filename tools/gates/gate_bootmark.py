#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_bootmark.py OUT_DIR NAME --marker ADDR=HEX [--report FILE]

Boot marker gate on the packed outputs (spec/image.md, rules BM2, BM3, BM5; runs after tools/pack.py, the Makefile
removes the outputs when it fails). The boot ROM runs bank 0 only with 0x55 0xAA at 0x7000; a bank 0 without it
does not boot, and every earlier check passed on such an image.
  B1 MARKER    NAME-bank0.bin is 64 KB and holds the marker bytes at ADDR
  B2 UNMARKED  NAME-bank0-unmarked.bin equals bank 0 except 0xFF at the marker (the BM5 middle stage)
  B3 1MB       NAME-1mb.bin starts with bank 0 (the comparison image carries the marker too)
  B4 SECTORS   NAME-sectors.tsv lists exactly the sixteen bank-0 sectors with the SHA-256 of bank 0, the marker
               sector included, then for each NAME-bankN.bin (N = 1 to 7) its bank-N sectors with its SHA-256
  B9 BANKN     (docs/banking.md; with NAME-bank1.bin .. NAME-bank7.bin, banks 2 to 4 = the OSD data banks) bank N is 64 KB
               or, when a protected range of the board starts inside it, the part below that range (bank 5: 60 KB),
               its 0x0000..--common-end equals bank 0 byte for byte (the common area), 0x7000-0x7FFF and
               0xFE00-0xFFFF are 0xFF, the 1 MB image holds it at N x 0x10000 and the manifest names its SHA-256
  B5 MANIFEST  manifest.json names the marker (address, bytes) and the SHA-256 of bank 0, the unmarked stage and the
               1 MB image as the files hold them
  B6 PLAN      NAME-writeplan.txt gives the marker and the SHA-256 of the marker sector unmarked and marked
  B7 RESERVE   the linker's .noi (copied into OUT_DIR) defines the reserve symbol _silma_boot_marker at ADDR
               (kernel/bootmark.s linked; gate_image.py checks that no other area covers the reserve)
  B10 PROTECT  every sector of the list lies inside the board's flash and off every protected range
               (tools/board_spec.py flash_map: HDCP key, settings); manifest.json carries that map and the code limit
               of spec/chip/<chip>/boot.tsv (--chip, required; a --marker other than boot.tsv's is refused).
               --spec-root DIR reads hw/ and spec/ from DIR (host tests)
  B8 SECTOR    the marker sector holds bytes besides the marker (0xFF elsewhere: spec/image.md BM1, Q27 closed by
               B1): the last write stage would erase and program a sector with code in it
Layout L1b (--layout l1b; spec/update/layout.md UP.R.PACK, tools/pack.py --layout l1b): the image's home bank is 1,
code bank N lies in bank N + 1, bank 0 is the loader's (only in the outputs when pack.py got --loader), the board map
is the one of that layout. The checks become:
  B1 B2 B8     on the loader bank when the outputs hold one; without a loader no bank-0 file and no bank-0 sector
  B3 1MB       the 1 MB image starts with the loader bank, or 0xFF in bank 0 without one
  B9 BANKN     banks 1 to 7 are 64 KB, their common area equals the home bank's, 0x7000-0x7FFF is 0xFF (the home bank:
               apart from the image header) and 0xFE00-0xFFFF is 0xFF
  B11 HEADER   the home bank holds a valid image header at 0x7000 (spec/update/package.md): home bank 1, one row per
               bank file (home first), every code area 0x8000-0xFDFF with its CRC, the common area CRC, the manifest id
  B12 HAND     the image's bytes 0x0078-0x007F are MOVX @DPTR,A and 7 NOP, and a loader's are the same (UP.B.HAND)
  B4 SECTORS   the loader's sectors (if any), then every sector of banks 1 to 7 with its SHA-256
  B6 PLAN      the header sector erased in stage 1 and written in stage 3 (with a loader: the marker sector in stage 4)
  B7 B10       as in layout L0 (the reserve keeps 0x7000, the header place, out of the link), on the L1b map
Exit 1 on any failure.
"""
import hashlib, json, os, re, sys

BANK = 0x10000
FLASH = 0x100000
HAND = bytes([0xF0] + [0x00] * 7)   # layout L1b: the image's bytes at 0x0078 (spec/update/boot.md UP.B.HAND)
SECTOR = 0x1000


def sha(b):
    return hashlib.sha256(b).hexdigest()


# boards whose flash layout spec/image.md describes (review point 19): read from spec, no board list here
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import board_spec  # noqa: E402

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')


def main():
    args = sys.argv[1:]
    pos = [x for i, x in enumerate(args)
           if not x.startswith('--') and (i == 0 or args[i - 1] not in ('--marker', '--report', '--board', '--common-end',
                                                                         '--chip', '--spec-root', '--layout'))]
    root = args[args.index('--spec-root') + 1] if '--spec-root' in args else ROOT
    out, name = pos[0], pos[1]
    # The never-written sectors (0x5F000 HDCP 1.4 key data, 0xBB000 / 0xBC000 settings), the 1 MB flash and the
    # bank-0 / 0x7000 marker layout are facts of the PCB800869 factory image (spec/image.md), not of the chip: on
    # another board a write could destroy its only key copy. The protected ranges come from the board's flash map
    # (tools/board_spec.py, B10) and the boot layout from the chip's boot.tsv (--chip, required); a board
    # must also be named in spec/image.md.
    board = args[args.index('--board') + 1] if '--board' in args else None
    layout = args[args.index('--layout') + 1] if '--layout' in args else 'l0'
    if layout not in ('l0', 'l1b'):
        sys.exit('gate_bootmark: --layout %r: l0 or l1b' % layout)
    if board not in board_spec.image_boards(root):
        sys.exit('gate_bootmark: board %r has no image layout of its own: the flash map, never-write sectors and boot '
                 'marker of spec/image.md are facts of %s; write the layout of that board first' % (
                     board, ', '.join(sorted(board_spec.image_boards(root))) or 'no board yet'))
    fmap = board_spec.flash_map(root, board, layout)
    if '--chip' not in args or '--marker' not in args:
        sys.exit('gate_bootmark: --chip CHIP and --marker ADDR=HEX needed')
    chip = args[args.index('--chip') + 1]
    bt = board_spec.boot(root, chip)
    mtxt = args[args.index('--marker') + 1]
    try:
        maddr, mb = int(mtxt.split('=')[0], 0), bytes.fromhex(mtxt.split('=')[1])
    except (ValueError, IndexError):
        sys.exit('gate_bootmark: --marker %r is not ADDR=HEX' % mtxt)
    if (maddr, mb) != (bt['marker_addr'], bt['marker_bytes']):
        sys.exit('gate_bootmark: --marker %s differs from spec/chip/%s/boot.tsv 0x%04X=%s' % (
            mtxt, chip, bt['marker_addr'], bt['marker_bytes'].hex().upper()))
    report = args[args.index('--report') + 1] if '--report' in args else None
    msec = maddr - maddr % SECTOR
    if layout == 'l1b':
        cend = int(args[args.index('--common-end') + 1], 0) if '--common-end' in args else None
        errs, info = check_l1b(out, name, board, fmap, bt, maddr, mb, cend)
        return finish(errs, [], info, report, name, mb, maddr)
    errs, info = [], []

    def load(fn, optional=False):
        p = os.path.join(out, fn)
        if not os.path.exists(p):
            if not optional:
                errs.append('missing   %s' % fn)
            return None
        return open(p, 'rb').read()

    bank0 = load(name + '-bank0.bin')
    unm = load(name + '-bank0-unmarked.bin')
    img = load(name + '-1mb.bin')
    sec = load(name + '-sectors.tsv')
    plan = load(name + '-writeplan.txt')
    man = load('manifest.json')
    noi = load('silma.noi')

    # B1
    if bank0 is not None:
        if len(bank0) != BANK:
            errs.append('B1 MARKER    bank 0 is %d bytes, expected %d' % (len(bank0), BANK))
        got = bank0[maddr:maddr + len(mb)]
        if got != mb:
            errs.append('B1 MARKER    bank 0 0x%04X holds %s, expected the boot marker %s (a bank 0 without it does not '
                        'boot)' % (maddr, got.hex(' ').upper(), mb.hex(' ').upper()))
        else:
            info.append('B1 MARKER    bank 0 0x%04X = %s' % (maddr, got.hex(' ').upper()))
    # B2
    if bank0 is not None and unm is not None:
        want = bytearray(bank0)
        want[maddr:maddr + len(mb)] = b'\xff' * len(mb)
        if bytes(want) != unm:
            diff = [i for i in range(min(len(unm), len(want))) if unm[i] != want[i]][:4]
            errs.append('B2 UNMARKED  the unmarked stage is not bank 0 with 0xFF at the marker (first differences at %s)' %
                        ', '.join('0x%04X' % d for d in diff) if diff else 'B2 UNMARKED  length %d' % len(unm))
        else:
            info.append('B2 UNMARKED  stage image = bank 0 with FF FF at 0x%04X' % maddr)
    # B3
    if bank0 is not None and img is not None:
        if len(img) != FLASH or img[:BANK] != bank0:
            errs.append('B3 1MB       the 1 MB image does not start with bank 0 (length %d)' % len(img))
        else:
            info.append('B3 1MB       1 MB image starts with bank 0 (marker 0x%04X = %s)' % (
                maddr, img[maddr:maddr + len(mb)].hex(' ').upper()))
    # B9 (code banks 1 to 7, docs/banking.md): a bank exists only when the build links its code (BANK1 cold code,
    # BANK2 OSD data bank, BANK3 second OSD data bank, BANK4 third, BANK5 "Bank 5", BANK6 M3 "Bank 6", BANK7 growth
    # "Bank 7"); the manifest says which
    # bank 5: only the part the board's flash map lets an image write (board_spec.bank_len: 0x50000-0x5EFFF on a board
    # whose HDCP key sector is 0x5F000), so its file is shorter than 64 KB and its sector list stops before 0x5F000
    hib = {}
    for n in (1, 2, 3, 4, 5, 6, 7):
        bk = load(name + '-bank%d.bin' % n, optional=True)
        tag = 'B9 BANK%d    ' % n
        if bk is None and man is not None and json.loads(man).get('bank%d' % n):
            errs.append('missing   %s (the manifest lists bank %d)' % (name + '-bank%d.bin' % n, n))
        if bk is None:
            continue
        cend = int(args[args.index('--common-end') + 1], 0) if '--common-end' in args else None
        blen = board_spec.bank_len(fmap, n, BANK)
        if cend is None or len(bk) != blen or blen <= msec + SECTOR or bank0 is None:
            errs.append('%sbank %d is %d bytes, common end %s: expected %d bytes (board %s flash map) and --common-end' % (
                tag, n, len(bk), cend, blen, board))
            continue
        hib[n] = bk
        nerr = len(errs)
        diff = [x for x in range(cend + 1) if bk[x] != bank0[x]]
        climit = bt['code_limit']
        # the top-of-bank range is empty for a short bank (bank 5 ends at 0xF000, below the code limit): its file length
        # check above already keeps it off the protected sector
        free = [x for x in list(range(msec, msec + SECTOR)) + list(range(climit, blen)) if bk[x] != 0xFF]
        if diff:
            errs.append('%scommon area differs from bank 0 at %d byte(s), first 0x%04X' % (tag, len(diff), diff[0]))
        if free:
            errs.append('%s%d byte(s) not 0xFF in the marker sector or the top of bank %d, first 0x%04X' % (
                tag, len(free), n, free[0]))
        if img is not None and img[n * BANK:n * BANK + blen] != bk:
            errs.append('%sthe 1 MB image does not hold bank %d at 0x%05X' % (tag, n, n * BANK))
        if man is not None and ((json.loads(man).get('bank%d' % n) or {}).get('sha256')) != sha(bk):
            errs.append('%smanifest bank%d sha256 differs from the file' % (tag, n))
        if len(errs) == nerr:
            info.append('%scommon 0x0000-0x%04X equal to bank 0, sha256 %s' % (tag, cend, sha(bk)))
    # B4
    if bank0 is not None and sec is not None:
        rows = [ln.split('\t') for ln in sec.decode().splitlines() if ln.strip() and not ln.startswith('#')]
        want = [('0x%05X' % s, '0x%04X' % SECTOR, sha(bank0[s:s + SECTOR])) for s in range(0, BANK, SECTOR)]
        for n, bk in sorted(hib.items()):
            want += [('0x%05X' % (n * BANK + s), '0x%04X' % SECTOR, sha(bk[s:s + SECTOR])) for s in range(0, len(bk), SECTOR)]
        got = [tuple(r[:3]) for r in rows]
        if got != want:
            bad = [w[0] for w, g in zip(want, got) if w != g] + (['row count %d' % len(got)] if len(got) != len(want) else [])
            errs.append('B4 SECTORS   sector list differs from bank 0: %s' % ', '.join(bad[:6]))
        elif ('0x%05X' % msec) not in [r[0] for r in got]:
            errs.append('B4 SECTORS   the marker sector 0x%05X is not in the sector list' % msec)
        else:
            info.append('B4 SECTORS   %d sectors (16 bank-0), marker sector 0x%05X sha256 %s' % (
                len(want), msec, sha(bank0[msec:msec + SECTOR])))
    # B5
    if man is not None:
        m = json.loads(man)
        bm = m.get('boot_marker') or {}
        if bm.get('addr') != '0x%04X' % maddr or bm.get('bytes') != mb.hex().upper():
            errs.append('B5 MANIFEST  boot_marker %r, expected 0x%04X %s' % (bm, maddr, mb.hex().upper()))
        checks = [('bank0', bank0, (m.get('bank0') or {}).get('sha256')),
                  ('bank0_unmarked', unm, (bm.get('bank0_unmarked') or {}).get('sha256')),
                  ('image_1mb', img, (m.get('image_1mb') or {}).get('sha256'))]
        for k, data, h in checks:
            if data is not None and h != sha(data):
                errs.append('B5 MANIFEST  %s sha256 %s, the file has %s' % (k, h, sha(data)))
        if not any(e.startswith('B5') for e in errs):
            info.append('B5 MANIFEST  marker %s at %s written by the %s' % (bm.get('bytes'), bm.get('addr'), bm.get('written_by')))
    # B6
    if plan is not None and bank0 is not None and unm is not None:
        t = plan.decode()
        need = ['marker\t0x%05X\t%s' % (maddr, mb.hex().upper()),
                'sector\t0x%05X\tunmarked\t%s' % (msec, sha(unm[msec:msec + SECTOR])),
                'sector\t0x%05X\tmarked\t%s' % (msec, sha(bank0[msec:msec + SECTOR]))]
        miss = [n for n in need if n not in t.splitlines()]
        stages = sorted(set(re.findall(r'^stage\t(\d)\t', t, re.M)))
        if miss or stages != ['1', '2', '3']:
            errs.append('B6 PLAN      write plan lacks %s%s' % ('; '.join(x.replace('\t', ' ')[:40] for x in miss),
                                                               '' if stages == ['1', '2', '3'] else ' stages 1-3'))
        else:
            info.append('B6 PLAN      three stages, the marker sector last')
    # B7
    if noi is not None:
        d = re.search(r'^DEF\s+_silma_boot_marker\s+0x([0-9A-Fa-f]+)', noi.decode(errors='replace'), re.M)
        if not d or int(d.group(1), 16) != maddr:
            errs.append('B7 RESERVE   _silma_boot_marker %s, expected at 0x%04X (kernel/bootmark.s not linked?)' % (
                '0x' + d.group(1) if d else 'not defined', maddr))
        else:
            info.append('B7 RESERVE   _silma_boot_marker at 0x%04X' % maddr)

    # B10: the sector list stays inside the board's flash and off every protected range
    # of tools/board_spec.py flash_map (a write there could destroy the board's only HDCP key copy); the manifest carries
    # that map as the spec has it
    if sec is not None:
        rows = [ln.split('\t') for ln in sec.decode().splitlines() if ln.strip() and not ln.startswith('#')]
        bad = []
        for r in rows:
            try:
                s, n = int(r[0], 0), int(r[1], 0)
            except (ValueError, IndexError):
                bad.append('unreadable row %r' % '\t'.join(r)[:40])
                continue
            if s < 0 or s + n > fmap['size']:
                bad.append('0x%05X outside the %d-byte flash' % (s, fmap['size']))
            bad += ['0x%05X touches 0x%05X %s' % (s, h[0], h[2]) for h in board_spec.protected_hits(fmap, s, n)]
        if bad:
            errs.append('B10 PROTECT  sector list of board %s: %s' % (board, '; '.join(bad[:6])))
        else:
            info.append('B10 PROTECT  %d sectors off %s' % (len(rows), ', '.join(
                '0x%05X %s' % (h[0], h[2]) for h in fmap['protect'])))
    if man is not None:
        mf = json.loads(man).get('flash')
        want = {'board': board, 'jedec': fmap['jedec'], 'parts': fmap['parts'], 'size': '0x%X' % fmap['size'],
                'protect': [{'start': '0x%05X' % s, 'size': '0x%X' % n, 'reason': r, 'writer': w}
                            for s, n, r, w in fmap['protect']]}
        if mf != want:
            errs.append('B10 PROTECT  manifest flash map %r differs from the one hw/boards/%s.conf gives' % (mf, board))
        if (json.loads(man).get('boot_layout') or {}).get('code_limit') != '0x%04X' % bt['code_limit']:
            errs.append('B10 PROTECT  manifest boot_layout differs from spec/chip/%s/boot.tsv' % chip)

    # B8
    warns = []
    if bank0 is not None and len(bank0) == BANK:
        rest = sum(1 for i in range(msec, msec + SECTOR) if bank0[i] != 0xFF and not (maddr <= i < maddr + len(mb)))
        if rest:
            errs.append('B8 SECTOR    sector 0x%05X holds %d bytes besides the marker: the last write stage rewrites a '
                         'sector with code in it (spec/QUESTIONS.md Q27)' % (msec, rest))
        else:
            info.append('B8 SECTOR    sector 0x%05X holds only the marker (0xFF elsewhere)' % msec)

    finish(errs, warns, info, report, name, mb, maddr)


def finish(errs, warns, info, report, name, mb, maddr):
    lines = ['FAIL ' + e for e in errs] + ['WARN ' + w for w in warns] + ['INFO ' + i for i in info]
    summary = 'gate_bootmark: %s, marker %s at 0x%04X, %d failures' % (name, mb.hex(' ').upper(), maddr, len(errs))
    if report:
        os.makedirs(os.path.dirname(os.path.abspath(report)), exist_ok=True)
        open(report, 'w').write('\n'.join(lines + ['# ' + summary]) + '\n')
    print('  %-12s %-4s %s' % ('bootmark', 'FAIL' if errs else 'PASS', summary))
    for e in errs + warns:
        print('      ' + e)
    sys.exit(1 if errs else 0)


def check_l1b(out, name, board, fmap, bt, maddr, mb, cend):
    """the layout L1b view (module text): (errors, info lines)"""
    import fwpkg
    fm = fwpkg.F
    errs, info = [], []
    msec = maddr - maddr % SECTOR
    home_n, nbank = 1, (1, 2, 3, 4, 5, 6, 7, 8)

    def load(fn):
        p = os.path.join(out, fn)
        return open(p, 'rb').read() if os.path.exists(p) else None

    man = load('manifest.json')
    m = json.loads(man) if man is not None else {}
    if man is None:
        errs.append('missing   manifest.json')
    elif m.get('layout') != 'l1b' or m.get('home_bank') != home_n:
        errs.append('B5 MANIFEST  layout %r home bank %r, expected l1b and %d' % (m.get('layout'), m.get('home_bank'), home_n))
    bank0, unm = load(name + '-bank0.bin'), load(name + '-bank0-unmarked.bin')
    img, sec, plan, noi = load(name + '-1mb.bin'), load(name + '-sectors.tsv'), load(name + '-writeplan.txt'), \
        load('silma.noi')
    for fn, data in ((name + '-1mb.bin', img), (name + '-sectors.tsv', sec), (name + '-writeplan.txt', plan),
                     ('silma.noi', noi)):
        if data is None:
            errs.append('missing   %s' % fn)
    with_loader = bool(m.get('bank0'))
    banks = {n: load(name + '-bank%d.bin' % n) for n in nbank}
    banks = {n: b for n, b in banks.items() if b is not None}
    for n in nbank:
        if bool(m.get('bank%d' % n)) != (n in banks):
            errs.append('B9 BANK%d    file %s, manifest %s' % (n, 'present' if n in banks else 'missing',
                                                                'lists it' if m.get('bank%d' % n) else 'does not list it'))
    home = banks.get(home_n)
    if home is None:
        errs.append('missing   %s (the home bank)' % (name + '-bank1.bin'))
        return errs, info
    # B1 B2 B8 B12: the loader bank
    if with_loader:
        if bank0 is None or unm is None:
            errs.append('missing   the loader bank files (the manifest lists bank 0)')
        else:
            if len(bank0) != BANK or bank0[maddr:maddr + len(mb)] != mb:
                errs.append('B1 MARKER    loader bank %d bytes, 0x%04X = %s, expected %d bytes and %s' % (
                    len(bank0), maddr, bank0[maddr:maddr + len(mb)].hex(' ').upper(), BANK, mb.hex(' ').upper()))
            else:
                info.append('B1 MARKER    loader bank 0x%04X = %s' % (maddr, mb.hex(' ').upper()))
            want = bytearray(bank0)
            want[maddr:maddr + len(mb)] = b'\xff' * len(mb)
            if bytes(want) != unm:
                errs.append('B2 UNMARKED  the unmarked stage is not the loader bank with 0xFF at the marker')
            else:
                info.append('B2 UNMARKED  stage image = loader bank with FF FF at 0x%04X' % maddr)
            rest = sum(1 for i in range(msec, msec + SECTOR) if i < len(bank0) and bank0[i] != 0xFF
                       and not maddr <= i < maddr + len(mb))
            if rest:
                errs.append('B8 SECTOR    loader sector 0x%05X holds %d bytes besides the marker' % (msec, rest))
            else:
                info.append('B8 SECTOR    loader sector 0x%05X holds only the marker' % msec)
            if bank0[0x0078:0x0080] != home[0x0078:0x0080]:
                errs.append('B12 HAND     loader 0x0078-0x007F %s, image %s (UP.B.HAND)' % (
                    bank0[0x0078:0x0080].hex(' ').upper(), home[0x0078:0x0080].hex(' ').upper()))
            else:
                info.append('B12 HAND     hand-over bytes 0x0078 = %s in loader and image' % home[0x0078:0x0080].hex(' ').upper())
    elif bank0 is not None or unm is not None:
        errs.append('B1 MARKER    a bank-0 file without a loader in the manifest (bank 0 is the loader\'s)')
    else:
        info.append('B1 MARKER    no loader in the outputs: no bank-0 file (the board keeps its loader)')
    if home[0x0078:0x0080] != HAND:
        errs.append('B12 HAND     image 0x0078-0x007F %s, expected %s (UP.B.HAND: MOVX @DPTR,A and 7 NOP)' % (
            home[0x0078:0x0080].hex(' ').upper(), HAND.hex(' ').upper()))
    # B11 HEADER
    hdr = None
    try:
        hdr = fwpkg.parse_header(home, fm['hdr_at'])
    except ValueError as e:
        errs.append('B11 HEADER   home bank 0x%04X: %s' % (fm['hdr_at'], e))
    if hdr is not None:
        nerr = len(errs)
        want_rows = [home_n] + sorted(n for n in banks if n != home_n)
        if hdr['home'] != home_n or [r['bank'] for r in hdr['rows']] != want_rows:
            errs.append('B11 HEADER   home %d rows %s, expected home %d rows %s' % (
                hdr['home'], [r['bank'] for r in hdr['rows']], home_n, want_rows))
        for r in hdr['rows']:
            bk = banks.get(r['bank'])
            if bk is None:
                continue
            if r['end'] != fm['code_top'] - 1 or r['crc'] != fwpkg.crc32(bk[r['start']:r['end'] + 1]):
                errs.append('B11 HEADER   bank %d row end 0x%04X CRC %08X: the file gives end 0x%04X CRC %08X' % (
                    r['bank'], r['end'], r['crc'], fm['code_top'] - 1, fwpkg.crc32(bk[r['start']:fm['code_top']])))
        if hdr['common_crc'] != fwpkg.crc32(home[:fm['common_size']]):
            errs.append('B11 HEADER   common area CRC %08X, the home bank gives %08X' % (
                hdr['common_crc'], fwpkg.crc32(home[:fm['common_size']])))
        if (m.get('image_header') or {}).get('id') != '%08X' % hdr['id']:
            errs.append('B11 HEADER   manifest image id %r, the header %08X' % ((m.get('image_header') or {}).get('id'),
                                                                               hdr['id']))
        if len(errs) == nerr:
            info.append('B11 HEADER   image id %08X, %d banks, variant %d, version %s, common CRC %08X' % (
                hdr['id'], hdr['n'], hdr['variant'], '.'.join(map(str, hdr['version'])), hdr['common_crc']))
    # B9 banks 1-7
    for n, bk in sorted(banks.items()):
        tag = 'B9 BANK%d    ' % n
        nerr = len(errs)
        if len(bk) != BANK or board_spec.bank_len(fmap, n, BANK) != BANK or cend is None:
            errs.append('%sbank %d is %d bytes (whole banks in L1b, board %s map lets %d), --common-end %s' % (
                tag, n, len(bk), board, board_spec.bank_len(fmap, n, BANK), cend))
            continue
        diff = [x for x in range(cend + 1) if bk[x] != home[x]]
        hsize = hdr['size'] if hdr is not None and n == home_n else 0
        # 0x7000-0x7FFF is 0xFF past the header, unless the bank's row says that its code begins there (UP.P.LOW)
        start = next((r['start'] for r in hdr['rows'] if r['bank'] == n), fm['code_start']) if hdr is not None else fm['code_start']
        free = [x for x in list(range(fm['hdr_at'] + hsize, start)) + list(range(bt['code_limit'], BANK))
                if bk[x] != 0xFF]
        if diff:
            errs.append('%scommon area differs from the home bank at %d byte(s), first 0x%04X' % (tag, len(diff), diff[0]))
        if free:
            errs.append('%s%d byte(s) not 0xFF in 0x7000-0x7FFF%s or 0x%04X-0xFFFF, first 0x%04X' % (
                tag, len(free), ' past the header' if hsize else '', bt['code_limit'], free[0]))
        if img is not None and img[n * BANK:(n + 1) * BANK] != bk:
            errs.append('%sthe 1 MB image does not hold bank %d at 0x%05X' % (tag, n, n * BANK))
        if (m.get('bank%d' % n) or {}).get('sha256') != sha(bk):
            errs.append('%smanifest bank%d sha256 differs from the file' % (tag, n))
        if len(errs) == nerr:
            info.append('%s%s, sha256 %s' % (tag, 'home bank, header + HICODE' if n == home_n else 'code bank %d' % (n - 1),
                                             sha(bk)))
    # B3
    if img is not None:
        z = bank0 if with_loader and bank0 is not None else b'\xff' * BANK
        if len(img) != FLASH or img[:BANK] != z:
            errs.append('B3 1MB       the 1 MB image (%d bytes) does not start with %s' % (
                len(img), 'the loader bank' if with_loader else '0xFF (no loader)'))
        else:
            info.append('B3 1MB       bank 0 = %s' % ('the loader' if with_loader else '0xFF'))
        if (m.get('image_1mb') or {}).get('sha256') != sha(img):
            errs.append('B5 MANIFEST  image_1mb sha256 differs from the file')
    # B4
    if sec is not None:
        rows = [tuple(ln.split('\t')[:3]) for ln in sec.decode().splitlines() if ln.strip() and not ln.startswith('#')]
        want = []
        if with_loader and bank0 is not None:
            want += [('0x%05X' % s, '0x%04X' % SECTOR, sha(bank0[s:s + SECTOR])) for s in range(0, BANK, SECTOR)]
        for n, bk in sorted(banks.items()):
            want += [('0x%05X' % (n * BANK + s), '0x%04X' % SECTOR, sha(bk[s:s + SECTOR])) for s in range(0, BANK, SECTOR)]
        if rows != want:
            bad = [w[0] for w, g in zip(want, rows) if w != g] + (['row count %d' % len(rows)] if len(rows) != len(want) else [])
            errs.append('B4 SECTORS   sector list differs from the bank files: %s' % ', '.join(bad[:6]))
        else:
            info.append('B4 SECTORS   %d sectors (%s banks %s)' % (len(want), 'loader +' if with_loader else 'no loader,',
                                                                    ' '.join(str(n) for n in sorted(banks))))
    # B6
    if plan is not None and hdr is not None:
        t = plan.decode().splitlines()
        hsec = home_n * BANK + fm['hdr_at'] - fm['hdr_at'] % SECTOR
        need = ['header\t0x%05X\t%08X' % (home_n * BANK + fm['hdr_at'], hdr['id']),
                'stage\t1\tsector 0x%05X erased (no image header)' % hsec]
        s3 = [ln for ln in t if ln.startswith('stage\t3\tsector 0x%05X = ' % hsec)]
        if not s3 or not s3[0].endswith('sha256 %s' % sha(home[hsec % BANK:hsec % BANK + SECTOR])):
            need.append('stage 3 sector 0x%05X with the header sector sha256' % hsec)
        if with_loader and bank0 is not None and unm is not None:
            need += ['marker\t0x%05X\t%s' % (maddr, mb.hex().upper()),
                     'sector\t0x%05X\tunmarked\t%s' % (msec, sha(unm[msec:msec + SECTOR])),
                     'sector\t0x%05X\tmarked\t%s' % (msec, sha(bank0[msec:msec + SECTOR]))]
            if not [ln for ln in t if ln.startswith('stage\t4\tsector 0x%05X ' % msec)]:
                need.append('stage 4 marker sector')
        miss = [x for x in need if x not in t]
        if miss:
            errs.append('B6 PLAN      write plan lacks %s' % '; '.join(x.replace('\t', ' ')[:48] for x in miss))
        else:
            info.append('B6 PLAN      header sector 0x%05X erased first, written %s' % (
                hsec, 'before the loader marker sector' if with_loader else 'last'))
    # B7
    if noi is not None:
        d = re.search(r'^DEF\s+_silma_boot_marker\s+0x([0-9A-Fa-f]+)', noi.decode(errors='replace'), re.M)
        if not d or int(d.group(1), 16) != maddr:
            errs.append('B7 RESERVE   _silma_boot_marker %s, expected at 0x%04X (keeps the header place out of the link)' % (
                '0x' + d.group(1) if d else 'not defined', maddr))
        else:
            info.append('B7 RESERVE   _silma_boot_marker at 0x%04X (the header place)' % maddr)
    # B10
    if sec is not None:
        bad = []
        for r in [ln.split('\t') for ln in sec.decode().splitlines() if ln.strip() and not ln.startswith('#')]:
            try:
                s0, n0 = int(r[0], 0), int(r[1], 0)
            except (ValueError, IndexError):
                bad.append('unreadable row %r' % '\t'.join(r)[:40])
                continue
            if s0 < 0 or s0 + n0 > fmap['size']:
                bad.append('0x%05X outside the %d-byte flash' % (s0, fmap['size']))
            bad += ['0x%05X touches 0x%05X %s' % (s0, h[0], h[2]) for h in board_spec.protected_hits(fmap, s0, n0)]
        if bad:
            errs.append('B10 PROTECT  sector list of board %s (L1b map): %s' % (board, '; '.join(bad[:6])))
        else:
            info.append('B10 PROTECT  sectors off %s (L1b map)' % ', '.join('0x%05X %s' % (h[0], h[2]) for h in fmap['protect']))
    if man is not None:
        want = {'board': board, 'jedec': fmap['jedec'], 'parts': fmap['parts'], 'size': '0x%X' % fmap['size'], 'layout': 'l1b',
                'protect': [{'start': '0x%05X' % s0, 'size': '0x%X' % n0, 'reason': r, 'writer': w}
                            for s0, n0, r, w in fmap['protect']]}
        if m.get('flash') != want:
            errs.append('B10 PROTECT  manifest flash map %r differs from the one hw/boards/%s.conf gives in layout l1b' % (m.get('flash'), board))
        if (m.get('boot_layout') or {}).get('code_limit') != '0x%04X' % bt['code_limit']:
            errs.append('B10 PROTECT  manifest boot_layout differs from boot.tsv')
    return errs, info


if __name__ == '__main__':
    main()
