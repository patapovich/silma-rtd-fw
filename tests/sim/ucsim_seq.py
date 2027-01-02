#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""ucsim_seq.py UCSIM IHX --noi NOI

The POLL bounds of the step-table sequencer (lib/seq.c) in the linked image, in ucsim (CPU type DS320; ucsim's
clock count is not the target's timing, so the bounds are in waits and in ucsim clocks). A POLL step on an XDATA
byte that never matches (timeout T us, error code 0x42) is planted in unused code memory and seq_run() is called on
it, twice, with two hal_loops5 values (two lengths of hal_delay_5us(1), each measured alone):

  * it returns SEQ_ERR with ctx->err = 0x42;
  * the part of its time that grows with the delay length is exactly ceil(T / 5) waits (each at least 5 us on the
    target, where hal_delay_cal() sets hal_loops5 against Timer2), so it gives up after at least T us;
  * the rest, the sequencer's own time, stays within CMAX + KMAX per wait (ucsim clocks; bounds with about
    20 % margin over the measurement of 2026-12-07: 3684-4528 fixed, about 475 per wait).

The same step with the byte already matching returns SEQ_DONE with no wait within CMAX.

The call: EA = 0, a return address 0x0000 pushed by hand, a breakpoint at 0x0000, 'run'; the time is the
difference of ucsim's clock counter ('state') before and after. A function above 0xFFFF is called in its own bank
(in layout l1b the image's first bank is bank 1, spec/update/layout.md). No RL6492 peripheral is involved.
"""
import re, sys

import ucsim_bank

XTAL = 14318000
TBL = 0xF000        # unused code memory of that bank (the main area ends below 0x7000, HICODE far below 0xF000)
POLLREG = 0xD8F0    # unused XDATA byte polled
CTX = 0xD8E0        # struct seq_ctx (pos, wait_ms, err) in unused XDATA
SP0 = 0x90
TIMEOUTS = [0, 5, 12, 50, 1000, 10000]
KMAX = 600          # bounds of the sequencer's own time in ucsim clocks: CMAX per step, KMAX per 5 us wait
CMAX = 5400
SEQ_DONE, SEQ_ERR = 0, 2


def noi_addr(path, sym):
    for ln in open(path, errors='replace'):
        m = re.match(r'^DEF\s+%s\s+0x([0-9A-Fa-f]+)' % re.escape(sym), ln)
        if m:
            return int(m.group(1), 16)
    sys.exit('FAIL ucsim_seq: symbol %s not in %s' % (sym, path))


def run(ucsim, ihx, cmds):
    return ucsim_bank.run(ucsim, ihx, cmds + 'quit\n', xtal='%g' % XTAL, timeout=600)


def call(ucsim, ihx, sym, func, dptr, loops5, pre=''):
    """clocks of one call of func (DPTR = dptr), the returned DPL, the 5 ctx bytes"""
    c = 'set memory sfr 0xa8 0x00\nbreak 0x0000\n'
    if func > 0xFFFF:   # before PRE, which puts the table into the mapped bank
        c += 'set memory xram 0x%04x 0x%02x\n' % (ucsim_bank.PBANK_SWITCH, func >> 16)
    c += pre
    c += 'set memory iram 0x%02x 0x%02x 0x%02x\n' % (sym['_hal_loops5'], loops5 & 0xFF, loops5 >> 8)
    c += 'set memory sfr 0x81 0x%02x\nset memory iram 0x%02x 0x00 0x00\n' % (SP0 + 2, SP0 + 1)
    c += 'set memory sfr 0x82 0x%02x 0x%02x\n' % (dptr & 0xFF, dptr >> 8)
    c += 'state\npc 0x%04x\nrun\nstate\ndump sfr 0x82 0x82\ndump xram 0x%04x 0x%04x\n' % (func & 0xFFFF, CTX, CTX + 4)
    out = run(ucsim, ihx, c)
    clks = [int(x) for x in re.findall(r'Total time since last reset=.*\((\d+) clks\)', out)]
    if len(clks) != 2 or 'Stop at 0x000000' not in out:
        sys.exit('FAIL ucsim_seq: no return from 0x%04x (ucsim output?)\n%s' % (func, out[-800:]))
    dpl = re.findall(r'0x82\s{2,}([0-9a-f]{2})\b', out)
    ctx = re.findall(r'0x%04x\s{2,}((?:[0-9a-f]{2} ){5})' % CTX, out)
    return clks[1] - clks[0], int(dpl[-1], 16), [int(x, 16) for x in ctx[-1].split()] if ctx else []


def main():
    if len(sys.argv) != 5 or sys.argv[3] != '--noi':
        sys.exit(__doc__)
    ucsim, ihx, noi = sys.argv[1], sys.argv[2], sys.argv[4]
    ucsim_bank.use_noi(noi)  # the pdata page through P2 (ucsim_bank)
    sym = {s: noi_addr(noi, s) for s in ('_seq_run', '_seq_run_PARM_2', '_seq_run_PARM_3', '_hal_loops5',
                                         '_hal_delay_5us')}
    fails = 0
    loops = (200, 400)
    d = [call(ucsim, ihx, sym, sym['_hal_delay_5us'], 1, lp)[0] for lp in loops]
    print('# hal_delay_5us(1) = %d / %d clks with hal_loops5 = %d / %d' % (d[0], d[1], loops[0], loops[1]))
    args = 'set memory xram 0x%04x 0x00 0x00\n' % sym['_seq_run_PARM_2']
    args += 'set memory xram 0x%04x 0x%02x 0x%02x\n' % (sym['_seq_run_PARM_3'], CTX & 0xFF, CTX >> 8)
    args += 'set memory xram 0x%04x 0x00 0x00 0x00 0x00 0x00\n' % CTX
    for t in TIMEOUTS + ['match']:
        tmo = 1000 if t == 'match' else t
        tbl = [5, POLLREG >> 8, POLLREG & 0xFF, 0x01, 0x01, tmo & 0xFF, tmo >> 8, 0x42, 0]
        pre = args + 'set memory rom 0x%04x %s\n' % (TBL, ' '.join('0x%02x' % v for v in tbl))
        pre += 'set memory xram 0x%04x 0x%02x\n' % (POLLREG, 0x01 if t == 'match' else 0xFE)
        res = [call(ucsim, ihx, sym, sym['_seq_run'], TBL, lp, pre) for lp in loops]
        e = [x[0] for x in res]
        # waits: the part of the time that grows with the delay length; the rest is the sequencer's own time
        n = (e[1] - e[0]) / float(d[1] - d[0])
        over = e[0] - round(n) * d[0]
        want = 0 if t == 'match' else -(-t // 5)
        ok = abs(n - round(n)) < 1e-6 and round(n) == want and over <= want * KMAX + CMAX
        if t == 'match':
            ok = ok and all(x[1] == SEQ_DONE for x in res)
            what = 'POLL matching at once: DONE, 0 waits, %d clks of its own (bound %d)' % (over, CMAX)
        else:
            ok = ok and all(x[1] == SEQ_ERR and len(x[2]) == 5 and x[2][4] == 0x42 for x in res)
            what = 'POLL timeout %d us: ERR 0x%02x after %g waits of 5 us (ceil(T/5) = %d), %d clks of its own ' \
                '(bound %d + %d per wait)' % (t, res[0][2][4] if len(res[0][2]) == 5 else -1, n, want, over,
                                              CMAX, KMAX)
        print('%s %s' % ('PASS' if ok else 'FAIL', what))
        fails += 0 if ok else 1
    print('ucsim_seq: %s (%d failures)' % ('PASS' if not fails else 'FAIL', fails))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
