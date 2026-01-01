#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_codebank.py AST_DIR NOI --idir PREPROCESSED_DIR [--bankarea 0x10000] [--csv OUT]

Coding rule 8 (memory space x banking): a pointer to a code-space table passed to a function linked in a
different code bank than the table. MOVC (__code pointer dereference) reads the bank that is mapped while the
callee runs, i.e. the callee's bank (or, for a common-area callee, the caller's bank).
For every CALL argument that is (after casts) a __code array / &__code object / __code pointer variable:
  table bank (from the .noi symbol address; 'C' below --bankarea), callee bank, caller bank.
  OK      callee in the table's bank, or callee in common and caller in the table's bank, or table in common
  CHECK   otherwise (the callee must not dereference the pointer itself)
Exit 1 if any CHECK whose callee dereferences a pointer parameter in C (DEREF / ARRAY_OP on a parameter).
Silma M0-M2 is one bank (--bankarea 0x10000: everything is common); the gate guards the later data banks."""
import sys, os, glob, re, csv
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sdccast as A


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
    ba = int(sys.argv[sys.argv.index('--bankarea') + 1], 0) if '--bankarea' in sys.argv else 0x2A00
    addr = load_noi(noi)

    def bank(sym):
        v = addr.get(sym)
        if v is None:
            return None
        return 'C' if (v & 0xFFFF) < ba else v >> 16
    funcs = {}
    for p in sorted(glob.glob(os.path.join(d, '*.ast'))):
        for f in A.load(p):
            funcs.setdefault(f.name, f)
    # which pointer parameters each function dereferences in C, directly or by passing them on (fixed point)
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
        d_, fl = set(), []
        for n in A.walk(f.root):
            if n.kind in ('DEREF', 'ARRAY_OP', 'PTR_ACCESS') and n.kids:
                x = n.kids[0]
                while x.kind in ('CAST', 'ADD', 'SUB') and x.kids:
                    x = x.kids[0]
                if x.kind == 'SYMBOL' and x.sym in idx and x.type and '*' in x.type:
                    d_.add(idx[x.sym])
            if n.kind == 'CALL':
                callee, args = A.args_of_call(n)
                for j, a_ in enumerate(args):
                    x = a_
                    while x.kind in ('CAST', 'ADD', 'SUB') and x.kids:
                        x = x.kids[0]
                    if x.kind == 'SYMBOL' and x.sym in idx and callee is not None and callee.sym:
                        fl.append((idx[x.sym], callee.sym, j))
        direct[name], flows[name] = d_, fl
    derefs = {k: set(v) for k, v in direct.items()}
    changed = True
    while changed:
        changed = False
        for name, fl in flows.items():
            for (pi, cn, cj) in fl:
                if cj in derefs.get(cn, ()) and pi not in derefs[name]:
                    derefs[name].add(pi)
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
                tb, cb, kb = bank(tab), bank(cn), bank(name)
                if tb is None or cb is None:
                    verdict = 'UNRESOLVED'
                elif tb == 'C' or cb == tb or (cb == 'C' and kb == tb):
                    verdict = 'OK'
                else:
                    verdict = 'CHECK'
                rows.append({'class': 'codebank', 'verdict': verdict, 'site': n.first_line(), 'caller': name,
                             'caller_bank': kb, 'callee': cn, 'callee_bank': cb, 'arg': i, 'table': tab,
                             'table_bank': tb, 'callee_derefs_param': i in derefs.get(cn, ())})
    for r in rows:
        if r['verdict'] != 'OK':
            print('%(verdict)-10s %(table)s[b%(table_bank)s] -> %(callee)s[b%(callee_bank)s] arg %(arg)s from %(caller)s[b%(caller_bank)s] deref=%(callee_derefs_param)s @ %(site)s' % r)
    print('# gate_codebank: %d code-table arguments, %d OK, %d CHECK, %d UNRESOLVED' % (
        len(rows), sum(r['verdict'] == 'OK' for r in rows), sum(r['verdict'] == 'CHECK' for r in rows),
        sum(r['verdict'] == 'UNRESOLVED' for r in rows)))
    if '--csv' in sys.argv:
        with open(sys.argv[sys.argv.index('--csv') + 1], 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()) if rows else ['class'])
            w.writeheader(); w.writerows(rows)
    sys.exit(1 if any(r['verdict'] == 'CHECK' and r['callee_derefs_param'] for r in rows) else 0)


if __name__ == '__main__':
    main()
