#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_neverwrite.py ASM_DIR NW_RULES_JSON NOI [--report OUT] [--allow FILE] [--seq JSON --ast DIR --root DIR]

The rows of the step tables (--seq, tools/gates/seqsites.py) are writes of the functions that run them, checked
by the same rules; seq_run's computed write is allowed (neverwrite.allow) only while that table check passes.

Recovery rule R1 and the M0 safe state on the generated code (coding rules 7, 11; design:interrupts, design:recovery):
  NW-VALUE     a write of a known value to a known address that a never-write rule (and the watchdog
               rules of spec/watchdog.md) forbids, or allows only in other functions
  NW-UNKNOWN   a write of a value the gate cannot follow to a register whose rule allows only some values
  NW-REFUSE    any write to a register that M0 must never write (DDC pin functions, flash engine, ISP mode,
               crystal and clock stop controls)
  NW-RANGE     an indexed write whose possible addresses include a never-write register
  NW-WINDOW    a write into the DDC RAM window E000-E7FF outside the EDID loader
  NW-COMPUTED  a write through an address the gate cannot follow (DPH not known) in a function that also
               writes a never-write register; audited exceptions in --allow ('COMPUTED<TAB>function<TAB>C source
               text<TAB>reason'), e.g. the DEBUG poke, whose target is checked at run time
  NW-HOLD      the DDC1 SCL hold (FF2E bit 0, rules 'hold' of NW_RULES_JSON): a function may return or call with
               the hold set; a park of the debug slave or a soft reset that a path reaches before FF2E is
               released; in the crash path, a write before the release
  NW-SFR       a port pin of the SFR space (P1, P3) written in another way than its rule (kind 'sfrbit': values for every
               function, values for named ones) allows, or without a rule, or with a value the gate cannot follow (a
               carry, cpl); one of these ports written as a byte (also inc / dec / pop / xch / djnz); an
               instruction whose machine code in the listing (.rst) writes a port, DPS, MPAGE or SPC_FNC, but whose operand
               the gate cannot read as one; a module without its listing; DPS written outside crt0, the DEBUG core test's
               second-pointer routine and the XDATA copy (DPS_OWNERS); SPC_FNC written at all (CORE.WRS)
  NW-DPSWIN    a DPS write of an owner that masks interrupts itself (DPS_SELF_MASK: kernel/xcopy.s) outside its
               EA = 0 window, or a call / jump out / return inside the window (text order; design:xcopy)
  NW-FUNCS     a write to a register that only named functions may write (rules of kind 'funcs': the M1a
               read-modify-writes, e.g. P0_09 only in the group-A power-up, P9D_A3 only in the AUX start; and of
               kind 'rmw' outside their functions)
  NW-RMW       rules of kind 'rmw' (round 3: the GDI clock P80_06, the ADC bandgap P0_C6/P0_D4, the LAB option
               registers): in a named function every write must be a read-modify-write of the same register whose
               value is proven from the generated code: a straight run of instructions from the read (MOVX A,@DPTR)
               to the write, followed bit by bit (known 0, known 1, kept from the read) through MOV, ANL, ORL and CLR
               of A and R0-R7; the bits outside the mask must be the read's own, the bits inside it the value
  NW-ORDER     write-order rules ('order' of NW_RULES_JSON, M1A.BL.FIRST): a write of FE21 = 0 that is not preceded
               on every path inside its function by FE23 = 1 (with no other FE23 write in between)
  NW-ISR       handler rules ('isr', M1A.ISR): an interrupt handler writes the panel pins, an M1a scaler page or the
               eDP pin functions, other than the listed exceptions (the crash path's FE23 = 1, FE23 in the backlight PWM's
               handler, the LED pins of the RTD2556T board in the Timer2 handler)
  NW-BLPWM     backlight PWM rule ('blpwm', BLD.ORDER): in an image with the PWM's handler, a function writes the
               backlight off (FE23 = 1) without a call of the PWM's stop before it on every path
  NW-RSTVCC    reset-path rule ('rstvcc', M1A.RST.VCC): a function that writes the soft reset (FFEE with bit 1, or a
               value the gate cannot follow) also writes FE21 (panel VCC): the chip reset and the next crt0 switch it
               off, a write before the reset makes VCC go off, on and off again (OF-VCCGLITCH)
  NW-CRT0      crt0 rule ('crt0', M1A.CRT0.PINS): crt0 writes the listed (register, value) pairs in this order,
               after its last snapshot read and before its first call
  RI           MOVX through @R0/@R1 (the page comes from MPAGE on this core, coding rule 7) other than the
               compiler's access to a PDATA object: in hand-written assembly, in an image without paged XDATA, or
               with an address the gate follows to a byte outside the PSEG area (s_PSEG, l_PSEG); the DEBUG core
               test's page routine (RI_OWNERS) is exempt. An address the gate cannot follow (an index) passes: SDCC
               emits MOVX @Ri only for PDATA lvalues, and PDATA is a page of its own (no pointer into it from XDATA)
  NW-MPAGE     MPAGE (SFR 0x92) written outside crt0 and the DEBUG core test's MPAGE routines (MPAGE_OWNERS), or,
               in an image with PDATA objects, crt0 does not set it to the PSEG page before its first call
  ISR-FFF4     an interrupt handler that returns (RETI) does not save and restore FFF4
DPTR arithmetic is followed (asmscan.track2): 'inc/dec dpl', 'inc dptr', register copies and the index
pattern 'add a,#lo(sym) / addc a,#hi(sym)' give the exact address or a set of possible addresses. In hand-written
assembly numbers are also followed over labels (flow_writes), so a write behind a branch counts with every value it can have.
"""
import json, os, re, sys, collections

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asmscan
import seqsites

DPS_NAMES = ('_DPS', '0x86')
# the functions besides crt0 that may write DPS: test 4 of the DEBUG core test (spec/core_test.md) steps it
# 0 -> 1 -> 0 with interrupts off (its caller masks them); the image's XDATA copy (kernel/xcopy.s, design:xcopy)
# steps it per byte inside its own EA = 0 windows; (module, function)
DPS_OWNERS = (('ip_core_core_test_dbg', '_dptr1_run'), ('kernel_xcopy', '_xdata_copy'))
# DPS owners that mask interrupts themselves: in the text order of the function every DPS write lies after a
# 'clr EA' and before the next EA write, with no call, jump out or return in between (NW-DPSWIN); handlers assume
# DPS = 0 (design:interrupts)
DPS_SELF_MASK = (('kernel_xcopy', '_xdata_copy'),)
EA_NAMES = ('_EA', 'ea', 'EA', '0xaf', '0xAF')
WIN_EXITS = ('lcall', 'acall', 'ljmp', 'ajmp', 'jmp', 'ret', 'reti')
# the one function that may use MOVX @R0 / @R1: test 3 of the DEBUG core test (spec/core_test.md) reads which page
# the core takes (MPAGE or P2) with interrupts off and writes only into the page it proved; (module, function)
RI_OWNERS = (('ip_core_core_test_dbg', '_test_page'),)
# MPAGE (SFR 0x92) names the PDATA page (crt0 sets it once, coding rule 7): the core test's page and mask routines
# change it with interrupts off and put the saved value back; (module, function). 0x92 as a bit address is P1.2.
MPAGE_NAMES = ('_MPAGE', '_CT_SFR_92', '0x92')
MPAGE_OWNERS = (('ip_core_core_test_dbg', '_test_page'), ('ip_core_core_test_dbg', '_test_masks'))
# SPC_FNC (rule CORE.WRS): its name, or its direct address in a byte write; 0x8F as a bit address is TCON.TF1
SPC_FNC_NAMES = ('_SPC_FNC', '0x8f', '0x8F')


SFR_EQU = re.compile(r'^\s*([A-Za-z_]\w*)\s*==?\s*0x0*([89A-F][0-9A-F])\s*(?:;.*)?$', re.I)


# the registers of the SFR space that NW-SFR and NW-MPAGE are about, as bytes
WATCHED = {0x86: 'DPS', 0x8F: 'SPC_FNC', 0x92: 'MPAGE'}


def hidden_writes(asm_dir, modules, read):
    """the messages about the instructions that write a port, DPS, MPAGE or SPC_FNC by their machine code and are not among those the
    gate read from the assembly ({(module, line)}): a number in another base, a sum, the half of an __sfr16, a name from elsewhere"""
    for mod in sorted(modules):
        path = os.path.join(asm_dir, mod + '.rst')
        if not os.path.exists(path):
            yield 'NW-SFR      %s: no listing %s.rst, its machine code cannot be checked' % (mod, mod)
            continue
        for line, text, a, bit in asmscan.direct_writes(path):
            place = asmscan.sfr_place('0x%02X' % a, bit)
            if (place or not bit and a in WATCHED) and (mod, line) not in read:
                yield 'NW-SFR      %s (%s.asm:%d): %s (writes %s in a form the gate does not read)' % (
                    mod, mod, line, text, WATCHED[a] if not place else '%s%s' % ({v: k for k, v in asmscan.PORTS.items()}[place[1]], '.%d' % place[2] if bit else ''))


def scan_modules(asm_dir):
    """(the hand-written modules of the assembly directory (Silma's .s files: no SDCC file header), module ->
    {name: '0xNN'} of its equates for an address of the SFR space, bit addresses among them)"""
    hand, alias = set(), {}
    for p in os.listdir(asm_dir):
        if p.endswith('.asm'):
            with open(os.path.join(asm_dir, p), errors='replace') as fh:
                text = fh.read()
            if 'File Created by SDCC' not in text[:400]:
                hand.add(p[:-4])
            names = {m.group(1): '0x%02X' % int(m.group(2), 16) for m in map(SFR_EQU.match, text.splitlines()) if m}
            if names:
                alias[p[:-4]] = names
    return hand, alias


def ri_const(f, k):
    """True when the R0 / R1 of the MOVX @Ri at instruction K got its value from a number (mov rN,#0x80): a fixed
    page offset, not the address of a PDATA object"""
    ri = [x[1:] for x in f.ins[k].args if x in ('@r0', '@r1')]
    if not ri:
        return False
    for j in range(k - 1, -1, -1):
        i = f.ins[j]
        if i.op in ('label', '.org') or i.op in asmscan.CALLS or i.op in asmscan.JUMPS:
            return False
        if i.args and i.args[0] == ri[0]:
            if i.op in ('inc', 'dec'):
                continue
            return i.op == 'mov' and len(i.args) == 2 and i.args[1].startswith('#') and \
                bool(asmscan.NUM.match(i.args[1][1:].strip().strip('()')))
    return False


def ri_problem(module, r_set, hand_asm, pseg, const=False):
    """why a MOVX @Ri of MODULE with the address value set R_SET is not a compiler PDATA access, or None"""
    base, size = pseg
    if module in hand_asm:
        return 'hand-written assembly: MOVX @Ri is for compiled PDATA objects only'
    if not size:
        return 'no PDATA object (PSEG) in this image'
    if const:
        return 'a constant page offset, not the address of a PDATA object'
    for v in r_set or ():
        a = v if v >= 0x100 else (base & 0xFF00) | v
        if not base <= a < base + size:
            return 'address 0x%04X is not in the PDATA objects (PSEG 0x%04X + %d bytes)' % (a, base, size)
    return None


def port_problem(place, v, func, rules):
    """why the write V (as asmscan.track2 says it) of FUNC to a port of the SFR space is refused, or None. PLACE: asmscan.sfr_place;
    RULES: those of kind 'sfrbit', first and last are bit addresses"""
    port = {a: n for n, a in asmscan.PORTS.items()}[place[1]]
    if place[2] is None:
        return '%s written as a byte' % port
    a = place[1] + place[2]
    pin = '%s.%d' % (port, place[2])
    hits = [r for r in rules if r['first'] <= a <= r['last']]
    if not hits:
        return '%s has no never-write rule' % pin
    r = min(hits, key=lambda x: x['last'] - x['first'])
    val, only = asmscan.BIT.get(v), r['only_in']
    if func in only.get('*', ()) or val is not None and (val in r['values'] or func in only.get('0x%02X' % val, ())):
        return None
    return '%s = %s, %s allows %s' % (pin, 'not known' if val is None else val, r['key'], '; '.join(
        ['%d' % x for x in r['values']] + ['%s only in %s' % (k, '/'.join(fs)) for k, fs in only.items()]) or 'no write')


def load_allow(path):
    out = {}
    if path and os.path.exists(path):
        for ln in open(path):
            if not ln.strip() or ln.lstrip().startswith('#'):
                continue
            f = ln.rstrip('\n').split('\t')
            if len(f) >= 3 and f[0] == 'COMPUTED':
                out[(f[1], f[2].strip())] = f[3] if len(f) > 3 else ''
    return out


# ---- rule kind 'rmw': a bit-level view of A and R0-R7 between a read and the write of one register. A value is
# (known 0, known 1, kept from the read) as three bit masks; the bits in none of them are not known.
B_KEEP = (0x00, 0x00, 0xFF)
B_UNK = (0x00, 0x00, 0x00)
STOPS = {'label', 'ret', 'reti', 'lcall', 'acall', 'call', 'ljmp', 'sjmp', 'ajmp', 'jmp', 'jz', 'jnz', 'jc', 'jnc',
         'jb', 'jnb', 'jbc', 'cjne', 'djnz', '.org'}
A_CHANGERS = {'xrl', 'add', 'addc', 'subb', 'inc', 'dec', 'cpl', 'rl', 'rr', 'rlc', 'rrc', 'swap', 'xch', 'xchd',
              'pop', 'movc', 'mul', 'div', 'da', 'movx'}


def b_const(c):
    return (0xFF ^ c, c, 0x00)


def b_and(x, y):
    k0 = x[0] | y[0]
    return (k0, x[1] & y[1], ((x[2] & y[1]) | (y[2] & x[1]) | (x[2] & y[2])) & (0xFF ^ k0))


def b_or(x, y):
    k1 = x[1] | y[1]
    return (x[0] & y[0], k1, ((x[2] & y[0]) | (y[2] & x[0]) | (x[2] & y[2])) & (0xFF ^ k1))


def rmw_value(f, j, k):
    """the value written by instruction k (MOVX @DPTR,A) as bits of the read at instruction j (MOVX A,@DPTR), or None
    when the run between them is not straight or uses an instruction this view does not follow"""
    regs = {'a': B_KEEP}

    def opnd(x):
        x = x.lower()
        if x.startswith('#'):
            try:
                return b_const(int(x[1:], 0) & 0xFF)
            except ValueError:
                return None
        if x == 'a':
            return regs.get('a', B_UNK)
        if x.startswith('ar') and x[2:].isdigit():
            x = x[1:]
        if x.startswith('r') and x[1:].isdigit():
            return regs.get(x, B_UNK)
        return None

    def dest(x):
        x = x.lower()
        if x.startswith('ar') and x[2:].isdigit():
            return x[1:]
        if x == 'a' or (x.startswith('r') and x[1:].isdigit()):
            return x
        return None

    for i in f.ins[j + 1:k]:
        op, args = i.op, [x.lower() for x in i.args]
        if op in STOPS:
            return None
        if op == 'mov' and len(args) == 2:
            d = dest(args[0])
            if d is None:
                if args[0] in ('dptr', 'dpl', 'dph'):
                    continue
                return None                 # a store to memory between the read and the write: not followed
            v = opnd(args[1])
            regs[d] = B_UNK if v is None else v
        elif op in ('anl', 'orl') and len(args) == 2:
            d = dest(args[0])
            if d is None:
                return None
            x, y = opnd(args[0]), opnd(args[1])
            if x is None or y is None:
                regs[d] = B_UNK
            else:
                regs[d] = b_and(x, y) if op == 'anl' else b_or(x, y)
        elif op == 'clr' and args == ['a']:
            regs['a'] = b_const(0)
        elif op in ('inc', 'dec') and args and args[0] == 'dptr':
            continue
        elif op in A_CHANGERS:
            for x in args or ['a']:
                d = dest(x)
                if d is not None:
                    regs[d] = B_UNK
            if op in ('mul', 'div', 'movc', 'movx', 'xch', 'pop', 'da'):
                regs['a'] = B_UNK
        elif op in ('nop', 'push', 'setb', 'clr'):
            continue
        else:
            return None
    i = f.ins[k]
    if i.op != 'movx' or [x.lower() for x in i.args] != ['@dptr', 'a']:
        return None
    return regs.get('a', B_UNK)


def rmw_ok(val, mask, value):
    out = 0xFF ^ mask
    return (val[2] & out) == out and (val[1] & mask) == (value & mask) and (val[0] & mask) == ((0xFF ^ value) & mask)


def solve_fn(f, entry, join, transfer):
    """forward dataflow over one function; returns (state before each instruction, None = unreachable)"""
    succ, exits = asmscan.cfg(f)
    n = len(f.ins)
    before = [None] * n
    if not n:
        return before
    before[0] = entry
    work = [0]
    while work:
        k = work.pop()
        out = transfer(k, before[k])
        for t in succ[k]:
            new = out if before[t] is None else join(before[t], out)
            if new != before[t]:
                before[t] = new
                work.append(t)
    return before


# instructions that leave A and DPTR as they are, whatever their operands
FLOW_KEEPS = {'label', 'push', 'nop', 'jz', 'jnz', 'jc', 'jnc', 'jb', 'jnb', 'sjmp', 'ljmp', 'ajmp', 'cjne'}
FLOW_DEST = {'mov', 'setb', 'clr', 'cpl', 'inc', 'dec', 'anl', 'orl', 'xrl', 'djnz', 'pop', 'jbc', 'xch'}    # change operand 1
FLOW_DPTR = {'dptr'} | {x.lower() for x in asmscan.DPTR_PARTS}


def flow_writes(f, syms):
    """{instruction index: (address, value set or None)} of the MOVX @DPTR,A of a hand-written function whose DPTR is one
    number on every path to it. asmscan.track2 forgets everything at a label, so it does not see a write behind a
    branch, as in kernel/isr_timer1.s: 'mov dptr,#PIN', then one of two values, a label and the write."""
    def num(x, mask=0xFFFF):
        v = asmscan.value(x, syms)
        return None if v is None else frozenset([v & mask])

    def tr(k, st):
        i = f.ins[k]
        op, args = i.op, i.args
        d = args[0].lower() if args else ''
        dptr, a = st
        if op in FLOW_KEEPS or (op == 'movx' and d == '@dptr'):
            return st
        if op == 'mov' and d == 'dptr':
            return num(args[1]), a
        if op == 'mov' and d in ('a', 'acc'):
            return dptr, num(args[1], 0xFF)
        if op == 'clr' and d == 'a':
            return dptr, frozenset([0])
        if op == 'movx' or op in A_CHANGERS and d == 'a' and op != 'xch':
            return dptr, None
        if op not in FLOW_DEST:
            return None, None
        ops = [x.lower() for x in args] if op == 'xch' else [d]
        if any(x in FLOW_DPTR for x in ops):
            dptr = None
        # a bit of A by name or by number (E0-E7) as well as A itself
        if any(x == 'a' or x.startswith('acc') or re.match(r'0x0*e[0-7]$', x) for x in ops):
            a = None
        return dptr, a

    def join(x, y):
        return tuple(None if p is None or q is None else p | q for p, q in zip(x, y))
    out = {}
    before = solve_fn(f, (None, None), join, tr)
    for k, i in enumerate(f.ins):
        if i.op == 'movx' and [x.lower() for x in i.args] == ['@dptr', 'a'] and before[k] is not None:
            dptr, a = before[k]
            if dptr is not None and len(dptr) == 1:
                out[k] = (min(dptr), a)
    return out


def dps_window_check(funcs, errs):
    """NW-DPSWIN: DPS_SELF_MASK owners write DPS only inside their own EA = 0 window (text order); each owner must
    be in the build when its module is"""
    mods = {f.module for f in funcs}
    for mod, name in DPS_SELF_MASK:
        fs = [f for f in funcs if f.module == mod and f.name == name]
        if mod in mods and not fs:
            errs.append('NW-DPSWIN   %s:%s: owner named by DPS_SELF_MASK not found' % (mod, name))
        for f in fs:
            masked, dps = False, 0
            for i in f.ins:
                a0 = i.args[0] if i.args else ''
                loc = '%s:%s (%s.asm:%d)' % (f.module, f.name, f.module, i.line)
                if a0 in EA_NAMES and i.op in ('clr', 'setb', 'mov', 'cpl'):
                    masked = i.op == 'clr'
                elif a0 in DPS_NAMES and i.op in ('inc', 'dec', 'mov', 'orl', 'anl', 'xrl'):
                    dps += 1
                    if not masked:
                        errs.append('NW-DPSWIN   %s: %s outside the EA = 0 window' % (loc, i.text))
                elif masked and i.op in WIN_EXITS:
                    errs.append('NW-DPSWIN   %s: %s inside the EA = 0 window' % (loc, i.text))
            if not dps:
                errs.append('NW-DPSWIN   %s:%s: no DPS write found (gate out of step with the code)' % (f.module,
                                                                                                    f.name))


def order_check(f, oev, rule, errs, where):
    """oev: instruction index -> 'set' (after_reg = after_value), 'clr' (another after_reg write), 'chk' (reg = value
    or a value that may be it). Every 'chk' needs 'set' before it on every path from the entry."""
    def tr(k, st):
        e = oev.get(k)
        return True if e == 'set' else (False if e == 'clr' else st)
    must = solve_fn(f, False, lambda a, b: a and b, tr)
    for k, e in oev.items():
        if e == 'chk' and must[k] is not None and not must[k]:
            errs.append('NW-ORDER    %s (%s.asm:%d): 0x%04X = 0x%02X without 0x%04X = 0x%02X before it on every path '
                        '(%s)' % (where, f.module, f.ins[k].line, rule['reg'], rule['value'], rule['after_reg'],
                                  rule['after_value'], rule['key']))


def blpwm_check(f, offs, rule, errs, where):
    """offs: instruction indices of the backlight-off writes; each needs a call of the PWM's stop before it on every
    path from the entry, with no call in between that may start the PWM again"""
    def tr(k, st):
        i = f.ins[k]
        if i.op not in asmscan.CALLS:
            return st
        return True if rule['stop'] in i.args else (False if any(x in i.args for x in rule['starts']) else st)
    must = solve_fn(f, False, lambda a, b: a and b, tr)
    for k in offs:
        if must[k] is not None and not must[k]:
            errs.append('NW-BLPWM    %s (%s.asm:%d): 0x%04X = 0x%02X without a call of %s before it on every path '
                        '(%s)' % (where, f.module, f.ins[k].line, rule['reg'], rule['value'], rule['stop'],
                                  rule['key']))


def hold_check(f, kinds, hold, errs, where):
    """path rules of the SCL hold on one function; kinds: instruction index -> event kind"""
    succ, exits = asmscan.cfg(f)
    n = len(f.ins)
    if not n:
        return
    preds = [[] for _ in range(n)]
    for k, s in enumerate(succ):
        for t in s:
            preds[t].append(k)

    def solve(entry, join, transfer):
        """forward dataflow; returns the state before each instruction (None = unreachable)"""
        before = [None] * n
        before[0] = entry
        work = [0]
        while work:
            k = work.pop()
            out = transfer(k, before[k])
            for t in succ[k]:
                new = out if before[t] is None else join(before[t], out)
                if new != before[t]:
                    before[t] = new
                    work.append(t)
        return before

    def tr_hold(k, s):
        e = kinds.get(k)
        return True if e == 'set' else (False if e == 'clr' else s)

    # H1: the hold may be set when the function returns, jumps out or calls
    may = solve(False, lambda a, b: a or b, tr_hold)
    for k in range(n):
        if may[k] is None:
            continue
        after = tr_hold(k, may[k])
        i = f.ins[k]
        if exits[k] and after:
            errs.append('NW-HOLD     %s (%s.asm:%d): may leave with FF2E bit 0 (SCL hold) set' % (where, f.module, i.line))
        elif i.op in asmscan.CALLS and may[k]:
            errs.append('NW-HOLD     %s (%s.asm:%d): calls with the SCL hold set' % (where, f.module, i.line))
    # H2: in a function with a soft reset, every park and the reset come after a release on every path
    if any(v == 'reset' for v in kinds.values()):
        def tr_released(k, s):
            e = kinds.get(k)
            return True if e == 'clr' else (False if e == 'set' else s)

        must = solve(False, lambda a, b: a and b, tr_released)
        for k, e in kinds.items():
            if e in ('park', 'reset') and must[k] is not None and not must[k]:
                errs.append('NW-HOLD     %s (%s.asm:%d): %s before FF2E is released (FF2E = 0x%02X must come first)' % (
                    where, f.module, f.ins[k].line, 'debug slave park' if e == 'park' else 'soft reset',
                    hold['release']))
    # H3: the crash path releases the hold with its first XDATA write
    if f.name in hold.get('release_first_in', []):
        first = solve(True, lambda a, b: a or b, lambda k, s: False if k in kinds else s)
        for k, e in kinds.items():
            if first[k] and e != 'clr':
                errs.append('NW-HOLD     %s (%s.asm:%d): XDATA write before the SCL release (first write must be '
                            'FF2E = 0x%02X)' % (where, f.module, f.ins[k].line, hold['release']))


def table_rows(rows, rule_for, orders, hold, rstvcc):
    """the rows of the step tables as writes of their callers (seqsites.py); a table gives no order or hold proof,
    so rows on such registers fail as the generator refuses them (SEQ-NW). A row of an rmw rule passes only as an
    RMW step whose mask and value the rule gives to every caller"""
    errs = []
    for r in rows:
        w = seqsites.written(r)
        if w is None:
            continue
        d, val, mask = w
        loc, fs = r['where'], [x.split(':')[-1] for x in r['funcs']]

        def inside(names):
            return bool(fs) and all(f in names or '_' + f in names for f in fs)
        for o in orders:
            if d in (o['reg'], o['after_reg']):
                errs.append('NW-ORDER    %s: 0x%04X has a write-order rule (%s): order is not provable in a table' % (
                    loc, d, o.get('key', 'order')))
        if hold and (d == hold['reg'] or d == hold['reset'][0]):
            errs.append('NW-HOLD     %s: 0x%04X is an SCL-hold / soft-reset register' % (loc, d))
        if rstvcc and d == rstvcc['reset'][0]:
            errs.append('NW-RSTVCC   %s: 0x%04X is the soft reset' % (loc, d))
        rl = rule_for(d)
        if rl is None:
            continue
        only = rl.get('only_in', {})
        if rl['kind'] == 'refuse':
            errs.append('NW-REFUSE   %s: write to 0x%04X (%s, %s)' % (loc, d, rl['key'], rl['source']))
        elif rl['kind'] == 'xram_window':
            errs.append('NW-WINDOW   %s: write to 0x%04X (%s)' % (loc, d, rl['key']))
        elif rl['kind'] == 'funcs':
            if not inside(only.get('*', [])):
                errs.append('NW-FUNCS    %s: write to 0x%04X outside %s (%s, %s)' % (
                    loc, d, '/'.join(only.get('*', [])), rl['key'], rl['source']))
        elif rl['kind'] == 'rmw':
            if not inside(only) or r['op'] != 'RMW' or not all(
                    any(m_ == mask and v_ == val for m_, v_ in only.get(f, only.get('_' + f, []))) for f in fs):
                errs.append('NW-RMW      %s: 0x%04X %s mask 0x%02X is not a read-modify-write its rule allows in '
                            'its callers (%s, %s)' % (loc, d, r['op'], mask, rl['key'], rl['source']))
        elif rl['kind'] == 'one_of':
            if val is None or mask != 0xFF:
                errs.append('NW-UNKNOWN  %s: value written to 0x%04X not known as a byte (%s allows %s)' % (
                    loc, d, rl['key'], ' '.join('0x%02X' % x for x in rl['values'])))
            elif val not in rl['values'] and not inside(only.get('0x%02X' % val, [])):
                errs.append('NW-VALUE    %s: 0x%02X written to 0x%04X (%s allows %s)' % (
                    loc, val, d, rl['key'], ' '.join('0x%02X' % y for y in rl['values'])))
    return errs


def main():
    rows, seq_errs, seq_on = seqsites.check(sys.argv)
    a = [x for i, x in enumerate(sys.argv[1:]) if not x.startswith('--') and sys.argv[i] not in ('--report', '--allow')]
    asm_dir, rules_p, noi = a[0], a[1], a[2]
    report = sys.argv[sys.argv.index('--report') + 1] if '--report' in sys.argv else None
    allow = load_allow(sys.argv[sys.argv.index('--allow') + 1] if '--allow' in sys.argv else None)
    data = json.load(open(rules_p))
    rules = [r for r in data['rules'] if r['kind'] != 'sfrbit']
    port_rules = [r for r in data['rules'] if r['kind'] == 'sfrbit']
    hold = data.get('hold')
    orders = data.get('order', [])
    isr = data.get('isr')
    rstvcc = data.get('rstvcc')
    blpwm = data.get('blpwm')
    crt0 = data.get('crt0')
    syms = asmscan.load_noi(noi)
    rst = asmscan.load_rst_syms(asm_dir)
    funcs = asmscan.load(asm_dir)
    hand_asm, sfr_alias = scan_modules(asm_dir)
    pseg = (syms.get('s_PSEG', 0), syms.get('l_PSEG', 0))
    mpage_crt0 = []         # (instruction index, function, value) of crt0's MPAGE writes
    if blpwm and blpwm['handler'] not in {f.name for f in funcs}:
        blpwm = None            # no backlight PWM in this image
    errs = []
    computed = collections.Counter()
    ranged = collections.Counter()
    writes = collections.Counter()
    allow_used = set()
    holdlog = {}
    rmwlog = []

    def rule_for(addr):
        best = None
        for r in rules:
            if r['first'] <= addr <= r['last']:
                if best is None or (r['last'] - r['first']) < (best['last'] - best['first']):
                    best = r
        return best

    seq_errs += table_rows(rows, rule_for, orders, hold, rstvcc) if seq_on else []
    seq_ok = seq_on and not seq_errs

    read = set()            # (module, line) of the direct writes that the gate knows as a port or a watched register
    for f in funcs:
        where = '%s:%s' % (f.module, f.name)
        rd_fff4 = wr_fff4 = False
        returns = any(i.op == 'reti' for i in f.ins)
        idx = {id(i): k for k, i in enumerate(f.ins)}
        kinds = {}              # instruction index -> 'set' / 'clr' / 'park' / 'reset' / 'w' (hold rules)
        oevs = [dict() for _ in orders]     # per order rule: instruction index -> 'set' / 'clr' / 'chk'
        in_isr = isr is not None and f.name in isr['funcs']
        nw_hit = False
        unresolved = []
        wr_seq = []             # (instruction index, address, values) of the known-address writes
        rd_seq = []             # (instruction index, address) of the known-address reads
        rmw_checks = []         # (instruction index, address, rule, location) of the writes of 'rmw' rules
        names = dict(syms, **rst.get(f.module, {}))
        flow = flow_writes(f, names) if f.module in hand_asm else {}
        for ev, i, t, v in asmscan.track2(f, names):
            loc = '%s (%s.asm:%d%s)' % (where, f.module, i.line, ' ' + i.src if i.src else '')
            if ev == 'ri':
                if (f.module, f.name) in RI_OWNERS:
                    continue
                why = ri_problem(f.module, t, hand_asm, pseg, ri_const(f, idx[id(i)]))
                if why:
                    errs.append('RI          %s: %s (%s)' % (loc, i.text, why))
                continue
            if ev == 'sfr':
                named = sfr_alias.get(f.module, {}).get(t, t)       # an equate of the module: its address
                bit = v in asmscan.BITS
                place = asmscan.sfr_place(t, bit) or asmscan.sfr_place(named, bit)
                if place or not bit and (t in DPS_NAMES + MPAGE_NAMES + SPC_FNC_NAMES or named in ('0x86', '0x8F', '0x92')):
                    read.add((f.module, i.line))
                if place:
                    why = port_problem(place, v, f.name, port_rules)
                    if why:
                        errs.append('NW-SFR      %s: %s (%s)' % (loc, i.text, why))
                elif (t in DPS_NAMES or named == '0x86' and not bit) and not f.module.endswith('crt0') and (f.module, f.name) not in DPS_OWNERS:
                    errs.append('NW-SFR      %s: %s (DPS is written by crt0 only)' % (loc, i.text))
                elif (t in MPAGE_NAMES or named == '0x92') and not (named == '0x92' and bit):
                    if f.module.endswith('crt0'):
                        mpage_crt0.append((idx[id(i)], f.name, v))
                    elif (f.module, f.name) not in MPAGE_OWNERS:
                        errs.append('NW-MPAGE    %s: %s (MPAGE names the PDATA page: crt0 sets it, nothing else '
                                    'writes it, coding rule 7)' % (loc, i.text))
                elif (t in SPC_FNC_NAMES or named == '0x8F') and (t == '_SPC_FNC' or not bit):
                    errs.append('NW-SFR      %s: %s (SPC_FNC is never written, rule CORE.WRS)' % (loc, i.text))
                continue
            if ev == 'rd':
                if t.exact == 0xFFF4:
                    rd_fff4 = True
                if t.exact is not None:
                    rd_seq.append((idx[id(i)], t.exact))
                continue
            # ev == 'wr'
            k = idx[id(i)]
            kinds[k] = 'w'
            if t.ranges is None and k in flow:
                at, v = flow[k]
                t = asmscan.Target({at >> 8}, {at & 0xFF})
            if t.ranges is None:
                computed[where] += 1
                unresolved.append((i, loc))
                continue
            vals = None if v is None else sorted(v)
            if in_isr:
                isr_hit = [(lo, hi) for lo, hi in isr['ranges'] if t.overlaps(lo, hi)]
                if isr_hit and t.exact is None:
                    errs.append('NW-ISR      %s: indexed write %s may reach an M1a register (%s)' % (loc, t.text(),
                                                                                                    isr['key']))
                # an exception with the value None: any value, for a register of one bit whose level follows a flag
                elif isr_hit and [f.name, t.exact, None] not in isr['except'] and \
                        not (vals and all([f.name, t.exact, x] in isr['except'] for x in vals)):
                    errs.append('NW-ISR      %s: handler writes 0x%04X (%s)' % (loc, t.exact, isr['key']))
            if t.exact is not None:
                for oi, o in enumerate(orders):
                    if t.exact == o['after_reg']:
                        oevs[oi][k] = 'set' if vals == [o['after_value']] else 'clr'
                    elif t.exact == o['reg'] and (vals is None or o['value'] in vals):
                        oevs[oi][k] = 'chk'
            if t.exact is None:
                ranged[where] += 1
                for r in rules:
                    if not t.overlaps(r['first'], r['last']):
                        continue
                    nw_hit = True
                    if r['kind'] == 'xram_window':
                        if f.name not in r.get('only_in', {}).get('*', []):
                            errs.append('NW-WINDOW   %s: indexed write %s reaches %s' % (loc, t.text(), r['key']))
                    else:
                        errs.append('NW-RANGE    %s: indexed write %s may reach 0x%04X-0x%04X (%s)' % (
                            loc, t.text(), r['first'], r['last'], r['key']))
                continue
            d = t.exact
            wr_seq.append((k, d, vals))
            if d < 0xD700 or d >= 0xE000:       # registers and DDC RAM (RAM writes are not listed)
                writes[(d, vals[0] if vals and len(vals) == 1 else None)] += 1
            if d == 0xFFF4:
                wr_fff4 = True
            if hold:
                if d == hold['reg']:        # a value that may hold SCL counts as a hold (unknown values fail anyway)
                    kinds[k] = 'clr' if vals is not None and not any(x & hold['mask'] for x in vals) else 'set'
                if any(d == p and vals == [pv] for p, pv in hold['park']):
                    kinds[k] = 'park'
                if d == hold['reset'][0] and vals is not None and any(x & hold['reset'][1] for x in vals):
                    kinds[k] = 'reset'
            r = rule_for(d)
            if r is None:
                continue
            nw_hit = True
            only = r.get('only_in', {})
            if r['kind'] == 'refuse':
                errs.append('NW-REFUSE   %s: write to 0x%04X (%s, %s)' % (loc, d, r['key'], r['source']))
            elif r['kind'] == 'xram_window':
                if f.name not in only.get('*', []):
                    errs.append('NW-WINDOW   %s: write to 0x%04X (%s)' % (loc, d, r['key']))
            elif r['kind'] == 'funcs':
                if f.name not in only.get('*', []):
                    errs.append('NW-FUNCS    %s: write to 0x%04X outside %s (%s, %s)' % (
                        loc, d, '/'.join(only.get('*', [])), r['key'], r['source']))
            elif r['kind'] == 'rmw':
                if f.name not in only:
                    errs.append('NW-FUNCS    %s: write to 0x%04X outside %s (%s, %s)' % (
                        loc, d, '/'.join(sorted(only)), r['key'], r['source']))
                else:
                    rmw_checks.append((k, d, r, loc))
            elif r['kind'] == 'one_of':
                if vals is None:
                    if f.name not in only.get('*', []):
                        errs.append('NW-UNKNOWN  %s: value written to 0x%04X not known (%s allows %s)' % (
                            loc, d, r['key'], ' '.join('0x%02X' % x for x in r['values'])))
                    continue
                for x in vals:
                    if x in r['values'] or f.name in only.get('0x%02X' % x, []):
                        continue
                    errs.append('NW-VALUE    %s: 0x%02X written to 0x%04X (%s allows %s%s)' % (
                        loc, x, d, r['key'], ' '.join('0x%02X' % y for y in r['values']),
                        ''.join('; 0x%s only in %s' % (kk[2:], '/'.join(fs)) for kk, fs in only.items() if kk != '*')))
        for k, d, r, loc in rmw_checks:
            js = [j for j, a_ in rd_seq if a_ == d and j < k]
            val = rmw_value(f, max(js), k) if js else None
            pairs = r['only_in'][f.name]
            if val is None:
                errs.append('NW-RMW      %s: write to 0x%04X is not a read-modify-write the gate can follow (%s)' % (
                    loc, d, r['key']))
            elif not any(rmw_ok(val, m_, v_) for m_, v_ in pairs):
                errs.append('NW-RMW      %s: 0x%04X written with known-0 %02X, known-1 %02X, kept %02X: not one of %s '
                            '(%s)' % (loc, d, val[0], val[1], val[2], ', '.join('mask 0x%02X value 0x%02X' % (m_, v_)
                                                                              for m_, v_ in pairs), r['key']))
            else:
                rmwlog.append('%s 0x%04X %s' % (where, d, r['key']))
        is_seq = f.name.lstrip('_') == seqsites.SEQ_RUN
        if nw_hit or is_seq:
            for i, loc in unresolved:
                key = (f.name, i.stext)
                if key in allow and (seq_ok or not is_seq):     # seq_run: only while the table check passes
                    allow_used.add(key)
                    continue
                errs.append('NW-COMPUTED %s: write through an address the gate cannot follow, in a function that '
                            'writes never-write registers: %s' % (loc, i.stext or i.text))
        if blpwm and f.name not in blpwm['exempt']:
            offs = [k for k, d, vals in wr_seq if d == blpwm['reg'] and (vals is None or blpwm['value'] in vals)]
            if offs:
                blpwm_check(f, offs, blpwm, errs, where)
                holdlog[where + ' blpwm'] = '%s %d' % (blpwm['key'], len(offs))
        if rstvcc:
            resets = [k for k, d, vals in wr_seq if d == rstvcc['reset'][0] and
                      (vals is None or any(x & rstvcc['reset'][1] for x in vals))]
            if resets:
                for k, d, vals in wr_seq:
                    if d == rstvcc['reg']:
                        errs.append('NW-RSTVCC   %s (%s.asm:%d): 0x%04X written in a function that resets the chip '
                                    '(%s)' % (where, f.module, f.ins[k].line, d, rstvcc['key']))
                holdlog[where + ' rstvcc'] = '%s %d' % (rstvcc['key'], sum(1 for x in wr_seq if x[1] == rstvcc['reg']))
        if crt0 and f.name == crt0['func']:
            first_call = min([k for k, i in enumerate(f.ins) if i.op in asmscan.CALLS] or [len(f.ins)])
            last_read = max([k for k, d in rd_seq if d in crt0['after_read']] or [-1])
            pos, at = 0, []
            for k, d, vals in sorted(wr_seq, key=lambda x: x[0]):
                if pos < len(crt0['seq']) and d == crt0['seq'][pos][0] and vals == [crt0['seq'][pos][1]]:
                    at.append(k)
                    pos += 1
            if pos < len(crt0['seq']):
                a, v = crt0['seq'][pos]
                errs.append('NW-CRT0     %s: 0x%04X = 0x%02X missing or out of order (%s: %s)' % (
                    where, a, v, crt0['key'], ', '.join('0x%04X = 0x%02X' % (x, y) for x, y in crt0['seq'])))
            elif at[0] <= last_read or at[-1] >= first_call:
                errs.append('NW-CRT0     %s (%s.asm:%d): the panel-pin writes must come after the snapshot read and '
                            'before the first call (%s)' % (where, f.module, f.ins[at[0]].line, crt0['key']))
            holdlog[where + ' crt0'] = '%s %d/%d' % (crt0['key'], pos, len(crt0['seq']))
            if pseg[1]:
                page = pseg[0] >> 8
                set_at = [k for k, fn, v in mpage_crt0 if fn == f.name and v == page and k < first_call]
                if not set_at or any(k >= first_call or v != page for k, fn, v in mpage_crt0 if fn == f.name):
                    errs.append('NW-MPAGE    %s: crt0 must set MPAGE = 0x%02X (the PDATA page, s_PSEG 0x%04X) once, '
                                'before its first call (coding rule 7)' % (where, page, pseg[0]))
                holdlog[where + ' mpage'] = '0x%02X %d' % (page, len(set_at))
        for oi, o in enumerate(orders):
            if any(e == 'chk' for e in oevs[oi].values()):
                order_check(f, oevs[oi], o, errs, where)
                holdlog[where + ' order'] = '%s %d' % (o['key'], sum(1 for e in oevs[oi].values() if e == 'chk'))
        if hold and any(e in ('set', 'clr', 'park', 'reset') for e in kinds.values()) or \
                (hold and f.name in hold.get('release_first_in', [])):
            hold_check(f, kinds, hold, errs, where)
            holdlog[where] = '/'.join('%s%d' % (e, sum(1 for v in kinds.values() if v == e))
                                      for e in ('set', 'clr', 'park', 'reset') if e in kinds.values())
        if returns and f.name.startswith('_isr') and not (rd_fff4 and wr_fff4):
            errs.append('ISR-FFF4    %s: handler returns without saving and restoring FFF4' % where)
    errs.extend(hidden_writes(asm_dir, {f.module for f in funcs}, read))
    if crt0 and crt0['func'] not in {f.name for f in funcs}:
        errs.append('NW-CRT0     %s: the startup function is not in the build' % crt0['func'])
    if hold:
        names = {f.name for f in funcs}
        for fn in hold.get('release_first_in', []):
            if fn not in names:
                errs.append('NW-HOLD     %s: crash-path function named by the hold rules is not in the build' % fn)

    dps_window_check(funcs, errs)
    errs += seq_errs
    lines = errs[:]
    lines.append('# step tables: %s, %d rows' % ('checked' if seq_on else 'NOT checked (no --seq)', len(rows)))
    lines.append('# unresolved-address writers (no never-write register in the same function): ' +
                 ', '.join('%s %d' % (k, n) for k, n in sorted(computed.items())))
    lines.append('# indexed writers (address sets clear of every rule): ' +
                 ', '.join('%s %d' % (k, n) for k, n in sorted(ranged.items())))
    lines.append('# audited unresolved writes used: ' + ', '.join('%s "%s"' % k for k in sorted(allow_used)))
    lines.append('# known-address register writes: %d distinct (address, value) pairs' % len(writes))
    lines.append('# SCL-hold events per function: ' + ', '.join('%s %s' % (k, v) for k, v in sorted(holdlog.items())))
    lines.append('# read-modify-writes proven (rules of kind rmw): ' + ', '.join(rmwlog))
    for k in sorted(set(allow) - allow_used):
        print('INFO  allowlist entry not used in this build: %s "%s"' % k)
    if report:
        with open(report, 'w') as fh:
            fh.write('\n'.join(lines) + '\n')
            for (d, v), n in sorted(writes.items(), key=lambda x: (x[0][0], -1 if x[0][1] is None else x[0][1])):
                fh.write('W 0x%04X %s x%d\n' % (d, '----' if v is None else '0x%02X' % v, n))
    for e in errs:
        print(e)
    print('# gate_neverwrite: %d functions, %d register write sites, %d indexed, %d unresolved (none beside a '
          'never-write register), %d hold-checked functions, %d violations' % (
              len(funcs), sum(writes.values()), sum(ranged.values()), sum(computed.values()), len(holdlog), len(errs)))
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
