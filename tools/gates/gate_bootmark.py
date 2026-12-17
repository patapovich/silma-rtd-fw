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
               sector included, then for each NAME-bankN.bin (N = 1 to 5) its bank-N sectors with its SHA-256
  B9 BANKN     (docs/banking.md; with NAME-bank1.bin .. NAME-bank5.bin, banks 2 to 4 = the OSD data banks) bank N is 64 KB
               or, when a protected range of the board starts inside it, the part below that range (bank 5: 60 KB),
               its 0x0000..--common-end equals bank 0 byte for byte (the common area), 0x7000-0x7FFF and
               0xFE00-0xFFFF are 0xFF, the 1 MB image holds it at N x 0x10000 and the manifest names its SHA-256
  B5 MANIFEST  manifest.json names the marker (address, bytes) and the SHA-256 of bank 0, the unmarked stage and the
               1 MB image as the files hold them
  B6 PLAN      NAME-writeplan.txt gives the marker and the SHA-256 of the marker sector unmarked and marked
  B7 RESERVE   the linker's .noi (copied into OUT_DIR) defines the reserve symbol _silma_boot_marker at ADDR
               (kernel/bootmark.s linked; gate_image.py checks that no other area covers the reserve)
  B10 PROTECT  every sector of the list lies inside the board's flash and off every protected range of
               spec/board/<board>_flash.tsv (HDCP key, settings); manifest.json carries that map and the code limit
               of spec/chip/<chip>/boot.tsv (--chip, required; a --marker other than boot.tsv's is refused).
               --spec-root DIR reads spec/ from DIR (host tests)
  B8 SECTOR    the marker sector holds bytes besides the marker (0xFF elsewhere: spec/image.md BM1, Q27 closed by
               B1): the last write stage would erase and program a sector with code in it
Exit 1 on any failure.
"""
import hashlib, json, os, re, sys

BANK = 0x10000
FLASH = 0x100000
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
                                                                         '--chip', '--spec-root'))]
    root = args[args.index('--spec-root') + 1] if '--spec-root' in args else ROOT
    out, name = pos[0], pos[1]
    # The never-written sectors (0x5F000 HDCP 1.4 key data, 0xBB000 / 0xBC000 settings), the 1 MB flash and the
    # bank-0 / 0x7000 marker layout are facts of the PCB800869 factory image (spec/image.md), not of the chip: on
    # another board a write could destroy its only key copy. The protected ranges come from the board's flash map
    # (spec/board/<board>_flash.tsv, B10) and the boot layout from the chip's boot.tsv (--chip, required); a board
    # must also be named in spec/image.md.
    board = args[args.index('--board') + 1] if '--board' in args else None
    if board not in board_spec.image_boards(root):
        sys.exit('gate_bootmark: board %r has no image layout of its own: the flash map, never-write sectors and boot '
                 'marker are PCB800869 facts (spec/image.md); write the layout of that board first' % board)
    fmap = board_spec.flash_map(root, board)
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
    # B9 (code banks 1 to 5, docs/banking.md): a bank exists only when the build links its code (BANK1 cold code,
    # BANK2 OSD data bank, BANK3 second OSD data bank, BANK4 third, BANK5 "Bank 5"); the manifest says which
    # bank 5: only the part the board's flash map lets an image write (board_spec.bank_len: 0x50000-0x5EFFF on a board
    # whose HDCP key sector is 0x5F000), so its file is shorter than 64 KB and its sector list stops before 0x5F000
    hib = {}
    for n in (1, 2, 3, 4, 5):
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

    # B10: the sector list stays inside the board's flash and off every protected range of
    # spec/board/<board>_flash.tsv (a write there could destroy the board's only HDCP key copy); the manifest carries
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
        want = {'board': board, 'jedec': fmap['jedec'], 'size': '0x%X' % fmap['size'],
                'protect': [{'start': '0x%05X' % s, 'size': '0x%X' % n, 'reason': r, 'writer': w}
                            for s, n, r, w in fmap['protect']]}
        if mf != want:
            errs.append('B10 PROTECT  manifest flash map %r differs from spec/board/%s_flash.tsv' % (mf, board))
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

    lines = ['FAIL ' + e for e in errs] + ['WARN ' + w for w in warns] + ['INFO ' + i for i in info]
    summary = 'gate_bootmark: %s, marker %s at 0x%04X, %d failures' % (name, mb.hex(' ').upper(), maddr, len(errs))
    if report:
        os.makedirs(os.path.dirname(os.path.abspath(report)), exist_ok=True)
        open(report, 'w').write('\n'.join(lines + ['# ' + summary]) + '\n')
    print('  %-12s %-4s %s' % ('bootmark', 'FAIL' if errs else 'PASS', summary))
    for e in errs + warns:
        print('      ' + e)
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
