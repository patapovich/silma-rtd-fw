#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_maskwin.py ASM_DIR THREADS_JSON NOI [--enable HANDLER=BIT]... [--high HANDLER]... [--never-clear THREAD=BIT]...
                  [--allow FILE] [--report OUT] [--seq SEQ_JSON --ast AST_DIR --root ROOT]

Coding rule 6 on the generated code: a multi-byte value that an interrupt handler writes is read, by code that this
handler can interrupt, only inside one window that masks the handler (its enable bit or EA cleared) from the first
byte to the last. The typed-AST gates check the C source; SDCC can still move a read out of the window (SDCC 4.6.5
#17339 moved the tick reads of k_now16 into plain locals after the ET2 restore: torn values, verification
2026-12-06, round 2, finding 2). This gate reads the assembly.

  fields   maximal runs of consecutive RAM bytes written by one handler that returns (direct DATA operands, @R0/@R1
           with a known pointer, MOVX through DPTR with a resolved address), cut at data symbol boundaries. RAM is
           DATA/IDATA 0x08-0xFF and XDATA D700-FCFF. A handler that never returns (no RETI in its thread: the crash
           path) writes nothing that anyone reads afterwards and is not a writer.
  readers  the threads that a writer can interrupt: main (every writer) and low-priority handlers (high-priority
           writers, --high).
  state    the interrupt-enable bits known to be 0 before each instruction, a forward must-analysis on the control
           flow of every function: clr, setb, cpl, mov bit,c, jbc (clears the bit on both paths), IE and EIE byte
           writes; a call removes every bit that the callee or its callees may set. The entry state of a function
           is the intersection over its call sites; the reset entry has IE = EIE = 0, handler entries have nothing
           masked. A writer is masked when EA or its enable bit (--enable HANDLER=BIT) is known 0.
  re-read  a counter field that its handler only advances by one with carry (the tick) may be read unmasked by the
           functions named in the allowlist (--allow, lines `REREAD module:function symbol reason`): the field is
           big-endian, its highest address is the byte the handler increments (the low byte) and the byte below it
           takes the carry (the carry byte). The gate checks the order of the reads on the generated code: the carry
           byte is read before the first and again after the last read of the low byte, a conditional jump follows
           that second read (the comparison), and every byte above the carry byte is read only after the first
           carry-byte read. What the function makes of the bytes is tested in the simulator (tests/sim/ucsim_tick.py).
