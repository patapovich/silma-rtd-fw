#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_bitnot.py AST_DIR [--modules modules.txt] [--csv OUT]

Coding rule 2: '~' (COMPL) or unary '-' (UMINUS) applied to a 1-bit truth value. SDCC promotes the bit
(CAST bit -> char/int), so ~0 = 0xFF.. and ~1 = 0xFE.. are both non-zero ("always true"), and the result is
passed on as a byte/int. Use '!' for a logical NOT.
Operand forms caught (through any chain of CASTs): __bit / _Bool symbol, call of a bit function, comparison or
logical operator result (EQ NE LT GT LE GE AND_OP OR_OP NOT); a bit-field of width 1 is not caught here (int
semantics).
Exit 1 if any site is found (gate)."""
import sys, os, glob, csv
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sdccast as A

BOOLOPS = ('EQ(==)', 'NE(!=)', 'LT(<)', 'GT(>)', 'LE(<=)', 'GE(>=)', 'AND_OP', 'OR_OP', 'NOT', '&&', '||')


def operand_kind(n):
    """strip casts; return description if the operand is a truth value, else None"""
    chain = []
    x = n
    while x.kind == 'CAST' and x.kids:
        chain.append(x)
        if A.is_bit(x.ftype):
            # keep descending to name the source
            pass
        x = x.kids[0]
    if any(A.is_bit(c.ftype) for c in chain) or A.is_bit(x.type):
        if x.kind == 'SYMBOL':
            return 'bit variable %s' % x.sym
        if x.kind == 'CALL':
            return 'bit function %s()' % (x.kids[0].sym if x.kids else '?')
        return 'bit-typed %s' % x.kind
    if x.kind.split('(')[0] in [b.split('(')[0] for b in BOOLOPS]:
        return 'truth value of %s' % x.kind
    return None


def context(n):
    """what consumes the result: walk up through casts"""
    p, child = n.parent, n
    while p is not None and p.kind == 'CAST':
        child, p = p, p.parent
    if p is None:
        return '?'
    if p.kind == 'PARMS' or (p.kind == 'CALL' and child is not p.kids[0]):
        q = p
        while q is not None and q.kind == 'PARMS':
            q = q.parent
        tgt = child.type if child.kind == 'CAST' else n.type
        return 'argument of %s() as %s' % (q.kids[0].sym if q is not None and q.kids else '?', tgt)
    if p.kind.startswith('ASSIGN'):
        return 'assigned to %s (%s)' % (p.kids[0].sym or p.kids[0].kind, p.kids[0].type)
    if p.kind == 'RETURN':
        return 'returned as %s' % p.type
    if p.kind == 'IF':
        return 'if condition'
    return 'operand of %s' % p.kind


def scan(files):
    out = []
    for path in files:
        for f in A.load(path):
            for n in A.walk(f.root):
                if n.kind not in ('COMPL', 'UMINUS') or not n.kids:
                    continue
                k = operand_kind(n.kids[0])
                if k:
                    out.append({'class': 'bitnot', 'module': f.module, 'function': f.name, 'site': n.first_line(),
                                'op': '~' if n.kind == 'COMPL' else '-', 'operand': k, 'use': context(n),
                                'result_type': n.type})
    return out


def main():
    ap = [a for a in sys.argv[1:] if not a.startswith('--')]
    d = ap[0]
    mods = None
    if '--modules' in sys.argv:
        mods = open(sys.argv[sys.argv.index('--modules') + 1]).read().split()
    files = sorted(glob.glob(os.path.join(d, '*.ast')))
    if mods:
        files = [x for x in files if os.path.basename(x)[:-4] in set(mods)]
    hits = scan(files)
    for h in hits:
        print('%(site)s | %(function)s | %(op)s on %(operand)s | %(use)s | result %(result_type)s' % h)
    if '--csv' in sys.argv:
        with open(sys.argv[sys.argv.index('--csv') + 1], 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=list(hits[0].keys()) if hits else ['class'])
            w.writeheader(); w.writerows(hits)
    print('# gate_bitnot: %d site(s) in %d module(s)' % (len(hits), len(files)))
    sys.exit(1 if hits else 0)


if __name__ == '__main__':
    main()
