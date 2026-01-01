#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_codebank.py AST_DIR NOI --idir PREPROCESSED_DIR --bankarea ADDR --rst DIR [--csv OUT]

Coding rule 8 (memory space x banking): a pointer to a code-space table passed to a function linked in a
different code bank than the table. MOVC (__code pointer dereference) reads the bank that is mapped while the
callee runs, i.e. the callee's bank (or, for a common-area callee, the caller's bank).
For every CALL argument that is (after casts) a __code array / &__code object / __code pointer variable:
  table bank ('C' = the common area, below --bankarea), callee bank, caller bank: from the .noi symbol address, for
  a static name (not in the .noi) from the relocated listings of --rst.
  OK      callee in the table's bank, or callee in common and caller in the table's bank, or table in common
  CHECK   otherwise (the callee must not use the pointer itself, only pass it on)
  UNRESOLVED  no address of the table (a pointer variable + n: its table is not known here) or of the callee; listed
Exit 1 if any CHECK whose callee uses the pointer: any use of the parameter but as an argument of a further call
(followed to that function), so also a copy that is read later; a callee without C source counts as a user.
Until 2026-12-23 the gate ran with --bankarea 0x10000 (one bank) on the banked image and could find nothing."""
import sys, os, glob, re, csv, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sdccast as A
from imgcheck import CODE_AREAS, load_listings


def load_noi(p):
    addr = {}
    for ln in open(p):
        m = re.match(r'^DEF _(\w+) (0x[0-9A-Fa-f]+)', ln)
        if m:
            addr[m.group(1)] = int(m.group(2), 16)
    return addr


def main():
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    d, noi = a[0], a[1]
    ba = int(sys.argv[sys.argv.index('--bankarea') + 1], 0)
    addr = load_noi(noi)
    static = collections.defaultdict(dict)       # module -> {label of its code and constants: address}
    data = set()                                 # labels of variables (a pointer variable is no table)
    for (mod, lab), (ad, area) in load_listings(sys.argv[sys.argv.index('--rst') + 1])[0].items():
        if area and CODE_AREAS.match(area):
            static[mod][lab] = ad
        else:
            data.add(lab)

    def bank(sym, f):
        """the bank of a name used in function f: 'C', a bank number or None"""
        own = static[f.module]
        if '_' + sym in own:
            v = {own['_' + sym]}
        else:       # a static of the function: _FUNCTION_NAME_level_block
            v = {ad for lab, ad in own.items() if re.match(r'_%s_%s_\d+_\d+$' % (f.name, sym), lab)}
            v = v or ({addr[sym]} if sym in addr and '_' + sym not in data else set())
        b = {'C' if (x & 0xFFFF) < ba else x >> 16 for x in v}
        return b.pop() if len(b) == 1 else None
    funcs = {}
    for p in sorted(glob.glob(os.path.join(d, '*.ast'))):
        for f in A.load(p):
            funcs.setdefault(f.name, f)
    # which pointer parameters each function uses, directly or by passing them on (fixed point)
    idir = sys.argv[sys.argv.index('--idir') + 1] if '--idir' in sys.argv else None
    pmap = {}
    if idir:
        for ip in glob.glob(os.path.join(idir, '**', '*.i'), recursive=True):
            for k, v in A.params_from_i(ip).items():
                pmap.setdefault(k, v)

    def params_of(f):
        return pmap.get(f.name) or [n.sym for n in A.walk(f.root) if n.kind == 'DECLARE'][:1]
    direct, flows = {}, {}
    for name, f in funcs.items():
        ps = params_of(f)
        idx = {s: i for i, s in enumerate(ps)}
        d_, fl, passed = set(), [], set()
        for n in A.walk(f.root):
            if n.kind == 'CALL':
                callee, args = A.args_of_call(n)
                for j, a_ in enumerate(args):
                    x = a_
                    while x.kind in ('CAST', 'ADD', 'SUB') and x.kids:
                        x = x.kids[0]
                    if x.kind == 'SYMBOL' and x.sym in idx and callee is not None and callee.sym:
                        fl.append((idx[x.sym], callee.sym, j))
                        passed.add(id(x))
            elif n.kind == 'SYMBOL' and n.sym in idx and id(n) not in passed:
                d_.add(idx[n.sym])
        direct[name], flows[name] = d_, fl
    uses = {k: set(v) for k, v in direct.items()}

    def used(fn, i):
        return i in uses[fn] if fn in uses else True

    changed = True
    while changed:
        changed = False
        for name, fl in flows.items():
            for (pi, cn, cj) in fl:
                if used(cn, cj) and pi not in uses[name]:
                    uses[name].add(pi)
                    changed = True
    rows = []
    for name, f in funcs.items():
        for n in A.walk(f.root):
            if n.kind != 'CALL':
                continue
            callee, args = A.args_of_call(n)
            cn = callee.sym if callee is not None else None
            if not cn:
                continue
            for i, arg in enumerate(args):
                x = arg
                while x.kind == 'CAST' and x.kids:
                    x = x.kids[0]
                tab = None
                if x.kind == 'SYMBOL' and x.type and '__code' in x.type and '[' in x.type:
                    tab = x.sym
                elif x.kind == 'ADDRESS_OF' and x.kids:
                    y = x.kids[0]
                    while y.kind in ('ARRAY_OP', 'PTR_ACCESS') and y.kids:
                        y = y.kids[0]
                    if y.kind == 'SYMBOL' and y.type and '__code' in y.type:
                        tab = y.sym
                elif x.kind == 'ADD' and x.kids and x.kids[0].kind == 'SYMBOL' and x.kids[0].type and '__code' in x.kids[0].type:
                    tab = x.kids[0].sym
                if not tab:
                    continue
                tb, cb, kb = bank(tab, f), bank(cn, f), bank(name, f)
                if tb is None or cb is None:
                    verdict = 'UNRESOLVED'
                elif tb == 'C' or cb == tb or (cb == 'C' and kb == tb):
                    verdict = 'OK'
                else:
                    verdict = 'CHECK'
                rows.append({'class': 'codebank', 'verdict': verdict, 'site': n.first_line(), 'caller': name,
                             'caller_bank': kb, 'callee': cn, 'callee_bank': cb, 'arg': i, 'table': tab,
                             'table_bank': tb, 'callee_uses': used(cn, i)})
    for r in rows:
        if r['verdict'] != 'OK':
            print('%(verdict)-10s %(table)s[b%(table_bank)s] -> %(callee)s[b%(callee_bank)s] arg %(arg)s from %(caller)s[b%(caller_bank)s] used=%(callee_uses)s @ %(site)s' % r)
    print('# gate_codebank: %d code-table arguments, %d OK, %d CHECK, %d UNRESOLVED' % (
        len(rows), sum(r['verdict'] == 'OK' for r in rows), sum(r['verdict'] == 'CHECK' for r in rows),
        sum(r['verdict'] == 'UNRESOLVED' for r in rows)))
    if '--csv' in sys.argv:
        with open(sys.argv[sys.argv.index('--csv') + 1], 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()) if rows else ['class'])
            w.writeheader(); w.writerows(rows)
    sys.exit(1 if any(r['verdict'] == 'CHECK' and r['callee_uses'] for r in rows) else 0)


if __name__ == '__main__':
    main()
