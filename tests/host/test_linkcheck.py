#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/linkcheck.py (B1, spec/image.md BM1): on made-up linker maps, a main area ending at 0x6FFF and
HICODE at 0x8000 pass; CSEG or CONST past 0x6FFF, and HICODE outside 0x8000-0xFDFF, fail; absolute areas (the boot
marker reserve) are not main-area code."""
import os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LC = os.path.join(ROOT, 'tools', 'linkcheck.py')
fails = 0


def area(name, a, s, fl):
    return ('Area                                    Addr        Size        Decimal Bytes (Attributes)\n'
            '--------------------------------        ----        ----        ------- ----- ------------\n'
            '%-32s    %08X    %08X =  %10d. bytes (%s)\n\n' % (name, a, s, s, fl))


def run(d, areas, extra=()):
    p = os.path.join(d, 'm.map')
    open(p, 'w').write(''.join(area(*x) for x in areas))
    return subprocess.run([sys.executable, LC, p, '--main-end', '0x6FFF', '--hicode', '0x8000:0xFDFF',
                           '--bank1', '0x18000:0x1FDFF', '--bank2', '0x28000:0x2FDFF', '--bank3', '0x38000:0x3FDFF',
                           '--bank4', '0x48000:0x4FDFF', '--bank5', '0x58000:0x5EFFF', '--bank6', '0x68000:0x6FDFF']
                          + list(extra), capture_output=True, text=True)


CASES = [
    ('main area to 0x6FFF and HICODE', 0, [('HOME', 0x80, 0xDC, 'REL,CON,CODE'), ('CSEG', 0x15C, 0x6E00, 'REL,CON,CODE'),
                                          ('CONST', 0x6F5C, 0xA4, 'REL,CON,CODE'), ('HICODE', 0x8000, 0x699, 'REL,CON,CODE'),
                                          ('BOOTMARK0', 0x7000, 2, 'ABS,CON,CODE'), ('XSEG', 0xE800, 0x249, 'REL,CON,XDATA')]),
    ('CONST past 0x6FFF', 1, [('CSEG', 0x15C, 0x6E00, 'REL,CON,CODE'), ('CONST', 0x6F5C, 0xA5, 'REL,CON,CODE')]),
    ('CSEG at 0x7100', 1, [('CSEG', 0x7100, 0x10, 'REL,CON,CODE')]),
    ('HICODE below 0x8000', 1, [('HICODE', 0x7F00, 0x10, 'REL,CON,CODE')]),
    ('HICODE past 0xFDFF', 1, [('HICODE', 0xFD00, 0x200, 'REL,CON,CODE')]),
    ('BANK1 in bank 1', 0, [('BANK1', 0x18000, 0x7E00, 'REL,CON,CODE')]),
    ('BANK1 in bank 0', 1, [('BANK1', 0x8000, 0x10, 'REL,CON,CODE')]),
    ('BANK1 past 0x1FDFF', 1, [('BANK1', 0x1FD00, 0x101, 'REL,CON,CODE')]),
    ('BANK2 in bank 2', 0, [('BANK2', 0x28000, 0x7E00, 'REL,CON,CODE')]),
    ('BANK2 in bank 1', 1, [('BANK2', 0x18000, 0x10, 'REL,CON,CODE')]),
    ('BANK2 past 0x2FDFF', 1, [('BANK2', 0x2FD00, 0x101, 'REL,CON,CODE')]),
    ('BANK3 in bank 3', 0, [('BANK3', 0x38000, 0x7E00, 'REL,CON,CODE')]),
    ('BANK3 in bank 2', 1, [('BANK3', 0x28000, 0x10, 'REL,CON,CODE')]),
    ('BANK3 past 0x3FDFF', 1, [('BANK3', 0x3FD00, 0x101, 'REL,CON,CODE')]),
    ('BANK4 in bank 4', 0, [('BANK4', 0x48000, 0x7E00, 'REL,CON,CODE')]),
    ('BANK4 in bank 3', 1, [('BANK4', 0x38000, 0x10, 'REL,CON,CODE')]),
    ('BANK4 past 0x4FDFF', 1, [('BANK4', 0x4FD00, 0x101, 'REL,CON,CODE')]),
    # bank 5 ends at 0x5EFFF: its last sector 0x5F000 holds the board's HDCP key data (docs/banking.md "Bank 5")
    ('BANK5 in bank 5', 0, [('BANK5', 0x58000, 0x7000, 'REL,CON,CODE')]),
    ('BANK5 in bank 4', 1, [('BANK5', 0x48000, 0x10, 'REL,CON,CODE')]),
    ('BANK5 into the HDCP sector 0x5F000', 1, [('BANK5', 0x58000, 0x7001, 'REL,CON,CODE')]),
    ('BANK6 in bank 6', 0, [('BANK6', 0x68000, 0x7E00, 'REL,CON,CODE')]),
    ('BANK6 in bank 5', 1, [('BANK6', 0x58000, 0x10, 'REL,CON,CODE')]),
    ('BANK6 past 0x6FDFF', 1, [('BANK6', 0x6FD00, 0x101, 'REL,CON,CODE')]),
    # code bank 7 (docs/banking.md "Bank 7"): flash bank 7, in layout L1b flash bank 8; no --bank7 = no such bank
    ('BANK7 without --bank7', 1, [('BANK7', 0x88000, 0x10, 'REL,CON,CODE')]),
    ('BANK7 in bank 7', 0, [('BANK7', 0x78000, 0x7E00, 'REL,CON,CODE')], ('--bank7', '0x78000:0x7FDFF')),
    ('BANK7 past 0x7FDFF', 1, [('BANK7', 0x7FD00, 0x101, 'REL,CON,CODE')], ('--bank7', '0x78000:0x7FDFF')),
    ('BANK7 in flash bank 8', 0, [('BANK7', 0x88000, 0x7E00, 'REL,CON,CODE')], ('--bank7', '0x88000:0x8FDFF')),
    ('BANK7 past 0x8FDFF', 1, [('BANK7', 0x8FD00, 0x101, 'REL,CON,CODE')], ('--bank7', '0x88000:0x8FDFF')),
    ('BANK7 in flash bank 7', 1, [('BANK7', 0x78000, 0x10, 'REL,CON,CODE')], ('--bank7', '0x88000:0x8FDFF')),
    # the chip's XRAM window (the RL6432's, without 0x in the Makefile's variable or with it)
    ('XSEG to the end of the window', 0, [('XSEG', 0xE800, 0xF00, 'REL,CON,XDATA')], ('--xram', 'E800:F6FF')),
    ('XSEG past the window', 1, [('XSEG', 0xE800, 0xF01, 'REL,CON,XDATA')], ('--xram', '0xE800:0xF6FF')),
    ('the shared frames past the window', 1, [('XSEG', 0xE800, 0xEC0, 'REL,CON,XDATA'), ('XFRAME', 0xF6C0, 0x41, 'REL,OVR,XDATA')],
     ('--xram', '0xE800:0xF6FF')),
    ('PSEG below the window', 1, [('PSEG', 0xE700, 0x20, 'REL,CON,PAG,XDATA')], ('--xram', '0xE800:0xF6FF')),
    ('an absolute XDATA area', 0, [('XABS', 0xD700, 0x20, 'ABS,CON,XDATA')], ('--xram', '0xE800:0xF6FF')),
]
with tempfile.TemporaryDirectory() as d:
    for what, want, areas, *extra in CASES:
        r = run(d, areas, *extra)
        if (r.returncode != 0) != bool(want):
            fails += 1
            print('FAIL: %s: rc %d %s' % (what, r.returncode, r.stdout.strip()))
print('%s: test_linkcheck (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
