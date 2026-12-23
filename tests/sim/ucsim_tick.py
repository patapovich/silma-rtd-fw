#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""ucsim_tick.py UCSIM IHX --noi NOI

The tick reads k_now16 and k_now32 (kernel/tick.s) of a linked image, in ucsim (CPU type DS320), against a tick
that advances at every possible point of the call. The Timer2 handler runs between two instructions of the main
loop and adds one with carry to the big-endian tick _k_tick; here the test does the same between two simulated
instructions, at every instruction of the function, for tick values with no carry, a carry into byte 2, into byte 1,
into byte 0 and the wrap of all 32 bits. Each call must return T or T + 1 (low 16 bits for k_now16), never a torn
value, and the cases together must see both (the injection really lands before and after the reads).

Negative controls: the same runs with k_now16's `mov dpl,#0x00` (the low byte after a detected carry) or k_now32's
second reads of bytes 0 and 1 patched to NOPs must give torn results, so the test sees a torn read when there is one.

The call: EA = 0 (ucsim's own Timer2 stays out), a return address 0x0000 pushed by hand, a breakpoint at 0x0000 (a
'step' stops there), DPTR = the result buffer of k_now32. No RL6492 peripheral is involved.
"""
import re, sys

import ucsim_bank

MARK = 0xD8F0       # unused XDATA byte: marker between the cases
BUF = 0xD8E0        # k_now32 result buffer (unused XDATA)
SP0 = 0x90          # stack pointer before the pushed return address
TICKS = [0x12345678, 0x123456FF, 0x1234FFFF, 0x12FFFFFF, 0x00FFFFFF, 0xFFFFFFFF]
MAX_STEPS = 40


def noi_addr(path, sym):
    for ln in open(path, errors='replace'):
        m = re.match(r'^DEF\s+%s\s+0x([0-9A-Fa-f]+)' % re.escape(sym), ln)
        if m:
            return int(m.group(1), 16)
    return None


def run(ucsim, ihx, cmds):
    return ucsim_bank.run(ucsim, ihx, cmds, timeout=300)


def be(v):
    return [(v >> 24) & 0xFF, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF]


def iram_set(addr, vals):
    return 'set memory iram 0x%02x %s\n' % (addr, ' '.join('0x%02x' % v for v in vals))


def cases(func, tick, t, patch=None):
    """ucsim commands: one case per injection point k (k = 0: before the first instruction). 'step' stops at the
    breakpoint on the return address; a case whose k steps already reached it advances the tick after the call."""
    c = 'set memory sfr 0xa8 0x00\nbreak 0x0000\n'
    if patch:
        c += 'set memory rom 0x%04x %s\n' % (patch[0], ' '.join('0x%02x' % v for v in patch[1]))
    dumps = 'dump sfr 0x82 0x83\ndump xram 0x%04x 0x%04x\n' % (BUF, BUF + 3)
    for k in range(MAX_STEPS + 1):
        c += 'set memory xram 0x%04x 0x%02x\n' % (MARK, k)
        c += 'set memory xram 0x%04x 0x00 0x00 0x00 0x00\n' % BUF
        c += iram_set(tick, be(t))
        c += 'set memory sfr 0x81 0x%02x\n' % (SP0 + 2) + iram_set(SP0 + 1, [0x00, 0x00])
        c += 'set memory sfr 0x82 0x%02x 0x%02x\n' % (BUF & 0xFF, BUF >> 8)
        c += 'pc 0x%04x\n' % func
        if k:
            c += 'step %d\n' % k
        c += dumps + 'set memory xram 0x%04x 0x01\n' % (MARK + 1)
        c += iram_set(tick, be((t + 1) & 0xFFFFFFFF)) + 'step %d\n' % (2 * MAX_STEPS) + dumps
    return c + 'quit\n'


def parse(out):
    """k -> (DPL, DPH, the 4 buffer bytes) after the return to the breakpoint"""
    res, cur, lines = {}, None, []
    for ln in out.split('\n') + ['0x%04x  ff' % MARK]:
        m = re.search(r'0x%04x\s{2,}([0-9a-f]{2})\b' % MARK, ln)
        if m:
            if cur is not None:
                res[cur] = '\n'.join(lines)
            cur, lines = int(m.group(1), 16), []
            continue
        lines.append(ln)
    out = {}
    for k, txt in res.items():
        if k > MAX_STEPS:
            continue
        m = re.search(r'0x%04x\s{2,}01\b' % (MARK + 1), txt)
        if not m:
            continue
        before, after = txt[:m.start()], txt[m.end():]
        # returned within the k steps (the stop is at the return address, as a breakpoint or as the last step): the
        # tick advanced after the call, the results are the first dumps
        back = 'Stop at 0x000000:'
        part = before if back in before else after
        if back not in part:
            continue
        # the last print of each (a 'set' prints the written bytes too)
        d = re.findall(r'0x82\s{2,}([0-9a-f]{2}) ([0-9a-f]{2})', part)
        b = re.findall(r'0x%04x\s{2,}((?:[0-9a-f]{2} ){4})' % BUF, part)
        if not d or not b:
            continue
        out[k] = (int(d[-1][0], 16), int(d[-1][1], 16), [int(x, 16) for x in b[-1].split()])
    return out


def check_func(ucsim, ihx, name, func, tick, t, patch=None, quiet=False):
    """number of torn results, the set of results seen (or None when ucsim gave nothing)"""
    res = parse(run(ucsim, ihx, cases(func, tick, t, patch)))
    if len(res) != MAX_STEPS + 1:
        print('FAIL %s T=%08X: %d of %d cases parsed (ucsim output?)' % (name, t, len(res), MAX_STEPS + 1))
        return 1, None
    t1 = (t + 1) & 0xFFFFFFFF
    want = {t & 0xFFFF, t1 & 0xFFFF} if name == 'k_now16' else {t, t1}
    bad, seen = 0, set()
    for k in sorted(res):
        dpl, dph, buf = res[k]
        v = (dph << 8 | dpl) if name == 'k_now16' else (buf[0] << 24 | buf[1] << 16 | buf[2] << 8 | buf[3])
        seen.add(v)
        if v not in want:
            bad += 1
            if not quiet:
                print('FAIL %s T=%08X: tick advanced after %d instructions: result %0*X, want %s' % (
                    name, t, k, 4 if name == 'k_now16' else 8, v,
                    ' or '.join('%0*X' % (4 if name == 'k_now16' else 8, w) for w in sorted(want))))
    return bad, seen


def main():
    a = [x for i, x in enumerate(sys.argv[1:]) if not x.startswith('--') and sys.argv[i] != '--noi']
    ucsim, ihx = a[0], a[1]
    noi = sys.argv[sys.argv.index('--noi') + 1]
    ucsim_bank.use_noi(noi)  # the pdata page through P2 (ucsim_bank)
    tick = noi_addr(noi, '_k_tick')
    funcs = {n: noi_addr(noi, '_' + n) for n in ('k_now16', 'k_now32')}
    if tick is None or None in funcs.values():
        sys.exit('ucsim_tick: _k_tick, _k_now16 or _k_now32 not in %s' % noi)
    fails = 0
    for name, func in sorted(funcs.items()):
        for t in TICKS:
            bad, seen = check_func(ucsim, ihx, name, func, tick, t)
            t1 = (t + 1) & 0xFFFFFFFF
            both = seen is not None and len(seen) == 2
            fails += bad + (0 if both else 1)
            print('%s %s T=%08X: %d injection points, results %s%s' % (
                'ok  ' if not bad and both else 'FAIL', name, t, MAX_STEPS + 1,
                ', '.join('%X' % v for v in sorted(seen or [])),
                '' if both else ' (want both T and T + 1: %08X, %08X)' % (t, t1)))
    # negative controls: without the low-byte clear after a detected carry (k_now16), and without the second reads
    # of bytes 0 and 1 (k_now32), the same runs must give torn results
    def find(func, pat):
        """address of the instruction with these bytes in the first 48 code bytes of func (ucsim lists code memory
        as instructions: address, bytes, mnemonic)"""
        rom = run(ucsim, ihx, 'dump rom 0x%04x 0x%04x\nquit\n' % (func, func + 47))
        m = re.search(r'0x([0-9a-f]{4})\s+%s\s+MOV' % pat, rom)
        return int(m.group(1), 16) if m else None
    controls = [('k_now16', 0x123456FF, find(funcs['k_now16'], '75 82 00'), 0, 3,
                 'k_now16 with the low-byte clear removed'),
                ('k_now32', 0x12FFFFFF, find(funcs['k_now32'], '7b 00'), -4, 4,
                 'k_now32 without the second reads of bytes 0 and 1')]
    for name, t, at, off, n, what in controls:
        if at is None:
            print('FAIL negative control: the instruction to patch is not in %s' % name)
            fails += 1
            continue
        bad, _seen = check_func(ucsim, ihx, name, funcs[name], tick, t, patch=(at + off, [0] * n), quiet=True)
        print('%s negative control: %s gives %d torn results' % ('ok  ' if bad else 'FAIL', what, bad))
        fails += 0 if bad else 1
    print('%s: ucsim_tick (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
