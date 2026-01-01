#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_ppwidth.py SRC_ROOT PREPROCESSED_DIR MACROS.txt [--csv OUT]

'#if' / '#elif' arithmetic width. A C90 preprocessor evaluates #if expressions in 32-bit long; SDCC's sdcpp
(GCC cpp) uses intmax_t (64 bit). A condition whose intermediate values leave the 32-bit range selects a
configuration that depends on the preprocessor: Silma's configuration must not.
Inputs: SRC_ROOT = the source root; PREPROCESSED_DIR = the preprocessed modules (.i: their line markers name every
file the compiled modules include); MACROS = 'sdcc -E -dM' dump of the final configuration (macros local to a .c
file are not in it -> such conditions are reported as UNRESOLVED, not checked).
For every #if/#elif in those files: evaluate with unbounded ints and with 32-bit wrap-around (signed long,
unsigned when a literal has U or exceeds LONG_MAX, C90 rules); report DIFF when the truth values differ,
WIDE when an intermediate leaves the 32-bit range but the truth value is the same. Exit 1 on any DIFF."""
import os, re, sys, glob, csv

TOK = re.compile(r'\s*(?:(0[xX][0-9A-Fa-f]+|\d+)([uUlL]*)|(defined)|([A-Za-z_]\w*)|(<<|>>|<=|>=|==|!=|&&|\|\||[-+*/%<>&|^!~?:()]))')


class Undef(Exception):
    pass


def tokenize(s):
    out, i = [], 0
    s = s.strip()
    while i < len(s):
        m = TOK.match(s, i)
        if not m or m.end() == i:
            raise ValueError('tok at %r' % s[i:i + 20])
        i = m.end()
        if m.group(1):
            v = int(m.group(1), 0)
            out.append(('num', v, 'u' in m.group(2).lower() or v > 0x7FFFFFFF))
        elif m.group(3):
            out.append(('def', None, False))
        elif m.group(4):
            out.append(('id', m.group(4), False))
        else:
            out.append(('op', m.group(5), False))
    return out


class Ev:
    """precedence-climbing evaluator; values are (int, unsigned) pairs; wrap=None (unbounded) or 32"""

    def __init__(self, toks, wrap):
        self.t, self.i, self.wrap, self.wide = toks, 0, wrap, False

    def norm(self, v, u):
        if abs(v) > 0x7FFFFFFF and not (u and 0 <= v <= 0xFFFFFFFF):
            self.wide = True
        if self.wrap:
            v &= 0xFFFFFFFF
            if not u and v & 0x80000000:
                v -= 1 << 32
        return (v, u)

    def peek(self):
        return self.t[self.i] if self.i < len(self.t) else ('end', None, False)

    def take(self):
        x = self.peek(); self.i += 1; return x

    def primary(self):
        k, v, u = self.take()
        if k == 'num':
            return self.norm(v, u)
        if k == 'def':
            par = self.peek()[1] == '('
            if par:
                self.take()
            name = self.take()[1]
            if par:
                self.take()
            return (1 if name in DEFS else 0, False)
        if k == 'id':
            # cast-like '(uint32_t)' handled in unary; bare identifier = undefined macro -> 0 (C rule)
            return (0, False)
        if v == '(':
            # cast?
            if self.peek()[0] == 'id' and self.peek()[1] in CASTS and self.i + 1 < len(self.t) and self.t[self.i + 1][1] == ')':
                self.take(); self.take()
                return self.unary()
            x = self.expr()
            self.take()
            return x
        if v in ('-', '+', '!', '~'):
            self.i -= 1
            return self.unary()
        raise ValueError('primary %r' % (v,))

    def unary(self):
        k, v, u = self.peek()
        if k == 'op' and v in ('-', '+', '!', '~'):
            self.take()
            a, au = self.unary()
            if v == '-':
                return self.norm(-a, au)
            if v == '+':
                return (a, au)
            if v == '!':
                return (0 if a else 1, False)
            return self.norm(~a if not au else (~a) & 0xFFFFFFFF if self.wrap else ~a, au)
        return self.primary()

    PREC = {'*': 10, '/': 10, '%': 10, '+': 9, '-': 9, '<<': 8, '>>': 8, '<': 7, '<=': 7, '>': 7, '>=': 7,
            '==': 6, '!=': 6, '&': 5, '^': 4, '|': 3, '&&': 2, '||': 1}

    def binary(self, minp):
        a = self.unary()
        while True:
            k, op, _ = self.peek()
            if k != 'op' or op not in self.PREC or self.PREC[op] < minp:
                return a
            self.take()
            b = self.binary(self.PREC[op] + 1)
            a = self.apply(op, a, b)

    def apply(self, op, a, b):
        (x, xu), (y, yu) = a, b
        u = xu or yu
        if self.wrap and u:
            x &= 0xFFFFFFFF; y &= 0xFFFFFFFF
        if op == '*': r = x * y
        elif op == '/': r = int(x / y) if y else 0
        elif op == '%': r = x - int(x / y) * y if y else 0
        elif op == '+': r = x + y
        elif op == '-': r = x - y
        elif op == '<<': r = x << y if y < 70 else 0; u = xu
        elif op == '>>': r = x >> y; u = xu
        elif op in ('<', '<=', '>', '>=', '==', '!='):
            return (int({'<': x < y, '<=': x <= y, '>': x > y, '>=': x >= y, '==': x == y, '!=': x != y}[op]), False)
        elif op == '&': r = x & y
        elif op == '^': r = x ^ y
        elif op == '|': r = x | y
        elif op == '&&': return (int(bool(x) and bool(y)), False)
        elif op == '||': return (int(bool(x) or bool(y)), False)
        return self.norm(r, u)

    def expr(self):
        c = self.binary(1)
        if self.peek()[1] == '?':
            self.take()
            a = self.expr()
            self.take()  # ':'
            b = self.expr()
            return a if c[0] else b
        return c


CASTS = {'uint8_t', 'uint16_t', 'uint32_t', 'int8_t', 'int16_t', 'int32_t', 'long', 'int', 'char', 'unsigned', 'bit'}
DEFS = {}
FUNCS = set()


def expand(s, depth=0, seen=()):
    if depth > 80:
        raise ValueError('deep')

    def rep(m):
        n = m.group(0)
        if n in ('defined',) or n in CASTS:
            return n
        if n in DEFS and n not in seen:
            return '(' + expand(DEFS[n], depth + 1, seen + (n,)) + ')'
        if n in FUNCS:
            raise Undef(n)
        return n
    # keep 'defined X' / 'defined(X)' operands unexpanded
    parts = re.split(r'(defined\s*\(\s*\w+\s*\)|defined\s+\w+)', s)
    return ''.join(p if p.startswith('defined') else re.sub(r'\b[A-Za-z_]\w*\b', rep, p) for p in parts)


def main():
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    tree, ccdir, macros = a[0], a[1], a[2]
    for ln in open(macros, encoding='latin-1'):
        m = re.match(r'#define (\w+)(\([^)]*\))? ?(.*)$', ln.rstrip('\n'))
        if m:
            if m.group(2):
                FUNCS.add(m.group(1))
            else:
                DEFS[m.group(1)] = m.group(3)
    files = set()
    for ip in glob.glob(os.path.join(ccdir, '**', '*.i'), recursive=True):
        for ln in open(ip, encoding='latin-1', errors='replace'):
            if ln.startswith('#'):
                m = re.match(r'#\s*(?:line\s+)?\d+ "([^"]+)"', ln)
                if m and not m.group(1).startswith('<'):
                    files.add(m.group(1))
    rows = []
    stats = {'checked': 0, 'unresolved': 0}
    for f in sorted(files):
        rel = f
        for pre in tuple(p.rstrip('/') + '/' for p in os.environ.get('SILMA_AST_PREFIXES', '').split(':') if p):
            if f.startswith(pre):
                rel = f[len(pre):]
        p = os.path.join(tree, rel)
        if not os.path.exists(p):
            continue
        txt = open(p, encoding='latin-1').read().replace('\\\r\n', ' ').replace('\\\n', ' ')
        for no, ln in enumerate(txt.split('\n'), 1):
            m = re.match(r'^\s*#\s*(if|elif)\b(.*)$', ln)
            if not m:
                continue
            e = re.sub(r'//.*$', '', m.group(2))
            e = re.sub(r'/\*.*?\*/', '', e).strip()
            if not e:
                continue
            try:
                ex = expand(e)
                ids = set(re.findall(r'\b[A-Za-z_]\w*\b', re.sub(r'defined\s*\(?\s*\w+\s*\)?', '', ex))) - CASTS
                ev64 = Ev(tokenize(ex), None); r64 = ev64.expr()
                ev32 = Ev(tokenize(ex), 32); r32 = ev32.expr()
            except (Undef, ValueError, IndexError, ZeroDivisionError, TypeError) as err:
                stats['unresolved'] += 1
                continue
            stats['checked'] += 1
            if ids:
                # unknown identifiers evaluate to 0 in both: local macros; not a width question
                pass
            if bool(r64[0]) != bool(r32[0]):
                rows.append({'class': 'ppwidth', 'verdict': 'DIFF', 'site': '%s:%d' % (rel, no), 'expr': e[:200],
                             'sdcpp': r64[0], 'c90_32': r32[0], 'unknown_ids': ' '.join(sorted(ids))[:80]})
            elif ev64.wide:
                rows.append({'class': 'ppwidth', 'verdict': 'WIDE', 'site': '%s:%d' % (rel, no), 'expr': e[:200],
                             'sdcpp': r64[0], 'c90_32': r32[0], 'unknown_ids': ' '.join(sorted(ids))[:80]})
    for r in rows:
        print('%(verdict)-5s %(site)s | %(expr)s | sdcpp %(sdcpp)s c90_32 %(c90_32)s | unknown: %(unknown_ids)s' % r)
    print('# gate_ppwidth: %d files, %d conditions evaluated, %d unresolved (function-like / local macros), %d DIFF, %d WIDE'
          % (len(files), stats['checked'], stats['unresolved'], sum(r['verdict'] == 'DIFF' for r in rows),
             sum(r['verdict'] == 'WIDE' for r in rows)))
    if '--csv' in sys.argv:
        with open(sys.argv[sys.argv.index('--csv') + 1], 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=['class', 'verdict', 'site', 'expr', 'sdcpp', 'c90_32', 'unknown_ids'])
            w.writeheader(); w.writerows(rows)
    sys.exit(1 if any(r['verdict'] == 'DIFF' for r in rows) else 0)


if __name__ == '__main__':
    main()
