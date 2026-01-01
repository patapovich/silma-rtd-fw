#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gates/gate_image.py rules BANK5 and BANKS (docs/banking.md "Bank 5", spec/image.md BK5) on
made-up linker outputs and the real budget.toml: code bank 5 bytes inside [areas] bank5_start..bank5_end pass;
a byte in the board's HDCP key sector 0x5F000 (spec/board/pcb800869_flash.tsv, never written), a byte below
bank5_start, a bank 6 byte outside bank6_start..bank6_end and a byte at 0x80000 and up (above code bank 7,
"Bank 7") fail; a bank 5 that holds more bytes than its budget fails; an image
without bank 5 bytes says so and passes. Rule DATA: IDATA (ISEG) inside budget [idata] start..0xFF passes, ISEG
in the stack (from 0x80) or past 0xFF fails."""
import os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GATE = os.path.join(ROOT, 'tools', 'gates', 'gate_image.py')
BUDGET = os.path.join(ROOT, 'budget.toml')
fails = 0


def ihx(addrs):
    """Intel HEX of one byte 0x00 at each address of @addrs (type 04 records for the upper 16 address bits)"""
    out, upper = [], None
    for a in sorted(addrs):
        if a >> 16 != upper:
            upper = a >> 16
            rec = bytes([2, 0, 0, 4, upper >> 8, upper & 0xFF])
            out.append(':' + (rec + bytes([-sum(rec) & 0xFF])).hex().upper())
        rec = bytes([1, (a >> 8) & 0xFF, a & 0xFF, 0, 0])
        out.append(':' + (rec + bytes([-sum(rec) & 0xFF])).hex().upper())
    return '\n'.join(out + [':00000001FF']) + '\n'


def area_map(areas):
    out = []
    for nm, (a, s, fl) in areas.items():
        out += ['Area                                    Addr        Size        Decimal Bytes (Attributes)',
                '--------------------------------        ----        ----        ------- ----- ------------',
                '%-32s    %08X    %08X =    %8d. bytes (%s)' % (nm, a, s, s, fl), '']
    return '\n'.join(out)


def run(addrs, areas=None, layout=None, xram=None, marker=None, first=0x00, noi=''):
    """gate_image over a map of @areas (default empty) and an image that holds a byte at each of @addrs plus a small
    bank 0, whose first byte is @first"""
    with tempfile.TemporaryDirectory() as d:
        open(os.path.join(d, 'img.map'), 'w').write(area_map(areas or {}))
        with open(os.path.join(d, 'img.noi'), 'w') as fh:
            fh.write(noi)
        rec = bytes([1, 0, 0, 0, first])
        with open(os.path.join(d, 'img.ihx'), 'w') as fh:
            fh.write(':%s%02X\n' % (rec.hex().upper(), -sum(rec) & 0xFF) + ihx(list(range(0x0001, 0x0100)) + list(addrs)))
        p = subprocess.run([sys.executable, GATE, d, 'img', BUDGET, '--debug', '0', '--lab', '0',
                            '--report', os.path.join(d, 'r.txt')] + (['--layout', layout] if layout else []) +
                           (['--xram', xram] if xram else []) + (['--marker', marker] if marker else []),
                           capture_output=True, text=True)
        rep = open(os.path.join(d, 'r.txt')).read() if os.path.exists(os.path.join(d, 'r.txt')) else p.stderr
        return p.returncode, rep


def check(cond, what):
    global fails
    if not cond:
        fails += 1
        print('FAIL', what)


def fails_of(rep, tag):
    return [l for l in rep.splitlines() if l.startswith('FAIL ' + tag)]


rc, rep = run([0x58000, 0x58001, 0x5EFFF])
check(rc == 0 and not fails_of(rep, '') and 'INFO BANK5    0x58000-0x5EFFF, 3 bytes' in rep,
      'bank 5 bytes from bank5_start up to 0x5EFFF pass: %r' % rep)
rc, rep = run([])
check(rc == 0 and 'no bank 5 bytes in this image' in rep, 'an image without bank 5 bytes passes: %r' % rep)
rc, rep = run([0x58000, 0x5F000])
check(rc == 1 and len(fails_of(rep, 'BANK5')) == 1 and '1 byte(s) outside 0x58000-0x5EFFF (first at 0x5F000)' in rep,
      'a byte in the HDCP key sector 0x5F000 fails BANK5: %r' % rep)
rc, rep = run([0x5FFFF])
check(rc == 1 and len(fails_of(rep, 'BANK5')) == 1 and 'outside 0x58000-0x5EFFF (first at 0x5FFFF)' in rep,
      'the last byte below 0x60000 fails: %r' % rep)
rc, rep = run([0x57FFF])
check(rc == 1 and len(fails_of(rep, 'BANK5')) == 1 and 'outside 0x58000-0x5EFFF (first at 0x57FFF)' in rep,
      'a byte below bank5_start fails: %r' % rep)
rc, rep = run([0x58000, 0x60000])
check(rc == 1 and fails_of(rep, 'BANK6') and 'outside 0x68000-0x6FDFF (first at 0x60000)' in rep
      and not fails_of(rep, 'BANK5'), 'a byte at 0x60000 (bank 6, below bank6_start) fails BANK6, not BANK5: %r' % rep)
rc, rep = run([0x58000, 0x68000])
check(rc == 0 and not fails_of(rep, 'BANK6'), 'bank 5 and bank 6 bytes inside their areas pass: %r' % rep)
rc, rep = run([0x58000, 0x80000])
check(rc == 1 and fails_of(rep, 'BANKS') and 'above code bank 7 (first at 0x80000)' in rep
      and not fails_of(rep, 'BANK5'), 'a byte at 0x80000 fails BANKS, not BANK5: %r' % rep)
# code bank 7 (docs/banking.md "Bank 7"): flash bank 7 in layout l0, flash bank 8 in l1b (measured on the l0 address)
rc, rep = run([0x78000, 0x7FDFF])
check(rc == 0 and 'INFO BANK7    0x78000-0x7FDFF, 2 bytes' in rep, 'l0: code bank 7 bytes in flash bank 7 pass: %r' % rep)
rc, rep = run([0x58000, 0x70000])
check(rc == 1 and fails_of(rep, 'BANK7') and 'outside 0x78000-0x7FDFF (first at 0x70000)' in rep,
      'l0: a byte below bank7_start fails BANK7: %r' % rep)
rc, rep = run([0x88000, 0x8FDFF], layout='l1b')
check(rc == 0 and 'INFO BANK7    0x78000-0x7FDFF, 2 bytes' in rep, 'l1b: code bank 7 bytes in flash bank 8 pass: %r' % rep)
rc, rep = run([0x98000], layout='l1b')
check(rc == 1 and fails_of(rep, 'BANKS') and 'above code bank 7 (first at 0x88000)' in rep,
      'l1b: a byte in flash bank 9 fails BANKS: %r' % rep)
rc, rep = run(range(0x58000, 0x5F000))
check(rc == 0 and 'WARN BANK5' in rep and 'above 85 % of the bank 5 budget 28672' in rep,
      'a full bank 5 (28672 bytes) passes with the 85 %% warning: %r' % rep)
rc, rep = run(range(0x58000, 0x5F001))
check(rc == 1 and 'exceed the bank 5 budget of 28672' in rep and 'first at 0x5F000' in rep,
      'one byte past a full bank 5 fails the budget and the area: %r' % rep)
# DATA: IDATA above the stack
rc, rep = run([], {'DSEG': (0x08, 0x40, 'REL,CON'), 'ISEG': (0xE8, 0x07, 'REL,CON')})
check(rc == 0 and not fails_of(rep, 'DATA') and 'IDATA 7 bytes' in rep, 'ISEG at 0xE8 passes: %r' % rep)
rc, rep = run([], {'ISEG': (0x80, 0x02, 'REL,CON')})
check(rc == 1 and len(fails_of(rep, 'DATA')) == 1 and 'not inside budget [idata]' in rep,
      'ISEG in the stack fails DATA: %r' % rep)
rc, rep = run([], {'ISEG': (0xE8, 0x19, 'REL,CON')})
check(rc == 1 and len(fails_of(rep, 'DATA')) == 1, 'ISEG past 0xFF fails DATA: %r' % rep)
# XRAM: the chip's linker window (--xram)
for xram, size, want in ((None, 0x1500, 0), (None, 0x1501, 1), ('0xE800:0xF6FF', 0xF00, 0), ('0xE800:0xF6FF', 0xF01, 1)):
    rc, rep = run([], {'XSEG': (0xE800, size, 'REL,CON,XDATA')}, xram=xram)
    check(rc == want and len(fails_of(rep, 'XRAM')) == want, 'XSEG of %d bytes in the window %s: %r' % (size, xram, rep))
rc, rep = run([], {'XSEG': (0xE800, 0x10, 'REL,CON,XDATA')}, xram='0xE900:0xF6FF')
check(rc == 1 and 'expected 0xE900' in rep, 'XSEG below the window fails XRAM: %r' % rep)
# a chip that starts without a boot marker: address 0 holds a jump and nothing reserves the marker's place
rc, rep = run([], marker='none', first=0x02)
check(rc == 0 and 'INFO BOOTMARK none' in rep, 'no marker, a jump at 0 passes: %r' % rep)
rc, rep = run([], marker='none', first=0x00)
check(rc == 1 and 'no jump at address 0' in rep, 'no marker and no jump at 0 fails: %r' % rep)
rc, rep = run([], marker='none', first=0x02, noi='DEF _silma_boot_marker 0x7000\n')
check(rc == 1 and '_silma_boot_marker is linked' in rep, 'the reserve symbol without a marker fails: %r' % rep)
print('test_gate_image: %s' % ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
