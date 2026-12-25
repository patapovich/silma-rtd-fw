#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""ucsim_idle.py UCSIM IHX --noi NOI

The decision of the core idle k_idle() (kernel/idle.s, design:idle) of a linked image, in ucsim. The call must reach
its write of PCON.IDL, with EA = 1, only when nothing waits; with any pending event byte, any raw bit or a tick since
the start of the pass it must return without that write, with EA = 1. The write of PCON.IDL must be the instruction
right after the SETB EA (the core takes no interrupt between the two). ucsim stops at the write: it is not executed.

An image without k_idle (DEBUG DP, kernel/k.h K_IDLE_IMAGE) passes with a note.
"""
import os, re, sys

import ucsim_bank
from ucsim_tick import noi_addr

MARK = 0xD8F0       # unused XDATA byte: marker between the cases
SP0 = 0x90          # stack pointer before the pushed return address
K_H = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'kernel', 'k.h')
IDL = [0x43, 0x87, 0x01]    # ORL PCON,#01
SETB_EA = [0xD2, 0xAF]
EA_ONLY = 0x80      # IE: EA = 1, every source off


def fill(kind, addr, vals):
    return 'set memory %s 0x%x %s\n' % (kind, addr, ' '.join('0x%02x' % v for v in vals))


def pending_bytes():
    """the size of k_pending: two bytes for each service of kernel/k.h, not a number of this test"""
    with open(K_H) as f:
        n = re.search(r'^#define SVC_COUNT\s+(\d+)u$', f.read(), re.M)
    if n is None:
        sys.exit('ucsim_idle: no plain number SVC_COUNT in kernel/k.h')
    return 2 * int(n.group(1))


def main():
    a = sys.argv[1:]
    ucsim, ihx, noi = a[0], a[1], a[a.index('--noi') + 1]
    func = noi_addr(noi, '_k_idle')
    if func is None:
        print('PASS: ucsim_idle (no k_idle in this image: the loop without a sleep)')
        return 0
    ucsim_bank.use_noi(noi)
    sym = {n: noi_addr(noi, n) for n in ('_k_pending', '_k_pass_tick', '_k_raw', '_k_tick')}
    if None in sym.values():
        sys.exit('ucsim_idle: %s not in %s' % (', '.join(n for n in sym if sym[n] is None), noi))
    mem = ucsim_bank.read_ihx(ihx)
    code = [mem.get(func + i, 0) for i in range(64)]
    at = next((i for i in range(2, 60) if code[i:i + 3] == IDL), None)
    if at is None or code[at - 2:at] != SETB_EA:
        print('FAIL: ucsim_idle: no SETB EA with ORL PCON,#01 right after it in k_idle')
        return 1
    stop = func + at
    pend_n = pending_bytes()
    # name, pending byte set (index or None), raw bits, tick low byte minus the pass's, idles?
    cases = [('nothing waits', None, 0, 0, True)]
    cases += [('pending byte %d' % i, i, 0, 0, False) for i in range(pend_n)]
    cases += [('raw bit %d' % b, None, 1 << b, 0, False) for b in range(8)]
    cases += [('tick + %d' % d, None, 0, d, False) for d in (1, 128, 255)]
    c = 'break 0x0000\nbreak 0x%04x\n' % stop
    for k, (_n, pend, raw, dt, _w) in enumerate(cases):
        c += fill('xram', MARK, [k])
        c += fill('xram', sym['_k_pending'], [0x10 if i == pend else 0 for i in range(pend_n)])
        c += fill('xram', sym['_k_pass_tick'], [0xF0, 0x12])
        c += fill('iram', sym['_k_tick'], [0x00, 0x01, 0x12, (0xF0 + dt) & 0xFF])
        c += fill('iram', sym['_k_raw'], [raw]) + fill('sfr', 0xA8, [EA_ONLY])
        c += fill('sfr', 0x81, [SP0 + 2]) + fill('iram', SP0 + 1, [0x00, 0x00])
        c += 'pc 0x%04x\nstep 400\ndump sfr 0xa8 0xa8\n' % func
    out = ucsim_bank.run(ucsim, ihx, c + 'quit\n', timeout=60)
    parts = re.split(r'0x%04x\s{2,}([0-9a-f]{2})\b' % MARK, out)
    got = {int(parts[i], 16): parts[i + 1] for i in range(1, len(parts) - 1, 2)}
    fails = 0
    for k, (name, _p, _r, _d, want) in enumerate(cases):
        txt = got.get(k, '')
        where = re.findall(r'Stop at 0x([0-9a-f]+)', txt)
        ie = re.findall(r'0xa8 IE:\s+0b[01]+ 0x([0-9a-f]{2})', txt)
        pc = int(where[-1], 16) if where else None
        ok = pc == (stop if want else 0) and bool(ie) and int(ie[-1], 16) & 0x80 != 0
        fails += not ok
        if not ok or want:
            print('%s %s: stop at %s, want %s, IE %s' % ('ok  ' if ok else 'FAIL', name, '%04X' % pc if pc is not None
                  else 'nowhere', '%04X (PCON.IDL)' % stop if want else '0000 (return)', ie[-1] if ie else '?'))
    print('%s: ucsim_idle, %d cases (%d failures)' % ('FAIL' if fails else 'PASS', len(cases), fails))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
