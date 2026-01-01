#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""fwpkg.py - the firmware update package of spec/update/package.md: packer, reader, LZSS and deflate coder.

The formats come from spec/update/format.tsv and the board's update layout from tools/board_spec.py update_layout() (the
same numbers lib/upd_fmt.h and build/board/<board>/upd_layout.h are generated from), so this module and the loader can not
disagree about an offset. Byte order: most significant byte first. CRC: CRC-32 of IEEE 802.3 (zlib.crc32).

  pack    an image (the common area once + every bank's code area) into a package
  info    print a package's header and records, check every CRC
  unpack  the bytes the loader's installer writes into the live slot, per bank (the reference of the host tests)

The update layout is the one of flash layout L1b (spec/update/layout.md, D16): the live slot is banks 1-8 whole,
the HDCP key sector at 0xBF000 (spec/flash/places_1mb.tsv, MAP_LAYOUT). A `make LAYOUT=l1b` build carries its
image header at 0x7000 of the home bank (tools/pack.py --layout l1b): `pack` takes board, variant, panel, version, build id
and settings layout from it and refuses a package whose image header differs from it (same image id: the installer
writes the package's header). An old link (home bank 0, no header) packs only with --bank-map (its banks moved into
the live slot: a size and format check only, that package does not run) and the meta options.

usage:
  fwpkg.py pack OUT --banks DIR --variant release
  fwpkg.py pack OUT --banks DIR --variant release --bank-map 0:1,1:2,... [--version 0.4.0.1] [--build-id 3357d3b]
  fwpkg.py info PKG
"""
import argparse
import glob
import os
import re
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_spec  # noqa: E402
import target  # noqa: E402
FORMAT_TSV = os.path.join('spec', 'update', 'format.tsv')
MAP_LAYOUT = 'l1b'      # the board flash map the update layout belongs to (tools/board_spec.flash_map)
KEY_ROWS = ('keys_start', 'old_keys_start', 'ksv_at', 'ksv_len', 'ksv_ones')     # rows of a board with a key in its flash
BANK_FILE = re.compile(r'-bank(\d+)\.bin$')


def consts(path, root=ROOT):
    """{name: int} of a gen_consts table (name, value, unit, source, meaning)"""
    out = {}
    with open(os.path.join(root, path)) as f:
        rows = [ln.rstrip('\n').split('\t') for ln in f if ln.strip() and not ln.startswith('#')]
    head = rows[0]
    if head[:2] != ['name', 'value']:
        raise SystemExit('fwpkg: %s: header %s' % (path, head))
    for r in rows[1:]:
        out[r[0]] = int(r[1], 0)
    return out


F = consts(FORMAT_TSV)


_LAYOUTS = {}


def layout(board=target.board(), root=ROOT):
    """{name: int} of the board's update layout, and board_loader, the oldest loader its boards hold (UP.P.DEFLATE); read once per
    board and tree, a copy"""
    key = (board, root)
    if key not in _LAYOUTS:
        _LAYOUTS[key] = {**board_spec.update_layout(root, board), 'board_loader': board_spec.board_loader(root, board)}
    return dict(_LAYOUTS[key])


def layout_of(board_id, root=ROOT):
    """the update layout of the board that calls itself @board_id (the identity of a board or of a package)"""
    name = board_spec.update_boards(root).get(board_id)
    if name is None:
        raise ValueError('no update layout for board %d' % board_id)
    return layout(name, root)


def ranges(lay):
    """{name: (start, size)} of the update layout's ranges"""
    return {k: (lay[k + '_start'], lay[k + '_size']) for k in ('loader', 'live', 'stage_a', 'stage_b', 'log')}


def layout_errors(lay, fmap, boot, fmap_l0=None):
    """the reasons an update layout breaks the board flash map of layout L1b (`fmap`), the chip's boot layout or, given
    `fmap_l0`, the old key place ([] = fine)"""
    bad = []
    r = ranges(lay)
    sec, bank = boot['sector_size'], boot['bank_size']
    if (lay['sector'], lay['bank']) != (sec, bank):
        bad.append('sector / bank size %#x / %#x, boot layout says %#x / %#x' % (lay['sector'], lay['bank'], sec, bank))
    # a chip without a boot marker has no sector the header has to share with it
    marker = F['hdr_at'] if boot['marker_addr'] is None else boot['marker_addr']
    if (F['code_top'], F['hdr_at']) != (boot['code_limit'], marker):
        bad.append('code top / header address %#x / %#x, boot layout code limit / marker %#x / %#x' % (
            F['code_top'], F['hdr_at'], boot['code_limit'], marker))
    for name, (s, z) in sorted(r.items()):
        if s % sec or z % sec or not z:
            bad.append('%s %#x+%#x is not whole sectors' % (name, s, z))
        if s + z > fmap['size']:
            bad.append('%s ends past the part (%#x)' % (name, fmap['size']))
        for ps, pz, why, _w in fmap['protect']:
            if s < ps + pz and ps < s + z:
                bad.append('%s %#x+%#x holds the protected %s range %#x' % (name, s, z, why, ps))
    names = sorted(r)
    for i, a in enumerate(names):
        for b in names[i + 1:]:
            (s1, z1), (s2, z2) = r[a], r[b]
            if s1 < s2 + z2 and s2 < s1 + z1:
                bad.append('%s and %s overlap' % (a, b))
    if r['loader'] != (boot['boot_bank'] * bank, bank):
        bad.append('the loader is not exactly the boot bank %d' % boot['boot_bank'])
    if r['live'] != (lay['home_bank'] * bank, (lay['last_bank'] + 1 - lay['home_bank']) * bank):
        bad.append('the live slot does not run from bank %d to the end of bank %d' % (lay['home_bank'], lay['last_bank']))
    if r['log'][1] != 2 * sec:
        bad.append('the boot record log is not two sectors')
    keys = [(ps, pz) for ps, pz, why, _w in fmap['protect'] if why == 'hdcp_key']
    if fmap['nokey']:
        bad += ['%s of a board without a key in its flash' % k for k in KEY_ROWS if k in lay]
        return bad
    if any(k not in lay for k in KEY_ROWS):
        return bad + ['no %s: the board keeps a key in its flash' % k for k in KEY_ROWS if k not in lay]
    if keys != [(lay['keys_start'], sec)]:
        bad.append('keys_start %#x is not the one key sector of the map (%s)' % (
            lay['keys_start'], ', '.join('%#x+%#x' % k for k in keys) or 'none'))
    old = (lay['old_keys_start'], sec)
    if not r['live'][0] <= old[0] < old[0] + sec <= r['live'][0] + r['live'][1]:
        bad.append('the old key place %#x is not a live slot sector' % old[0])
    if fmap_l0 is not None and [(ps, pz) for ps, pz, why, _w in fmap_l0['protect'] if why == 'hdcp_key'] != [old]:
        bad.append('old_keys_start %#x is not the key sector of the layout L0 map' % old[0])
    if lay['ksv_at'] + lay['ksv_len'] > sec:
        bad.append('the KSV at %#x does not fit a sector' % lay['ksv_at'])
    return bad


def crc32(data, c=0):
    return zlib.crc32(data, c) & 0xFFFFFFFF


def be(v, n):
    return v.to_bytes(n, 'big')


def ube(b, off, n):
    return int.from_bytes(b[off:off + n], 'big')


# ------------------------------------------------------------------ LZSS (package.md UP.P.LZSS)
# A flag byte heads every 8 items, least significant bit first: 1 = a literal byte follows, 0 = a match of two
# bytes: (distance - 1) >> 4, then ((distance - 1) & 0x0F) << 4 | (length - LZ_MIN). The decoder stops after the
# record's raw length; unused flag bits of the last group are 0.

def lzss_encode(data, chain=64):
    win, lo, hi = F['lz_window'], F['lz_min'], F['lz_max']
    out = bytearray()
    heads = {}
    i, n = 0, len(data)
    flag_at, bit = -1, 8

    def item(literal):
        nonlocal flag_at, bit
        if bit == 8:
            flag_at, bit = len(out), 0
            out.append(0)
        if literal:
            out[flag_at] |= 1 << bit
        bit += 1

    def remember(p):
        if p + lo <= n:
            heads.setdefault(bytes(data[p:p + lo]), []).append(p)

    while i < n:
        best, dist = 0, 0
        for p in reversed(heads.get(bytes(data[i:i + lo]), [])[-chain:]):
            if i - p > win:
                break
            m = 0
            while m < hi and i + m < n and data[p + m] == data[i + m]:
                m += 1
            if m > best:
                best, dist = m, i - p
                if m == hi:
                    break
        if best >= lo:
            item(False)
            d = dist - 1
            out += bytes([d >> 4, ((d & 0x0F) << 4) | (best - lo)])
            for k in range(best):
                remember(i + k)
            i += best
        else:
            item(True)
            out.append(data[i])
            remember(i)
            i += 1
    return bytes(out)


def lzss_decode(data, raw):
    lo = F['lz_min']
    out = bytearray()
    i, flags, bit = 0, 0, 8
    while len(out) < raw:
        if bit == 8:
            flags, bit, i = data[i], 0, i + 1
        if flags >> bit & 1:
            out.append(data[i])
            i += 1
        else:
            d = ((data[i] << 4) | (data[i + 1] >> 4)) + 1
            m = (data[i + 1] & 0x0F) + lo
            i += 2
            if d > len(out):
                raise ValueError('LZSS distance %d before the record start at %d' % (d, len(out)))
            for _ in range(m):
                out.append(out[-d])
        bit += 1
    if len(out) != raw:
        raise ValueError('LZSS: a match runs past the raw length (%d > %d)' % (len(out), raw))
    return bytes(out), i


# ------------------------------------------------------------------ deflate (package.md UP.P.DEFLATE)
# A raw stream of RFC 1951, no zlib header or checksum around it. The distance may reach the format's whole 32 KB: the loader
# reads what it has written before from the flash.

def deflate_encode(data):
    """the shortest of a few settings of the encoder"""
    out = []
    for mem in (8, 9):
        for strategy in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_FILTERED):
            c = zlib.compressobj(9, zlib.DEFLATED, -zlib.MAX_WBITS, mem, strategy)
            out.append(c.compress(bytes(data)) + c.flush())
    return min(out, key=len)


