#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""tools/gen_dpcd.py: the committed board/pcb800869/dpcd_caps.c, read back as the loader reads the stream (count,
address bits 19:16, 15:8, 7:0, bytes; count 0 ends it), gives exactly the address / value pairs of
spec/dp/dpcd_caps.tsv; the identity bytes 0x400-0x40B are declared and Silma's, with the firmware revision of the
release version; the run splitter starts a new run at a gap and after 255 bytes; bad rows are refused."""
import csv
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_dpcd  # noqa: E402
from osd_design import RELEASE_VERSION  # noqa: E402

fails = []


def check(cond, what):
    if not cond:
        fails.append(what)


def stream_of(c_text):
    body = c_text[c_text.index('board_dpcd_caps[] = {'):c_text.index('};')]
    body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
    return [int(x.rstrip('u'), 0) for x in re.findall(r'\b(0x[0-9A-Fa-f]+|\d+u?)\b', body.split('{', 1)[1])]


def decode(st):
    out, i = {}, 0
    while i < len(st) and st[i]:
        n, a = st[i], st[i + 1] << 16 | st[i + 2] << 8 | st[i + 3]
        for k in range(n):
            out[a + k] = st[i + 4 + k]
        i += 4 + n
    check(i == len(st) - 1, 'the stream ends with its end byte, the last byte of the table')
    return out


spec = {int(r['dpcd'], 16): int(r['value'], 16)
        for r in csv.DictReader(open(os.path.join(ROOT, gen_dpcd.SPEC), newline=''), delimiter='\t')}
got = decode(stream_of(open(os.path.join(ROOT, gen_dpcd.OUT_C)).read()))
check(got == spec, 'committed stream = spec rows (%d vs %d bytes, differ at %s)'
      % (len(got), len(spec), sorted(set(got.items()) ^ set(spec.items()))[:4]))
# the declared link; pattern 3 belongs to HBR2
check(spec.get(0x00001) == 0x0A and spec.get(0x00002) == 0x84, 'HBR x4 without pattern 3 declared')
check(spec.get(0x00001) != 0x14 or spec.get(0x00002, 0) & 0x40, 'an HBR2 receiver declares pattern 3')
# DP 1.2: a sink declares OUI support (0x007 bit 7) and has its OUI, a device id of six ASCII characters (the rest
# 0x00), the hardware revision and the firmware revision at 0x400-0x40B
check(spec.get(0x00007, 0) & 0x80, 'OUI support declared')
check(bytes(spec.get(a, 0xFF) for a in range(0x400, 0x403)) == b'\x00\xE0\x4C', 'the sink OUI 00-E0-4C')
check(bytes(spec.get(a, 0xFF) for a in range(0x403, 0x409)) == b'SILMA\0', 'device id SILMA')
check([spec.get(0x40A), spec.get(0x40B)] == [int(n) for n in RELEASE_VERSION.split('.')[:2]],
      'firmware revision = release version %s' % RELEASE_VERSION)
check(all(spec.get(a) == 0 for a in (0x68028, 0x68029, 0x6802A, 0x6802B, 0x6921D, 0x6921E, 0x6921F)),
      'no content protection claimed, every status cell loaded')
check(all(spec.get(0x2200 + a) == spec.get(a) for a in range(0x10)), '0x2200-0x220F = copy of 0x000-0x00F')


def row(a):
    return {'_addr': a, '_value': 0, 'name': 'X'}


rs = gen_dpcd.runs([row(a) for a in list(range(0, 300)) + [0x400, 0x401]])
check([len(r) for r in rs] == [255, 45, 2], 'runs split at 255 bytes and at a gap: %s' % [len(r) for r in rs])
check(decode(stream_of(gen_dpcd.gen_c(rs))) == {a: 0 for a in list(range(0, 300)) + [0x400, 0x401]},
      'split runs read back')

for bad, what in ((('0x0001', '0x00'), 'four-digit address'), (('0x00001', '0x100'), 'two-byte value')):
    p = os.path.join(os.environ.get('TMPDIR', '/tmp'), 'test_gen_dpcd_%d.tsv' % os.getpid())
    with open(p, 'w') as fh:
        fh.write('\t'.join(gen_dpcd.COLS) + '\n' + '\t'.join(bad + ('X', 'm', '')) + '\n')
    try:
        gen_dpcd.read_rows(p)
        fails.append('refuses a %s' % what)
    except SystemExit:
        pass
    finally:
        os.remove(p)

if fails:
    print('test_gen_dpcd: FAIL\n  ' + '\n  '.join(fails))
    sys.exit(1)
print('test_gen_dpcd: PASS (%d DPCD bytes, %d runs)' % (len(spec), len(gen_dpcd.runs(gen_dpcd.read_rows(
    os.path.join(ROOT, gen_dpcd.SPEC))))))
