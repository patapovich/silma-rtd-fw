#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: the readers of the status codes, tools/silma_link.py and tools/silma_link.ps1 (spec/ddcci/README.md "Status codes").

  * the codes of spec/ddcci/vcp.tsv are the program's, in their order
  * the texts of pictures, refusals, links and counts
  * a monitor over a bad bus (no acknowledge, the null message, an old answer, a broken one), one without the codes, one with a
    newer version of them
  * the Windows script has the same lists of names; with a PowerShell on this computer (PWSH=path) it also explains the same codes
    with the same words

usage: test_silma_link.py
"""
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import fwupd_proto as U  # noqa: E402
import silma_link as L  # noqa: E402

fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def codes(*v):
    return dict(zip((0x60,) + tuple(range(0xE0, 0xE9)), v))


# 60, E0 .. E8 and the lines they give
CASES = (
    (codes(0x0F, 1, 0x0001, 2048, 1536, 5995, 0x0A10, 0x14B4, 0x0300, 3),
     ['Input USB-C', 'Picture 2048 x 1536 at 59.95 Hz', 'USB-C link up, a picture on it, 4 lanes of 5.4 Gb/s',
      'Video mode DisplayPort over USB-C is on', 'Format RGB, 10 bits a colour, HDR (PQ)',
      'EDID the computer has read it since it was plugged in', 'Links 3 trained, 0 lost since the monitor started']),
    (codes(0x0F, 1, 0x0C02, 3840, 2160, 6000, 0x0842, 0x06B1, 0xFF02, 2),
     ['Input USB-C', 'Picture refused: the link is too slow for it (3840 x 2160 at 60.00 Hz)',
      'USB-C link up, a picture on it, 1 lane of 1.62 Gb/s', 'Video mode DisplayPort over USB-C is on',
      'Format YCbCr 4:4:4, 8 bits a colour, SDR, interlaced', 'EDID the computer has not read it since it was plugged in',
      'Links 255 or more trained, 2 lost since the monitor started']),
    (codes(0x11, 1, 0x0000, 0, 0, 0, 0x0004, 0x0080, 0, 0),
     ['Input HDMI', 'Picture no signal', 'USB-C no link', 'Video mode DisplayPort over USB-C is off',
      'EDID the computer has not read it since it was plugged in', 'Links 0 trained, 0 lost since the monitor started']),
    (codes(0x11, 1, 0x0001, 1920, 1080, 6000, 0x0004, 0x0000, 0x0101, 1),
     ['Input HDMI', 'Picture 1920 x 1080 at 60.00 Hz', 'USB-C nothing is plugged in']),
    (codes(0x0F, 1, 0x6302, 0, 0, 0, 0x0004, 0x0092, 0, 1),
     ['Input USB-C', 'Picture refused: code 99', 'USB-C the link is being trained, 2 lanes of code 0',
      'Video mode DisplayPort over USB-C is off', 'EDID the computer has read it since it was plugged in',
      'Links 0 trained, 0 lost since the monitor started']),
)


def reply(payload):
    f = bytes([0x6E, 0x80 | len(payload)]) + bytes(payload)
    return f + bytes([U.xor(0x50, f)])


class Monitor:
    """answers Get VCP; @faults: what happens to the n-th read or write, by turns"""

    def __init__(self, v, faults=()):
        self.v, self.faults, self.n, self.out, self.old = v, faults, 0, b'', reply([2, 0, 0x10, 0, 0, 100, 0, 50])

    def fault(self):
        self.n += 1
        return self.faults[self.n % len(self.faults)] if self.faults else ''

    def write(self, frame):
        check(frame[0] == 0x51 and frame[1] == 0x82 and frame[2] == 0x01 and U.xor(0x6E, frame) == 0, 'a Get only: %s' % frame.hex())
        if self.fault() == 'nak':
            raise OSError(6, 'no acknowledge')
        c = frame[3]
        x = self.v.get(c)
        self.out = reply([2, 1, c] + [0] * 5) if x is None else reply([2, 0, c, 0, 0xFF, 0xFF, x >> 8, x & 0xFF])

    def read(self, n):
        f = self.fault()
        if f == 'nak':
            raise OSError(6, 'no acknowledge')
        return {'null': b'\x6e\x80\xbe' + b'\0' * 8, 'old': self.old, 'broken': self.out[:-1] + b'\xff'}.get(f, self.out)[:n]


def said(call):
    try:
        call()
    except L.LinkError as e:
        return str(e)
    return ''


def main():
    global fails
    with open(os.path.join(ROOT, 'spec/ddcci/vcp.tsv'), encoding='utf-8') as f:
        rows = [ln.split('\t') for ln in f if ln.startswith('0x')]
    have = [int(r[0], 16) for r in rows if r[-1].strip() == 'usbc']
    check(have == list(range(L.FIRST, L.FIRST + L.COUNT)), 'the codes of vcp.tsv: %s' % have)

    for v, want in CASES:
        got = ['%s %s' % x for x in L.lines(v)]
        check(got == want, 'codes %s:\n  %s\n  want\n  %s' % (L.raw(v), '\n  '.join(got), '\n  '.join(want)))

    v = CASES[0][0]
    for faults in ((), ('', 'nak', ''), ('', '', '', 'null'), ('', '', 'old', '', ''), ('', 'broken', '', '', '')):
        check(L.Reader(Monitor(v, faults), sleep=lambda s: None).all() == v, 'read over a bus with %s' % (faults,))
    check('older' in said(L.Reader(Monitor({0x60: 0x11}), sleep=lambda s: None).all), 'a monitor without the codes')
    check('version 2' in said(L.Reader(Monitor({**v, 0xE0: 2}), sleep=lambda s: None).all), 'a newer version')
    check('no right answer' in said(L.Reader(Monitor(v, ('null',)), sleep=lambda s: None).all), 'only null messages')
    check('does not answer' in said(L.Reader(Monitor(v, ('nak',)), sleep=lambda s: None).all), 'no acknowledge')

    ps1 = os.path.join(ROOT, 'tools/silma_link.ps1')
    with open(ps1, encoding='utf-8') as f:
        text = f.read()
    check(text.isascii(), 'silma_link.ps1 is ASCII: Windows PowerShell 5 reads it by the code page of the computer')
    for what, table in (('Inputs', L.INPUTS), ('Reasons', L.REASONS), ('Rates', L.RATES), ('States', L.STATES), ('Colours', L.COLOURS), ('Hdrs', L.HDRS)):
        m = re.search(r'^\$%s = @\{(.*?)\}' % what, text, re.S | re.M)
        mine = {int(k, 0): t for k, t in re.findall(r"(\w+) = '([^']*)'", m.group(1))} if m else None
        check(mine == table, '$%s of silma_link.ps1: %s' % (what, mine))
    pwsh = os.environ.get('PWSH') or shutil.which('pwsh')
    if pwsh:
        for v, want in CASES:
            r = subprocess.run([pwsh, '-NoProfile', '-File', ps1, '-Decode', L.raw(v)], capture_output=True, text=True, timeout=120)
            got = [re.sub(r'^(.{11}) ', lambda m: m.group(1).rstrip() + ' ', ln) for ln in r.stdout.splitlines()]
            check(got == want, 'silma_link.ps1 %s: %s %s' % (L.raw(v), got, r.stderr[:400]))
    print('test_silma_link: %s%s' % ('%d FAILED' % fails if fails else 'all passed', '' if pwsh else ' (no PowerShell here: its lists only)'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
