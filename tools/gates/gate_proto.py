#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_proto.py AST_DIR [--csv OUT]

The function type a caller uses (its visible prototype) differs from the definition in another module. The
linker does not check types; with SDCC a return in C (bit) vs DPL (byte), a 16-bit vs 8-bit parameter
(_PARM_n size) or a missing parameter silently passes wrong values.
Compares the callee SYMBOL type at every CALL with the FUNCTION header of the definition (qualifiers fixed /
storage dropped). Exit 1 on any mismatch."""
import sys, os, glob, re, csv, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sdccast as A


def norm(t):
    # __banked: the definition's FUNCTION header does not show it, the caller's view does; a call that misses
    # the attribute is caught by gate_xbank.py (a banked function entered by a plain call), docs/banking.md
    t = re.sub(r'\s*\b__banked\b', '', t)
    t = re.sub(r'(\b(fixed|literal|register|__xdata|__data|__code|__idata|__bit|__sbit|data)\b|const-|volatile-)\s*', '', t)
    t = re.sub(r'\s+', ' ', t).replace(' ,', ',').replace('( ', '(').replace(' )', ')')
    return t.strip()


def main():
    d = [x for x in sys.argv[1:] if not x.startswith('--')][0]
    defs, mods = {}, {}
    calls = []
    for p in sorted(glob.glob(os.path.join(d, '*.ast'))):
        for f in A.load(p):
            m = re.match(r'FUNCTION \(_?\w+=0x[0-9a-f]+\) type \((.*)\) args \((.*)\)\s*$', f.header)
            if m:
                defs[f.name] = norm('%s function (%s)' % (m.group(1), m.group(2)))
                mods[f.name] = f.module
            for n in A.walk(f.root):
                if n.kind == 'CALL' and n.kids and n.kids[0].kind == 'SYMBOL' and n.kids[0].type:
                    t = n.kids[0].type
                    if 'function' not in t:
                        continue
                    calls.append((n.kids[0].sym, norm(t), f.module, f.name, n.first_line()))
    rows, seen = [], set()
    for (sym, t, mod, fn, site) in calls:
        if sym not in defs:
            continue
        dt = defs[sym]
        ct = re.sub(r'\s*fixed\s*$', '', t)
        if ct != dt and (sym, ct) not in seen:
            seen.add((sym, ct))
            rows.append({'class': 'proto', 'function': sym, 'defined_in': mods[sym], 'definition': dt,
                         'caller_module': mod, 'caller': fn, 'caller_view': ct, 'site': site})
    for r in rows:
        print('%(function)s: def %(definition)s | %(caller)s sees %(caller_view)s @ %(site)s' % r)
    print('# gate_proto: %d calls checked against %d definitions, %d mismatching views' % (len(calls), len(defs), len(rows)))
    if '--csv' in sys.argv:
        with open(sys.argv[sys.argv.index('--csv') + 1], 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=['class', 'function', 'defined_in', 'definition', 'caller_module', 'caller', 'caller_view', 'site'])
            w.writeheader(); w.writerows(rows)
    sys.exit(1 if rows else 0)


if __name__ == '__main__':
    main()