def deflate_decode(data, raw):
    """(the bytes, how many of @data the stream took), ValueError on any fault"""
    d = zlib.decompressobj(-zlib.MAX_WBITS)
    try:
        out = d.decompress(bytes(data), raw + 1)
    except zlib.error as e:
        raise ValueError('deflate: %s' % e)
    if len(out) != raw or not d.eof:
        raise ValueError('deflate: the stream does not end with the raw length %d' % raw)
    return out, len(data) - len(d.unused_data)


CODERS = {'lzss': ('method_lzss', lzss_encode), 'deflate': ('method_deflate', deflate_encode)}


def coder_of(lay):
    """the coder of the packages of this board: deflate when every board of the kind has a loader that knows it"""
    return 'deflate' if lay['board_loader'] >= F['loader_deflate'] else 'lzss'


# ------------------------------------------------------------------ image header
def code_end(lay, bank):
    """last bank address (0xXXFF) a code area of bank `bank` may use: 0xFDFF, or lower where the live slot ends
    inside the bank (none in layout L1b: every bank is whole)"""
    top = F['code_top'] - 1
    lo = bank * lay['bank']
    s, z = lay['live_start'], lay['live_size']
    if s <= lo < s + z:
        return min(top, s + z - 1 - lo)
    raise ValueError('bank %d is not in the live slot' % bank)


