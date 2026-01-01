#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_isrshared.py AST_DIR THREADS_JSON [--csv OUT]

Coding rule 6: globals referenced by the main thread and by an interrupt thread (or by two interrupt threads)
that are not volatile. SDCC propagates / caches a value inside a function, so a main-loop read of a handler-
written global that is not volatile can turn into a constant ('clr x / sjmp .' hang).
Thread sets come from THREADS_JSON (threads_of['module:function'], tools/gates/threads.py). For each shared
non-volatile global, every main-thread READ is located and marked LOOP if the reading function reads it inside a
loop that contains no call (the pattern SDCC can turn into a constant / register loop) -> BROKEN candidate;
other reads -> SUSPECT (value may be stale within one function only). Exit 1 if any LOOP site (gate)."""
import sys, os, glob, json, csv, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sdccast as A

WRITE_PARENTS = ('ASSIGN(=)', 'pre-INC_OP', 'post-INC_OP', 'pre-DEC_OP', 'post-DEC_OP')


def is_write(n):
    p, c = n.parent, n
    # climb member / array access: a write to st.x or a[i] writes the global
    while p is not None and p.kind in ('PTR_ACCESS', 'ARRAY_OP', 'ADDRESS_OF') and p.kids and p.kids[0] is c:
        if p.kind == 'ADDRESS_OF':
            return None          # address taken: unknown use
        c, p = p, p.parent
    if p is not None and (p.kind.startswith('ASSIGN') or p.kind in WRITE_PARENTS) and p.kids and p.kids[0] is c:
        return True
    return False


def loop_ranges(f):
    """(label-based) loops: SDCC lowers while/for/do to LABEL _whilecontinue_N ... GOTO _whilecontinue_N /
    LABEL _dobody_N ... IF ... goto _dobody_N / _forcond. Return list of (start_index, end_index, has_call)."""
    seq = list(A.walk(f.root))
    pos = {id(n): i for i, n in enumerate(seq)}
    labels = {}
    for i, n in enumerate(seq):
        if n.kind == 'LABEL' and n.kids and n.kids[0].sym:
            labels[n.kids[0].sym] = i
    loops = []
    for i, n in enumerate(seq):
        tgt = None
        if n.kind == 'GOTO' and n.kids and n.kids[0].sym:
            tgt = n.kids[0].sym
        elif n.kind in ('NE(!=)', 'EQ(==)') and 'goto' in n.text:
            tgt = n.text.split('goto')[-1].strip()
        if tgt and tgt in labels and labels[tgt] < i:
            s = labels[tgt]
            has_call = any(seq[j].kind == 'CALL' for j in range(s, i + 1))
            loops.append((s, i, has_call))
    return seq, pos, loops


def main():
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    d, tj = a[0], a[1]
    th = json.load(open(tj))['threads_of']
    files = sorted(glob.glob(os.path.join(d, '*.ast')))
    refs = collections.defaultdict(list)     # sym -> [(thread set, module:func, node, write?)]
    vol = {}
    funcs = {}
    for p in files:
        for f in A.load(p):
            key = '%s:%s' % (f.module, f.name)
            ts = th.get(key)
            if not ts:
                continue
            funcs[key] = f
            for n in A.walk(f.root):
                if n.kind != 'SYMBOL' or not n.sym or not n.type or 'function' in n.type:
                    continue
                if 'L0:0 B0' not in n.text:
                    continue          # not a global (static locals carry L>0)
                vol.setdefault(n.sym, 'volatile' in n.type)
                refs[n.sym].append((tuple(ts), key, n, is_write(n)))
    shared = {}
    for s, lst in refs.items():
        threads = set(t for r in lst for t in r[0])
        isr = [t for t in threads if t != 'main']
        if not vol.get(s) and (('main' in threads and isr) or len(isr) > 1):
            shared[s] = (sorted(threads), lst)
    rows = []
    loopcache = {}
    for s, (ts, lst) in sorted(shared.items()):
        wr_isr = sorted(set(k for (tt, k, n, w) in lst if w and any(t != 'main' for t in tt)))
        wr_main = sorted(set(k for (tt, k, n, w) in lst if w and 'main' in tt))
        for (tt, k, n, w) in lst:
            if w is not False or 'main' not in tt:
                continue
            f = funcs[k]
            if k not in loopcache:
                loopcache[k] = loop_ranges(f)
            seq, pos, loops = loopcache[k]
            i = pos.get(id(n))
            inloop = [l for l in loops if l[0] <= i <= l[1]]
            kind = 'LOOP-NOCALL' if any(not l[2] for l in inloop) else ('LOOP' if inloop else 'READ')
            rows.append({'class': 'isrshared', 'symbol': s, 'threads': ','.join(ts), 'site': n.first_line(),
                         'function': k, 'read_kind': kind, 'written_by_isr': ';'.join(wr_isr[:3]),
                         'written_by_main': ';'.join(wr_main[:3])})
    seen = set()
    for r in rows:
        key = (r['symbol'], r['function'], r['read_kind'])
        if key in seen:
            continue
        seen.add(key)
        print('%(read_kind)-11s %(symbol)-40s %(threads)-22s %(function)s @ %(site)s | isr writes: %(written_by_isr)s' % r)
    print('# shared non-volatile globals: %d: %s' % (len(shared), ' '.join(sorted(shared))))
    if '--csv' in sys.argv:
        with open(sys.argv[sys.argv.index('--csv') + 1], 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()) if rows else ['class'])
            w.writeheader(); w.writerows(rows)
    bad = [r for r in rows if r['read_kind'] == 'LOOP-NOCALL' and r['written_by_isr']]
    print('# gate_isrshared: %d LOOP-NOCALL main reads of ISR-written non-volatile globals' % len(bad))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
