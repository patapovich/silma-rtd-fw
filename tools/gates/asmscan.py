#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""asmscan.py - shared reader of the build's assembly (SDCC --fverbose-asm output and Silma's .s modules).

Used by threads.py, gate_neverwrite.py and gate_speccov.py.

load(asm_dir) -> list of Func(module, name, area, ins), where ins = [Ins(op, args, text, line, src, stext)].
Only code areas (HOME, CSEG, HICODE, BANK1, GSINIT*, GSFINAL) are read; a function starts at a global label (not
'NNNNN$').
'src' is the C source line of the instruction ('file:line') when the compiler wrote one, 'stext' its text.

track2(func, syms) walks the instructions of one function in order with sets of possible values for A, C,
R0-R7, DPL and DPH, and yields the memory events (see its docstring): a MOVX through DPTR carries a Target (one
address, a set of addresses or ranges, or 'unresolved' when DPH is not known). It follows the DPTR arithmetic
SDCC emits: 'inc dptr', 'inc/dec dpl/dph' (register tracking replaces 'mov dptr,#X' by 'dec dpl' when DPTR is
X + 1), 'mov dpl/dph,A/Rn' and the 'add a,#lo(sym) / addc a,#hi(sym)' index pattern.
track(func, syms) is the older view of the same walk with the one known DPTR / A value or None.
cfg(func) gives the successor lists of the instructions (for path checks such as the SCL-hold rule).
Knowledge is dropped at every label (a branch can arrive there), after every call and unconditional jump.
syms: symbol -> address (from the .noi and the listings), used to resolve '#_sym' and '#(_sym + 0x0004)'.
"""
import os, re, glob

CODE_AREAS = re.compile(r'^(HOME|CSEG|HICODE|BANK\d+|GSINIT\d*|GSFINAL|VECTOR)$')   # BANK1: code bank 1 (docs/banking.md)
AREA = re.compile(r'^\s*\.area\s+(\w+)')
LABEL = re.compile(r'^([A-Za-z_][\w]*)::?(.*)$')
LOCAL = re.compile(r'^(\d+\$):(.*)$')
SRCL = re.compile(r'^;\s+(\S.*?\.[ch]):(\d+):\s?(.*)$')  # .h: inline hooks (kernel/int1_dbg.h)
NUM = re.compile(r'^(0x[0-9A-Fa-f]+|\d+)$')
RST_LABEL = re.compile(r'^([A-Za-z_][\w]*)::?\s*(?:;.*)?$')
RST_EQUATE = re.compile(r'^([A-Za-z_][\w]*)\s*==?')


class Ins:
    __slots__ = ('op', 'args', 'text', 'line', 'src', 'stext')

    def __init__(self, op, args, text, line, src, stext=''):
        self.op, self.args, self.text, self.line, self.src, self.stext = op, args, text, line, src, stext


class Func:
    __slots__ = ('module', 'name', 'area', 'ins', 'labels')

    def __init__(self, module, name, area):
        self.module, self.name, self.area, self.ins, self.labels = module, name, area, [], set()


# the ports of the SFR space whose pins the firmware may drive, and what track2 says of a write to one bit
PORTS = {'P1': 0x90, 'P3': 0xB0}
BIT = {'clr': 0, 'c0': 0, 'setb': 1}
BITS = tuple(BIT) + ('cpl', 'c?')


# a name of a register means the same in any case; every other operand stays as it is written
REG_NAMES = {'a', 'acc', 'ab', 'c', 'dptr', '@dptr', '@a+dptr', '@a+pc', 'dpl', 'dph', '@r0', '@r1'} | {'r%d' % n for n in range(8)}
ACC_BIT = re.compile(r'(_?acc[._][0-7]|0x0*e[0-7])$', re.I)
# the instructions that write a direct address: opcode -> (index of the address byte, it is a bit address)
DIRECT = {0x10: (1, True), 0x92: (1, True), 0xB2: (1, True), 0xC2: (1, True), 0xD2: (1, True), 0x85: (2, False)}
DIRECT.update({op: (1, False) for op in [0x05, 0x15, 0x42, 0x43, 0x52, 0x53, 0x62, 0x63, 0x75, 0xC5, 0xD0, 0xD5, 0xF5] + list(range(0x86, 0x90))})
RST_CODE = re.compile(r'^\s+[0-9A-F]{6}((?: [0-9A-F]{2})+)\s+\[\s*\d+\]\s*(\d+)\s(.*)$')     # an instruction has its cycles in the listing, data has none


def direct_writes(path):
    """(line of the .asm, text, address, it is a bit address) of every instruction of a relocated listing that writes a direct address, read
    from the machine code: no spelling of the operand hides one"""
    with open(path, errors='replace') as fh:
        for m in map(RST_CODE.match, fh):
            code = bytes.fromhex(m.group(1)) if m else b''
            at, bit = DIRECT.get(code[0], (0, False)) if m else (0, False)
            if at and at < len(code):
                yield int(m.group(2)), m.group(3).strip(), code[at], bit


def sfr_place(name, bit):
    """('sfr', address, bit) of a port pin of the SFR space (_P3_7 or 0xB7 in a bit instruction), ('sfr', address, None) of
    a whole port (_P3 or 0xB0 in a byte instruction), else None"""
    m = re.fullmatch(r'(?:_P|[Pp])([13])(?:[_.]([0-7]))?', name)       # (_p1 is a variable of a program)
    if m:
        return ('sfr', PORTS['P' + m.group(1)], None if m.group(2) is None else int(m.group(2)))
    a = int(name, 16) if re.fullmatch(r'0x0*[0-9A-Fa-f]{2}', name) else 0
    if bit:
        return ('sfr', a & 0xF8, a & 7) if a & 0xF8 in PORTS.values() else None
    return ('sfr', a, None) if a in PORTS.values() else None


def load(asm_dir):
    funcs = []
    for p in sorted(glob.glob(os.path.join(asm_dir, '*.asm'))):
        mod = os.path.basename(p)[:-4]
        area, cur, src, stext = None, None, None, ''
        for no, raw in enumerate(open(p, errors='replace'), 1):
            line = raw.rstrip('\n')
            m = AREA.match(line)
            if m:
                area = m.group(1)
                cur = None
                continue
            m = SRCL.match(line)
            if m:
                src = '%s:%s' % (m.group(1), m.group(2))
                stext = m.group(3).strip()
                continue
            code = line.split(';', 1)[0].rstrip()
            if not code.strip():
                continue
            if area is None or not CODE_AREAS.match(area):
                continue
            m = LABEL.match(code)
            if m and not code.startswith((' ', '\t')):
                name = m.group(1)
                if not re.match(r'^ar[0-7]$', name):
                    cur = Func(mod, name, area)
                    funcs.append(cur)
                code = m.group(2)
                if not code.strip():
                    continue
            m = LOCAL.match(code.strip())
            if m:
                if cur is not None:
                    cur.ins.append(Ins('label', [m.group(1)], m.group(1) + ':', no, src))
                code = m.group(2)
                if not code.strip():
                    continue
            s = code.strip()
            if s.startswith('.') or re.match(r'^[\w$]+\s*=', s):
                if cur is not None and s.startswith('.org'):
                    cur.ins.append(Ins('.org', [s.split(None, 1)[1].strip()], s, no, src))
                continue
            if cur is None:
                continue
            parts = s.split(None, 1)
            op = parts[0].lower()
            args = [x.lower() if x.lower() in REG_NAMES else x for x in (y.strip() for y in parts[1].split(','))] if len(parts) > 1 else []
            cur.ins.append(Ins(op, args, s, no, src, stext))
    return funcs


def load_noi(path):
    syms = {}
    if path and os.path.exists(path):
        for ln in open(path, errors='replace'):
            m = re.match(r'^DEF\s+(\S+)\s+0x([0-9A-Fa-f]+)', ln)
            if m:
                syms[m.group(1)] = int(m.group(2), 16)
    return syms


def load_rst_syms(asm_dir):
    """module -> {symbol: address} from the relocated listings (sdld -u) next to the assembly: module-local labels
    (static variables, local functions) and equates (static objects at a fixed address: '_x = 0xdc00') are not in
    the .noi"""
    out = {}
    for p in sorted(glob.glob(os.path.join(asm_dir, '*.rst'))):
        mod = os.path.basename(p)[:-4]
        d = out.setdefault(mod, {})
        for ln in open(p, errors='replace'):
            if len(ln) < 41:
                continue
            text = ln[40:].strip()
            for pat, a in ((RST_LABEL, ln[6:12]), (RST_EQUATE, ln[27:33])):     # each kind has its address column
                m = pat.match(text)
                if m and re.fullmatch(r'[0-9A-F]{6}', a):
                    d[m.group(1)] = int(a, 16) & 0xFFFF
    return out


def value(expr, syms):
    """'#0x12', '#_sym', '#(_sym + 0x0004)', '#(_sym >> 8)', '#_sym >> 8' -> int or None"""
    e = expr.strip()
    if not e.startswith('#'):
        return None
    e = e[1:].strip()
    while e.startswith('(') and e.endswith(')'):
        e = e[1:-1].strip()
    m = NUM.match(e)
    if m:
        return int(e, 0) & 0xFFFF
    m = re.match(r'^([A-Za-z_][\w$]*)\s*(?:([+-])\s*(0x[0-9A-Fa-f]+|\d+))?\s*(?:(>>|&)\s*(0x[0-9A-Fa-f]+|\d+))?$', e)
    if m and m.group(1) in syms:
        v = syms[m.group(1)]
        if m.group(2):
            v = v + int(m.group(3), 0) if m.group(2) == '+' else v - int(m.group(3), 0)
        if m.group(4) == '>>':
            v >>= int(m.group(5), 0)
        elif m.group(4) == '&':
            v &= int(m.group(5), 0)
        return v & 0xFFFF
    return None


CALLS = ('lcall', 'acall')
JUMPS = ('ljmp', 'ajmp', 'sjmp', 'jmp')
A_NAMES = ('a', 'acc', '0xe0', '0xE0')
DPL_NAMES = ('dpl', '0x82', '_DPL')
DPH_NAMES = ('dph', '0x83', '_DPH')
DPTR_PARTS = DPL_NAMES + DPH_NAMES
REG = re.compile(r'^a?r([0-7])$')
COND_JUMPS = ('jz', 'jnz', 'jc', 'jnc', 'jb', 'jnb', 'jbc', 'cjne', 'djnz')
SET_CAP = 64            # a byte with more possible values than this counts as unknown


class Target:
    """possible XDATA addresses of a MOVX through DPTR.
    exact: the one address (int) or None; ranges: [(lo, hi)] or None = unresolved (DPH not known)."""
    __slots__ = ('exact', 'ranges')

    def __init__(self, dph, dpl):
        self.exact, self.ranges = None, None
        if dph is None:
            return
        rs = []
        for h in sorted(dph):
            if dpl is None:
                rs.append((h << 8, (h << 8) | 0xFF))
            else:
                rs.extend(((h << 8) | l, (h << 8) | l) for l in sorted(dpl))
        self.ranges = rs
        if dpl is not None and len(dph) == 1 and len(dpl) == 1:
            self.exact = rs[0][0]

    def overlaps(self, first, last):
        return self.ranges is not None and any(lo <= last and first <= hi for lo, hi in self.ranges)

    def text(self):
        if self.ranges is None:
            return 'unresolved'
        if self.exact is not None:
            return '0x%04X' % self.exact
        return ' '.join('0x%04X-0x%04X' % r if r[0] != r[1] else '0x%04X' % r[0] for r in self.ranges[:4]) + \
            (' ...' if len(self.ranges) > 4 else '')


def _set(vals):
    s = frozenset(v & 0xFF for v in vals)
    return None if len(s) > SET_CAP else s


def _one(v):
    return None if v is None else frozenset([v & 0xFF])


def _map(s, fn):
    return None if s is None else _set(fn(x) for x in s)


def _exact(s):
    return next(iter(s)) if s is not None and len(s) == 1 else None


class _State:
    __slots__ = ('a', 'c', 'dpl', 'dph', 'r')

    def __init__(self):
        self.reset()

    def reset(self):
        self.a = self.c = self.dpl = self.dph = None    # None = any value
        self.r = [None] * 8


def track2(f, syms):
    """Walk the instructions of one function in order with value sets for A, C, R0-R7, DPL and DPH.
    Yields ('wr', ins, Target, a_set), ('rd', ins, Target, None), ('ri', ins, r_set, None) (r_set: the value set of
    the R0 / R1 that gives the address, None = not known) and
    ('sfr', ins, dest, value) where value is a byte (int), 'setb'/'clr'/'cpl'/'orl'/'anl'/'xrl'/'inc'/'dec'/'pop'/'xch'/'djnz',
    'c0' / 'c?' (a bit moved from the carry: known 0 / not known) or None; 'clr' also for jbc.
    Knowledge is dropped at every label (a branch may arrive there), after every call and after every
    unconditional jump. DPTR arithmetic that SDCC emits (inc dptr, inc/dec dpl/dph, mov dpl/dph from A or Rn,
    add/addc of a symbol to an index) is followed, so an indexed write gives a set of possible addresses."""
    st = _State()

    def src(x):
        x = x.strip()
        if x.startswith('#'):
            return _one(value(x, syms))
        if x in A_NAMES:
            return st.a
        m = REG.match(x)
        if m:
            return st.r[int(m.group(1))]
        if x in DPL_NAMES:
            return st.dpl
        if x in DPH_NAMES:
            return st.dph
        return None

    def put(d, v):
        """returns True when d is a tracked location"""
        if d in A_NAMES:
            st.a = v
        elif REG.match(d):
            st.r[int(REG.match(d).group(1))] = v
        elif d in DPL_NAMES:
            st.dpl = v
        elif d in DPH_NAMES:
            st.dph = v
        else:
            return False
        return True

    def get(d):
        return src(d)

    def arith(op, a, b, c):
        """A op B (+/- carry): (result set, carry set); the carry is always 0 or 1"""
        both = frozenset([0, 1])
        if a is None or b is None:
            return None, both
        cs = (0,) if op == 'add' else tuple(c if c is not None else both)
        res, car = set(), set()
        for x in a:
            for y in b:
                for k in cs:
                    t = x - y - k if op == 'subb' else x + y + k
                    res.add(t & 0xFF)
                    car.add(1 if (t < 0 or t > 0xFF) else 0)
        return _set(res), frozenset(car)

    for i in f.ins:
        op, args = i.op, i.args
        if op in ('label', '.org'):
            st.reset()
            continue
        if args and ACC_BIT.match(args[0]) and (op in ('clr', 'setb', 'cpl', 'jbc') or op == 'mov' and args[1:] == ['c']):
            st.a = None                     # one bit of A (0xE0 is A itself in a byte instruction only)
            yield ('sfr', i, args[0], 'clr' if op == 'jbc' else 'c?' if op == 'mov' else op)
            continue
        if op == 'movx':
            if args and args[0] == '@dptr':
                yield ('wr', i, Target(st.dph, st.dpl), st.a)
            elif len(args) == 2 and args[1] == '@dptr':
                yield ('rd', i, Target(st.dph, st.dpl), None)
                st.a = None
            else:
                ri = [x for x in args if x in ('@r0', '@r1')]
                yield ('ri', i, st.r[int(ri[0][-1])] if ri else None, None)
                if args and args[0] in A_NAMES:
                    st.a = None
            continue
        if op == 'movc':
            st.a = None
            continue
        if op in CALLS:
            st.reset()
            continue
        if op in JUMPS or op in ('ret', 'reti'):
            st.reset()
            continue
        if op == 'mov' and len(args) == 2:
            d, s = args
            if d == 'dptr':
                v = value(s, syms)
                st.dpl, st.dph = (None, None) if v is None else (_one(v & 0xFF), _one(v >> 8))
                continue
            if d == 'c':
                st.c = None
                continue
            v = src(s)
            if put(d, v):
                continue
            if s == 'c':
                yield ('sfr', i, d, 'c0' if st.c == frozenset([0]) else 'c?')
            else:
                yield ('sfr', i, d, _exact(v))
            continue
        if op == 'clr' and args:
            if args[0] in A_NAMES:
                st.a = _one(0)
            elif args[0] == 'c':
                st.c = frozenset([0])
            else:
                yield ('sfr', i, args[0], op)
            continue
        if op == 'setb' and args:
            if args[0] == 'c':
                st.c = frozenset([1])
            else:
                yield ('sfr', i, args[0], op)
            continue
        if op == 'cpl' and args:
            if args[0] in A_NAMES:
                st.a = _map(st.a, lambda x: ~x)
            elif args[0] == 'c':
                st.c = None if st.c is None else frozenset(1 - x for x in st.c)
            else:
                yield ('sfr', i, args[0], op)
            continue
        if op in ('inc', 'dec') and args:
            d = args[0]
            k = 1 if op == 'inc' else -1
            if d == 'dptr':
                if op == 'dec' or st.dph is None:       # (the 8051 has no 'dec dptr')
                    st.dpl = st.dph = None
                elif st.dpl is None:
                    st.dph = _set(list(st.dph) + [h + 1 for h in st.dph])
                else:
                    wrap = 0xFF in st.dpl
                    st.dpl = _map(st.dpl, lambda x: x + 1)
                    if wrap:
                        st.dph = _set(list(st.dph) + [h + 1 for h in st.dph])
                continue
            cur = get(d)
            if not put(d, _map(cur, lambda x: x + k)):
                yield ('sfr', i, d, op)     # memory operand: not tracked; a direct SFR is written
            continue
        if op == 'djnz' and args:
            d = args[0]
            if not put(d, _map(get(d), lambda x: x - 1)):
                yield ('sfr', i, d, op)
            continue
        if op == 'jbc' and args:
            yield ('sfr', i, args[0], 'clr')        # the bit is 0 after it, jump or not
            continue
        if op in ('add', 'addc', 'subb') and len(args) == 2 and args[0] in A_NAMES:
            st.a, st.c = arith(op, st.a, src(args[1]), st.c)
            continue
        if op in ('orl', 'anl', 'xrl') and len(args) == 2:
            d, s = args
            if d == 'c':
                st.c = None
                continue
            fn = {'orl': lambda x, y: x | y, 'anl': lambda x, y: x & y, 'xrl': lambda x, y: x ^ y}[op]
            cur, v = get(d), src(s)
            res = None if cur is None or v is None else _set(fn(x, y) for x in cur for y in v)
            if not put(d, res):
                yield ('sfr', i, d, op)
            continue
        if op in ('rl', 'rr', 'swap') and args and args[0] in A_NAMES:
            fn = {'rl': lambda x: (x << 1) | (x >> 7), 'rr': lambda x: (x >> 1) | ((x & 1) << 7),
                  'swap': lambda x: (x << 4) | (x >> 4)}[op]
            st.a = _map(st.a, fn)
            continue
        if op in ('rlc', 'rrc') and args and args[0] in A_NAMES:
            st.a, st.c = None, None
            continue
        if op == 'xch' and len(args) == 2:
            a0, b0 = args
            va, vb = get(a0), get(b0)
            if not put(b0, va):
                yield ('sfr', i, b0, op)
            if not put(a0, vb if REG.match(b0) or b0 in DPTR_PARTS else None):
                pass
            continue
        if op == 'pop' and args:
            if not put(args[0], None):
                yield ('sfr', i, args[0], op)
            continue
        if op in ('mul', 'div'):
            st.a, st.c = None, frozenset([0])
            continue
        if op == 'cjne':
            st.c = None
            continue
        # anything else that names a tracked location first (da, xchd, ...)
        if args and put(args[0], None):
            continue
        if op in ('xchd', 'da'):
            st.a = None


def track(f, syms):
    """compatibility view of track2: ('wr', ins, dptr, a) etc. with dptr / a = the one known value or None"""
    for ev, i, t, v in track2(f, syms):
        if ev in ('wr', 'rd'):
            yield (ev, i, t.exact, _exact(v) if ev == 'wr' else None)
        elif ev == 'sfr':
            yield (ev, i, t, v)
        else:
            yield (ev, i, None, None)


def cfg(f):
    """successor lists of f.ins (indices) and the exit flags: ret/reti, a jump out of the function (tail call),
    or the end of the instruction list"""
    lab = {i.args[0]: k for k, i in enumerate(f.ins) if i.op == 'label'}
    succ, exits = [], []
    n = len(f.ins)
    for k, i in enumerate(f.ins):
        nxt = [k + 1] if k + 1 < n else []
        out = k + 1 >= n
        if i.op in ('ret', 'reti'):
            s, out = [], True
        elif i.op in ('sjmp', 'ljmp', 'ajmp'):
            t = i.args[0] if i.args else ''
            s = [lab[t]] if t in lab else []
            out = t not in lab
        elif i.op == 'jmp':
            s, out = sorted(lab.values()), False        # jump table: any label of the function
        elif i.op in COND_JUMPS:
            t = i.args[-1] if i.args else ''
            s = nxt + ([lab[t]] if t in lab else [])
            out = out or (t not in lab)
        else:
            s = nxt
        succ.append(s)
        exits.append(out)
    return succ, exits


def calls(f):
    """direct call / jump targets of a function (global labels only)"""
    out = []
    for i in f.ins:
        if i.op in CALLS + ('ljmp', 'ajmp') and i.args:
            t = i.args[0]
            if not re.match(r'^\d+\$$', t) and re.match(r'^[A-Za-z_][\w]*$', t):
                out.append((i.op, t, i))
    return out
