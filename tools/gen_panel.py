#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_panel.py - a panel profile as a generated table.

Reads spec/edp/panel_profile.tsv and the chip's own rows in spec/chip/<chip>/panel_profile.tsv (one row per value of
struct panel_profile of panel/panel.h, plus the named inputs of the formulas: path, value, meaning; an
'#@ formulas:' header line names their documents) and writes panel_profile.c into the folder of the pair
(tools/target.py pair_dir: board/<board>/ for the board's own panel). A row with the value `panel` or `board` takes its
number from the file of the panel or of the board (hw/, tools/silmalib/values.py). The C file has one named constant per
value with its meaning, a derived value as its formula in C (a macro of the named inputs and the helpers
of panel/panel_expr.h, exact unsigned long long math folded by the compiler) followed by a STATIC_ASSERT against the
value computed here, and the
struct initializer built from those names only. Formulas are parsed with ast over a small grammar (no eval of file
text); every intermediate is checked to stay in 0 .. 2^64 - 1, so the C expression is exact. The transmitter's drive bytes are
those of one level ('#@ drive_for:' of the chip's rows): a pair that asks for another level stops here. The host test
tests/host/test_panel_profile.c computes the derived values again. The member order, kinds and array sizes are read
from struct panel_profile of panel/panel.h (no hand copy); reg: names are checked against chip/<chip>/fields.h, chip: names against
chip/<chip>/chip_dpll_fit.h. The
output goes through the pinned formatter (tools/style/cfmt.py); --check formats a fresh generation the same way and
compares bytes (whitespace-only compare only when no formatter is reachable, with a note).
"""
import argparse
import ast
import csv
import os
import re
import sys
import textwrap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from style import cfmt  # noqa: E402
import target  # noqa: E402
from silmalib import conf, values  # noqa: E402

TARGET = target.load(ROOT)
SPEC = 'spec/edp/panel_profile.tsv'
CHIP_SPEC = 'spec/chip/%s/panel_profile.tsv'
OUT = os.path.join(target.pair_dir(ROOT, TARGET), 'panel_profile.c')
HEADER = 'panel/panel.h'      # struct panel_profile: member order, kinds and array sizes are read from here
FIELDS = 'chip/%s/fields.h' % TARGET.chip
CHIPFIT = 'chip/%s/chip_dpll_fit.h' % TARGET.chip  # chip: rows (tools/gen_consts.py)
CHIPDEFINE = re.compile(r'^#define\s+(CHIP_\w+)\s+(\d+)UL$', re.M)
COMMENT_ONE_LINE = 90         # longest note on one comment line (column limit 100 of .clang-format)
MEMBER = re.compile(r'^\s*(uint8_t|uint16_t)\s+(\w+)(?:\[([^\]]+)\])?;', re.M)
HDEFINE = re.compile(r'^#define\s+(\w+)\s+(0[xX][0-9A-Fa-f]+|\d+)[uU]?\b', re.M)
META = re.compile(r'^#@\s*(\w+):\s*(.*?)\s*$')
LIMIT = {'uint8_t': 0xFF, 'uint16_t': 0xFFFF}
WIDE = 1 << 64                # unsigned long long: the C formulas are exact while every intermediate stays below
BYTE_BITS = 8
HELPERS = {                   # name: (arguments, value, C macro of panel/panel_expr.h)
    'b0': (1, lambda x: x & ((1 << BYTE_BITS) - 1), 'PANEL_B0'),
    'b1': (1, lambda x: (x >> BYTE_BITS) & ((1 << BYTE_BITS) - 1), 'PANEL_B1'),
    'b2': (1, lambda x: (x >> (2 * BYTE_BITS)) & ((1 << BYTE_BITS) - 1), 'PANEL_B2'),
    'rdiv': (2, lambda a, b: (a + a + b) // (b + b), 'PANEL_RDIV'),
    'cdiv': (2, lambda a, b: (a + b - 1) // b, 'PANEL_CDIV'),
}
BINOP = {ast.Add: '+', ast.Sub: '-', ast.Mult: '*', ast.FloorDiv: '/', ast.Mod: '%', ast.LShift: '<<',
         ast.RShift: '>>', ast.BitAnd: '&', ast.BitOr: '|'}
CMPOP = {ast.Eq: '==', ast.LtE: '<=', ast.Lt: '<'}


def die(msg):
    sys.exit('gen_panel: ' + msg)


def cname(path):
    """PANEL_<PATH>; a designated slot 'member.PANEL_<SLOT>_IDX' names itself PANEL_<SLOT>"""
    m = re.match(r'^\w+\.PANEL_(\w+)_IDX$', path)
    return 'PANEL_' + (m.group(1) if m else re.sub(r'\W', '_', path).upper())


def binop(op, a, b, where):
    if op in (ast.FloorDiv, ast.Mod) and b == 0:
        die('%s: division by zero' % where)
    if op in (ast.LShift, ast.RShift) and b >= 64:
        die('%s: shift by %d' % (where, b))
    fn = {ast.Add: lambda: a + b, ast.Sub: lambda: a - b, ast.Mult: lambda: a * b, ast.FloorDiv: lambda: a // b,
          ast.Mod: lambda: a % b, ast.LShift: lambda: a << b, ast.RShift: lambda: a >> b, ast.BitAnd: lambda: a & b,
          ast.BitOr: lambda: a | b}
    n = fn[op]()
    if not 0 <= n < WIDE:
        die('%s: intermediate %d leaves 0 .. 2^64 - 1 (the C formula would not be exact)' % (where, n))
    return n


def calc(node, name, where, formula=True):
    """(value, C text) of an expression node; name(word) -> (value, C text). Formula grammar: + - * // % << >> & |,
    one comparison == <= <, the helpers, names, the numbers 0 and 1. Header grammar (formula=False): + - * / and
    any integer, no helpers."""
    t = type(node)
    if t is ast.Expression:
        return calc(node.body, name, where, formula)
    if t is ast.Constant and type(node.value) is int:
        if formula and node.value not in (0, 1):
            die('%s: a number other than 0 / 1 in a formula (give it a row of its own)' % where)
        return node.value, '%dull' % node.value
    if t is ast.Name:
        return name(node.id)
    if t is ast.BinOp and (type(node.op) in BINOP or (not formula and type(node.op) is ast.Div)):
        op = ast.FloorDiv if type(node.op) is ast.Div else type(node.op)
        (a, ca), (b, cb) = calc(node.left, name, where, formula), calc(node.right, name, where, formula)
        return binop(op, a, b, where), '(%s %s %s)' % (ca, BINOP[op], cb)
    if t is ast.Compare and formula and len(node.ops) == 1 and type(node.ops[0]) in CMPOP:
        (a, ca), (b, cb) = calc(node.left, name, where), calc(node.comparators[0], name, where)
        v = {ast.Eq: a == b, ast.LtE: a <= b, ast.Lt: a < b}[type(node.ops[0])]
        return int(v), '(%s %s %s)' % (ca, CMPOP[type(node.ops[0])], cb)
    if t is ast.Call and formula and type(node.func) is ast.Name and node.func.id in HELPERS and not node.keywords:
        argc, fn, macro = HELPERS[node.func.id]
        if len(node.args) != argc:
            die('%s: %s takes %d arguments' % (where, node.func.id, argc))
        args = [calc(x, name, where) for x in node.args]
        return fn(*[v for v, _ in args]), '%s(%s)' % (macro, ', '.join(c for _, c in args))
    die('%s: %s is not allowed in a formula' % (where, ast.dump(node)[:60]))


def parse(text, where):
    try:
        return ast.parse(text, mode='eval')
    except SyntaxError as e:
        die('%s: formula does not parse: %s' % (where, e.msg))


def read_spec(path, root=ROOT, t=TARGET):
    """(rows by path in file order, meta lines)"""
    rows, meta = {}, {}
    with open(path) as f:
        lines = f.read().splitlines()
    for ln in lines:
        m = META.match(ln)
        if m:
            meta[m.group(1)] = m.group(2)
    try:
        have = {'panel': values.panel(values.read(root, 'panel', t.panel)),
                'board': values.board(values.read(root, 'board', t.board))}
        lines, _ = values.fill(os.path.relpath(path, root), [ln for ln in lines if ln and not ln.startswith('#')], have)
    except (conf.ConfError, ValueError) as e:
        die(str(e))
    for r in csv.DictReader(lines, delimiter='\t'):
        p = r['path']
        if p in rows:
            die('%s: duplicate path %s' % (path, p))
        if not (r['meaning'] or '').strip():
            die('%s: %s has no meaning' % (path, p))
        rows[p] = r
    return rows, meta


def profile(root=ROOT, t=TARGET):
    """the rows of the pair: the common ones and the chip's, those of the two files with their number"""
    chip_spec = CHIP_SPEC % t.chip
    rows, meta = read_spec(os.path.join(root, SPEC), root, t)
    own, own_meta = read_spec(os.path.join(root, chip_spec), root, t)
    twice = [p for p in own if p in rows]
    if twice:
        die('%s: %s is a row of %s too' % (chip_spec, ', '.join(twice), SPEC))
    rows.update(own)
    for k, path, m in (('formulas', SPEC, meta), ('drive_for', chip_spec, own_meta)):
        if k not in m:
            die('%s: no "#@ %s:" header line' % (path, k))
    for part in own_meta['drive_for'].split(','):
        w, _, want = part.strip().partition(' ')
        if w not in rows or int(rows[w]['value'], 0) != int(want, 0):
            die('%s + %s ask for %s %s; the chip\'s drive bytes are known for %s only (%s)' % (
                t.board, t.panel, w, rows.get(w, {}).get('value'), own_meta['drive_for'], chip_spec))
    return rows, meta


def macros(text):
    return {m.group(1): int(m.group(2), 0) for m in HDEFINE.finditer(text)}


def layout(text, hmac):
    """[(member, type, count or None)] of struct panel_profile"""
    m = re.search(r'^struct panel_profile \{(.*?)^\};', text, re.M | re.S)
    if not m:
        die('%s: no struct panel_profile' % HEADER)

    def name(w):
        if w not in hmac:
            die('%s: array size names %s, no number macro' % (HEADER, w))
        return hmac[w], w

    out = []
    for typ, member, count in MEMBER.findall(m.group(1)):
        n = None
        if count:
            where = '%s: array size of %s' % (HEADER, member)
            n = calc(parse(re.sub(r'(\d)[uU]\b', r'\1', count), where), name, where, formula=False)[0]
        out.append((member, typ, n))
    return out


class Gen:
    """one pass: the #defines (one per spec row, the inputs of a formula defined before it) and the initializer of
    struct panel_profile built from their names"""

    def __init__(self, rows, hmac, fmac):
        self.rows, self.hmac, self.fmac = rows, hmac, fmac
        self.defs, self.names, self.vals, self.busy, self.refs = [], {}, {}, set(), set()
        for p in rows:
            if cname(p) in hmac:
                die('%s: name %s is a macro of %s' % (p, cname(p), HEADER))

    def note(self, text):
        if len(text) <= COMMENT_ONE_LINE:
            self.defs.append('/* %s */' % text)
        else:                          # checkpatch block comment form: the formatter would reflow it otherwise
            self.defs.extend(['/*'] + [' * ' + ln for ln in textwrap.wrap(text, COMMENT_ONE_LINE)] + [' */'])

    def ref(self, path, w):
        """(value, C name) of the row w named in the formula or alias of row path"""
        if w == path or w not in self.rows or '.' in w or w in HELPERS:
            die('%s: unknown name %s' % (path, w))
        self.refs.add(w)
        c = self.define(w)
        return self.vals[w], c

    def define(self, path, limit=None):
        """the C name of a row, defined once; a #define with its source and meaning for every row but reg: / chip:"""
        if path not in self.names:
            if path in self.busy:
                die('%s: formula loop' % path)
            self.busy.add(path)
            self.names[path] = self.emit(path)
        n = self.vals[path]
        if limit is not None and not 0 <= n <= limit:
            die('%s: value %d does not fit its member' % (path, n))
        return self.names[path]

    def emit(self, path):
        r, v = self.rows[path], self.rows[path]['value']
        if v.startswith(('reg:', 'chip:')):
            w = v.split(':', 1)[1]
            if w not in self.fmac:
                die('%s: %s is no number of %s or %s' % (path, w, FIELDS, CHIPFIT))
            self.vals[path] = self.fmac[w]
            return w
        if v.startswith('='):
            self.vals[path] = self.ref(path, v[1:])[0]
            return self.names[v[1:]]
        if v.startswith('expr:'):
            e = v[len('expr:'):].strip()
            n, text = calc(parse(e, path), lambda w: self.ref(path, w), path)
            self.note('%s: %s' % (e, r['meaning']))
            self.defs.append('#define %s %s' % (cname(path), text))
            self.defs.append('STATIC_ASSERT(%s == %dull, "%s: value of gen_panel");' % (cname(path), n, cname(path)))
        else:
            try:
                n = int(v, 0)
            except ValueError:
                die('%s: value %s is no integer' % (path, v))
            if not 0 <= n < WIDE:
                die('%s: value %d out of range' % (path, n))
            self.note(r['meaning'])
            self.defs.append('#define %s %sull' % (cname(path), '0x%0*X' % (len(v) - 2, n) if v[:2].lower() == '0x'
                                                     else '%d' % n))
        self.vals[path] = n
        return cname(path)

    def array(self, member, typ, n):
        """the rows member.<index or slot name> in file order; numbered rows count 0, 1, ...; slot names designate"""
        items = [p for p in self.rows if p.startswith(member + '.')]
        idx = [p[len(member) + 1:] for p in items]
        if len(items) != n:
            die('%d rows for %s[%d]' % (len(items), member, n))
        if all(i.isdigit() for i in idx):
            if idx != [str(i) for i in range(n)]:
                die('rows %s do not count 0..%d' % (', '.join(idx), n - 1))
            return '{ ' + ', '.join(self.define(p, LIMIT[typ]) for p in items) + ' }'
        if any(i not in self.hmac for i in idx) or sorted(self.hmac[i] for i in idx) != list(range(n)):
            die('slots %s of %s are not the slots 0..%d of %s' % (', '.join(idx), member, n - 1, HEADER))
        return '{ ' + ', '.join('[%s] = %s' % (i, self.define(p, LIMIT[typ])) for i, p in zip(idx, items)) + ' }'


def gen(header_text, fields_text):
    """the generated C file of the pair"""
    rows, meta = profile()
    hmac = macros(header_text)
    fmac = macros(fields_text)
    fit = any(r['value'].startswith('chip:') for r in rows.values())
    if fit:
        fmac.update({m.group(1): int(m.group(2)) for m in CHIPDEFINE.finditer(read(os.path.join(ROOT, CHIPFIT)))})
    g = Gen(rows, hmac, fmac)
    body = []
    for m, typ, n in layout(header_text, hmac):
        if n is not None:
            body.append('\t.%s = %s,' % (m, g.array(m, typ, n)))
        elif m in rows:
            body.append('\t.%s = %s,' % (m, g.define(m, LIMIT[typ])))
        else:
            die('no row for member %s' % m)
    members = set(p.split('.')[0] for p in rows if '.' in p) | set(m for m, _, _ in layout(header_text, hmac))
    stale = sorted(p for p in rows if p not in g.names or ('.' not in p and p not in members and p not in g.refs))
    if stale:
        die('rows no member or formula uses: %s' % ', '.join(stale))
    head = [
        '// SPDX-License-Identifier: GPL-2.0-or-later',
        '/* Copyright (C) 2026 The Silma authors */',
        '/*',
        ' * Generated by tools/gen_panel.py from the files of the panel and the board in hw/ and from',
        ' * %s and %s: do not edit (make panel).' % (SPEC, CHIP_SPEC % TARGET.chip),
    ] + [' * ' + ln for ln in textwrap.wrap(
        'Profile of the panel. Derived values as formulas of named inputs (%s), each with a static check of the '
        'generator value.' % meta['formulas'],
        COMMENT_ONE_LINE)] + [
        ' */',
    ] + ['#include "chip_dpll_fit.h"'] * fit + [
        '#include "chip_fields.h"',
        '#include "panel/panel.h"',
        '#include "panel/panel_expr.h"',
        '',
    ]
    return '\n'.join(head + g.defs + ['', 'const struct panel_profile CODE panel = {'] + body + ['};', ''])


def squash(t):
    """text without the formatter's freedom: whitespace, macro line continuations, comment reflow"""
    return re.sub(r'\s+', '', re.sub(r'\n[ \t]*\*(?!/)', ' ', t.replace('\\\n', '')))


def read(path):
    with open(path) as f:
        return f.read()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if the committed file is stale')
    a = ap.parse_args()
    out = OUT
    text = gen(read(os.path.join(ROOT, HEADER)), read(os.path.join(ROOT, FIELDS)))
    p = os.path.join(ROOT, out)
    if a.check:
        old = read(p) if os.path.exists(p) else None
        try:
            same = old == cfmt.format_files({out: text})[out]
        except cfmt.NoFormatter as e:
            print('gen_panel: no formatter (%s): whitespace-free compare' % e, file=sys.stderr)
            same = old is not None and squash(old) == squash(text)
        if not same:
            die('stale: %s (run: make panel)' % out)
        print('gen_panel: %s fresh' % out)
        return
    files = cfmt.format_generated({out: text}, 'gen_panel')
    with open(p, 'w') as f:
        f.write(files[out])
    print('gen_panel: wrote %s' % out)


if __name__ == '__main__':
    main()