def variant_byte(variant, panel):
    """the variant byte of a header: the number of the panel (spec/panel/panels.tsv) above the variant of the build"""
    if not 0 <= variant < 1 << F['ih_panel_shift'] or not 0 <= panel < 1 << (8 - F['ih_panel_shift']):
        raise ValueError('variant %d or panel %d does not fit the header' % (variant, panel))
    return panel << F['ih_panel_shift'] | variant


def split_variant(byte):
    """{'variant', 'panel'} of the variant byte of a header or of a board's identity"""
    return {'variant': byte & ((1 << F['ih_panel_shift']) - 1), 'panel': byte >> F['ih_panel_shift']}


def header_size(n):
    return F['ih_off_rows'] + F['row_size'] * n + F['crc_size']


def split_bank(b):
    """(bank, code bytes, first address) of an entry (bank, code) or (bank, code, first address) of a list of banks:
    the code area begins at 0x8000 when no address is given (UP.P.LOW)"""
    bank, code, start = b if len(b) == 3 else (*b, F['code_start'])
    if start not in (F['code_start'], F['code_low']):
        raise ValueError('bank %d code area from 0x%04X' % (bank, start))
    return bank, code, start


def code_from(b):
    """first address of the code area of a whole bank file (64 KB, not the home bank): 0x7000 when that sector holds
    anything, else 0x8000 (UP.P.LOW)"""
    return F['code_low'] if strip_ff(b[F['code_low']:F['code_start']]) else F['code_start']


