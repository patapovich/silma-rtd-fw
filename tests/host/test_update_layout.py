#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: the firmware update layout (tools/board_spec.py update_layout, spec/update/layout.md layout L1b) against
the flash map of the board in layout L1b and the chip's boot layout.

  * the real layout passes tools/fwpkg.layout_errors(): whole sectors, inside the part, no range holds a protected
    row (HDCP key sector 0xBF000, settings sectors), no two ranges overlap, the loader is exactly bank 0, the live
    slot runs from the home bank to the end of the last bank with no gap, the log is two sectors; keys_start is the
    L1b map's key sector, old_keys_start the L0 map's (hw/boards/pcb800869.conf) and a live slot sector,
    ksv_at / ksv_len the KSV of build/board/pcb800869/hdcp_cfg.h in both layouts
  * broken copies are refused: staging B into the settings sectors, the live slot into staging B, a range into
    bank 0, a half sector, an overlap, a range past the part, the log over the key sector, another key place
  * the generated header build/board/pcb800869/upd_layout.h names the same values (gate gen checks that the
    header is fresh; this checks the values the C allow lists use)
  * the largest package of each variant fits the smaller staging slot today (UP.L.SIZE) when a build is at hand
    (SILMA_UPD_BUILD=<build dir>, optional; a LAYOUT=l1b folder as it is, an old link moved up one bank)
  * second_board(): the layout of rtd2556t_97, a board without a key in its flash and with the log behind staging A
    (UP.L.TLOG, UP.L.NOKEY): the same checks, no key row, and the generated header
"""
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_spec  # noqa: E402
import fwpkg  # noqa: E402

fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def header_values(board, lay):
    """the generated header names the layout's values, no more and no fewer"""
    lay = {k: v for k, v in lay.items() if k != 'board_loader'}      # for the packer alone (package.md UP.P.CODER)
    hdr = open(os.path.join(ROOT, 'build', 'board', board, 'upd_layout.h')).read()
    got = {m.group(1).lower(): int(m.group(2), 0) for m in re.finditer(r'#define UPDL_(\w+) (0x[0-9A-Fa-f]+|\d+)UL', hdr)}
    check(got == lay, '%s: upd_layout.h values differ from the layout: %s' % (board, sorted(
        k for k in set(got) | set(lay) if got.get(k) != lay.get(k))))


def second_board():
    board = 'rtd2556t_97'
    fmap = board_spec.flash_map(ROOT, board, fwpkg.MAP_LAYOUT)
    boot = board_spec.boot(ROOT, 'rl6432')
    lay = fwpkg.layout(board)
    first = fwpkg.layout('pcb800869')
    bad = fwpkg.layout_errors(lay, fmap, boot)
    check(not bad, '%s: real layout: %s' % (board, bad))
    check(fmap == board_spec.flash_map(ROOT, board), '%s: one flash map for both layouts' % board)
    check(lay['board_id'] != first['board_id'] and lay['chip_id'] != first['chip_id'], '%s: ids of its own' % board)
    check(all(lay[k] == first[k] for k in ('live_start', 'live_size', 'home_bank', 'last_bank', 'stage_b_start',
                                           'stage_b_size', 'stage_a_start')), '%s: slots where the first board has them' % board)
    top = lay['log_start'] + lay['log_size']
    for name, change in {
            'the log where the first board has it (settings here)': {'log_start': first['log_start']},
            'staging B into the data of the factory firmware': {'stage_b_size': lay['stage_b_size'] + lay['sector']},
            'staging A into the log': {'stage_a_size': lay['stage_a_size'] + lay['sector']},
            'the log past the part': {'log_start': fmap['size'] - lay['sector']},
            'a key row': {'keys_start': top},
            'live slot into staging B': {'live_size': lay['live_size'] + lay['sector']}}.items():
        check(fwpkg.layout_errors({**lay, **change}, fmap, boot), '%s: broken copy passes: %s' % (board, name))
    check(fwpkg.layout_errors({k: v for k, v in first.items() if k != 'ksv_at'},
                              board_spec.flash_map(ROOT, 'pcb800869', fwpkg.MAP_LAYOUT), board_spec.boot(ROOT, 'rl6492')),
          'pcb800869 without a key row passes')
    header_values(board, lay)


