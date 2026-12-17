#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gates/gate_image.py rules BANK5 and BANKS (docs/banking.md "Bank 5", spec/image.md BK5) on
made-up linker outputs and the real budget.toml: code bank 5 bytes inside [areas] bank5_start..bank5_end pass;
a byte in the board's HDCP key sector 0x5F000 (spec/board/pcb800869_flash.tsv, never written), a byte below
bank5_start and a byte at 0x60000 and up fail; a bank 5 that holds more bytes than its budget fails; an image
without bank 5 bytes says so and passes."""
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


def run(addrs):
    """gate_image over an empty map and an image that holds a byte at each of @addrs plus a small bank 0"""
    with tempfile.TemporaryDirectory() as d:
        open(os.path.join(d, 'img.map'), 'w').write('')
        open(os.path.join(d, 'img.ihx'), 'w').write(ihx(list(range(0x0000, 0x0100)) + list(addrs)))
        p = subprocess.run([sys.executable, GATE, d, 'img', BUDGET, '--debug', '0', '--lab', '0',
                            '--report', os.path.join(d, 'r.txt')], capture_output=True, text=True)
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
check(rc == 1 and fails_of(rep, 'BANKS') and 'above code bank 5 (first at 0x60000)' in rep
      and not fails_of(rep, 'BANK5'), 'a byte at 0x60000 fails BANKS, not BANK5: %r' % rep)
rc, rep = run(range(0x58000, 0x5F000))
check(rc == 0 and 'WARN BANK5' in rep and 'above 85 % of the bank 5 budget 28672' in rep,
      'a full bank 5 (28672 bytes) passes with the 85 %% warning: %r' % rep)
rc, rep = run(range(0x58000, 0x5F001))
check(rc == 1 and 'exceed the bank 5 budget of 28672' in rep and 'first at 0x5F000' in rep,
      'one byte past a full bank 5 fails the budget and the area: %r' % rep)
print('test_gate_image: %s' % ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