def image_header(meta, common, banks):
    """banks: [(bank, code bytes from 0x8000 up to the code end)], home bank first; split_bank()"""
    n = len(banks)
    if not 1 <= n <= F['max_banks']:
        raise ValueError('%d banks (1..%d)' % (n, F['max_banks']))
    if len(common) != F['common_size']:
        raise ValueError('common area %d bytes' % len(common))
    h = bytearray([F['ih_magic0'], F['ih_magic1'], F['ih_magic2'], F['ih_magic3'], F['ih_format'],
                   meta['board'], meta['chip'], variant_byte(meta['variant'], meta.get('panel', 0))])
    h += bytes(meta['version']) + bytes(meta['build_id'])
    h += bytes([banks[0][0], n]) + be(meta.get('settings', 0), 2) + be(crc32(common), 4)
    for k, (bank, code, start) in enumerate(split_bank(b) for b in banks):
        end = start + len(code) - 1
        if end & 0xFF != 0xFF:
            raise ValueError('bank %d code area ends at 0x%04X, not at 0xXXFF' % (bank, end))
        if start != F['code_start'] and not k:
            raise ValueError('home bank %d code area from 0x%04X, the place of the header' % (bank, start))
        h += bytes([bank, end >> 8, 0xFF if start == F['code_start'] else start >> 8, 0xFF]) + be(crc32(code), 4)
    h += be(crc32(bytes(h)), 4)
    assert len(h) == header_size(n)
    return bytes(h)


def parse_header(h, off=0):
    """dict of an image header at h[off:], ValueError on any fault"""
    if bytes(h[off:off + 4]) != bytes([F['ih_magic0'], F['ih_magic1'], F['ih_magic2'], F['ih_magic3']]):
        raise ValueError('image header magic')
    if h[off + F['ih_off_format']] != F['ih_format']:
        raise ValueError('image header format %d' % h[off + F['ih_off_format']])
    n = h[off + F['ih_off_nbanks']]
    if not 1 <= n <= F['max_banks']:
        raise ValueError('image header: %d banks' % n)
    size = header_size(n)
    body = bytes(h[off:off + size - F['crc_size']])
    if crc32(body) != ube(h, off + size - F['crc_size'], 4):
        raise ValueError('image header CRC')
    rows = []
    for k in range(n):
        r = off + F['ih_off_rows'] + k * F['row_size']
        s = h[r + F['row_off_start']]
        start = F['code_start'] if s == 0xFF else s << 8
        if start != F['code_start'] and (start != F['code_low'] or not k):
            raise ValueError('image header: bank row %d begins at 0x%04X' % (k, start))
        rows.append({'bank': h[r + F['row_off_bank']], 'start': start, 'end': (h[r + F['row_off_end']] << 8) | 0xFF,
                     'crc': ube(h, r + F['row_off_crc'], 4)})
    return {'board': h[off + F['ih_off_board']], 'chip': h[off + F['ih_off_chip']],
            **split_variant(h[off + F['ih_off_variant']]), 'version': tuple(h[off + 8:off + 12]),
            'build_id': bytes(h[off + 12:off + 16]), 'home': h[off + F['ih_off_home']], 'n': n,
            'settings': ube(h, off + F['ih_off_settings'], 2), 'common_crc': ube(h, off + F['ih_off_common_crc'], 4),
            'rows': rows, 'size': size, 'id': ube(h, off + size - F['crc_size'], 4)}