def main():
    fmap = board_spec.flash_map(ROOT, 'pcb800869', fwpkg.MAP_LAYOUT)
    fmap_l0 = board_spec.flash_map(ROOT, 'pcb800869')
    boot = board_spec.boot(ROOT, 'rl6492')
    lay = fwpkg.layout()
    bad = fwpkg.layout_errors(lay, fmap, boot, fmap_l0)
    check(not bad, 'real layout: %s' % bad)
    check(fwpkg.MAP_LAYOUT == 'l1b', 'the update layout belongs to flash layout L1b')
    check(fwpkg.layout_errors(lay, fmap_l0, boot), 'the layout passes the L0 map (its live slot holds 0x5F000)')

    broken = {
        'staging B into settings A': {'stage_b_size': lay['stage_b_size'] + lay['sector']},
        'live slot into staging B': {'live_size': lay['live_size'] + lay['sector']},
        'live slot into bank 0': {'live_start': lay['live_start'] - lay['sector'],
                                  'live_size': lay['live_size'] + lay['sector']},
        'live slot short of the last bank': {'live_size': lay['live_size'] - lay['sector']},
        'log over the key sector': {'log_size': lay['log_size'] + lay['sector']},
        'key place not the map\'s': {'keys_start': lay['keys_start'] - lay['sector']},
        'old key place not the L0 map\'s': {'old_keys_start': lay['old_keys_start'] - lay['sector']},
        'old key place outside the live slot': {'old_keys_start': lay['stage_b_start']},
        'KSV past the sector': {'ksv_at': lay['sector'] - 2},
        'half a sector': {'log_size': lay['log_size'] - 0x800},
        'staging A over the log': {'stage_a_start': lay['log_start'] + lay['sector']},
        'staging A over the calibration table': {'stage_a_size': lay['stage_a_size'] + lay['sector']},
        'past the part': {'stage_a_size': fmap['size'] - lay['stage_a_start'] + lay['sector']},
        'log of one sector': {'log_size': lay['sector']},
        'last bank beyond the live slot': {'last_bank': lay['last_bank'] + 1},
    }
    for name, change in broken.items():
        b = dict(lay)
        b.update(change)
        check(fwpkg.layout_errors(b, fmap, boot, fmap_l0), 'broken copy passes: %s' % name)

    header_values('pcb800869', lay)
    second_board()

    # the code area a live bank may hold: 0x8000-0xFDFF in every bank (UP.L1B.MAP: no short bank)
    for bank in range(lay['home_bank'], lay['last_bank'] + 1):
        end = fwpkg.code_end(lay, bank)
        lo = bank * lay['bank']
        check(end == fwpkg.F['code_top'] - 1, 'bank %d code area ends at 0x%04X' % (bank, end))
        check(not board_spec.protected_hits(fmap, lo + fwpkg.F['code_start'], end + 1 - fwpkg.F['code_start']),
              'bank %d code area to 0x%04X holds a protected range' % (bank, end))
    for bank in (0, lay['last_bank'] + 1):
        try:
            fwpkg.code_end(lay, bank)
            check(False, 'code_end of bank %d outside the live slot' % bank)
        except ValueError:
            pass

    # the key guard's KSV place = the HDCP loader's (both layouts: the key block sits at the same sector offset)
    hcfg = open(os.path.join(ROOT, 'build', 'board', 'pcb800869', 'hdcp_cfg.h')).read()
    starts = [int(v, 16) for v in re.findall(r'#define HDCP_KEY_BLOCK_START (0x[0-9A-Fa-f]+)ul', hcfg)]
    ksv_len = re.search(r'#define HDCP_KSV_LEN\s+(\d+)u', hcfg)
    check(sorted(starts) == [lay['old_keys_start'] + lay['ksv_at'], lay['keys_start'] + lay['ksv_at']],
          'hdcp_cfg.h key blocks %s are not ksv_at 0x%X of both key places' % ([hex(x) for x in starts], lay['ksv_at']))
    check(ksv_len and int(ksv_len.group(1)) == lay['ksv_len'], 'hdcp_cfg.h KSV length')
    check(lay['ksv_ones'] * 2 == lay['ksv_len'] * 8, 'a KSV has as many ones as zeros (HDCP 1.4)')

    build = os.environ.get('SILMA_UPD_BUILD')
    if build:
        for variant, d in (('release', 'pcb800869'), ('debug', 'pcb800869-debug'), ('lab', 'pcb800869-debug-lab')):
            for suffix in ('-l1b', ''):
                out = os.path.join(build, d + suffix, 'out')
                if not os.path.isdir(out):
                    continue
                # a LAYOUT=l1b link carries its header; an old link (home bank 0) moves up one bank (UP.L1B.MAP)
                hdr = fwpkg.built_header(out, variant, lay)
                bmap = None if hdr else {k: k + 1 for k in fwpkg.banks_of(out, variant)}
                common, banks = fwpkg.image_from_build(out, variant, lay, bmap)
                p = fwpkg.pack({'board': lay['board_id'], 'chip': lay['chip_id'], 'variant': 0,
                                'version': [0, 0, 0, 0], 'build_id': b'\0\0\0\0'}, common, banks, lay)
                print('test_update_layout: %s%s package %d B (smaller slot %d B)' % (
                    variant, suffix, len(p), min(lay['stage_a_size'], lay['stage_b_size'])))

    print('%s: test_update_layout (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
