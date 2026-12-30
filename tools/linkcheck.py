#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""linkcheck.py MAP --main-end ADDR --hicode LO:HI [--bank1 LO:HI] [--bank2 LO:HI] [--bank3 LO:HI] [--bank4 LO:HI]
    [--bank5 LO:HI] [--bank6 LO:HI] [--bank7 LO:HI] [--xram LO:HI]

Link-time layout limit (spec/image.md BM1, B1): every relocatable code area of the linker map (flags REL and CODE:
HOME, CSEG, CONST, GSINIT, GSFINAL, XINIT, ...) except HICODE ends at or below --main-end (0x6EFF: the data of the
panel lie above it, spec/edp/panel_block.md, and sector 0x07000 holds only the boot marker), HICODE lies inside LO..HI (0x8000-0xFDFF), and the code bank 1 area BANK1 (docs/banking.md)
lies inside the --bank1 range (flash addresses 0x18000-0x1FDFF: bank 1, 0x8000-0xFDFF), the OSD data bank area BANK2 inside
the --bank2 range (0x28000-0x2FDFF: bank 2, 0x8000-0xFDFF), the second OSD data bank area BANK3 inside the --bank3
range (0x38000-0x3FDFF: bank 3, 0x8000-0xFDFF), the third OSD data bank area BANK4 inside the --bank4 range
(0x48000-0x4FDFF: bank 4, 0x8000-0xFDFF), the bank 5 area BANK5 inside the --bank5 range (0x58000-0x5EFFF: bank 5,
0x8000-0xEFFF; it ends below the board's HDCP key sector 0x5F000, docs/banking.md "Bank 5") and the M3 bank area BANK6
inside the --bank6 range (0x68000-0x6FDFF: bank 6, 0x8000-0xFDFF). --xram: every XDATA area the linker places lies in
the chip's XRAM window (hexadecimal, the Makefile's XRAM_WINDOW). The Makefile runs it right after the
link and removes the linked image when it fails, so a main area past that is a link error on every variant.
Exit 1 on any area outside its range.
"""
import re, sys


def areas(path):
    """name -> (address, size, flags): the largest entry of each area (the map lists an area once per module)"""
    out = {}
    lines = open(path, errors='replace').read().split('\n')
    for k, ln in enumerate(lines):
        if ln.startswith('Area') and k + 2 < len(lines):
            m = re.match(r'^(\S+)\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+=\s+(\d+)\. bytes \(([^)]*)\)', lines[k + 2])
            if m:
                a, s = int(m.group(2), 16), int(m.group(3), 16)
                if m.group(1) not in out or s > out[m.group(1)][1]:
                    out[m.group(1)] = (a, s, m.group(5).split(','))
    return out


def check(path, main_end, hi_lo, hi_hi, b1_lo=None, b1_hi=None, b2_lo=None, b2_hi=None, b3_lo=None, b3_hi=None, b4_lo=None, b4_hi=None,
          b5_lo=None, b5_hi=None, b6_lo=None, b6_hi=None, b7_lo=None, b7_hi=None):
    errs = []
    banks = {'BANK1': (1, b1_lo, b1_hi), 'BANK2': (2, b2_lo, b2_hi), 'BANK3': (3, b3_lo, b3_hi), 'BANK4': (4, b4_lo, b4_hi),
             'BANK5': (5, b5_lo, b5_hi), 'BANK6': (6, b6_lo, b6_hi), 'BANK7': (7, b7_lo, b7_hi)}
    for name, (a, s, fl) in sorted(areas(path).items()):
        if not s or 'REL' not in fl or 'CODE' not in fl:
            continue
        end = a + s - 1
        if name == 'HICODE':
            if a < hi_lo or end > hi_hi:
                errs.append('area HICODE at 0x%04X-0x%04X lies outside 0x%04X-0x%04X' % (a, end, hi_lo, hi_hi))
        elif name in banks:
            n, lo, hi = banks[name]
            if lo is None or a < lo or end > hi:
                errs.append('area %s at 0x%05X-0x%05X lies outside the bank %d range %s' % (
                    name, a, end, n, 'none (no --bank%d)' % n if lo is None else '0x%05X-0x%05X' % (lo, hi)))
        elif end > main_end:
            errs.append('area %s at 0x%04X-0x%04X ends past the main area limit 0x%04X (the data of the panel come next; '
                        'move code to HICODE: Makefile HICODE_SRCS)' % (name, a, end, main_end))
    return errs


def check_xram(path, lo, hi):
    """every area the linker places in XDATA (REL) ends inside the window lo..hi. The linker says so too, but a banked
    link also gets its 'Insufficient ROM' message, which the Makefile tolerates, and the driver's status is the same"""
    return ['area %s at 0x%04X-0x%04X lies outside the XRAM window 0x%04X-0x%04X' % (name, a, a + s - 1, lo, hi)
            for name, (a, s, fl) in sorted(areas(path).items())
            if s and 'REL' in fl and 'XDATA' in fl and (a < lo or a + s - 1 > hi)]


def main():
    a = sys.argv[1:]
    opt = lambda k: a[a.index(k) + 1]
    lo, hi = (int(x, 0) for x in opt('--hicode').split(':'))
    b1 = [int(x, 0) for x in opt('--bank1').split(':')] if '--bank1' in a else [None, None]
    b2 = [int(x, 0) for x in opt('--bank2').split(':')] if '--bank2' in a else [None, None]
    b3 = [int(x, 0) for x in opt('--bank3').split(':')] if '--bank3' in a else [None, None]
    b4 = [int(x, 0) for x in opt('--bank4').split(':')] if '--bank4' in a else [None, None]
    b5 = [int(x, 0) for x in opt('--bank5').split(':')] if '--bank5' in a else [None, None]
    b6 = [int(x, 0) for x in opt('--bank6').split(':')] if '--bank6' in a else [None, None]
    b7 = [int(x, 0) for x in opt('--bank7').split(':')] if '--bank7' in a else [None, None]
    errs = check(a[0], int(opt('--main-end'), 0), lo, hi, *(b1 + b2 + b3 + b4 + b5 + b6 + b7))
    if '--xram' in a:
        errs += check_xram(a[0], *(int(x, 16) for x in opt('--xram').split(':')))
    for e in errs:
        print('linkcheck: ' + e)
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