# ------------------------------------------------------------------ package
def strip_ff(b):
    return bytes(b).rstrip(b'\xff')


def record(bank, addr, raw, coder='lzss'):
    """@coder: a name of CODERS, or 'stored'"""
    raw = strip_ff(raw)
    data, method = raw, F['method_stored']
    if coder != 'stored':
        name, encode = CODERS[coder]
        coded = encode(raw)
        if len(coded) < len(raw):
            data, method = coded, F[name]
    if len(raw) > 0xFFFF or len(data) > 0xFFFF:
        raise ValueError('record of bank %d too long' % bank)
    return bytes([bank]) + be(addr, 2) + be(len(raw), 2) + be(len(data), 2) + bytes([method]) + data


def pack(meta, common, banks, lay, flags=0, min_loader=1, coder=None):
    """common: 0x7000 bytes; banks: [(bank, code bytes 0x8000..code_end)] home first; split_bank(). The package bytes;
    @min_loader or the lowest loader that installs these code areas (UP.P.LOW) and records (UP.P.DEFLATE), whichever is higher;
    @coder of the records, None: the board's"""
    banks = [split_bank(b) for b in banks]
    if any(start != F['code_start'] for _, _, start in banks):
        min_loader = max(min_loader, F['loader_low'])
    for bank, code, start in banks:
        if not lay['home_bank'] <= bank <= lay['last_bank']:
            raise ValueError('bank %d outside the live slot %d-%d' % (bank, lay['home_bank'], lay['last_bank']))
        if start + len(code) - 1 > code_end(lay, bank):
            raise ValueError('bank %d code area reaches 0x%04X (end 0x%04X)' % (
                bank, start + len(code) - 1, code_end(lay, bank)))
    if banks[0][0] != lay['home_bank']:
        raise ValueError('first bank %d is not the home bank %d' % (banks[0][0], lay['home_bank']))
    hdr = image_header(meta, common, banks)
    coder = coder or coder_of(lay)
    recs = [record(banks[0][0], 0, common, coder)] + [record(b, s, c, coder) for b, c, s in banks]
    if any(r[F['rec_off_method']] == F['method_deflate'] for r in recs):
        min_loader = max(min_loader, F['loader_deflate'])
    body = b''.join(recs)
    total = F['pk_off_image'] + len(hdr) + len(body) + F['crc_size']
    head = bytes([F['pk_magic0'], F['pk_magic1'], F['pk_magic2'], F['pk_magic3'], F['pk_format'], flags,
                  min_loader, len(recs)]) + be(total, 4)
    p = head + hdr + body
    p += be(crc32(p), 4)
    smallest = min(lay['stage_a_size'], lay['stage_b_size'])
    if len(p) > smallest:
        raise ValueError('package %d bytes > smallest staging slot %d (UP.L.SIZE)' % (len(p), smallest))
    return p


