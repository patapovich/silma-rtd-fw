#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""threads.py ASM_DIR OUT_DIR [--allow-shared FUNC]...

Call graph of the linked program from the build's assembly (asmscan.py), and the interrupt rules of design:interrupts:
  * roots: the reset vector (thread 'main') and every interrupt vector that jumps to a handler (thread = the
    handler's name), read from the vector table module (the '.org 0xNN' / 'ljmp _handler' pairs);
  * OUT_DIR/threads.json   {"threads_of": {"module:function": [threads]}} for gate_isrshared.py
  * OUT_DIR/cinfo/silma.ci.json   {"isr": {"handler": vector}} for imgcheck.py (G1)
Gate (exit 1):
  ISR-SHARED   a function reachable from a handler is also reachable from main (handler code must be disjoint
               from main-loop code: non-reentrant locals); --allow-shared names audited exceptions
               (register-only routines such as the busy-wait loop)
  ISR-RUNTIME  a handler reaches a routine that is not in the build's own assembly (runtime library helpers:
               multiply, divide, shift, generic pointers, atomic rollback)
  ISR-INDIRECT a handler makes an indirect call
"""
import collections, json, os, re, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asmscan
import seqsites


def vectors(asm_dir):
    """vector number -> handler label, plus the reset target, from absolute code areas ('.area X (ABS,CODE)')"""
    vec, reset = {}, None
    for p in sorted(os.listdir(asm_dir)):
        if not p.endswith('.asm'):
            continue
        org, abs_code = None, False
        for ln in open(os.path.join(asm_dir, p), errors='replace'):
            s = ln.split(';', 1)[0].strip()
            m = re.match(r'^\.area\s+\w+\s*(?:\(([^)]*)\))?', s)
            if m:
                attrs = (m.group(1) or '').upper().replace(' ', '').split(',')
                abs_code = 'ABS' in attrs and 'CODE' in attrs
                org = None
                continue
            if not abs_code:
                continue
            m = re.match(r'^\.org\s+(0x[0-9A-Fa-f]+|\d+)$', s)
            if m:
                org = int(m.group(1), 0)
                continue
            m = re.match(r'^ljmp\s+([A-Za-z_]\w*)$', s)
            if m and org is not None:
                if org == 0:
                    reset = m.group(1)
                elif org >= 3 and (org - 3) % 8 == 0:
                    vec[(org - 3) // 8] = m.group(1)
                org = None
    return vec, reset


def main():
    rows, seq_errs, seq_on = seqsites.check(sys.argv)
    args = sys.argv[1:]
    allow = set()
    while '--allow-shared' in args:
        k = args.index('--allow-shared')
        allow.add(args[k + 1])
        del args[k:k + 2]
    asm_dir, out = args[0], args[1]
    funcs = asmscan.load(asm_dir)
    by = {}
    for f in funcs:
        by.setdefault(f.name, f)
    vec, reset = vectors(asm_dir)
    errs = []
    if reset is None:
        errs.append('NO-RESET   no reset vector found')

    def reach(root):
        seen, st, ext, ind = set(), [root], set(), []
        while st:
            n = st.pop()
            if n in seen:
                continue
            seen.add(n)
            f = by.get(n)
            if f is None:
                ext.add(n)
                continue
            for i in f.ins:
                if i.op in ('jmp',) or (i.op in asmscan.CALLS and not i.args):
                    ind.append((n, i.text))
            for op, t, i in asmscan.calls(f):
                st.append(t)
        return seen, ext, ind

    threads = collections.defaultdict(set)
    main_set, main_ext, _ = reach(reset) if reset else (set(), set(), [])
    for n in main_set:
        threads[n].add('main')
    isr_sets = {}
    for v, h in sorted(vec.items()):
        s, ext, ind = reach(h)
        isr_sets[h] = s
        for n in s:
            threads[n].add(h[1:] if h.startswith('_') else h)
        for e in sorted(ext):
            errs.append('ISR-RUNTIME  %s (vector %d) reaches %s, which is not Silma code' % (h, v, e))
        for fn, t in ind:
            errs.append('ISR-INDIRECT %s (vector %d): %s in %s' % (h, v, t, fn))
        for n in sorted(s & main_set):
            if n in by and n not in allow:
                errs.append('ISR-SHARED   %s is reached by %s (vector %d) and by main' % (n, h, v))
    errs += seq_errs
    isr_fn = set().union(*isr_sets.values()) if isr_sets else set()
    isr_wr = {}         # registers an interrupt handler writes (known addresses of the handlers' closure)
    for f in funcs:
        if f.name in isr_fn:
            for ev, i, d, v in asmscan.track(f, {}):
                if ev == 'wr' and d is not None and not 0xD700 <= d < 0xE800:
                    isr_wr.setdefault(d, f.name)
    for r in rows:     # step tables run in the main context only (seqsites.py, lib/seq.c)
        for fn in r['funcs']:
            nm = fn.split(':')[-1]
            if nm in isr_fn or '_' + nm in isr_fn:
                errs.append('ISR-SEQ      %s: caller %s is reached by an interrupt handler' % (r['where'], fn))
        w = seqsites.written(r)
        if w and w[0] in isr_wr:
            errs.append('ISR-SEQ      %s: 0x%04X is also written by %s (interrupt)' % (r['where'], w[0], isr_wr[w[0]]))
    tj = {}
    for f in funcs:
        ts = sorted(threads.get(f.name, ()))
        if ts:
            nm = f.name[1:] if f.name.startswith('_') else f.name
            tj['%s:%s' % (f.module, nm)] = ts
    os.makedirs(os.path.join(out, 'cinfo'), exist_ok=True)
    with open(os.path.join(out, 'threads.json'), 'w') as fh:
        json.dump({'threads_of': tj}, fh, indent=1, sort_keys=True)
    with open(os.path.join(out, 'cinfo', 'silma.ci.json'), 'w') as fh:
        json.dump({'isr': {(h[1:] if h.startswith('_') else h): v for v, h in vec.items()}}, fh, indent=1)
    for e in errs:
        print(e)
    print('# threads: main reaches %d routines (+%d runtime); handlers %s; %d violations' % (
        len(main_set), len(main_ext), ', '.join('%s(%d) %d' % (h, v, len(isr_sets[h])) for v, h in sorted(vec.items())),
        len(errs)))
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
