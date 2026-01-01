#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_narrow.py AST_DIR [--csv OUT]

Coding rule 4 (SDCC defect): SDCC 4.6.5 #17339 narrows an expression to the width of its final use BEFORE it
turns '(x >> k) & m' into GETBYTE / GETWORD / GETABIT, so the byte / bit is taken from an operand that has
already been cut down, e.g. GETBYTE(OR(buf[3], 0) [unsigned-char], 16) = 0, where C takes byte k/8 of the
full-width value. Seen as 'warning 116: left shifting more than size of object changed to zero' on some (not
all) sites. Triggered by values composed from bytes with << and | and then split again.

Reports every GETBYTE / GETWORD / GETABIT / RIGHT_SHIFT / LEFT_SHIFT whose constant bit offset / count is >= the
width of the operand type as the AST carries it (the operand is then provably zero or the shift is a no-op
mistake), plus GETBYTE/GETWORD whose offset + width exceeds the operand width. Exit 1 if any (gate)."""
import sys, os, glob, csv
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sdccast as A


def const_val(n):
    if n.kind == 'CONSTANT':
        import re
        m = re.search(r'value = (-?\d+)', n.text)
        return int(m.group(1)) if m else None
    return None


def width(t):
    s = A.scalar_size(t)
    if s is None:
        if t and '*' in t:
            return 16
        return None
    return 1 if s == 0 else 8 * s


def src_expr(n, depth=0):
    """compact text of a subtree (for the report)"""
    k = n.kind
    if k == 'SYMBOL':
        return n.sym or '?'
    if k == 'CONSTANT':
        v = const_val(n)
        return str(v)
    if k == 'CAST':
        return '(%s)%s' % ((n.ttype or '?').split(' ')[0], src_expr(n.kids[0], depth + 1) if n.kids else '?')
    if k == 'ARRAY_OP' and len(n.kids) == 2:
        return '%s[%s]' % (src_expr(n.kids[0]), src_expr(n.kids[1]))
    if depth > 6:
        return '...'
    return '%s(%s)' % (k, ', '.join(src_expr(c, depth + 1) for c in n.kids))


def scan(files):
    out = []
    for path in files:
        for f in A.load(path):
            for n in A.walk(f.root):
                if n.kind not in ('GETBYTE', 'GETWORD', 'GETABIT', 'RIGHT_SHIFT', 'LEFT_SHIFT') or len(n.kids) != 2:
                    continue
                k = const_val(n.kids[1])
                w = width(n.kids[0].type)
                if k is None or w is None:
                    continue
                need = {'GETBYTE': 8, 'GETWORD': 16, 'GETABIT': 1}.get(n.kind, 1)
                bad = False
                if n.kind == 'LEFT_SHIFT':
                    bad = k >= width(n.type) if width(n.type) else False
                else:
                    bad = k + need > w
                if bad and n.kids[0].kind != 'CONSTANT':
                    out.append({'class': 'narrow', 'module': f.module, 'function': f.name, 'site': n.first_line(),
                                'node': n.kind, 'offset': k, 'operand_type': n.kids[0].type,
                                'expr': src_expr(n)[:200]})
    return out


def main():
    d = [a for a in sys.argv[1:] if not a.startswith('--')][0]
    files = sorted(glob.glob(os.path.join(d, '*.ast')))
    hits = scan(files)
    for h in hits:
        print('%(site)s | %(function)s | %(node)s offset %(offset)s of %(operand_type)s | %(expr)s' % h)
    if '--csv' in sys.argv:
        with open(sys.argv[sys.argv.index('--csv') + 1], 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=['class', 'module', 'function', 'site', 'node', 'offset', 'operand_type', 'expr'])
            w.writeheader(); w.writerows(hits)
    print('# gate_narrow: %d site(s) in %d module(s)' % (len(hits), len(files)))
    sys.exit(1 if hits else 0)


if __name__ == '__main__':
    main()