def parse(p, lay=None):
    """dict of a package (header, image header, records with data offsets), ValueError on any fault"""
    if len(p) < F['pk_off_image'] + F['crc_size']:
        raise ValueError('package too short')
    if bytes(p[:4]) != bytes([F['pk_magic0'], F['pk_magic1'], F['pk_magic2'], F['pk_magic3']]):
        raise ValueError('package magic')
    if p[F['pk_off_format']] != F['pk_format']:
        raise ValueError('package format %d' % p[F['pk_off_format']])
    total = ube(p, F['pk_off_len'], 4)
    if total > len(p) or total < F['pk_off_image'] + F['crc_size']:
        raise ValueError('package length %d (%d bytes there)' % (total, len(p)))
    if crc32(bytes(p[:total - 4])) != ube(p, total - 4, 4):
        raise ValueError('package CRC')
    img = parse_header(p, F['pk_off_image'])
    nrec = p[F['pk_off_nrec']]
    if nrec != img['n'] + 1:
        raise ValueError('package: %d records for %d banks' % (nrec, img['n']))
    at = F['pk_off_image'] + img['size']
    recs = []
    for k in range(nrec):
        if at + F['rec_hdr_size'] > total - 4:
            raise ValueError('record %d past the end' % k)
        r = {'bank': p[at], 'addr': ube(p, at + 1, 2), 'raw': ube(p, at + 3, 2), 'stored': ube(p, at + 5, 2),
             'method': p[at + 7], 'data': at + F['rec_hdr_size']}
        at = r['data'] + r['stored']
        if at > total - 4:
            raise ValueError('record %d data past the end' % k)
        want = (img['home'], 0) if k == 0 else (img['rows'][k - 1]['bank'], img['rows'][k - 1]['start'])
        if (r['bank'], r['addr']) != want:
            raise ValueError('record %d goes to bank %d 0x%04X, not %d 0x%04X' % (k, r['bank'], r['addr'], *want))
        limit = F['common_size'] if k == 0 else img['rows'][k - 1]['end'] + 1 - img['rows'][k - 1]['start']
        if r['raw'] > limit:
            raise ValueError('record %d writes %d bytes (room %d)' % (k, r['raw'], limit))
        if r['method'] not in (F['method_stored'], F['method_lzss'], F['method_deflate']):
            raise ValueError('record %d method %d' % (k, r['method']))
        recs.append(r)
    if at != total - 4:
        raise ValueError('package: %d bytes after the last record' % (total - 4 - at))
    if lay is not None:
        if img['home'] != lay['home_bank']:
            raise ValueError('home bank %d' % img['home'])
        for row in img['rows']:
            if not lay['home_bank'] <= row['bank'] <= lay['last_bank'] or row['end'] > code_end(lay, row['bank']):
                raise ValueError('bank row %d end 0x%04X outside the live slot' % (row['bank'], row['end']))
    return {'flags': p[F['pk_off_flags']], 'min_loader': p[F['pk_off_loader']], 'total': total, 'image': img,
            'records': recs, 'crc': ube(p, total - 4, 4)}


def record_bytes(p, r):
    d = bytes(p[r['data']:r['data'] + r['stored']])
    if r['method'] == F['method_stored']:
        if len(d) != r['raw']:
            raise ValueError('stored record %d != %d bytes' % (len(d), r['raw']))
        return d
    out, used = (deflate_decode if r['method'] == F['method_deflate'] else lzss_decode)(d, r['raw'])
    if used != len(d):
        raise ValueError('record: %d of %d stored bytes used' % (used, len(d)))
    return out


def unpack(p, lay):
    """{bank: 64 KB bytes} the installer leaves in the live slot (bytes of the bank outside the image = 0xFF)"""
    info = parse(p, lay)
    img = info['image']
    common = record_bytes(p, info['records'][0]).ljust(F['common_size'], b'\xff')
    if crc32(common) != img['common_crc']:
        raise ValueError('common area CRC')
    out = {}
    for k, row in enumerate(img['rows']):
        code = record_bytes(p, info['records'][k + 1]).ljust(row['end'] + 1 - row['start'], b'\xff')
        if crc32(code) != row['crc']:
            raise ValueError('bank %d code CRC' % row['bank'])
        b = bytearray(b'\xff' * lay['bank'])
        b[0:F['common_size']] = common
        b[row['start']:row['end'] + 1] = code
        if row['bank'] == img['home']:
            hs = F['pk_off_image']
            b[F['hdr_at']:F['hdr_at'] + img['size']] = p[hs:hs + img['size']]
        out[row['bank']] = bytes(b)
    return out


