#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_rdorder.py AST_DIR ASM_DIR [--csv OUT]

Coding rule 3: order of volatile register reads inside one C expression. C leaves operand order open, and
latched register groups (counters read MSB-first, read-to-clear flags) depend on it.
For every C source line: the source-order list of constant-address volatile XDATA reads (AST pre-order, reads
only: DEREF of a constant address that is not the left side of an assignment) vs the order of
'mov dptr,#ADDR / [inc dptr] / movx a,@dptr' reads in the SDCC asm block of that line (ASM_DIR/<module>.asm,
built with --fverbose-asm). Lines whose read sequences differ (same addresses, other order) are reported with
the addresses. Exit 1 if any. Reads through called functions and pointers are not seen here: read such
registers into locals, one statement each."""
import sys, os, glob, re, csv, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sdccast as A

CL = re.compile(r'^;\s+(\S.*?\.c):(\d+):')


def const_val(n):
    m = re.search(r'value = (-?\d+)', n.text)
    return int(m.group(1)) if m else None


def ast_reads(path):
    per = collections.OrderedDict()
    for f in A.load(path):
        for n in A.walk(f.root):
            if n.kind != 'DEREF' or not n.kids or n.kids[0].kind != 'CONSTANT':
                continue
            if not n.type or 'volatile' not in n.type or '__xdata' not in n.type:
                continue
            p = n.parent
            if p is not None and p.kind.startswith('ASSIGN') and p.kids and p.kids[0] is n and p.kind == 'ASSIGN(=)':
                continue      # pure write
            per.setdefault((f.name, n.first_line()), []).append(const_val(n.kids[0]))
    return per


def asm_reads(path):
    per = collections.OrderedDict()
    cur, dptr, fn = None, None, None
    for ln in open(path, errors='replace'):
        m = CL.match(ln)
        if m:
            cur = '%s:%s' % (m.group(1), m.group(2)); dptr = None
            continue
        mm = re.match(r'^;\s+function\s+(\w+)', ln)
        if mm:
            fn = mm.group(1)
        s = ln.split(';')[0].strip()
        if not s or cur is None:
            continue
        m = re.match(r'mov\s+dptr,#(0x[0-9a-fA-F]+|\d+)$', s)
        if m:
            dptr = int(m.group(1), 0); continue
        if s == 'inc\tdptr' or re.match(r'inc\s+dptr$', s):
            dptr = dptr + 1 if dptr is not None else None; continue
        m = re.match(r'mov\s+(dpl|dph),#(0x[0-9a-fA-F]+|\d+)$', s)
        if m and dptr is not None:
            v = int(m.group(2), 0)
            dptr = (dptr & 0xFF00) | v if m.group(1) == 'dpl' else (dptr & 0x00FF) | (v << 8)
            continue
        m = re.match(r'(inc|dec)\s+(dpl|dph)$', s)
        if m and dptr is not None:
            step = 1 if m.group(1) == 'inc' else -1
            if m.group(2) == 'dpl':
                dptr = (dptr & 0xFF00) | ((dptr + step) & 0xFF)
            else:
                dptr = (dptr + (step << 8)) & 0xFFFF
            continue
        if re.match(r'movx\s+a,@dptr$', s):
            if dptr is not None:
                per.setdefault((fn, cur), []).append(dptr)
            continue
        if re.match(r'(lcall|ljmp|acall|ajmp|mov\s+dptr|movc|pop\s+dp[lh]|mov\s+dp[lh]|xch\s+a,dp[lh]|.*\bdp[lh]\b\s*$)', s) or re.search(r'\bdp[lh]\b', s.split(',')[0]):
            dptr = None
    return per


def main():
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    d, ccdir = a[0], a[1]
    rows = []
    total = 0
    for p in sorted(glob.glob(os.path.join(d, '*.ast'))):
        mod = os.path.basename(p)[:-4]
        asm = os.path.join(ccdir, mod + '.asm')
        if not os.path.exists(asm):
            continue
        ar = ast_reads(p)
        mr = asm_reads(asm)
        # index asm by (function, line)
        for (fname, site), seq in ar.items():
            if len(seq) < 2 or len(set(seq)) < 2:
                continue
            total += 1
            got = mr.get((fname, site))
            if got is None:
                continue
            # compare the order of first occurrences of the addresses both lists share
            common = [x for x in seq if x in got]
            def firsts(l):
                o = []
                for x in l:
                    if x in common and x not in o:
                        o.append(x)
                return o
            s1, s2 = firsts(seq), firsts(got)
            if s1 != s2:
                rows.append({'class': 'rdorder', 'module': mod, 'function': fname, 'site': site,
                             'source_order': ' '.join('%04X' % x for x in s1), 'sdcc_order': ' '.join('%04X' % x for x in s2)})
    for r in rows:
        print('%(site)s | %(function)s | source %(source_order)s | sdcc %(sdcc_order)s' % r)
    print('# gate_rdorder: %d lines with >= 2 distinct volatile register reads, %d in a different order' % (total, len(rows)))
    if '--csv' in sys.argv:
        with open(sys.argv[sys.argv.index('--csv') + 1], 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=['class', 'module', 'function', 'site', 'source_order', 'sdcc_order'])
            w.writeheader(); w.writerows(rows)
    sys.exit(1 if rows else 0)


if __name__ == '__main__':
    main()