Gate (exit 1):
  MASK-OUT     a reader function reads two or more bytes of one field and one of these reads runs while the writer
               may be enabled (and the function is not an allowlisted re-reader of that field)
  MASK-SPLIT   all of them run masked, but an instruction between the first and the last may enable the writer
               again (two windows: the value can still tear)
  REREAD-ORDER an allowlisted re-reader does not read in the order above
  REREAD-STALE an allowlist entry names a function or symbol that does not read a field
  NEVER-CLEAR  code of THREAD may clear BIT while the bit may be 1 (--never-clear main=ET2: the main loop never masks
               Timer2, so an MCU halt never stops it inside a Timer2-masked section; spec/watchdog.md, halt evidence).
               A clear that finds the bit known 0 (crt0's IE = 0 at reset) is not counted; one the state analysis
               does not reach is.
  MASK-SEQ     a step-table row (seqsites.py: a write of the function that passes the table to seq_run) writes RAM
               (XDATA D700-FCFF): the window analysis does not follow table data, so tables write registers only;
               the message names the handler whose multi-byte field holds the address. SEQ-* errors of the table
               check (missing or stale seq_tables.json, unattributed seq_run call) also fail this gate.
Reads through addresses the gate cannot follow (MOVX through a computed DPTR, @R0/@R1 with an unknown pointer) are
counted in the summary, not checked. A value read in two different functions is not seen as one read.
"""
import os, re, sys, json, collections

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asmscan
import threads as threadmod
import seqsites

EA = 0xAF
BYTE_REGS = {'_ie': 0xA8, 'ie': 0xA8, '0xa8': 0xA8, '_eie': 0xE8, 'eie': 0xE8, '0xe8': 0xE8}
BIT_NAMES = {'ea': 0xAF, 'es1': 0xAE, 'et2': 0xAD, 'es': 0xAC, 'es0': 0xAC, 'et1': 0xAB, 'ex1': 0xAA, 'et0': 0xA9,
             'ex0': 0xA8, 'ex2': 0xE8, 'ex3': 0xE9, 'ex4': 0xEA, 'ex5': 0xEB, 'ewdi': 0xEC}
TRACKED = frozenset(list(range(0xA8, 0xB0)) + list(range(0xE8, 0xF0)))
NOT_DIRECT = {'a', 'acc', 'c', 'ab', 'dptr', '@dptr', '@a+dptr', '@a+pc'} | {'r%d' % k for k in range(8)}
DIRECT = re.compile(r'^\(?\s*([A-Za-z_][\w$]*)\s*(?:\+\s*(0x[0-9A-Fa-f]+|\d+))?\s*\)?$')
NUMBER = re.compile(r'^(0x[0-9A-Fa-f]+|\d+)$')
DATA_AREA = re.compile(r'^\s*\.area\s+(\w+)\s*(?:\(([^)]*)\))?')
DATA_LABEL = re.compile(r'^([A-Za-z_][\w$]*)::?\s*(?:\.ds\s+(\d+|0x[0-9A-Fa-f]+))?\s*$')
EQUATE = re.compile(r'^([A-Za-z_][\w$]*)\s*=\s*(0x[0-9A-Fa-f]+|\d+)\s*$')
X_RAM = (0xD700, 0xFCFF)
D_RAM_DIRECT = (0x08, 0x7F)
D_RAM_INDIRECT = (0x08, 0xFF)
WIDE = 64               # a MOVX target with more possible addresses than this counts as not followed


def bit_of(opnd):
    o = opnd.strip().lower()
    if o.startswith('_'):
        o2 = o[1:]
        if o2 in BIT_NAMES:
            return BIT_NAMES[o2]
    if o in BIT_NAMES:
        return BIT_NAMES[o]
    if NUMBER.match(o):
        v = int(o, 0)
        return v if v in TRACKED else None
    return None


def byte_of(opnd):
    return BYTE_REGS.get(opnd.strip().lower())


def imm(opnd):
    o = opnd.strip()
    if o.startswith('#'):
        o = o[1:].strip().strip('()')
        if NUMBER.match(o):
            return int(o, 0) & 0xFF
    return None


def ie_effect(i):
    """(bits set to 0 for sure, bits that may become 1) of one instruction"""
    op, a = i.op, i.args
    if op == 'clr' and a and bit_of(a[0]) is not None:
        return {bit_of(a[0])}, set()
    if op in ('setb', 'cpl') and a and bit_of(a[0]) is not None:
        return set(), {bit_of(a[0])}
    if op == 'jbc' and a and bit_of(a[0]) is not None:
        return {bit_of(a[0])}, set()
    if op == 'mov' and len(a) == 2 and a[1].strip().lower() == 'c' and bit_of(a[0]) is not None:
        return set(), {bit_of(a[0])}
    if op in ('mov', 'orl', 'anl', 'xrl', 'pop') and a and byte_of(a[0]) is not None:
        base = byte_of(a[0])
        bits = set(range(base, base + 8))
        v = imm(a[1]) if len(a) > 1 else None
        if op == 'mov' and v is not None:
            return {base + k for k in range(8) if not (v >> k) & 1}, {base + k for k in range(8) if (v >> k) & 1}
        if op == 'orl' and v is not None:
            return set(), {base + k for k in range(8) if (v >> k) & 1}
        if op == 'anl':
            return ({base + k for k in range(8) if not (v >> k) & 1} if v is not None else set()), set()
        return set(), bits
    return set(), set()


def may_clear(i):
    """interrupt-enable bits that one instruction may set to 0"""
    op, a = i.op, i.args
    if op in ('clr', 'cpl', 'jbc') and a and bit_of(a[0]) is not None:
        return {bit_of(a[0])}
    if op == 'mov' and len(a) == 2 and a[1].strip().lower() == 'c' and bit_of(a[0]) is not None:
        return {bit_of(a[0])}
    if op in ('mov', 'orl', 'anl', 'xrl', 'pop', 'xch', 'inc', 'dec', 'djnz') and a and byte_of(a[0]) is not None:
        base = byte_of(a[0])
        v = imm(a[1]) if len(a) > 1 else None
        if v is None:
            return set() if op == 'orl' else set(range(base, base + 8))
        if op == 'mov' or op == 'anl':
            return {base + k for k in range(8) if not (v >> k) & 1}
        if op == 'xrl':
            return {base + k for k in range(8) if (v >> k) & 1}
        return set()
    return set()


def load_allow(path):
    """REREAD entries: list of (module, function, symbol, reason)"""
    out = []
    if not path:
        return out
    for n, ln in enumerate(open(path), 1):
        ln = ln.split('#', 1)[0].strip()
        if not ln:
            continue
        parts = ln.split(None, 3)
        if len(parts) < 4 or parts[0] != 'REREAD' or ':' not in parts[1]:
            sys.exit('gate_maskwin: %s line %d: want `REREAD module:function symbol reason`' % (path, n))
        mod, fn = parts[1].split(':', 1)
        out.append((mod, fn, parts[2], parts[3]))
    return out


def reread_order(f, sites, fld):
    """problems (list of text) of an unmasked read of a big-endian counter field by the re-read rule"""
    low = max(fld)
    carry = low - 1
    if carry not in fld:
        return ['the field has no carry byte below 0x%04X' % low]
    at = collections.defaultdict(list)
    for k, ads in sites:
        for a in ads:
            at[a].append(k)
    errs = []
    if not at[low]:
        return ['the low byte 0x%04X is not read' % low]
    if not at[carry] or min(at[carry]) > min(at[low]):
        errs.append('the carry byte 0x%04X is not read before the first read of the low byte' % carry)
    later = [k for k in at[carry] if k > max(at[low])]
    if not later:
        errs.append('the carry byte 0x%04X is not read again after the last read of the low byte' % carry)
    elif not any(f.ins[j].op in asmscan.COND_JUMPS for j in range(min(later) + 1, len(f.ins))):
        errs.append('no conditional jump (the comparison) after the second read of the carry byte')
    if at[carry]:
        first = min(at[carry])
        for a in sorted(fld):
            if a < carry and at[a] and min(at[a]) < first:
                errs.append('byte 0x%04X is read before the first read of the carry byte' % a)
    return errs


def data_symbols(asm_dir, glob_syms, mod_syms):
    """space ('D' / 'X') -> set of addresses where a data symbol starts"""
    starts = {'D': set(), 'X': set()}
    for p in sorted(os.listdir(asm_dir)):
        if not p.endswith('.asm'):
            continue
        mod = p[:-4]
        space = None
        for ln in open(os.path.join(asm_dir, p), errors='replace'):
            code = ln.split(';', 1)[0].strip()
            if not code:
                continue
            m = DATA_AREA.match(code)
            if m:
                attrs = (m.group(2) or '').upper()
                space = 'X' if 'XDATA' in attrs else ('D' if 'DATA' in attrs and 'BIT' not in attrs else None)
                continue
            if space is None:
                continue
            m = EQUATE.match(code)
            if m:
                if not re.match(r'^ar[0-7]$', m.group(1)):
                    starts[space].add(int(m.group(2), 0) & 0xFFFF)
                continue
            m = DATA_LABEL.match(code)
            if m:
                a = mod_syms.get(mod, {}).get(m.group(1), glob_syms.get(m.group(1)))
                if a is not None:
                    starts[space].add(a)
    return starts


class Walker:
    """reads and writes of RAM by one function: lists of (instruction index, space, frozenset of addresses), and
    the count of accesses whose address the gate cannot follow"""

    def __init__(self, f, syms):
        self.f, self.syms = f, syms
        self.reads, self.writes, self.unknown = [], [], 0
        movx = {}
        for ev, ins, t, _v in asmscan.track2(f, syms):
            if ev in ('wr', 'rd'):
                movx[id(ins)] = (ev, t)
        r = [None, None]                    # R0, R1 when set from an immediate
        for k, i in enumerate(f.ins):
            op, a = i.op, i.args
            if op in ('label', '.org') or op in asmscan.CALLS or op in asmscan.JUMPS or op in ('ret', 'reti'):
                r = [None, None]
                continue
            if op == 'movx':
                ev, t = movx.get(id(i), (None, None))
                if ev is None:
                    continue
                addrs = self.target(t)
                if addrs is None:
                    self.unknown += 1
                elif addrs:
                    (self.reads if ev == 'rd' else self.writes).append((k, 'X', addrs))
                continue
            rd, wr = self.roles(op, a)
            for n in rd:
                self.access(self.reads, k, a[n], r)
            for n in wr:
                self.access(self.writes, k, a[n], r)
            # pointer registers: only 'mov rN,#imm' and inc/dec of a known value are followed
            if a and a[0].strip().lower() in ('r0', 'r1', 'ar0', 'ar1'):
                n = int(a[0].strip()[-1])
                if op == 'mov' and len(a) == 2 and a[1].strip().startswith('#'):
                    r[n] = asmscan.value(a[1], self.syms)
                elif op in ('inc', 'dec') and r[n] is not None:
                    r[n] = (r[n] + (1 if op == 'inc' else -1)) & 0xFF
                else:
                    r[n] = None
            elif op in ('xch',) and len(a) == 2 and a[1].strip().lower() in ('r0', 'r1'):
                r[int(a[1].strip()[-1])] = None

    @staticmethod
    def roles(op, a):
        """operand indices read and written (direct or @Ri operands only are looked at later)"""
        if not a:
            return (), ()
        if any(x.strip().lower() == 'c' for x in a):
            return (), ()                   # bit operations: one bit is atomic
        if op == 'mov' and len(a) == 2:
            return (1,), (0,)
        if op in ('add', 'addc', 'subb') and len(a) == 2:
            return (1,), ()
        if op in ('orl', 'anl', 'xrl') and len(a) == 2:
            return (0, 1), (0,)
        if op == 'cjne' and len(a) == 3:
            return (0, 1), ()
        if op == 'push':
            return (0,), ()
        if op == 'pop':
            return (), (0,)
        if op in ('xch', 'xchd') and len(a) == 2:
            return (0, 1), (0, 1)
        if op in ('inc', 'dec', 'djnz'):
            return (0,), (0,)
        return (), ()

    def access(self, lst, k, opnd, r):
        o = opnd.strip()
        lo = o.lower()
        if not o or o.startswith('#') or lo in NOT_DIRECT:
            return
        if lo in ('@r0', '@r1'):
            v = r[int(lo[-1])]
            if v is None:
                self.unknown += 1
            elif D_RAM_INDIRECT[0] <= v <= D_RAM_INDIRECT[1]:
                lst.append((k, 'D', frozenset([v])))
            return
        if lo.startswith('@'):
            return
        a = None
        if NUMBER.match(o):
            a = int(o, 0)
        else:
            m = DIRECT.match(o)
            if m and m.group(1) in self.syms:
                a = self.syms[m.group(1)] + (int(m.group(2), 0) if m.group(2) else 0)
        if a is not None and D_RAM_DIRECT[0] <= a <= D_RAM_DIRECT[1]:
            lst.append((k, 'D', frozenset([a])))

    @staticmethod
    def target(t):
        """frozenset of XDATA RAM addresses (possibly empty: only registers), or None when not followed"""
        if t is None or t.ranges is None:
            return None
        n = sum(hi - lo + 1 for lo, hi in t.ranges)
        if n > WIDE:
            return None
        return frozenset(x for lo, hi in t.ranges for x in range(lo, hi + 1) if X_RAM[0] <= x <= X_RAM[1])


def main():
    args = sys.argv[1:]
    seq_rows, seq_errs, _seq_on = seqsites.check(args)
    opts = collections.defaultdict(list)
    pos = []
    k = 0
    while k < len(args):
        if args[k] in ('--enable', '--high', '--report', '--never-clear', '--allow'):
            opts[args[k]].append(args[k + 1])
            k += 2
        else:
            pos.append(args[k])
            k += 1
    asm_dir, tj, noi = pos[0], pos[1], pos[2]
    enable = {}
    for e in opts['--enable']:
        h, b = e.split('=', 1)
        enable[h] = bit_of(b)
    high = set(opts['--high'])
    never_clear = []
    for e in opts['--never-clear']:
        t, b = e.split('=', 1)
        never_clear.append((t, bit_of(b), b))
    allow = load_allow(opts['--allow'][0] if opts['--allow'] else None)
    threads_of = json.load(open(tj))['threads_of']
    funcs = asmscan.load(asm_dir)
    glob_syms = asmscan.load_noi(noi)
    mod_syms = asmscan.load_rst_syms(asm_dir)
    by = {}
    for f in funcs:
        by.setdefault(f.name, f)

    def syms_of(f):
        d = dict(glob_syms)
        d.update(mod_syms.get(f.module, {}))
        return d

    def thr(f):
        return threads_of.get('%s:%s' % (f.module, f.name[1:] if f.name.startswith('_') else f.name), [])

    starts = data_symbols(asm_dir, glob_syms, mod_syms)
    walk = {f.name: Walker(f, syms_of(f)) for f in funcs if thr(f)}

    # ---- writers: handlers that return, and their fields
    handler_threads = sorted(set(t for f in funcs for t in thr(f) if t != 'main'))
    returns = {h: any(i.op == 'reti' for f in funcs if h in thr(f) for i in f.ins) for h in handler_threads}
    fields = {}                             # handler -> list of (space, frozenset of addresses)
    for h in handler_threads:
        if not returns[h]:
            continue
        wr = collections.defaultdict(set)
        for f in funcs:
            if h in thr(f):
                for (_k, sp, ads) in walk[f.name].writes:
                    wr[sp] |= ads
        out = []
        for sp, ads in wr.items():
            run = []
            for a in sorted(ads):
                if run and (a != run[-1] + 1 or a in starts[sp]):
                    out.append((sp, frozenset(run)))
                    run = []
                run.append(a)
            if run:
                out.append((sp, frozenset(run)))
        fields[h] = [x for x in out if len(x[1]) >= 2]

    # ---- interrupt-enable state: may-enable summaries, then entry states and per-instruction states
    direct_kill = {}
    for f in funcs:
        s = set()
        for i in f.ins:
            s |= ie_effect(i)[1]
        direct_kill[f.name] = s
    kill = {n: set(s) for n, s in direct_kill.items()}
    changed = True
    while changed:
        changed = False
        for f in funcs:
            for _op, t, _i in asmscan.calls(f):
                if t in kill and not kill[t] <= kill[f.name]:
                    kill[f.name] |= kill[t]
                    changed = True

    def transfer(i, s):
        if i.op in asmscan.CALLS and i.args:
            return s - kill.get(i.args[0], set())
        clr, may = ie_effect(i)
        return (s | clr) - may

    vec, reset = threadmod.vectors(asm_dir)
    entry = {}
    if reset:
        entry[reset] = TRACKED
    for h in vec.values():
        entry[h] = frozenset()
    states = {}
    work = [n for n in entry if n in by]
    while work:
        n = work.pop()
        f = by[n]
        succ, _exits = asmscan.cfg(f)
        before = [None] * len(f.ins)
        if not f.ins:
            continue
        before[0] = entry[n]
        todo = [0]
        while todo:
            k = todo.pop()
            out = transfer(f.ins[k], before[k])
            for t in succ[k]:
                new = out if before[t] is None else before[t] & out
                if new != before[t]:
                    before[t] = new
                    todo.append(t)
        states[n] = before
        for k, i in enumerate(f.ins):
            if before[k] is None:
                continue
            tgt = None
            if i.op in asmscan.CALLS and i.args:
                tgt = i.args[0]
            elif i.op in ('ljmp', 'ajmp') and i.args and not re.match(r'^\d+\$$', i.args[0]):
                tgt = i.args[0]
            if tgt in by:
                new = before[k] if tgt not in entry else entry[tgt] & before[k]
                if tgt not in entry or new != entry[tgt]:
                    entry[tgt] = new
                    work.append(tgt)

    def masked(h, s):
        return s is not None and (EA in s or (enable.get(h) is not None and enable[h] in s))

    # ---- the bits that a thread never clears while they may be 1
    errs = []
    for t, bit, bname in never_clear:
        for f in funcs:
            if t not in thr(f):
                continue
            # an instruction the state analysis did not reach counts as 'the bit may be 1'
            before = states.get(f.name) or [None] * len(f.ins)
            for k, i in enumerate(f.ins):
                if bit not in may_clear(i) or (before[k] is not None and bit in before[k]):
                    continue
                errs.append('NEVER-CLEAR %s:%s (thread %s) may clear %s: line %d `%s` (%s)' % (
                    f.module, f.name, t, bname, i.line, i.text, i.src or '?'))

    # ---- allowlisted re-readers: (module, function name with '_') -> set of field start addresses
    reread = {}
    used = set()
    for mod, fn, sym, _why in allow:
        a = mod_syms.get(mod, {}).get(sym, glob_syms.get(sym))
        if a is None:
            errs.append('REREAD-STALE allowlist: no symbol %s' % sym)
            continue
        reread.setdefault((mod, fn if fn.startswith('_') else '_' + fn), set()).add(a)

    # ---- reads
    checked, unknown_reads, rereads = 0, 0, []
    for f in funcs:
        ts = thr(f)
        if not ts or f.name not in states:
            continue
        w = walk[f.name]
        before = states[f.name]
        if any(t == 'main' or t not in high for t in ts):
            unknown_reads += w.unknown
        for h, flds in fields.items():
            preempts = any((t == 'main' and h != 'main') or (t != 'main' and t != h and t not in high and h in high)
                           for t in ts)
            if not preempts:
                continue
            for sp, fld in flds:
                sites = [(k, ads & fld) for (k, s2, ads) in w.reads if s2 == sp and ads & fld]
                touched = set()
                for _k, a in sites:
                    touched |= a
                if len(touched) < 2:
                    continue
                checked += 1
                name = '%s 0x%04X-0x%04X' % ('DATA' if sp == 'D' else 'XDATA', min(fld), max(fld))
                where = '%s:%s' % (f.module, f.name)
                out = [k for k, _a in sites if not masked(h, before[k])]
                key = (f.module, f.name)
                if out and key in reread and sp == 'D' and reread[key] & fld:
                    used.add(key)
                    probs = reread_order(f, sites, fld)
                    for p in probs:
                        errs.append('REREAD-ORDER %s reads %s (written by %s) unmasked, allowlisted: %s' % (
                            where, name, h, p))
                    if not probs:
                        rereads.append('%s %s' % (where, name))
                    continue
                for k in out:
                    i = f.ins[k]
                    errs.append('MASK-OUT   %s reads %s (written by %s) while %s may run: line %d `%s` (%s)' % (
                        where, name, h, h, i.line, i.text, i.src or '?'))
                if out:
                    continue
                ks = sorted(k for k, _a in sites)
                for k in range(ks[0], ks[-1]):
                    if before[k] is not None and not masked(h, transfer(f.ins[k], before[k])):
                        i = f.ins[k]
                        errs.append('MASK-SPLIT %s reads %s (written by %s) in two windows: line %d `%s` (%s) '
                                    'enables it between the reads' % (where, name, h, i.line, i.text, i.src or '?'))
                        break
    errs.extend(seq_errs)
    for r in seq_rows:      # step-table rows: register writes of their callers, never RAM
        w = seqsites.written(r)
        if w is None or not X_RAM[0] <= w[0] <= X_RAM[1]:
            continue
        held = [h for h, flds in sorted(fields.items()) for sp, fld in flds if sp == 'X' and w[0] in fld]
        errs.append('MASK-SEQ   %s writes RAM 0x%04X%s: step tables write registers only' % (
            r['where'], w[0], ' (field of %s)' % '/'.join(held) if held else ''))
    for key in sorted(set(reread) - used):
        errs.append('REREAD-STALE allowlist: %s:%s reads no allowlisted field unmasked' % key)
    nfields = sum(len(v) for v in fields.values())
    lines = errs + ['reread %s' % r for r in rereads] + [
        '# maskwin: %d multi-byte fields written by returning handlers (%s); %d multi-byte reads by '
        'interruptible code checked (%d by the re-read rule); %s never cleared; %d accesses not followed; '
        '%d table rows; %d violations' % (
            nfields, ', '.join('%s %d' % (h, len(v)) for h, v in sorted(fields.items())), checked, len(rereads),
            ', '.join('%s by %s' % (b, t) for t, _x, b in never_clear) or 'nothing', unknown_reads, len(seq_rows), len(errs))]
    detail = []
    for h, flds in sorted(fields.items()):
        for sp, fld in flds:
            detail.append('field %s %s 0x%04X-0x%04X' % (h, sp, min(fld), max(fld)))
    for ln in lines:
        print(ln)
    if opts['--report']:
        with open(opts['--report'][0], 'w') as fh:
            fh.write('\n'.join(detail + lines) + '\n')
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