# ------------------------------------------------------------------ builds
def banks_of(d, variant):
    """{bank: bytes} of silma-<board>[-variant]-bankN.bin in a build out/ directory"""
    out = {}
    for f in sorted(glob.glob(os.path.join(d, '*-bank*.bin'))):
        m = BANK_FILE.search(f)
        name = os.path.basename(f)
        if m and ('-debug' not in name and name.count('-dp') >= variant.count('-dp') if variant.startswith('release')
                  else '-debug-dp' in name if variant == 'dp' else '-' + variant in name):
            out[int(m.group(1))] = open(f, 'rb').read()
    if not out:
        raise SystemExit('fwpkg: no bank files of %s in %s' % (variant, d))
    return out


def built_header(d, variant, lay):
    """the image header a `make LAYOUT=l1b` build carries at hdr_at of its home bank file (parse_header dict plus
    'bytes'), or None (an old link)"""
    raw = banks_of(d, variant)
    home = raw.get(lay['home_bank'], b'')
    magic = bytes([F['ih_magic0'], F['ih_magic1'], F['ih_magic2'], F['ih_magic3']])
    if home[F['hdr_at']:F['hdr_at'] + 4] != magic:
        return None
    h = parse_header(home, F['hdr_at'])
    h['bytes'] = bytes(home[F['hdr_at']:F['hdr_at'] + h['size']])
    return h


def image_from_build(d, variant, lay, bank_moves=None):
    """(common, [(bank, code, first address)]) of a build, home bank first; bank_moves {built bank: live bank} moves the banks of an
    old link (a format and size check only: such a package does not run)"""
    raw = banks_of(d, variant)
    magic = bytes([F['ih_magic0'], F['ih_magic1'], F['ih_magic2'], F['ih_magic3']])
    if bank_moves is None and 0 in raw and raw.get(lay['home_bank'], b'')[F['hdr_at']:F['hdr_at'] + 4] == magic:
        del raw[0]          # tools/pack.py --layout l1b --loader: bank 0 is the loader, not a bank of the image
    common = raw[min(raw)][:F['common_size']]
    bank_moves = bank_moves or {k: k for k in raw}
    if sorted(bank_moves) != sorted(raw):
        raise SystemExit('fwpkg: bank map %s does not name the built banks %s' % (sorted(bank_moves), sorted(raw)))
    banks = []
    for k in sorted(raw, key=lambda k: (k != min(raw), bank_moves[k])):
        b = raw[k]
        if b[:F['common_size']] != common:
            raise SystemExit('fwpkg: bank %d common area differs from bank %d' % (k, min(raw)))
        bank = bank_moves[k]
        end = code_end(lay, bank)
        start = code_from(b) if banks else F['code_start']      # the home bank, the first, has the header there
        code = b[start:end + 1].ljust(end + 1 - start, b'\xff')
        if strip_ff(b[end + 1:]):
            raise SystemExit('fwpkg: built bank %d holds code past 0x%04X of live bank %d' % (k, end, bank))
        banks.append((bank, code, start))
    return common, banks


VARIANTS = {'release': 'variant_release', 'debug': 'variant_debug', 'lab': 'variant_lab', 'dp': 'variant_dp',
            'release-dp': 'variant_release_dp'}


