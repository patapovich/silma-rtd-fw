# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""board_spec.py: board and chip facts the host tools read from hw/ and spec/ instead of typing them.

flash(root, board)      -> (size in bytes, JEDEC id as upper-case hex) of the board's flash part (hw/boards/<board>.conf, flash)
board_flash(root, board) -> Board: what the file of the board says about its flash
places(root, board, layout) -> {name: Place} of what Silma uses in a flash of that size (spec/flash/places_<size>mb.tsv) on this board
flash_map(root, board, layout='l0') -> dict: size, jedec, parts = every ID an image of the board fits, protect = [(start, size, reason, writer)] = the board's [protected flash]
                        and the places no image file ever fills (settings, calibration table); layout l1b: the keys are where the key
                        move of spec/update/keys.md puts them; nokey = the board says that it keeps no keys
update_layout(root, board) -> {name: number} of the firmware update: slots, log, keys, the numbers of the board and of its chip
update_boards(root)     -> {number: board} of spec/update/ids.tsv; board_loader(root, board) -> the oldest loader version of its boards
key_block(root)         -> {name: number} of spec/hdcp/block.tsv
part(root, jedec)       -> the row of spec/flash/parts.tsv; write_rows(root, jedec) -> {name: row} of spec/flash/write.tsv
protect_row(root, jedec) -> the row of spec/flash/protect.tsv
boot(root, chip)        -> dict: the rows of spec/chip/<chip>/boot.tsv (numbers as int, marker_bytes as bytes); a chip
                        that starts without a boot marker says boot_marker = none: marker_addr None, marker_bytes b''
xram_link(root, chip)   -> (first, last) of the linker's XRAM window: two rows of the same file, which a chip without a
                        boot marker has too
frames_shared(root, chip) -> do the frames of the functions share places in images of this chip (row frames_shared, tools/frame_overlay.py)
image_boards(root)      -> boards named on the 'Boards of this layout:' line of spec/image.md
protected_hits(fmap, start, size) -> the protect rows the range [start, start + size) touches

CLI: board_spec.py marker CHIP | code-limit CHIP | xram CHIP (first, size, first:last) | frames CHIP (yes, no) | protect BOARD | places BOARD
     [--layout l0|l1b] [--root DIR]
