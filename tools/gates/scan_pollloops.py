#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""scan_pollloops.py AST_DIR [--csv OUT]  (report, not a gate)

Coding rule 10 (timing): loops that poll a volatile register without any call and without a calibrated delay.
Their timeout is an iteration count, so its length in microseconds depends on the code the compiler generated.
Lists each loop with the registers it reads and whether it is bounded by a counter. Silma waits on kernel
timers; every loop listed here needs a stated bound."""
import sys, os, glob, csv, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sdccast as A
from gate_isrshared import loop_ranges


DELAY_SYMS = ('hal_loops5',)          # the calibrated busy-wait count (hal/delay.h)


def main():
    d = [x for x in sys.argv[1:] if not x.startswith('--')][0]
    rows = []
    for p in sorted(glob.glob(os.path.join(d, '*.ast'))):
        for f in A.load(p):
            seq, pos, loops = loop_ranges(f)
            for (s, e, has_call) in loops:
                if has_call:
                    continue
                body = seq[s:e + 1]
                regs = sorted(set(re.search(r'value = (-?\d+)', n.kids[0].text).group(1) for n in body
                                  if n.kind == 'DEREF' and n.kids and n.kids[0].kind == 'CONSTANT' and n.type and 'volatile' in n.type))
                if not regs:
                    continue
                delay = any(n.kind == 'SYMBOL' and n.sym and n.sym in DELAY_SYMS for n in body)
                counted = any(n.kind in ('pre-DEC_OP', 'post-DEC_OP', 'pre-INC_OP', 'post-INC_OP') and n.kids and n.kids[0].kind == 'SYMBOL'
                              and n.kids[0].sym and n.kids[0].sym not in DELAY_SYMS for n in body)
                rows.append({'class': 'pollloop', 'module': f.module, 'function': f.name, 'site': next((n.src() for n in body if n.line > 0 and n.file != '(null)'), '?'),
                             'regs': ' '.join('%04X' % int(r) for r in regs[:6]), 'calibrated_delay': delay, 'counter': counted})
    seen = set()
    for r in rows:
        k = (r['function'], r['regs'])
        if k in seen:
            continue
        seen.add(k)
        if not r['calibrated_delay']:
            print('%(function)-45s regs %(regs)-30s counter=%(counter)s @ %(site)s' % r)
    print('# scan_pollloops: %d call-free polling loops, %d with a calibrated DELAY, %d without' % (
        len(rows), sum(r['calibrated_delay'] for r in rows), sum(not r['calibrated_delay'] for r in rows)))
    if '--csv' in sys.argv:
        with open(sys.argv[sys.argv.index('--csv') + 1], 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()) if rows else ['class'])
            w.writeheader(); w.writerows(rows)


if __name__ == '__main__':
    main()
