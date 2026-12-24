#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_gen_ir.py - the NEC windows of tools/gen_ir.py against pulse tables (spec/ir/README.md "Windows").

A pulse table = burst and space times of one code in us. Every time is counted in decoder samples and compared with the
generated windows; the bits that come out must be the bytes that went in: nominal times, a remote 5 % fast or slow, a
receiver that makes every burst up to 160 us longer or shorter, both together, and any start of the sample clock. Codes of
other protocols (RC5, RC6, SIRC, 38 kHz lamp noise) must not decode. The committed files must be fresh.
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_ir  # noqa: E402

fails = 0


def check(ok, msg):
    global fails
    if not ok:
        fails += 1
        print('FAIL: ' + msg)


KHZ = gen_ir.crystal_khz()
WIN = gen_ir.windows(KHZ)
UNIT = {r['name']: int(r['unit']) for r in gen_ir.rows(gen_ir.NEC)}
T_US = int(gen_ir.sample()['value']) * 1000.0 / KHZ


def fits(name, samples):
    lo, hi = WIN[name]
    return lo <= samples // UNIT[name] <= hi


def nec(data):
    out = [9000, 4500]
    for byte in data:
        for b in range(8):
            out += [560, 1690 if byte >> b & 1 else 560]
    return out + [560]


REPEAT = [9000, 2250, 560]


def bent(pulses, speed, stretch):
    """a remote of another clock, then a receiver that moves the end of every burst"""
    return [p * speed + (stretch if i % 2 == 0 else -stretch) for i, p in enumerate(pulses)]


def decode(pulses, phase=0.0):
    """samples of every pulse, then the windows: the bytes, 'repeat' or None"""
    edges, t = [phase], phase
    for p in pulses:
        t += p / T_US
        edges.append(t)
    n = [int(b) - int(a) for a, b in zip(edges, edges[1:])]
    if len(n) < 3 or not fits('burst', n[0]):
        return None
    if fits('repeat', n[1]):
        return 'repeat' if len(n) == 3 and fits('mark', n[2]) else None
    if not fits('leader', n[1]) or len(n) != 2 + 64 + 1:
        return None
    bits = []
    for i in range(2, len(n), 2):
        if not fits('mark', n[i]):
            return None
        if i + 1 < len(n):
            one, zero = fits('space1', n[i + 1]), fits('space0', n[i + 1])
            if one == zero:
                return None
            bits.append(int(one))
    return [sum(bits[8 * k + b] << b for b in range(8)) for k in range(4)]


codes = [[0x00, 0xFF, c, c ^ 0xFF] for c in range(256)]
for speed in (0.95, 1.0, 1.05):
    for stretch in (-160, -80, 0, 80, 160):
        for phase in (0.0, 0.3, 0.6, 0.95):
            bad = [c[2] for c in codes if decode(bent(nec(c), speed, stretch), phase) != c]
            check(not bad, 'speed %.2f stretch %d phase %.2f: %d commands wrong' % (speed, stretch, phase, len(bad)))
            check(decode(bent(REPEAT, speed, stretch), phase) == 'repeat', 'repeat code %.2f %d %.2f' % (
                speed, stretch, phase))
# far outside: a wrong clock must not decode
for speed in (0.7, 1.4):
    check(decode(bent(nec(codes[24]), speed, 0)) is None, 'speed %.2f decodes' % speed)
others = {
    'rc5': [889, 889] * 14,
    'rc6': [2666, 889] + [444, 444] * 20,
    'sirc': [2400, 600] + [1200, 600, 600, 600] * 6,
    'lamp': [300, 700] * 40,
    'one long level': [500000],
}
for name, pulses in others.items():
    check(decode(pulses) is None, name + ' decodes')
# one bit cut off or too many is no code
check(decode(nec(codes[1])[:-2]) is None and decode(nec(codes[1]) + [560, 560]) is None, 'a code of 31 or 33 bits')
# the windows hold the public times; the factory windows of the leader lie inside them
for r in gen_ir.rows(gen_ir.NEC):
    check(fits(r['name'], int(int(r['nominal']) / T_US)), r['name'] + ' nominal')
check(WIN['leader'][0] <= 0x34 and WIN['leader'][1] >= 0x3E, 'leader window against the factory one')

rem = gen_ir.remotes()
for name, (addr, keys) in rem.items():
    ev = {k[1] for k in keys}
    check({'UP', 'DOWN', 'OK', 'BACK', 'MENU'} <= ev, '%s: the menu needs more keys than %s' % (name, sorted(ev)))
    check(all(not k[2] or k[1] in ('UP', 'DOWN', 'LEFT', 'RIGHT') for k in keys), name + ': only the arrows repeat')
check(subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_ir.py'), '--check'],
                     stdout=subprocess.DEVNULL).returncode == 0, 'gen_ir.py --check')
print('%s: test_gen_ir (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