What the flash of a board is and what it keeps is a board fact, which places Silma takes there the project's choice, the boot
layout a chip fact (design:memory-map, spec/image.md). All are checked here, so every reader gets the same refusals.
"""
import argparse
import collections
import os
import re

import target
from silmalib import conf, values

PLACES = 'spec/flash/places_%dmb.tsv'
PARTS, WRITE, IDS, BLOCK = 'spec/flash/parts.tsv', 'spec/flash/write.tsv', 'spec/update/ids.tsv', 'spec/hdcp/block.tsv'
PROTECT = 'spec/flash/protect.tsv'
ERASE_LIMIT_MS = 500                          # the watchdog warns after 586 ms (spec/watchdog.md, FL.DOG), and the processor stands still in an erase
# one kind of block protection (PROTECT, map). clear: the bits of status 1 and 2 that protect something; lock: status 1 that protects
# everything and lets the protect pin guard the status itself
Map = collections.namedtuple('Map', 'clear lock')
MAPS = {'low64k': Map((0xFC, 0x41), 0xFC)}
SR_WRITES = ('01x2', '01')                    # the forms of the status write that the firmware and ./silma know
KEYS = 'keys of the board'                    # the line of [protected flash] about the keys
LAYOUTS = ('l0', 'l1b')                       # spec/update/layout.md: the key place differs, and who has bank 0
OWN = {'settings_': 'settings', 'calib_': 'calibration'}      # places of the table that a board may name too, by the same sector
Place = collections.namedtuple('Place', 'start size meaning')
Board = collections.namedtuple('Board', 'path size jedec keys places chip')      # keys: (start, size) or None; places: [(start, size, line)]
BOOT_KEYS = ('boot_bank', 'bank_size', 'sector_size', 'code_limit', 'bank_switch')
MARKER_KEYS = ('marker_addr', 'marker_bytes')
XDATA_FIRST, XDATA_REGS = 0xD700, 0xFD00     # XDATA RAM starts at D700, the MCU registers at FD00 (spec/image.md)
SECTOR = 0x1000                               # the 4 KB erase, the unit of every place here
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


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
    """what the page of the board says about its flash; None for a board without a page"""
    p = os.path.join(root, 'spec', 'board', board + '.md')
    if not os.path.exists(p):
        return None
    for ln in open(p):
        if ln.startswith('| SPI flash |'):
            m = re.search(r'(\d+)\s*MB', ln)
            j = re.search(r'JEDEC ID ((?:[0-9A-Fa-f]{2}\s?){3})', ln)
            if m and j:
                return int(m.group(1)) << 20, j.group(1).replace(' ', '').upper()
    raise SystemExit('board_spec: %s has no "SPI flash" row with "N MB" and "JEDEC ID xx xx xx"' % p)


def board_flash(root, board):
    """what the file of the board says about its flash; every sentence of a refusal is for the person who writes that file"""
    path = 'hw/boards/%s.conf' % board
    if not os.path.exists(os.path.join(root, path)):
        raise SystemExit('board_spec: board %r has no flash map: no file %s says how large its flash is and what must stay in it' % (
            board, path))
    try:
        c = values.read(root, 'board', board)
    except conf.ConfError as e:
        raise SystemExit('board_spec: %s' % e) from None
    if not c.known('board', 'flash'):
        raise SystemExit('board_spec: %s: flash: the size and the id must be known before an image is packed' % c.where('board', 'flash'))
    mb, jedec = re.match(r'(\d+) MB, id (.*)', c.get('board', 'flash'), re.I).groups()
    size, jedec = int(mb) << 20, jedec.replace(' ', '').upper()
    if not c.known('protected flash', KEYS):
        raise SystemExit('board_spec: %s: %s: where the board keeps its HDCP key (hdcp_key) must be known before any image is packed '
                         'for it (none = it keeps no key)' % (c.where('protected flash', KEYS), KEYS))
    found = []
    for line, v in c.sections['protected flash'].items():
        if line == KEYS and v.raw == 'none':
            continue
        if v.raw in conf.UNKNOWN:
            raise SystemExit('board_spec: %s: %s: not known: an image could overwrite it' % (c.where('protected flash', line), line))
        start, n = conf.place(v.raw)
        if n <= 0 or start + n > size:
            raise SystemExit('board_spec: %s: %s = %s lies outside the %d-byte flash' % (
                c.where('protected flash', line), line, v.raw, size))
        found.append((start, n, line))
    found.sort()
    for a, b in zip(found, found[1:]):
        if b[0] < a[0] + a[1]:
            raise SystemExit('board_spec: %s: "%s" and "%s" overlap' % (path, a[2], b[2]))
    md = _md_flash(root, board)
    if md not in (None, (size, jedec)):
        raise SystemExit('board_spec: %s flash %d bytes JEDEC %s, but spec/board/%s.md says %d bytes JEDEC %s' % (
            path, size, jedec, board, md[0], md[1]))
    keys = next(((s, n) for s, n, line in found if line == KEYS), None)
    return Board(path, size, jedec, keys, [p for p in found if p[2] != KEYS], target.family(root, c.get('board', 'chip')))


def _overlap(a, b):
    return a[0] < b[0] + b[1] and b[0] < a[0] + a[1]


def _own(name, start, n, p):
    """is the place p of the board the sector itself: "settings N" and "calibration N" are the names of Silma's own"""
    return any(name.startswith(a) and p[2].startswith(b) for a, b in OWN.items()) and p[:2] == (start, n)


def places(root, board, layout='l0'):
    """{name: Place}: of the rows with one name the first that is free on the board (the head of the table has the rule)"""
    if layout not in LAYOUTS:
        raise SystemExit('board_spec: layout %r: one of %s (spec/update/layout.md)' % (layout, ', '.join(LAYOUTS)))
    b = board_flash(root, board)
    path = PLACES % (b.size >> 20)
    if not os.path.exists(os.path.join(root, path)):
        raise SystemExit('board_spec: %s: a flash of %d MB: there is no table %s, so Silma has no places in it yet' % (
            b.path, b.size >> 20, path))
    rows = table(root, path)
    for r in rows:
        s, n = int(r['start'], 0), int(r['size'], 0)
        if r['layout'] not in LAYOUTS + ('both',) or n <= 0 or s % SECTOR or n % SECTOR or s + n > b.size:
            raise SystemExit('board_spec: %s: %s: layout l0, l1b or both, and whole sectors inside the flash' % (path, r['name']))
    rows = [r for r in rows if r['layout'] in (layout, 'both') and r['for'] in ('all', b.chip, 'keys' if b.keys else '-')]
    out = {}
    for name in dict.fromkeys(r['name'] for r in rows):
        why = ''
        for r in (r for r in rows if r['name'] == name):
            s, n = int(r['start'], 0), int(r['size'], 0)
            hits = [p[2] for p in b.places if _overlap((s, n), p) and not _own(name, s, n, p)]
            hits += [x for x, p in out.items() if _overlap((s, n), p)]
            # the image goes round the keys (bank_len); the live slot takes their place after the key move, whole or not at all
            if b.keys and _overlap((s, n), b.keys) and not (name == 'live' and s <= b.keys[0] and sum(b.keys) <= s + n):
                hits.append(KEYS)
            if name == 'image' or not hits:
                out[name] = Place(s, n, r['meaning'])
                break
            why = '%s, 0x%05X, %d KB: %s' % (name, s, n >> 10, ', '.join(hits))
        else:
            raise SystemExit('board_spec: %s: no place is left for %s of %s: it lies over what the board keeps' % (b.path, why, path))
    if b.keys and layout == 'l1b' and not _overlap(out['live'], b.keys):
        raise SystemExit('board_spec: %s: %s lies outside the live slot of %s: the key move does not know it' % (b.path, KEYS, path))
    return out


