# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""board_spec.py: board and chip facts the host tools read from spec/ instead of typing them.

flash(root, board)      -> (size in bytes, JEDEC id as upper-case hex) of the board's flash part
flash_map(root, board, layout='l0') -> dict: size, jedec, protect = [(start, size, reason, writer)]
                        (spec/board/<board>_flash.tsv; layout l1b: <board>_flash_l1b.tsv, the map after the key move of
                        spec/update/keys.md), nokey = the map says in a nokey row that no range is kept for a key
boot(root, chip)        -> dict: the rows of spec/chip/<chip>/boot.tsv (numbers as int, marker_bytes as bytes); a chip
                        that starts without a boot marker says boot_marker = none: marker_addr None, marker_bytes b''
xram_link(root, chip)   -> (first, last) of the linker's XRAM window: two rows of the same file, which a chip without a
                        boot marker has too
image_boards(root)      -> boards named on the 'Boards of this layout:' line of spec/image.md
protected_hits(fmap, start, size) -> the protect rows the range [start, start + size) touches

CLI: board_spec.py marker CHIP | code-limit CHIP | xram CHIP (first, size, first:last) | protect BOARD [--layout l0|l1b] [--root DIR]
The flash map is a board fact (where this board keeps its HDCP key and its settings), the boot layout a chip fact
(design:memory-map, spec/image.md). Both tables are checked here, so every reader gets the same refusals.
"""
import argparse
import os
import pathlib
import re

FLASH_COLS = ['kind', 'start', 'size', 'jedec', 'reason', 'writer']
REASONS = ('hdcp_key', 'settings', 'factory_other')
WRITERS = ('refuse', 'allow')
REASONS += ('calib',)                         # the calibration table's sectors (spec/settings/README.md)
BOOT_KEYS = ('boot_bank', 'bank_size', 'sector_size', 'code_limit', 'bank_switch')
MARKER_KEYS = ('marker_addr', 'marker_bytes')
XDATA_FIRST, XDATA_REGS = 0xD700, 0xFD00     # XDATA RAM starts at D700, the MCU registers at FD00 (spec/image.md)
REPO = str(pathlib.Path(__file__).resolve().parent.parent)


def _rows(path, what):
    """Rows of a tab-separated spec table as dicts; a row whose column count differs from the header is refused."""
    head, rows = None, []
    for n, ln in enumerate(open(path), 1):
        ln = ln.rstrip('\n')
        if not ln.strip() or ln.startswith('#'):
            continue
        cells = ln.split('\t')
        if head is None:
            head = cells
            continue
        if len(cells) != len(head):
            raise SystemExit('board_spec: %s:%d has %d columns, the header %d (%s)' % (path, n, len(cells), len(head),
                                                                                     what))
        rows.append(dict(zip(head, cells)))
    if head is None:
        raise SystemExit('board_spec: %s has no header row (%s)' % (path, what))
    return head, rows


def _md_flash(root, board):
    p = os.path.join(root, 'spec', 'board', board + '.md')
    for ln in open(p):
        if ln.startswith('| SPI flash |'):
            m = re.search(r'(\d+)\s*MB', ln)
            j = re.search(r'JEDEC ID ((?:[0-9A-Fa-f]{2}\s?){3})', ln)
            if m and j:
                return int(m.group(1)) << 20, j.group(1).replace(' ', '').upper()
    raise SystemExit('board_spec: %s has no "SPI flash" row with "N MB" and "JEDEC ID xx xx xx"' % p)


LAYOUTS = {'l0': '_flash.tsv', 'l1b': '_flash_l1b.tsv'}    # spec/update/layout.md: the key place differs


def flash_map(root, board, layout='l0'):
    if layout not in LAYOUTS:
        raise SystemExit('board_spec: layout %r: one of %s (spec/update/layout.md)' % (layout, ', '.join(LAYOUTS)))
    p = os.path.join(root, 'spec', 'board', board + LAYOUTS[layout])
    if layout != 'l0' and not os.path.exists(p) and os.path.exists(os.path.join(root, 'spec', 'board', board + LAYOUTS['l0'])):
        # the maps differ in the place of the key sector alone: a board without one has one map for every layout
        m = flash_map(root, board)
        if m['nokey']:
            return m
    if not os.path.exists(p):
        raise SystemExit('board_spec: board %r has no flash map %s: protected ranges (HDCP key, settings) are board '
                         'facts; write the map before packing an image for it' % (board, p))
    head, rows = _rows(p, 'flash map')
    if head != FLASH_COLS:
        raise SystemExit('board_spec: %s header %s, expected the columns %s' % (p, head, FLASH_COLS))
    parts = [r for r in rows if r['kind'] == 'flash']
    if len(parts) != 1:
        raise SystemExit('board_spec: %s needs exactly one "flash" row, has %d' % (p, len(parts)))
    fr = parts[0]
    size, jedec = int(fr['size'], 0), fr['jedec'].upper()
    if (int(fr['start'], 0) != 0 or not re.fullmatch(r'[0-9A-F]{6}', jedec) or (fr['reason'], fr['writer']) != ('part', '-')):
        raise SystemExit('board_spec: %s flash row: start 0, jedec 6 hex digits, reason "part" and writer "-"' % p)
    protect = []
    for r in rows:
        if r['kind'] in ('flash', 'nokey'):
            continue
        if r['kind'] != 'protect':
            raise SystemExit('board_spec: %s: unknown kind %r' % (p, r['kind']))
        s, n = int(r['start'], 0), int(r['size'], 0)
        if r['reason'] not in REASONS or r['writer'] not in WRITERS:
            raise SystemExit('board_spec: %s protect 0x%05X: reason must be one of %s, writer one of %s'
                             % (p, s, REASONS, WRITERS))
        if r['reason'] == 'hdcp_key' and r['writer'] != 'refuse':
            raise SystemExit('board_spec: %s protect 0x%05X: an hdcp_key range is always "refuse" for the writer (the '
                             'board\'s only key copy)' % (p, s))
        if n <= 0 or s < 0 or s + n > size:
            raise SystemExit('board_spec: %s protect 0x%05X size 0x%X lies outside the %d-byte flash' % (p, s, n, size))
        protect.append((s, n, r['reason'], r['writer']))
    protect.sort()
    for a, b in zip(protect, protect[1:]):
        if b[0] < a[0] + a[1]:
            raise SystemExit('board_spec: %s protect rows 0x%05X and 0x%05X overlap' % (p, a[0], b[0]))
    keys = any(x[2] == 'hdcp_key' for x in protect)
    nokey = [(r['start'], r['size'], r['jedec'], r['reason'], r['writer']) for r in rows if r['kind'] == 'nokey']
    if nokey not in ([], [('-', '-', '-', 'hdcp_key', '-')]):
        raise SystemExit('board_spec: %s: one nokey row at most, reason hdcp_key, start, size, jedec and writer "-"' % p)
    if keys and nokey:
        raise SystemExit('board_spec: %s has a nokey row beside an hdcp_key range' % p)
    if not keys and not nokey:
        raise SystemExit('board_spec: %s names no hdcp_key range: where the board keeps its HDCP key must be known '
                         'before any image is packed for it (no range to keep: say so in a nokey row)' % p)
    md = _md_flash(root, board)
    if md != (size, jedec):
        raise SystemExit('board_spec: %s flash %d bytes JEDEC %s, but spec/board/%s.md says %d bytes JEDEC %s' % (
            p, size, jedec, board, md[0], md[1]))
    return {'size': size, 'jedec': jedec, 'protect': protect, 'nokey': bool(nokey)}


def flash(root, board):
    m = flash_map(root, board)
    return m['size'], m['jedec']


def protected_hits(fmap, start, size):
    return [x for x in fmap['protect'] if start < x[0] + x[1] and x[0] < start + size]


def bank_len(fmap, n, bank):
    """Bytes of code bank n (bank size `bank`) a Silma image may hold: the whole bank when no protected range touches
    it; the bank up to a protected range that runs to the end of the bank (bank 5 of a board whose HDCP key sector is
    the last sector of bank 5: 0x50000-0x5EFFF, 60 KB). The image file of such a bank is that long, so no tool that
    lays it into flash or into a 1 MB image can reach the protected sector. Any other protected range in the bank (one
    in the middle, or one that starts below the bank) leaves it no room (0): the image is refused, never cut."""
    lo, hi = n * bank, (n + 1) * bank
    hits = protected_hits(fmap, lo, bank)
    if not hits:
        return bank
    first = min(s for s, _z, _r, _w in hits)
    if first < lo or any(s + z < hi for s, z, _r, _w in hits):
        return 0
    return first - lo


def _boot_rows(root, chip):
    p = os.path.join(root, 'spec', 'chip', chip, 'boot.tsv')
    return p, _rows(p, 'boot layout')[1]


def xram_link(root, chip):
    p, rows = _boot_rows(root, chip)
    v = {k: [r['value'] for r in rows if r['key'] == k] for k in ('xram_link_first', 'xram_link_last')}
    if any(len(x) != 1 for x in v.values()):
        raise SystemExit('board_spec: %s needs one row xram_link_first and one xram_link_last' % p)
    first, last = (int(x[0], 0) for x in v.values())
    if first & 0xFF or not XDATA_FIRST <= first < last < XDATA_REGS:
        raise SystemExit('board_spec: %s: the linker XRAM window 0x%04X-0x%04X must start a 256-byte page and lie '
                         'between 0x%04X and the MCU registers at 0x%04X' % (p, first, last, XDATA_FIRST, XDATA_REGS))
    return first, last


def boot(root, chip):
    p, rows = _boot_rows(root, chip)
    keys = [r['key'] for r in rows]
    dup = sorted({k for k in keys if keys.count(k) > 1})
    out = {r['key']: r['value'] for r in rows}
    marker = 'boot_marker' not in out
    miss = [k for k in BOOT_KEYS + (MARKER_KEYS if marker else ()) if k not in keys]
    if dup or miss:
        raise SystemExit('board_spec: %s: keys given twice %s, keys missing %s' % (p, dup, miss))
    if not marker and (out['boot_marker'] != 'none' or any(k in out for k in MARKER_KEYS)):
        raise SystemExit('board_spec: %s: boot_marker is "none" (a chip that starts without one) or the row is missing '
                         'and %s are there' % (p, ' and '.join(MARKER_KEYS)))
    for k in ('boot_bank', 'bank_size', 'sector_size', 'code_limit') + (('marker_addr',) if marker else ()):
        out[k] = int(out[k], 0)
    if not marker:
        if out['code_limit'] > out['bank_size'] or out['bank_size'] % out['sector_size']:
            raise SystemExit('board_spec: %s: code_limit at most bank_size, bank_size a whole number of sectors' % p)
        out['marker_addr'], out['marker_bytes'] = None, b''
        return out
    out['marker_bytes'] = bytes.fromhex(out['marker_bytes'])
    ma, ml, bank = out['marker_addr'], len(out['marker_bytes']), out['bank_size']
    if (ml != 2 or out['code_limit'] > bank or bank % out['sector_size'] or ma + ml > out['code_limit']
            or ma // out['sector_size'] != (ma + ml - 1) // out['sector_size']):
        raise SystemExit('board_spec: %s: the marker must be 2 bytes inside one sector below code_limit, code_limit '
                         'at most bank_size, bank_size a whole number of sectors' % p)
    return out


def image_boards(root):
    for ln in open(os.path.join(root, 'spec', 'image.md')):
        if ln.startswith('Boards of this layout:'):
            names = re.findall(r'([a-z0-9_]+) \(spec/board/', ln)
            return tuple(n for n in names if os.path.exists(os.path.join(root, 'spec', 'board', n + '.md')))
    return ()


def cli():
    """Print one fact: the Makefile takes the boot marker from here."""
    parser = argparse.ArgumentParser(prog='board_spec.py')
    parser.add_argument('what', choices=('marker', 'code-limit', 'xram', 'protect'))
    parser.add_argument('name', help='chip (marker, code-limit, xram) or board (protect)')
    parser.add_argument('--root', default=REPO)
    parser.add_argument('--layout', default='l0', choices=sorted(LAYOUTS))
    a = parser.parse_args()
    if a.what == 'marker':
        b = boot(a.root, a.name)
        print('none' if b['marker_addr'] is None else '0x%04X=%s' % (b['marker_addr'], b['marker_bytes'].hex().upper()))
    elif a.what == 'code-limit':
        print('0x%04X' % boot(a.root, a.name)['code_limit'])
    elif a.what == 'xram':
        first, last = xram_link(a.root, a.name)
        print('0x%04X 0x%X 0x%04X:0x%04X' % (first, last + 1 - first, first, last))
    else:
        for s, n, reason, writer in flash_map(a.root, a.name, a.layout)['protect']:
            print('0x%05X\t0x%X\t%s\t%s' % (s, n, reason, writer))


if __name__ == '__main__':
    cli()
