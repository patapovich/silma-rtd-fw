#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""trial_board.py TRIAL_DIR OUT_DIR - a trial image in the files that the writer of a first image takes
(docs/porting-guide.md, "The trial image").

TRIAL_DIR is what tools/pack.py --trial made. The table spec/board/<board>_trial.tsv says which stand-ins may run on the
board, with a reason each; anything else is refused, and so is a board without that table. A skipped gate has to say itself
why the image may run on a board without it (ON_BOARD in its reason, tools/gates/run_gates.sh).
OUT_DIR: first-bank0.bin, first-banks.bin, first-sectors.tsv, manifest.json and edid.hex as tools/first_pack.py makes them,
and the symbols. Only for a chip without a boot marker: sector 0 with the reset vector is the last one of the list.

The list is the same for every trial image: all sectors of the code banks but the free ones of the table. So the next
image, or the board's own firmware, replaces every byte of this one. A free sector keeps what the board's own firmware
has there; a linked byte in it is refused.
"""
import csv
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import board_spec  # noqa: E402
import first_edid  # noqa: E402
import first_pack  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BANK = 0x10000
BLANK = 0xFF                      # an erased flash byte
COLS = ['kind', 'what', 'reason']
KINDS = ('stand-in', 'free')
ON_BOARD = re.compile(r'; on a board: \S')


def stop(text):
    raise SystemExit('trial_board: %s; nothing written' % text)


def table(path):
    """-> {kind: {what}} of a board's trial table"""
    if not os.path.isfile(path):
        stop('no %s: nobody has said what of a trial image may run on this board' % os.path.relpath(path, ROOT))
    got = {k: set() for k in KINDS}
    with open(path, encoding='utf-8') as fh:
        rd = csv.DictReader((ln for ln in fh if not ln.startswith('#')), delimiter='\t')
        if rd.fieldnames != COLS:
            stop('columns %r, expected %r' % (rd.fieldnames, COLS))
        for r in rd:
            if r['kind'] not in KINDS or r['what'] in got[r['kind']] or not all((r[c] or '').strip() for c in COLS):
                stop('bad row %r' % (r['what'],))
            got[r['kind']].add(r['what'])
    return got


def sector_list(img, free, size, banks):
    """the flash addresses in write order: every sector of the code banks but the free ones, sector 0 last"""
    end = banks * BANK
    for a in sorted(free):
        if a % size or not 0 < a < end:
            stop('0x%05X is no sector that can stay free' % a)
        if any(b != BLANK for b in img[a:a + size]):
            stop('the image has bytes in the free sector 0x%05X' % a)
    return [a for a in range(size, end, size) if a not in free] + [0]


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    src, out = argv[1:]
    with open(os.path.join(src, 'trial.json'), encoding='utf-8') as fh:
        info = json.load(fh)
    with open(os.path.join(src, info['emulator']['file']), 'rb') as fh:
        img = fh.read()
    if first_pack.sha(img) != info['emulator']['sha256']:
        stop('the image is not the one of trial.json')
    board, chip = info['board'], info['chip']
    boot = board_spec.boot(ROOT, chip)
    if boot['marker_addr'] is not None:
        stop('%s starts by a boot marker' % chip)
    may = table(os.path.join(ROOT, 'spec', 'board', board + '_trial.tsv'))
    more = sorted(set(info['stand_ins']) - may['stand-in'])
    if more:
        stop('stand-in without a row in the trial table: %s' % ', '.join(more))
    more = sorted(g for g, why in info['gates_skipped'].items() if not ON_BOARD.search(why))
    if more:
        stop('skipped gate that does not say why a board may do without it: %s' % ', '.join(more))
    if img[0] != first_pack.OP_LJMP:
        stop('no jump at the reset vector')
    size, end = boot['sector_size'], first_pack.BANKS * BANK
    if any(b != BLANK for b in img[end:]):
        stop('bytes above the code banks')
    order = sector_list(img, {int(x, 16) for x in may['free']}, size, first_pack.BANKS)
    hits = [h for a in order for h in board_spec.protected_hits(board_spec.flash_map(ROOT, board), a, size)]
    if hits:
        stop('the list has a protected sector')
    noi = os.path.join(src, 'silma.noi')
    held = first_pack.id_in(img, noi)
    if held == 0 or held != int(info['build_id'], 16):
        stop('the image holds build id 0x%08X, trial.json says %s' % (held, info['build_id']))
    if board not in first_edid.FULL:
        stop('no EDID of its own for %s (tools/first_edid.py)' % board)
    edid = first_edid.make(first_edid.base(os.path.join(ROOT, first_edid.BASE)), *first_edid.FULL[board])
    at = first_pack.symbol(noi, '_board_edid')
    if img[at:at + len(edid)] != edid:
        stop('the image does not hold the EDID of %s' % board)
    files = {
        'first-bank0.bin': img[:BANK], 'first-banks.bin': img[BANK:end],
        'first-sectors.tsv': ('# flash_addr\tlength\tsha256 (trial image; nothing else is written)\n'
                              '# in write order: the last sector is the one that lets the image start (tools/trial_board.py)\n' +
                              ''.join('0x%05X\t0x%04X\t%s\n' % (a, size, first_pack.sha(img[a:a + size])) for a in order)).encode(),
        'edid.hex': first_edid.text(edid).encode()}
    man = {
        'name': 'trial-' + info['name'], 'board': board, 'chip': chip, 'build_id': info['build_id'], 'variant': info['variant'],
        'kind': 'trial image (docs/porting-guide.md): the full firmware with stand-ins; picture on the panel, backlight %s, writes only the settings sectors'
                % ('left off (DARK=1)' if info['variant'].get('dark') == '1' else 'ON'),
        'trial': True, 'boot_marker': None,
        'bank0': {'file': 'first-bank0.bin', 'sha256': first_pack.sha(files['first-bank0.bin'])},
        'banks': {'file': 'first-banks.bin', 'sha256': first_pack.sha(files['first-banks.bin']), 'first': '0x%05X' % BANK},
        'sectors': {'file': 'first-sectors.tsv', 'count': len(order), 'size': size, 'last': '0x%05X' % order[-1],
                    'free': sorted(may['free'])},
        'stand_ins': info['stand_ins'], 'gates_skipped': info['gates_skipped']}
    files['manifest.json'] = (json.dumps(man, indent=1) + '\n').encode()
    for extra in sorted(info['extras']) + sorted(info['licences']):
        with open(os.path.join(src, extra), 'rb') as fh:
            files[re.sub(r'^silma\.', 'first.', extra)] = fh.read()
    os.makedirs(out, exist_ok=True)
    for name, data in files.items():
        with open(os.path.join(out, name), 'wb') as fh:
            fh.write(data)
    print('trial_board: %s %s: %d sectors, last 0x%05X, free %s, %d stand-ins' % (
        man['name'], info['build_id'], len(order), order[-1], ' '.join(sorted(may['free'])), len(info['stand_ins'])))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
