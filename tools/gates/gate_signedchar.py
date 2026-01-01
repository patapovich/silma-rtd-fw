#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_signedchar.py AST_DIR [--csv OUT]

Coding rule 5: plain 'char' is UNSIGNED in SDCC 4.x unless --fsigned-char (the build does not pass it). Every
value of plain-char type in a compiled function is reported with how it is used: widening cast (sign vs zero
extension), comparison, division, right shift, or plain byte use. Exit 1 if any plain-char value is widened /
compared / divided / shifted (the uses where signedness changes the result): write 'signed char' or uint8_t."""
import sys, os, glob, csv
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sdccast as A

SENSITIVE = ('LT(<)', 'GT(>)', 'LE(<=)', 'GE(>=)', 'EQ(==)', 'NE(!=)', 'DIV', 'MOD', 'RIGHT_SHIFT')


def main():
    d = [x for x in sys.argv[1:] if not x.startswith('--')][0]
    rows = []
    for p in sorted(glob.glob(os.path.join(d, '*.ast'))):
        for f in A.load(p):
            for n in A.walk(f.root):
                if n.kind == 'DECLARE' and A.is_plain_char(n.type):
                    rows.append({'class': 'signedchar', 'kind': 'declaration', 'function': f.name, 'site': n.first_line(), 'detail': n.sym})
                if n.kind == 'CAST' and A.is_plain_char(n.ftype):
                    w = A.scalar_size(n.ttype)
                    if w and w > 1 or (n.ttype and 'float' in n.ttype):
                        rows.append({'class': 'signedchar', 'kind': 'widening', 'function': f.name, 'site': n.first_line(),
                                     'detail': 'char -> %s' % n.ttype})
                if n.kind in SENSITIVE and any(A.is_plain_char(k.type) for k in n.kids):
                    rows.append({'class': 'signedchar', 'kind': 'sensitive-op', 'function': f.name, 'site': n.first_line(),
                                 'detail': n.kind})
    for r in rows:
        print('%(kind)-13s %(function)-36s %(site)s %(detail)s' % r)
    bad = [r for r in rows if r['kind'] != 'declaration']
    print('# gate_signedchar: %d plain-char declarations, %d signedness-sensitive uses' % (len(rows) - len(bad), len(bad)))
    if '--csv' in sys.argv:
        with open(sys.argv[sys.argv.index('--csv') + 1], 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=['class', 'kind', 'function', 'site', 'detail'])
            w.writeheader(); w.writerows(rows)
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