def main():
    ap = argparse.ArgumentParser(epilog='The whole text: the head of %s.' % os.path.relpath(__file__))
    sub = ap.add_subparsers(dest='cmd', required=True)
    a1 = sub.add_parser('pack')
    a1.add_argument('out')
    a1.add_argument('--banks', required=True, help='build out/ directory with the bank files')
    a1.add_argument('--variant', default='release', choices=sorted(VARIANTS))
    a1.add_argument('--board', default=target.board())
    a1.add_argument('--version', help='A.B.C.D (default: the built header\'s, else 0.0.0.0)')
    a1.add_argument('--build-id', help='hex, the first 4 bytes of the git commit (default: the built header\'s)')
    a1.add_argument('--settings', type=int, help='settings layout (default: the built header\'s, else 0)')
    a1.add_argument('--bank-map', dest='bank_moves', default='', help='built:live,... e.g. 0:1,1:2,2:3,3:4,4:6,5:5 (old link)')
    a1.add_argument('--downgrade', action='store_true')
    a2 = sub.add_parser('info')
    a2.add_argument('pkg')
    a2.add_argument('--board', default=target.board())
    a = ap.parse_args()
    if a.cmd == 'pack':
        lay = layout(a.board)
        bmap = {int(x.split(':')[0]): int(x.split(':')[1]) for x in a.bank_moves.split(',')} if a.bank_moves else None
        common, banks = image_from_build(a.banks, a.variant, lay, bmap)
        meta = {'board': lay['board_id'], 'chip': lay['chip_id'], 'variant': F[VARIANTS[a.variant]],
                'version': [int(x) for x in (a.version or '0.0.0.0').split('.')],
                'build_id': bytes.fromhex((a.build_id or '')[:8].ljust(8, '0')), 'settings': a.settings or 0}
        built = None if bmap else built_header(a.banks, a.variant, lay)
        if built:
            given = {k: meta[k] for k, v in (('version', a.version), ('build_id', a.build_id),
                                              ('settings', a.settings)) if v is not None}
            meta.update({k: built[k] for k in ('board', 'chip', 'variant', 'panel', 'build_id', 'settings')})
            meta['version'] = list(built['version'])
            for k, v in sorted(given.items()):
                if v != meta[k]:
                    raise SystemExit('fwpkg: --%s %s differs from the built image header (%s)' % (
                        k.replace('_', '-'), v, meta[k]))
            if built['variant'] != F[VARIANTS[a.variant]]:
                raise SystemExit('fwpkg: the built header names variant %d, --variant %s is %d' % (
                    built['variant'], a.variant, F[VARIANTS[a.variant]]))
        p = pack(meta, common, banks, lay, F['pk_flag_downgrade'] if a.downgrade else 0)
        if built and p[F['pk_off_image']:F['pk_off_image'] + built['size']] != built['bytes']:
            raise SystemExit('fwpkg: the package image header differs from the built one (image id %08X vs %08X)' % (
                parse(p)['image']['id'], built['id']))
        with open(a.out, 'wb') as f:
            f.write(p)
        unique = len(strip_ff(common)) + sum(len(strip_ff(c)) for _b, c, _s in banks)
        print('fwpkg: %s: %d banks, %d unique bytes -> %d package bytes (%.1f KB)' % (
            a.out, len(banks), unique, len(p), len(p) / 1024))
        return
    lay = layout(a.board)
    p = open(a.pkg, 'rb').read()
    info = parse(p, lay)
    img = info['image']
    print('package %d bytes, CRC %08X, flags %02X, loader >= %d' % (info['total'], info['crc'], info['flags'],
                                                                     info['min_loader']))
    print('image id %08X board %d chip %d variant %d panel %d version %s build %s home %d settings %d' % (
        img['id'], img['board'], img['chip'], img['variant'], img['panel'], '.'.join(map(str, img['version'])),
        img['build_id'].hex(), img['home'], img['settings']))
    for k, r in enumerate(info['records']):
        print('  record %d: bank %d 0x%04X raw %d stored %d method %d' % (k, r['bank'], r['addr'], r['raw'],
                                                                          r['stored'], r['method']))
    unpack(p, lay)
    print('every CRC checked')


if __name__ == '__main__':
    main()