def flash_map(root, board, layout='l0'):
    own = places(root, board, layout)
    b = board_flash(root, board)
    mine = [(p.start, p.size, 'calib' if name.startswith('calib') else 'settings', 'allow') for name, p in own.items()
            if name.startswith(('settings', 'calib'))]
    keys = [own['keys'][:2]] if 'keys' in own else [b.keys] if b.keys else []
    protect = [(s, n, 'hdcp_key', 'refuse') for s, n in keys] + mine
    taken = {p[:2] for p in mine}
    protect += [(s, n, 'factory_other', 'allow') for s, n, _ in b.places if (s, n) not in taken]
    return {'size': b.size, 'jedec': b.jedec, 'parts': parts_for(root, b.jedec, b.size), 'protect': sorted(protect), 'nokey': b.keys is None}


def table(root, path):
    return _rows(os.path.join(root, path), 'table')[1]


def _numbers(root, path):
    """{name: number} of a table of numbers"""
    out = {}
    for r in table(root, path):
        if r['name'] in out:
            raise SystemExit('board_spec: %s: %s twice' % (path, r['name']))
        out[r['name']] = int(r['value'], 0)
    return out


def key_block(root):
    k = _numbers(root, BLOCK)
    if sorted(k) != ['keys_len', 'ksv_at', 'ksv_len', 'ksv_ones']:
        raise SystemExit('board_spec: %s: the rows are ksv_at, ksv_len, ksv_ones and keys_len' % BLOCK)
    # a KSV has 40 bits, half of them ones; the download port takes 8 bytes a key, at most 40 keys
    if k['ksv_len'] != 5 or k['ksv_ones'] != 20 or k['keys_len'] % 8 or not 0 < k['keys_len'] <= 320:
        raise SystemExit('board_spec: %s: a KSV is 5 bytes with 20 ones, the keys are 8 to 320 bytes, 8 each' % BLOCK)
    if k['ksv_at'] < 0 or k['ksv_at'] + k['ksv_len'] + k['keys_len'] > SECTOR:
        raise SystemExit('board_spec: %s: the block does not lie inside one sector' % BLOCK)
    return k


def part(root, jedec):
    """the part with this ID; several rows with one ID are parts that write alike, or they are refused"""
    rows = [r for r in table(root, PARTS) if r['id'] == jedec]
    if not rows or any((r['page'], r['erase']) != (rows[0]['page'], rows[0]['erase']) for r in rows):
        raise SystemExit('board_spec: %s: %s part with the ID %s' % (PARTS, 'more than one kind of' if rows else 'no', jedec))
    if '20:4K' not in rows[0]['erase'].split() or not rows[0]['page'].isdigit():
        raise SystemExit('board_spec: %s: %s has no erase of 4 KB or no page size' % (PARTS, jedec))
    return rows[0]


def part_size(root, jedec):
    """bytes of the part with this ID; None: not known, or parts of several sizes have it"""
    sizes = {r['size_kb'] for r in table(root, PARTS) if r['id_op'] == '9F' and r['id'] == jedec}
    return int(min(sizes)) * 1024 if len(sizes) == 1 and min(sizes).isdigit() else None


def protect_row(root, jedec):
    """the row of PROTECT for this ID; None = nobody read the data sheet"""
    rows = [r for r in table(root, PROTECT) if r['id'] == jedec]
    if len(rows) > 1 or any(r['map'] not in (*MAPS, '-') or r['sr_write'] not in (*SR_WRITES, '-') for r in rows):
        raise SystemExit('board_spec: %s: %s: one row, with a map and a status write this tool knows' % (PROTECT, jedec))
    return rows[0] if rows else None


