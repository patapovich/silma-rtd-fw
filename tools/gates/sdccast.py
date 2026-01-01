#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""sdccast.py - parser for SDCC '--dump-ast' output (typed front-end AST after decorateType).

Produce the dumps with the same compiler + flags as the build, from the build's preprocessed sources:
    sdcc <build flags> -S --dump-ast -o M.asm M.c > M.ast   (M.c = the preprocessed module)
(tools/gates/run_gates.sh does this for every module of a Silma build.)

Line format:  <file>:<line>:<2 spaces per depth><NODE text> [type (T)] | CAST ... from type (A) to type (B)
FUNCTION header lines start a function. Blocks '{ Lx:y Bz' / '}' are nodes too (children = statements).

API: load(path) -> list of Func(name, rtype, args, root); Node(kind, text, type, ftype, ttype, file, line, kids,
parent); helpers sizeof_t(type), is_char/is_bit, walk(node), src(node) = 'file:line' (tree-relative).
"""
import re, os, gzip

LINE = re.compile(r'^(.*?):(-?\d+):( *)(.*)$')
TREE_PREFIXES = tuple(p.rstrip('/') + '/' for p in os.environ.get('SILMA_AST_PREFIXES', '').split(':') if p)


def paren(s, i):
    """s[i] == '(' -> index after the matching ')'"""
    d = 0
    for j in range(i, len(s)):
        if s[j] == '(':
            d += 1
        elif s[j] == ')':
            d -= 1
            if d == 0:
                return j + 1
    return len(s)


def grab_type(s, key):
    k = s.find(key)
    if k < 0:
        return None
    i = k + len(key)
    while i < len(s) and s[i] == ' ':
        i += 1
    if i >= len(s) or s[i] != '(':
        return None
    e = paren(s, i)
    return s[i + 1:e - 1]


class Node:
    __slots__ = ('kind', 'text', 'type', 'ftype', 'ttype', 'file', 'line', 'kids', 'parent', 'depth', 'func', 'sym')

    def __init__(self, text, file, line, depth):
        self.text, self.file, self.line, self.depth = text, file, line, depth
        self.kids, self.parent, self.func = [], None, None
        t = text
        if t.startswith('DECLARE SYMBOL'):
            self.kind = 'DECLARE'
        elif t.startswith('{'):
            self.kind = 'BLOCK'
        elif t.startswith('}'):
            self.kind = 'ENDBLOCK'
        else:
            self.kind = t.split(' ', 1)[0]
        self.sym = None
        if self.kind in ('SYMBOL', 'DECLARE'):
            m = re.search(r'\(L\d+:\d+ B\d+ (\w+)=', t)
            if m:
                self.sym = m.group(1)
        if self.kind == 'CAST':
            self.ftype = grab_type(t, 'from type')
            self.ttype = grab_type(t, 'to type')
            self.type = self.ttype
        else:
            self.ftype = self.ttype = None
            k = t.rfind(' type (')
            # the node's own type is the LAST top-level 'type (...)' (function types nest)
            self.type = None
            m = re.search(r'\) type \(', t) or re.search(r'^\S+ type \(', t)
            if ' type (' in t:
                # first ' type (' after the node header
                i = t.find(' type (')
                self.type = grab_type(t, ' type') if i >= 0 else None
                # for SYMBOL lines the header contains '(L.. @ ..)' before ' type ('
                j = t.find(') type (')
                if j >= 0:
                    self.type = grab_type(t[j + 1:], ' type')

    def src(self):
        f = self.file
        for p in TREE_PREFIXES:
            if f.startswith(p):
                f = f[len(p):]
        return '%s:%d' % (f, self.line)

    def first_line(self):
        """nearest real source line (some nodes carry line 0)"""
        n = self
        while n is not None and (n.line <= 0 or n.file == '(null)'):
            n = n.parent
        if n is None:
            for d in walk(self):
                if d.line > 0 and d.file != '(null)':
                    return d.src()
            return '?'
        return n.src()

    def __repr__(self):
        return '<%s %s %s>' % (self.kind, self.type, self.src())


class Func:
    __slots__ = ('name', 'header', 'root', 'module')

    def __init__(self, name, header, module):
        self.name, self.header, self.module = name, header, module
        self.root = Node('{ FUNC', '(null)', 0, -1)
        self.root.kind = 'FUNCROOT'


def load(path):
    op = gzip.open if path.endswith('.gz') else open
    module = os.path.basename(path).split('.')[0]
    funcs, cur, stack = [], None, None
    with op(path, 'rt', errors='replace') as fh:
        for raw in fh:
            raw = raw.rstrip('\n')
            if raw.startswith('FUNCTION ('):
                m = re.match(r'FUNCTION \(_?(\w+)=', raw)
                cur = Func(m.group(1) if m else '?', raw, module)
                funcs.append(cur)
                stack = [cur.root]
                continue
            if cur is None or raw.startswith('tree ('):
                continue
            m = LINE.match(raw)
            if not m:
                continue
            f, ln, ind, text = m.group(1), int(m.group(2)), m.group(3), m.group(4)
            depth = len(ind) // 2
            n = Node(text, f, ln, depth)
            n.func = cur
            while len(stack) > 1 and stack[-1].depth >= depth:
                stack.pop()
            n.parent = stack[-1]
            stack[-1].kids.append(n)
            stack.append(n)
    return funcs


def walk(n):
    st = [n]
    while st:
        x = st.pop()
        yield x
        st.extend(reversed(x.kids))


def args_of_call(call):
    """CALL node -> (callee SYMBOL/expr node, [arg nodes]) (PARMS is a right-nested list)."""
    if not call.kids:
        return None, []
    callee, rest = call.kids[0], call.kids[1:]
    out = []
    while rest:
        a = rest[0]
        if a.kind == 'PARMS':
            rest = a.kids
            continue
        out.append(a)
        rest = rest[1:]
    return callee, out


BASE = re.compile(r'^(?:const-|volatile-|restrict-)*(signed-|unsigned-)?(char|short|int|long-long|long|float|bit|_Bool|void)\b(?:-int)?')


def base_scalar(t):
    """type string -> (signedness, base) of a non-pointer scalar type, else None"""
    if t is None or '*' in t or 'function' in t or t.startswith(('struct', 'union')) or '[' in t:
        return None
    t2 = re.sub(r'^(const-|volatile-)+', '', t)
    m = re.match(r'(signed-|unsigned-)?(long-long|long|short|int|char|float|bit|_Bool|void)', t2)
    if not m:
        return None
    return (m.group(1) or '', m.group(2))


def is_plain_char(t):
    b = base_scalar(t)
    return b is not None and b == ('', 'char') and 'bitfield' not in t


def is_bit(t):
    b = base_scalar(t)
    return b is not None and b[1] in ('bit', '_Bool')


SIZES = {'char': 1, 'bit': 0, '_Bool': 1, 'short': 2, 'int': 2, 'long': 4, 'long-long': 8, 'float': 4, 'void': 0}


def scalar_size(t):
    b = base_scalar(t)
    return SIZES.get(b[1]) if b else None


def is_signed_scalar(t):
    b = base_scalar(t)
    if not b:
        return None
    if b[1] in ('bit', '_Bool', 'void'):
        return False
    if b[1] == 'char':
        return b[0] == 'signed-'          # plain char = unsigned under SDCC 4.x defaults
    if b[1] == 'float':
        return True
    return b[0] != 'unsigned-'


def pointee(t):
    """'unsigned-int __xdata* fixed' -> 'unsigned-int __xdata' (outermost pointer level)"""
    if t is None or '*' not in t or 'function' in t:
        return None
    i = t.rfind('*')
    return t[:i].strip()


SRCLINES = {}


def srcline(tree_root, rel, line):
    """read one line of the tree source (laptop copy or CT path)"""
    key = (tree_root, rel)
    if key not in SRCLINES:
        p = os.path.join(tree_root, rel)
        try:
            SRCLINES[key] = open(p, encoding='latin-1').read().split('\n')
        except OSError:
            SRCLINES[key] = []
    L = SRCLINES[key]
    return L[line - 1].strip() if 0 < line <= len(L) else ''


DEF_RE_CACHE = {}


def params_from_i(ifile):
    """function name -> [parameter names] from the definitions in a preprocessed source (.i)"""
    if ifile in DEF_RE_CACHE:
        return DEF_RE_CACHE[ifile]
    txt = open(ifile, encoding='latin-1', errors='replace').read()
    txt = re.sub(r'^#.*$', '', txt, flags=re.M)
    out = {}
    for m in re.finditer(r'\b(\w+)\s*\(([^()]*(?:\([^()]*\)[^()]*)*)\)\s*(?:__\w+(?:\s*\([^)]*\))?\s*)*\{', txt):
        name, plist = m.group(1), m.group(2)
        if name in ('if', 'while', 'for', 'switch', 'return', 'sizeof'):
            continue
        ps = []
        if plist.strip() not in ('', 'void'):
            for piece in plist.split(','):
                mm = re.search(r'(\w+)\s*(?:\[[^\]]*\])*\s*$', piece.strip())
                if mm:
                    ps.append(mm.group(1))
        out.setdefault(name, ps)
    DEF_RE_CACHE[ifile] = out
    return out
