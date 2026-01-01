#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""target_id.py: is the thing at the other end of the cable what this image was made for?

A flash tool asks this before its first write enable. Everything here works on values somebody has read: this file
touches no bus, and it needs nothing but the image's manifest.json, so a flash tool may carry a copy of it.

    expected(root, chip, board, fmap)   -> the manifest's 'target' (tools/pack.py writes it), from spec/flash/target.tsv
    registers(target)                   -> the registers to read, as numbers (page * 0x100 + register)
    judge(target, found)                -> one line per item: {'item', 'state', 'want', 'got', 'why'}
    refusal(lines, reported=())         -> None when every item matches, else the text that names what differs

found = {'jedec': '5E6014', 'regs': {0x0000: 0xD0, ...}, 'key_place': 0x5F000, 'content': 'name of the image there'}.
What is missing or None was not read. state is match, mismatch or unknown; a write needs match everywhere. 'reported' names
items that may be unknown (never different) without stopping the write.

The key place is an address. Nothing here takes, reads or prints what is stored there.

    target_id.py show CHIP BOARD                  the target of an image for that board
    target_id.py judge MANIFEST FOUND.json        exit 0 = every item matches, 3 = refused"""
import argparse
import json
import os
import sys

FORMAT = 1
TABLE = os.path.join('spec', 'flash', 'target.tsv')
COLS = ('kind', 'name', 'reg', 'value', 'unset')
KINDS = ('chip', 'board')
MATCH, MISMATCH, UNKNOWN = 'match', 'mismatch', 'unknown'


def table(root):
    """{(kind, name): [(register, value, unset)]}; ValueError for a table that is not whole"""
    out, head = {}, None
    with open(os.path.join(root, TABLE), encoding='utf-8') as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip('\n')
            if not line or line[0] == '#':
                continue
            cells = line.split('\t')
            if head is None:
                head = cells
                if any(c not in head for c in COLS):
                    raise ValueError('%s: the columns %s are needed' % (TABLE, ', '.join(COLS)))
                continue
            if len(cells) != len(head):
                raise ValueError('%s:%d: %d cells, the header has %d' % (TABLE, n, len(cells), len(head)))
            row = dict(zip(head, cells))
            reg, value, unset = (int(row[c], 16) for c in COLS[2:])
            if row['kind'] not in KINDS or not 0 <= reg <= 0xFFFF or value == unset or max(value, unset) > 0xFF:
                raise ValueError('%s:%d: a bad row' % (TABLE, n))
            rows = out.setdefault((row['kind'], row['name']), [])
            if any(reg == r[0] for r in rows):
                raise ValueError('%s:%d: register 0x%04X twice' % (TABLE, n, reg))
            rows.append((reg, value, unset))
    return out


def expected(root, chip, board, fmap):
    """fmap: board_spec.flash_map() of the board and the layout"""
    rows = table(root)
    keys = [x[0] for x in fmap['protect'] if x[2] == 'hdcp_key']

    def regs(kind, name):
        return [{'reg': '0x%04X' % r, 'value': '%02X' % v, 'unset': '%02X' % u} for r, v, u in rows.get((kind, name), [])]
    return {'format': FORMAT, 'jedec': fmap['jedec'], 'chip': chip, 'chip_regs': regs('chip', chip),
            'board': board, 'board_regs': regs('board', board), 'key_place': '0x%05X' % keys[0] if keys else None}


def registers(target):
    return [int(r['reg'], 16) for k in ('chip_regs', 'board_regs') for r in target[k]]


def _line(item, state, want, got, why=''):
    return {'item': item, 'state': state, 'want': want, 'got': got, 'why': why}


def _regs(item, name, rows, found, unset_why):
    want = ' '.join('%s=%s' % (r['reg'], r['value']) for r in rows)
    if not rows:
        return _line(item, UNKNOWN, name, None, 'the image names no register that tells this %s' % item)
    vals = [found.get(int(r['reg'], 16)) for r in rows]
    got = ' '.join('%s=%s' % (r['reg'], '--' if v is None else '%02X' % v) for r, v in zip(rows, vals))
    want, got = '%s (%s)' % (name, want), got
    if None in vals:
        return _line(item, UNKNOWN, want, got, 'not read')
    if all(v == int(r['value'], 16) for r, v in zip(rows, vals)):
        return _line(item, MATCH, want, got)
    if all(v == int(r['unset'], 16) for r, v in zip(rows, vals)):
        return _line(item, UNKNOWN, want, got, unset_why)
    return _line(item, MISMATCH, want, got)


def judge(target, found):
    if target.get('format') != FORMAT:
        raise ValueError('target format %r: this tool knows %d' % (target.get('format'), FORMAT))
    out = []
    jedec = found.get('jedec')
    if jedec is None or jedec in ('000000', 'FFFFFF'):
        out.append(_line('flash', UNKNOWN, target['jedec'], jedec, 'the flash part gave no ID'))
    else:
        out.append(_line('flash', MATCH if jedec == target['jedec'] else MISMATCH, target['jedec'], jedec))
    regs = found.get('regs') or {}
    out.append(_regs('chip', target['chip'], target['chip_regs'], regs, 'the identity registers have no power'))
    out.append(_regs('board', target['board'], target['board_regs'], regs, 'the pins are as a reset leaves them'))
    if target['key_place'] is not None:
        place = found.get('key_place')
        got = None if place is None else '0x%05X' % place
        out.append(_line('key place', UNKNOWN if place is None else MATCH if got == target['key_place'] else MISMATCH,
                         target['key_place'], got, 'no record of it' if place is None else ''))
    content = found.get('content')
    out.append(_line('content', UNKNOWN if content is None else MATCH, 'a known image', content,
                     'bank 0 is no image this tool knows' if content is None else ''))
    return out


def refusal(lines, reported=()):
    bad = [x for x in lines if x['state'] != MATCH and not (x['state'] == UNKNOWN and x['item'] in reported)]
    if not bad:
        return None
    return '; '.join('%s %s: the image is for %s, found %s%s' % (
        x['item'], 'differs' if x['state'] == MISMATCH else 'unknown', x['want'], x['got'] or 'nothing',
        ' (%s)' % x['why'] if x['why'] else '') for x in bad)


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('what', choices=('show', 'judge'))
    p.add_argument('first')
    p.add_argument('second')
    p.add_argument('--layout', default='l0')
    p.add_argument('--root', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
    a = p.parse_args()
    if a.what == 'show':
        import board_spec
        print(json.dumps(expected(a.root, a.first, a.second, board_spec.flash_map(a.root, a.second, a.layout)), indent=1))
        return 0
    with open(a.first, encoding='utf-8') as f:
        target = json.load(f).get('target')
    if target is None:
        print('REFUSED: the manifest does not say what the image is for')
        return 3
    with open(a.second, encoding='utf-8') as f:
        found = json.load(f)
    found['regs'] = {int(k, 16): int(v, 16) for k, v in (found.get('regs') or {}).items()}
    if isinstance(found.get('key_place'), str):
        found['key_place'] = int(found['key_place'], 16)
    lines = judge(target, found)
    for x in lines:
        print('%-9s %-8s want %s, found %s%s' % (x['item'], x['state'], x['want'], x['got'] or '-',
                                               ' (%s)' % x['why'] if x['why'] else ''))
    why = refusal(lines)
    print('REFUSED: ' + why if why else 'the target is what the image was made for')
    return 3 if why else 0


if __name__ == '__main__':
    sys.exit(main())