def not_written(row):
    """why Silma does not write a part of PROTECT (the end of a sentence), or None"""
    if row['sr_write'] == '-':
        return 'its write protection can only be changed for good, and a cut in that moment could leave it locked'
    if row['map'] == '-':
        return 'its write protection divides the flash in another way'
    if not row['erase_max_ms'].isdigit() or int(row['erase_max_ms']) > ERASE_LIMIT_MS:
        return 'one erase may take it longer than Silma can wait'
    return None


def parts_for(root, jedec, size):
    """FL.PARTS: the IDs of the parts that an image made for the part JEDEC writes as well: the same map, at least as large"""
    own = protect_row(root, jedec)
    if own is None or not_written(own):
        return [jedec]                                          # no image writes it: write_rows() says why
    return sorted(r['id'] for r in table(root, PROTECT)
                  if r['map'] == own['map'] and not not_written(r) and (part_size(root, r['id']) or 0) >= size)


def write_rows(root, jedec):
    """the numbers an image writes this part with: those of its map"""
    own = protect_row(root, jedec)
    why = 'nobody has read its data sheet yet' if own is None else not_written(own)
    if why:
        raise SystemExit('board_spec: %s: no image that saves anything for a flash with the ID %s: %s' % (PROTECT, jedec, why))
    return {r['name']: r for r in table(root, WRITE) if r['map'] == own['map']}


def _ids(root, kind):
    out = {}
    for r in table(root, IDS):
        if r['kind'] not in ('board', 'chip') or not r['id'].isdigit() or not 0 < int(r['id']) < 256:
            raise SystemExit('board_spec: %s: %s: kind board or chip, id 1 to 255' % (IDS, r['name']))
        if r['kind'] == kind:
            if int(r['id']) in out or r['name'] in out.values():
                raise SystemExit('board_spec: %s: %s: a name or a number twice' % (IDS, r['name']))
            out[int(r['id'])] = r['name']
    return out


def update_boards(root):
    return _ids(root, 'board')


def board_loader(root, board):
    """the oldest loader version a board of this kind holds (spec/update/ids.tsv): what a package for it may ask for"""
    row = next((r for r in table(root, IDS) if (r['kind'], r['name']) == ('board', board)), None)
    if row is None or not row['loader'].isdigit() or int(row['loader']) < 1:
        raise SystemExit('board_spec: %s: %s: no loader version' % (IDS, board))
    return int(row['loader'])


def update_layout(root, board):
    """the numbers of the firmware update on this board (spec/update/layout.md, layout l1b)"""
    b = board_flash(root, board)
    own = places(root, board, 'l1b')
    bt = boot(root, b.chip)
    ids = {}
    for kind, name in (('board', board), ('chip', b.chip)):
        ids[kind] = next((n for n, x in _ids(root, kind).items() if x == name), None)
        if ids[kind] is None:
            raise SystemExit('board_spec: %s: no number for the %s %s: an update could not tell it from another one' % (IDS, kind, name))
    out = {'sector': bt['sector_size'], 'page': int(part(root, b.jedec)['page']), 'bank': bt['bank_size'],
           'loader_start': own['loader'].start, 'loader_size': own['loader'].size, 'board_id': ids['board'], 'chip_id': ids['chip'],
           'home_bank': own['live'].start // bt['bank_size'], 'last_bank': (own['live'].start + own['live'].size) // bt['bank_size'] - 1}
    for name in ('live', 'stage_a', 'stage_b', 'log'):
        out[name + '_start'], out[name + '_size'] = own[name][:2]
    if b.keys:
        out['keys_start'], out['old_keys_start'] = own['keys'].start, b.keys[0]
        out.update((k, v) for k, v in key_block(root).items() if k != 'keys_len')
    return out


def flash(root, board):
    b = board_flash(root, board)
    return b.size, b.jedec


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


def frames_shared(root, chip):
    p, rows = _boot_rows(root, chip)
    v = [r['value'] for r in rows if r['key'] == 'frames_shared']
    if v not in ([], ['yes'], ['no']):
        raise SystemExit('board_spec: %s: frames_shared is one row, yes or no' % p)
    return v == ['yes']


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
    parser.add_argument('what', choices=('marker', 'code-limit', 'xram', 'frames', 'protect', 'places'))
    parser.add_argument('name', help='chip (marker, code-limit, xram, frames) or board (protect, places)')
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
    elif a.what == 'frames':
        print('yes' if frames_shared(a.root, a.name) else 'no')
    elif a.what == 'places':
        for name, p in places(a.root, a.name, a.layout).items():
            print('0x%05X\t0x%X\t%s\t%s' % (p.start, p.size, name, p.meaning))
    else:
        for s, n, reason, writer in flash_map(a.root, a.name, a.layout)['protect']:
            print('0x%05X\t0x%X\t%s\t%s' % (s, n, reason, writer))


if __name__ == '__main__':
    cli()
