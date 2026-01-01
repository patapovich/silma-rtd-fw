#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""sp_gate.py - build gate for code whose correctness depends on the hardware-stack layout.

Runs on the LINKED build (check stage): every <module>.rst listing in the link directory (address + bytes +
source text of every instruction), the NoICE symbol file, the map and the image (.ihx, or .bin). Code without a
listing (library modules pulled from mcs51.lib) is disassembled from the image at its map symbols.

Why: SDCC passes some data on the stack (the hidden result pointer of a struct-returning function, stack
arguments of runtime helpers such as sdcc_gptr_cmp, reentrant frames) and the callee finds it at a fixed offset
below its own SP. That offset assumes exactly ONE 2-byte return address between the data and the callee. Two of
our tools insert more:
  * a cross-bank call goes  LCALL __tb_F -> __rb_call (pushes a 2-byte switch-back address) -> RET into F,
    so F sees 4 bytes instead of 2 (a hang seen in an earlier banked build);
  * an outlined block (__ol_*) is entered with LCALL, so any SP read inside it, or any call made from inside it
    to a function that reads its caller's stack, is 2 bytes off.

What it does:
  1. Finds every instruction that names SP (direct address 0x81, decoded from the BYTES, so 'sp', '_SP' and
     '0x81' spellings are all caught) and classifies it:
       STARTUP   mov sp,#x in the startup module (--startup, default crt0)
       CLEANUP   dec sp / mov a,sp;add a,#-n;mov sp,a directly after a call (caller removes stack data)
       READ      mov a,sp / mov rN,sp / mov dir,sp: the value is followed (A, R0-R7, direct, XDATA store and
                 reload, add #imm / inc / dec, both sides of every branch inside the routine, into the outlined
                 blocks it calls) to every @Ri / movx @Ri access. Each access gets an ENTRY OFFSET
                 E = (offset from the SP value) + (pushes since the routine entry), so E = 0 / -1 is the routine's
                 own return address and E <= -2 is the caller's frame. A use the tracker does not model
                 (other arithmetic, push, store to IDATA/PDATA, XDATA address, argument in DPL/DPH/B of a call
                 or tail jump, return value, jmp @a+dptr, branch out of the routine) -> FAIL SP-UNTRACKED.
       anything else -> FAIL UNCLASSIFIED
  2. Routine contexts: interrupt handlers (vector table targets) and ISR tails (routines entered only by LJMP
     from a handler epilogue at depth 0, e.g. sdcc_atomic_maybe_rollback): E must be 0/-1 (interrupted PC).
     Normal routines: E <= -2 or a write at E <= 0 or a POP below the entry depth = STACK READER (strict);
     reads at E = 0/-1 only = RETURN-ADDRESS READER (warning unless allowlisted).
  3. Rules (FAIL = hard stop):
       STUB-STACKARG     a call site that pushes stack data and calls a __tb_ bank stub
       STUB-READER       a strict stack reader that has a bank stub
       OUTLINED-SP       an SP access inside an __ol_ block
       OUTLINED-STACK    push/pop not balanced inside an __ol_ block
       OUTLINED-CALL-READER  a call to a strict stack reader from inside an __ol_ block
       TAILJUMP-READER   LJMP/AJMP into a strict stack reader
       ADDR-TAKEN-READER the address of a strict stack reader is taken (function pointer / table)
       COMMON-DIRECT-READER  common code calls a banked address that holds a strict stack reader
       INDIRECT-STACKARG stack data passed through an indirect call (callee unknown)
       ISR-DEEP          an interrupt handler / ISR tail reads below the interrupted PC
       DEPTH-UNCERTAIN   a routine with stack accesses whose push/pop depth cannot be followed linearly
       REENTRANT         _bp (reentrant frames) or an SP increase that allocates a frame
       UNCLASSIFIED      any other instruction that names SP
       LISTING-MISMATCH  listing bytes differ from the image
       SP-UNTRACKED      an SP-derived value reaches a use the tracker cannot follow (fail-closed; audit + allowlist)
       FRAME-MISMATCH    a direct call of a caller-stack reader passes fewer stack bytes than the reader reads
       ALLOW-STALE       an allowlist entry whose routine code changed (skeleton differs)
     Warnings (no stop): UNREAD-STACKARG (stack data passed to a callee that never reads it), ALLOW-UNUSED
     (allowlist entry with nothing to match in this image, e.g. a debug-only routine in a release build),
     return-address readers reached through a stub / outlined block / tail jump.
  4. Allowlist (--allow FILE): 'KIND LABEL SKEL8 reason...', KIND = diag (stack bytes used only for logging /
     comparison; covers the reach rules STUB-READER, OUTLINED-CALL-READER, TAILJUMP-READER, COMMON-DIRECT-READER,
     ADDR-TAKEN-READER, FRAME-MISMATCH) or ok (audited: covers every rule of that routine). SKEL8 = sha256 of the routine's opcode skeleton (operands masked, so it survives
     relocation but not code changes); the report prints it for every finding.

usage: sp_gate.py --link DIR [--name silma] [--image FILE] [--allow FILE] [--out REPORT] [--json FILE]
                  [--window N] [--bankarea ADDR] [--startup MODULE]
exit 0 pass, 1 gate failed, 2 input error
Silma links one unbanked image in M0-M2: no stubs and no outlined blocks; the stack rules for handlers and
startup code still apply.
"""
import argparse, collections, glob, hashlib, json, os, re, sys

SPADDR = 0x81
STARTUP = 'crt0'

# ------------------------------------------------------------------------------------------------ 8051 decode
def ilen(op):
    lo, hi = op & 0x0F, op >> 4
    if lo == 1: return 2                                        # ajmp / acall
    if op in (0x02, 0x12, 0x10, 0x20, 0x30, 0x43, 0x53, 0x63, 0x75, 0x85, 0x90, 0xB4, 0xB5, 0xD5): return 3
    if 0xB6 <= op <= 0xBF: return 3                              # cjne @ri / rn,#,rel
    if op in (0x05, 0x15, 0x24, 0x25, 0x34, 0x35, 0x40, 0x42, 0x44, 0x45, 0x50, 0x52, 0x54, 0x55, 0x60, 0x62,
              0x64, 0x65, 0x70, 0x72, 0x74, 0x76, 0x77, 0x80, 0x82, 0x86, 0x87, 0x92, 0x94, 0x95, 0xA0, 0xA2,
              0xA6, 0xA7, 0xB0, 0xB2, 0xC0, 0xC2, 0xC5, 0xD0, 0xD2, 0xE5, 0xF5): return 2
    if 0x78 <= op <= 0x7F or 0x88 <= op <= 0x8F or 0xA8 <= op <= 0xAF or 0xD8 <= op <= 0xDF: return 2
    return 1

DIR1 = {0x05, 0x15, 0x25, 0x35, 0x45, 0x55, 0x65, 0x95, 0xC5, 0xE5, 0xF5, 0x42, 0x43, 0x52, 0x53, 0x62, 0x63,
        0x75, 0x86, 0x87, 0xA6, 0xA7, 0xB5, 0xC0, 0xD0, 0xD5} | set(range(0x88, 0x90)) | set(range(0xA8, 0xB0))

def direct_operands(b):
    """direct (internal RAM / SFR) addresses named by the instruction bytes b"""
    op = b[0]
    if op == 0x85: return [b[1], b[2]]
    if op in DIR1: return [b[1]]
    return []

def names_sp(b): return SPADDR in direct_operands(b)

def is_call(op): return op == 0x12 or (op & 0x1F) == 0x11
def is_jump(op): return op == 0x02 or (op & 0x1F) == 0x01

def code_target(addr24, b):
    """16-bit target of lcall/ljmp/acall/ajmp"""
    op = b[0]
    if op in (0x02, 0x12): return b[1] << 8 | b[2]
    if (op & 0x0F) == 1:
        pc = ((addr24 & 0xFFFF) + 2) & 0xFFFF
        return (pc & 0xF800) | ((op & 0xE0) << 3) | b[1]
    return None

def skel(blist):
    """opcode skeleton: operands masked (relocation-proof fingerprint of a routine)"""
    h = hashlib.sha256()
    for b in blist: h.update(bytes([b[0], len(b)]))
    return h.hexdigest()[:8]

def sx(v): return v - 256 if v >= 128 else v

# ------------------------------------------------------------------------------------------------ inputs
class Ins:
    __slots__ = ('addr', 'b', 'text', 'mod', 'rt', 'line', 'depth')
    def __init__(s, addr, b, text, mod, rt, line):
        s.addr, s.b, s.text, s.mod, s.rt, s.line, s.depth = addr, b, text, mod, rt, line, None

class Routine:
    def __init__(s, name, mod, entry, kind):
        s.name, s.mod, s.entry, s.kind = name, mod, entry, kind     # kind: func | ol | stub | asm | nolist
        s.ins = []
        s.cname = None
        s.irregular = None          # reason the linear depth could not be followed
        s.min_depth = 0
        s.ctx = 'normal'            # normal | isr | isrtail
        s.acc = []                  # stack accesses: (E, write, start_ins, access_ins)
        s.reader = None             # None | 'strict' | 'retaddr'
        s.refs = []                 # (ins, how) how = call | jump
        s.addr_taken = []
    def disp(s):
        return f'{s.mod}/{s.cname or s.name}'

INS_RE = re.compile(r'^\s+([0-9A-F]{6})((?: [0-9A-F]{2})+)\s+\[\s*\d+\]\s*(\d+)\s(.*)$')
LBL_RE = re.compile(r'^\s+([0-9A-F]{6})\s+(\d+)\s+([A-Za-z_$.][\w$.]*)::?\s*(;.*)?$')
AREA_RE = re.compile(r'^\s*\d+\s+\.area\s+(\w+)\s*(\(([^)]*)\))?')
FUNC_RE = re.compile(r'^\s+\d+\s+;\s+function\s+(\w+)\s*$')
BYTES_RE = re.compile(r'^\s+([0-9A-F]{6})((?: [0-9A-F]{2})+)(?:\s|$)')
ANY_RE = re.compile(r'^\s+(?:[0-9A-F]{6}(?: [0-9A-F]{2})*)?\s+\d+\s(.*)$')
DATA_DIR = re.compile(r'^(?:[\w$]+::?\s*)?\.(dw|db|byte|word)\b(.*)$', re.I)
SYM_RE = re.compile(r'(?<![\w$.])([A-Za-z_][\w]*)')

def load_image(path):
    img = bytearray(b'\xff' * 0x100000)
    if path.endswith('.bin'):
        d = open(path, 'rb').read(); img[:len(d)] = d; return img
    base = 0
    for line in open(path):
        line = line.strip()
        if not line.startswith(':'): continue
        r = bytes.fromhex(line[1:]); n, a, t = r[0], r[1] << 8 | r[2], r[3]
        if t == 0: img[base + a: base + a + n] = r[4:4 + n]
        elif t == 4: base = (r[4] << 8 | r[5]) << 16
        elif t == 2: base = (r[4] << 8 | r[5]) << 4
    return img

def parse_rst(path, routines, ins_all, imm_refs, bp_hits, code_labels, covered):
    mod = os.path.basename(path)[:-4]
    has_func_comments = False
    code = False; cur = None; pend = None
    for ln, l in enumerate(open(path, errors='replace'), 1):
        m = AREA_RE.match(l)
        if m:
            attrs = (m.group(3) or '').upper()
            code = 'CODE' in attrs or m.group(1) in ('CSEG', 'HICODE', 'HOME', 'CONST', 'XINIT', 'GSFINAL', 'RTKSW', 'RTKSTUB') \
                or m.group(1).startswith(('BANK', 'GSINIT'))
            continue
        m = FUNC_RE.match(l)
        if m: pend = m.group(1); has_func_comments = True; continue
        m = LBL_RE.match(l)
        if m:
            if not code: continue
            name = m.group(3)
            code_labels.add(int(m.group(1), 16))
            if name.endswith('$') or re.match(r'^\d', name): continue
            addr = int(m.group(1), 16)
            if name.startswith('__ol_'): kind = 'ol'
            elif name.startswith('__tb_'): kind = 'stub'
            elif pend and name == '_' + pend: kind = 'func'
            elif has_func_comments: continue          # other labels inside SDCC functions do not start a routine
            else: kind = 'asm'
            cur = Routine(name, mod, addr, kind)
            if kind == 'func': cur.cname = pend; pend = None
            routines.append(cur)
            continue
        m = INS_RE.match(l)
        if m and code:
            text = m.group(4).split(';')[0].strip()
            if not text or text.startswith('.'):
                pass
            else:
                b = bytes.fromhex(m.group(2).replace(' ', ''))
                i = Ins(int(m.group(1), 16), b, re.sub(r'\s+', ' ', text), mod, cur, ln)
                ins_all.append(i)
                if cur is not None: cur.ins.append(i)
                if '#' in text:
                    for s in SYM_RE.findall(text.split('#', 1)[1]): imm_refs[s].append((mod, ln, i.addr, text))
                if re.search(r'(?<![\w$])_bp(?![\w$])', text): bp_hits.append((mod, ln, text))
            continue
        md = BYTES_RE.match(l) if code else None
        if md:
            a0 = int(md.group(1), 16); covered.update(range(a0, a0 + len(md.group(2).split())))
        m = ANY_RE.match(l) if code else None
        if m:
            md = DATA_DIR.match(m.group(1).strip())
            if md:
                for s in SYM_RE.findall(md.group(2).split(';')[0]): imm_refs[s].append((mod, ln, None, md.group(0)[:80]))

# ------------------------------------------------------------------------------------------------ analysis
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--link', required=True)
    ap.add_argument('--name', default='silma')
    ap.add_argument('--startup', default='crt0', help='module whose mov sp,#imm is the startup code')
    ap.add_argument('--image', help='.ihx or .bin (default LINK/NAME.ihx)')
    ap.add_argument('--allow')
    ap.add_argument('--out')
    ap.add_argument('--json')
    ap.add_argument('--window', type=int, default=96)
    ap.add_argument('--bankarea', help='start of the banked window (default: from the map, BANK1 base)')
    a = ap.parse_args()
    global STARTUP
    STARTUP = a.startup
    L = a.link
    noi = os.path.join(L, a.name + '.noi'); mapf = os.path.join(L, a.name + '.map')
    image = a.image or os.path.join(L, a.name + '.ihx')
    for p in (noi, mapf, image):
        if not os.path.exists(p): print(f'sp_gate: missing {p}'); return 2
    img = load_image(image)
    sym = {}; byaddr = collections.defaultdict(list)
    for line in open(noi, errors='replace'):
        m = re.match(r'^DEF\s+(\S+)\s+0x([0-9A-Fa-f]+)', line)
        if m: sym[m.group(1)] = int(m.group(2), 16); byaddr[int(m.group(2), 16)].append(m.group(1))
    csyms = set(); cname = {}
    for line in open(mapf, errors='replace'):
        m = re.match(r'^C:\s+([0-9A-F]{8})\s+(\S+)', line)
        if m and re.match(r'^[sl]_\w+$', m.group(2)): continue     # linker area start / length symbols, not code
        if m: csyms.add(int(m.group(1), 16)); cname.setdefault(int(m.group(1), 16), m.group(2))
    bankarea = None
    m = re.search(r'^BANK1\s*=\s*0x([0-9a-fA-F]+)', open(mapf, errors='replace').read(), re.M)
    if m: bankarea = int(m.group(1), 16) & 0xFFFF
    if os.path.exists(os.path.join(L, 'bankarea')): bankarea = int(open(os.path.join(L, 'bankarea')).read().strip(), 0)
    if a.bankarea: bankarea = int(a.bankarea, 0)
    if bankarea is None: bankarea = 0x10000                  # unbanked image
    rb_bank = {sym[f'__rb_bank{k}']: k for k in range(16) if f'__rb_bank{k}' in sym}

    routines = []; ins_all = []; imm_refs = collections.defaultdict(list); bp_hits = []
    code_labels = set(); covered = set()
    rsts = sorted(glob.glob(os.path.join(L, '*.rst')))
    if not rsts: print('sp_gate: no .rst listings in', L); return 2
    for p in rsts: parse_rst(p, routines, ins_all, imm_refs, bp_hits, code_labels, covered)

    F = []      # findings: (level, rule, text, routine-or-None)
    def find(level, rule, text, rt=None): F.append((level, rule, text, rt))

    # listing bytes = image bytes
    bad = 0
    for i in ins_all:
        if bytes(img[i.addr:i.addr + len(i.b)]) != i.b:
            bad += 1
            if bad <= 5: find('FAIL', 'LISTING-MISMATCH', f'{loc(i, bankarea)} {i.mod}.rst:{i.line} listing {i.b.hex()} image {bytes(img[i.addr:i.addr+len(i.b)]).hex()}')
    # code without a listing (library modules): decode from the image at code symbols that no listing labels
    csorted = sorted(csyms)
    nolist = []
    for k, s in enumerate(csorted):
        if s in code_labels or s in covered: continue
        end = csorted[k + 1] if k + 1 < len(csorted) else s + 256
        mn = cname.get(s, '?%06X' % s)
        names = [n for n in byaddr.get(s, []) if n.startswith(mn)] or [mn]
        r = Routine(names[0], '(library)', s, 'nolist'); pc = s
        while pc < end and pc < s + 512 and pc not in covered:
            n = ilen(img[pc]); b = bytes(img[pc:pc + n])
            i = Ins(pc, b, dis_text(b), '(library)', r, 0); r.ins.append(i); ins_all.append(i); pc += n
        if r.ins: routines.append(r); nolist.append(r)

    entry = {}
    for r in routines:
        if r.entry not in entry or entry[r.entry].kind in ('asm',): entry[r.entry] = r
    by16 = collections.defaultdict(list)
    for r in routines: by16[r.entry & 0xFFFF].append(r)

    def bank_of(addr):
        return 'C' if (addr < 0x10000 and (addr & 0xFFFF) < bankarea) else addr >> 16
    def resolve(i):
        t = code_target(i.addr, i.b)
        if t is None: return None, None
        if t < bankarea: return t, entry.get(t)
        cb = bank_of(i.addr)
        if cb == 'C': return ('?', t), None              # common -> banked address: bank not known statically
        a24 = (cb << 16) | t
        return a24, entry.get(a24)

    # stubs: mov r0,#lo ; mov r1,#hi ; ljmp __rb_bankN
    stub_target = {}
    for r in routines:
        if r.kind == 'stub' and len(r.ins) >= 3:
            b0, b1, b2 = r.ins[0].b, r.ins[1].b, r.ins[2].b
            if b0[0] == 0x78 and b1[0] == 0x79 and b2[0] == 0x02:
                k = rb_bank.get(b2[1] << 8 | b2[2])
                if k is not None:
                    stub_target[r.entry] = (k << 16) | (b1[1] << 8 | b0[1]) if (b1[1] << 8 | b0[1]) >= bankarea else (b1[1] << 8 | b0[1])
    trampolines = {r.entry for r in routines if r.ins and (r.ins[0].b[:1] == b'\x73' or
                   (len(r.ins) > 1 and r.ins[0].b == b'\xe4' and r.ins[1].b == b'\x73'))}

    # push depth per routine, along the control flow from the entry (depth = bytes pushed since entry)
    for r in routines: cfg_depth(r)

    # references (calls / jumps) by bytes
    for i in ins_all:
        op = i.b[0]
        if is_call(op) or is_jump(op):
            t24, tr = resolve(i)
            if isinstance(t24, tuple):
                for cand in by16.get(t24[1], []):
                    cand.refs.append((i, 'call' if is_call(op) else 'jump', 'common->banked'))
            elif tr is not None:
                tr.refs.append((i, 'call' if is_call(op) else 'jump', ''))

    # interrupt handlers from the vector table (bank 0 copy of common)
    isr = {}
    vec_end = min([c for c in csyms if c > 2] + [0x83])
    for v in range(0x03, vec_end, 8):
        if img[v] == 0x02:
            t = img[v + 1] << 8 | img[v + 2]
            if t in entry: isr[t] = v
    for r in routines:
        if r.entry in isr: r.ctx = 'isr'
    for r in routines:
        if r.ctx == 'normal' and r.refs and all(h == 'jump' and i.rt is not None and i.rt.ctx == 'isr' and i.depth == 0
                                                for i, h, _ in r.refs):
            r.ctx = 'isrtail'

    # ---------------------------------------------------------------- SP accesses
    spacc = []      # rows for the report: (class, ins, detail, verdict)
    cleanup_sites = []
    def prev_ins(i):
        r = i.rt
        if r is None: return None
        k = r.ins.index(i)
        return r.ins[k - 1] if k else None
    idx_cache = {}
    def rindex(i):
        r = i.rt
        if r not in idx_cache: idx_cache[r] = {id(x): n for n, x in enumerate(r.ins)}
        return idx_cache[r][id(i)]

    def dptr_before(rt, k):
        for j in range(k - 1, max(-1, k - 6), -1):
            b = rt.ins[j].b
            if b[0] == 0x90: return b[1] << 8 | b[2]
            if b[0] in (0xA3, 0x12, 0x02, 0x80, 0x73, 0x22) or (b[0] & 0x1F) == 0x01 or b[0] in COND or \
               any(x in (0x82, 0x83) for x in direct_operands(b)): return None
        return None

    ARITH = (set(range(0x24, 0x30)) | set(range(0x34, 0x40)) | set(range(0x44, 0x50)) | set(range(0x54, 0x60)) |
             set(range(0x64, 0x70)) | set(range(0x94, 0xA0)))
    A_USE = {0x03, 0x13, 0x23, 0x33, 0xC4, 0xD4, 0xF4, 0x84, 0xA4, 0x83, 0x93}
    AT_RI_COMBINE = {0x26, 0x27, 0x36, 0x37, 0x46, 0x47, 0x56, 0x57, 0x66, 0x67, 0x96, 0x97, 0xC6, 0xC7, 0xD6, 0xD7, 0xF6, 0xF7}
    AT_RI_WRITE = {0x06, 0x07, 0x16, 0x17, 0x76, 0x77, 0xA6, 0xA7, 0xC6, 0xC7, 0xD6, 0xD7, 0xF6, 0xF7}
    AT_RI_SETS_A = {0x26, 0x27, 0x36, 0x37, 0x46, 0x47, 0x56, 0x57, 0x66, 0x67, 0x96, 0x97, 0xC6, 0xC7, 0xD6, 0xD7, 0xE6, 0xE7}
    # SDCC passes the first argument / returns the value in DPL (1 byte), DPL DPH (2), DPL DPH B (3), +A (4 bytes).
    # A alone carries data only as the top byte of a long/float, so a live SP value in A at a call / RET is taken
    # as a stale scratch value (seen in an earlier build: a sampler kept SP-16 in A after storing it, then called on).
    ARGS = (0x82, 0x83, 0xF0)
    idxmap = {}
    def index_of(rt, a24):
        if rt not in idxmap: idxmap[rt] = {x.addr: n for n, x in enumerate(rt.ins)}
        return idxmap[rt].get(a24)

    def track(start_rt, k0, regs):
        """follow SP-derived values from instruction k0 of start_rt along every path of the routine (both sides of
        each branch, jumps inside the routine, into the outlined blocks it calls).
        returns (accesses, escapes, spwrites, lost); lost = an SP-derived value is used in a way the tracker does not
        model (arithmetic other than add #imm / inc / dec, pushed, stored to IDATA, used as an XDATA address, passed
        to a call or a tail jump, returned, jmp @a+dptr, branch out of the routine): fail-closed."""
        acc = []; esc = []; spw = []; lost = []
        budget = [a.window * 8]; seen = set()
        A = 'A'
        def dloc(d): return A if d == 0xE0 else d
        def run(rt, k, regs, dptr, xst, lvl):
            def g(x): return regs.get(x)
            def setr(x, v):
                if v is None: regs.pop(x, None)
                else: regs[x] = v
            def lose(i, why): lost.append((i, why))
            while regs:
                if k >= len(rt.ins):
                    lose(rt.ins[-1], 'the path runs off the end of the routine'); return dptr, False
                if budget[0] <= 0:
                    lose(rt.ins[k], 'path budget exhausted (--window)'); return dptr, False
                if lvl == 0:
                    st = (id(rt), k, tuple(sorted((str(x), v) for x, v in regs.items())))
                    if st in seen: return dptr, False
                    seen.add(st)
                budget[0] -= 1
                i = rt.ins[k]; b = i.b; op = b[0]; k += 1
                live_args = [x for x in ARGS if x in regs]
                # ---- @R0/@R1 forms: an access through an SP-derived pointer is a stack access
                if (op & 0x0F) in (6, 7):
                    ri = op & 1
                    if ri in regs: acc.append(('I', regs[ri], op in AT_RI_WRITE, i))
                    if op in AT_RI_COMBINE and A in regs: lose(i, 'SP-derived value combined with / stored to IDATA')
                    if op in (0xA6, 0xA7) and dloc(b[1]) in regs: lose(i, 'SP-derived value stored to IDATA')
                    if op in (0x86, 0x87): setr(dloc(b[1]), None)
                    elif op in AT_RI_SETS_A: setr(A, None)
                    continue
                # ---- modelled moves and offsets
                if op == 0x24 and A in regs: regs[A] += sx(b[1]); continue          # add a,#imm
                if op == 0x04 and A in regs: regs[A] += 1; continue
                if op == 0x14 and A in regs: regs[A] -= 1; continue
                if 0xF8 <= op <= 0xFF: setr(op - 0xF8, g(A)); continue              # mov Rn,a
                if 0xE8 <= op <= 0xEF: setr(A, g(op - 0xE8)); continue              # mov a,Rn
                if 0xC8 <= op <= 0xCF:
                    x, y = g(A), g(op - 0xC8); setr(A, y); setr(op - 0xC8, x); continue
                if 0x08 <= op <= 0x0F:
                    if (op - 8) in regs: regs[op - 8] += 1
                    continue
                if 0x18 <= op <= 0x1F:
                    if (op - 0x18) in regs: regs[op - 0x18] -= 1
                    continue
                if op == 0xF5:                                                       # mov dir,a
                    if b[1] == SPADDR:
                        if A in regs: spw.append((regs[A], i))
                        continue
                    setr(dloc(b[1]), g(A)); continue
                if op == 0xE5: setr(A, g(dloc(b[1]))); continue
                if 0x88 <= op <= 0x8F:
                    if b[1] == SPADDR:
                        if (op - 0x88) in regs: spw.append((regs[op - 0x88], i))
                        continue
                    setr(dloc(b[1]), g(op - 0x88)); continue
                if 0xA8 <= op <= 0xAF: setr(op - 0xA8, g(dloc(b[1]))); continue
                if op == 0x85:                                                       # mov dst,src = 85 src dst
                    if b[2] == SPADDR:
                        if dloc(b[1]) in regs: spw.append((regs[dloc(b[1])], i))
                        continue
                    setr(dloc(b[2]), g(dloc(b[1]))); continue
                if op == 0xC5:
                    x, y = g(A), g(dloc(b[1])); setr(A, y); setr(dloc(b[1]), x); continue
                if op == 0x90: dptr = b[1] << 8 | b[2]; setr(0x82, None); setr(0x83, None); continue
                if op == 0xA3:
                    if 0x82 in regs or 0x83 in regs: lose(i, 'SP-derived value used as an XDATA pointer')
                    dptr = None if dptr is None else dptr + 1; continue
                if op == 0xF0:                                                       # movx @dptr,a
                    if 0x82 in regs or 0x83 in regs: lose(i, 'SP-derived value used as an XDATA address')
                    if A in regs:
                        esc.append((i, dptr, regs[A]))
                        if dptr is not None: xst[dptr] = regs[A]
                    continue
                if op == 0xE0:                                                       # movx a,@dptr
                    if 0x82 in regs or 0x83 in regs: lose(i, 'SP-derived value used as an XDATA address')
                    setr(A, xst.get(dptr) if dptr is not None else None); continue
                if op in (0xE2, 0xE3, 0xF2, 0xF3):                                   # movx @Ri (PDATA)
                    ri = op & 1
                    if ri in regs: acc.append(('X', regs[ri], op in (0xF2, 0xF3), i))
                    if op in (0xF2, 0xF3) and A in regs: lose(i, 'SP-derived value stored to PDATA')
                    if op in (0xE2, 0xE3): setr(A, None)
                    continue
                # ---- consumers that are not modelled -> lost
                if op in ARITH:
                    lo = op & 0x0F
                    src = dloc(b[1]) if lo == 5 else ((op & 7) if lo >= 8 else None)
                    if A in regs or (src is not None and src in regs): lose(i, 'arithmetic on an SP-derived value')
                    setr(A, None); continue
                if op in A_USE:
                    if A in regs: lose(i, 'SP-derived value in ' + i.text)
                    setr(A, None)
                    if op in (0x84, 0xA4):
                        if 0xF0 in regs: lose(i, 'SP-derived value in ' + i.text)
                        setr(0xF0, None)
                    continue
                if op in (0x42, 0x52, 0x62, 0x43, 0x53, 0x63):                       # orl/anl/xrl dir,a / dir,#
                    if dloc(b[1]) in regs or (op in (0x42, 0x52, 0x62) and A in regs): lose(i, 'logic on an SP-derived value')
                    setr(dloc(b[1]), None); continue
                if op == 0xC0:
                    if dloc(b[1]) in regs: lose(i, 'SP-derived value pushed')
                    continue
                if op == 0xD0: setr(dloc(b[1]), None); continue
                if op in (0x10, 0x92, 0xB2, 0xC2, 0xD2) and ((0xE0 <= b[1] <= 0xE7 and A in regs) or (0xF0 <= b[1] <= 0xF7 and 0xF0 in regs)):
                    lose(i, 'bit operation on an SP-derived value')
                if 0xD8 <= op <= 0xDF and (op - 0xD8) in regs: lose(i, 'SP-derived value used as a loop counter')
                if op == 0xD5 and dloc(b[1]) in regs: lose(i, 'SP-derived value used as a loop counter')
                if op == 0x73:
                    lose(i, 'jmp @a+dptr with a live SP-derived value'); return dptr, False
                # ---- calls, returns
                if is_call(op):
                    t24, tr = resolve(i)
                    if tr is not None and tr.kind == 'ol' and lvl < 8:
                        dptr, ok = run(tr, 0, regs, dptr, xst, lvl + 1)
                        if not ok: return dptr, False
                        continue
                    if live_args: lose(i, 'SP-derived value in an argument register of ' + i.text)
                    regs.clear(); continue
                if op in (0x22, 0x32):
                    if lvl > 0 and op == 0x22: return dptr, True
                    if live_args: lose(i, 'SP-derived value returned')
                    return dptr, False
                # ---- branches: follow both sides inside the routine
                t = rel_target(i)
                if t is not None:
                    tk = index_of(rt, t)
                    if op in COND:
                        if tk is not None: run(rt, tk, dict(regs), dptr, dict(xst), lvl)
                        else: lose(i, 'conditional branch out of the routine with a live SP-derived value')
                        if 0xD8 <= op <= 0xDF: setr(op - 0xD8, None)
                        continue
                    if tk is not None: k = tk; continue
                    t24, tr = resolve(i) if op != 0x80 else (None, None)
                    if tr is not None and tr.kind == 'ol' and lvl < 8:
                        run(tr, 0, regs, dptr, xst, lvl + 1); return dptr, False
                    if live_args: lose(i, 'SP-derived value passed by the tail jump ' + i.text)
                    return dptr, False
                # ---- everything else: clear what the instruction overwrites
                if op in (0x74, 0xE4): setr(A, None)
                if 0x78 <= op <= 0x7F: setr(op - 0x78, None)
                if op in (0x05, 0x15):
                    if dloc(b[1]) in regs: regs[dloc(b[1])] += 1 if op == 0x05 else -1
                elif op in (0x75, 0x92, 0xB2, 0xC2, 0xD2):
                    if op == 0x75: setr(dloc(b[1]), None)
                if op in (0x82, 0x83) or (op in DIR1 and b[1] in (0x82, 0x83)): dptr = None
            return dptr, True
        run(start_rt, k0, regs, dptr_before(start_rt, k0 - 1), {}, 0)
        return acc, esc, spw, lost

    for i in ins_all:
        if not names_sp(i.b): continue
        r = i.rt; op = i.b[0]
        where = loc(i, bankarea)
        if r is None:
            spacc.append(('UNCLASSIFIED', i, 'outside any routine', 'FAIL')); find('FAIL', 'UNCLASSIFIED', f'{where} {i.mod}.rst:{i.line} {i.text}: SP access outside a routine'); continue
        if r.kind == 'ol':
            spacc.append(('OUTLINED-SP', i, r.name, 'FAIL'))
            find('FAIL', 'OUTLINED-SP', f'{where} {i.mod}.rst:{i.line} {r.name}: "{i.text}" inside an outlined block: the block is entered with LCALL, so SP is 2 bytes higher than in the function it came from; exclude the function from outlining (or fix outline.py)', r)
            continue
        if op == 0x75:
            if r.mod == STARTUP or r.mod.endswith('_' + STARTUP) or 'gsinit' in r.name.lower():
                spacc.append(('STARTUP', i, r.name, 'ok')); continue
            spacc.append(('UNCLASSIFIED', i, 'mov sp,#imm outside crt0', 'FAIL')); find('FAIL', 'UNCLASSIFIED', f'{where} {r.disp()}: {i.text}: SP set outside the startup code', r); continue
        if i.b == b'\x15\x81':
            k = rindex(i); j = k - 1
            while j >= 0 and r.ins[j].b == b'\x15\x81': j -= 1
            if j >= 0 and is_call(r.ins[j].b[0]):
                if j == k - 1:
                    n = 1; jj = k + 1
                    while jj < len(r.ins) and r.ins[jj].b == b'\x15\x81': n += 1; jj += 1
                    cleanup_sites.append((r.ins[j], n, r))
                spacc.append(('CLEANUP', i, f'after {r.ins[j].text}', 'ok')); continue
            spacc.append(('UNCLASSIFIED', i, 'dec sp not after a call', 'FAIL')); find('FAIL', 'UNCLASSIFIED', f'{where} {r.disp()}: dec sp that does not follow a call', r); continue
        regs = None
        if op == 0xE5: regs = {'A': 0}
        elif 0xA8 <= op <= 0xAF: regs = {op - 0xA8: 0}
        elif op == 0x85 and i.b[1] == SPADDR: regs = {('A' if i.b[2] == 0xE0 else i.b[2]): 0}
        if regs is None:
            if op == 0xF5 and rindex(i) >= 2 and r.ins[rindex(i) - 2].b == b'\xe5\x81':
                continue                          # SP write of an adjust sequence: judged at its mov a,sp
            spacc.append(('UNCLASSIFIED', i, i.text, 'FAIL')); find('FAIL', 'UNCLASSIFIED', f'{where} {r.disp()}: "{i.text}" names SP in a way the gate does not know', r); continue
        k = rindex(i)
        accs, escs, spw, lost = track(r, k + 1, regs)
        if lost:
            seenl = set()
            for li, why in lost:
                if (li.addr, why) in seenl: continue
                seenl.add((li.addr, why))
                find('FAIL', 'SP-UNTRACKED', f'{where} {r.disp()}: the SP value read by "{i.text}" reaches {loc(li, bankarea)} "{li.text}": {why}; the gate cannot prove which stack bytes are used: audit, then allowlist (ok/diag) or rewrite', r)
                if len(seenl) >= 3: break
        d = i.depth
        if d is None:
            d = 0
            if r.irregular is None: r.irregular = f'the SP read at {i.addr & 0xFFFF:04X} is not reached from the entry by the control-flow walk'
        if spw:
            K, wi = spw[0]
            pk = r.ins[k - 1] if k else None
            if K < 0 and pk is not None and is_call(pk.b[0]):
                cleanup_sites.append((pk, -K, r)); spacc.append(('CLEANUP', i, f'sp -= {-K} after {pk.text}', 'ok')); continue
            if K > 0:
                spacc.append(('REENTRANT', i, f'sp += {K}', 'FAIL')); find('FAIL', 'REENTRANT', f'{where} {r.disp()}: allocates {K} stack bytes (reentrant frame); the banking and outlining tools do not support stack frames', r); continue
            spacc.append(('UNCLASSIFIED', i, f'SP adjust {K} not after a call', 'FAIL')); find('FAIL', 'UNCLASSIFIED', f'{where} {r.disp()}: SP adjust {K} that is not a call cleanup', r); continue
        Es = sorted({(off + d, w) for sp_, off, w, ai in accs})
        for sp_, off, w, ai in accs:
            r.acc.append((off + d, w, i, ai, sp_))
        det = []
        if accs:
            es = sorted({off + d for _, off, _, _ in accs})
            det.append('entry offsets ' + ','.join('%+d' % e for e in es) + (' (writes)' if any(w for _, _, w, _ in accs) else ''))
            if any(ai.rt is not r for _, _, _, ai in accs):
                det.append('offset applied in ' + ','.join(sorted({ai.rt.name for _, _, _, ai in accs if ai.rt is not r})) + ' (SP value captured inline, carried in a register: correct)')
            if any(sp_ == 'X' for sp_, _, _, _ in accs): det.append('SP value used as a PDATA address')
        for ei, dp, v in escs:
            det.append('SP%+d stored to XDATA %s' % (v, ('0x%04X %s' % (dp, ','.join(byaddr.get(dp, [])[:1]))) if dp is not None else '?'))
        if not accs and not escs: det.append('value not used for a stack access')
        spacc.append(('READ', i, '; '.join(det) + f' [push depth {d}, context {r.ctx}]', 'pending'))

    # ---------------------------------------------------------------- readers
    readers = []
    for r in routines:
        if not r.acc and not (r.min_depth < 0 and r.kind not in ('ol',)): continue
        es = [e for e, w, *_ in r.acc]
        strict = any(e <= -2 for e in es) or any(w and e <= 0 for e, w, *_ in r.acc) or r.min_depth < 0 \
            or any(x[4] == 'X' for x in r.acc)
        r.reader = 'strict' if strict else ('retaddr' if any(e <= 0 for e in es) else None)
        if r.ctx in ('isr', 'isrtail'):
            deep = [e for e in es if e < -1]
            if deep:
                find('FAIL', 'ISR-DEEP', f'{r.disp()} ({r.ctx}) reads entry offset {min(deep):+d}: below the interrupted PC, i.e. the interrupted code\'s own stack', r)
            if bank_of(r.entry) != 'C':
                find('FAIL', 'ISR-DEEP', f'{r.disp()} ({r.ctx}) reads the interrupt frame but is not in common', r)
            r.reader = 'isrframe'
        if r.acc and r.irregular:
            find('FAIL', 'DEPTH-UNCERTAIN', f'{r.disp()}: stack accesses at entry offsets {sorted(set(es))} but the push depth is not linear ({r.irregular}); audit and allowlist', r)
        if r.reader: readers.append(r)

    for b in bp_hits[:5]:
        find('FAIL', 'REENTRANT', f'{b[0]}.rst:{b[1]} "{b[2]}": _bp (reentrant frame pointer)')
    if '_bp' in sym:
        find('FAIL', 'REENTRANT', f'_bp is linked at 0x{sym["_bp"]:X}: reentrant code present')

    for r in readers:
        if r.reader == 'isrframe': continue
        lvl = 'FAIL' if r.reader == 'strict' else 'WARN'
        what = 'reads its caller\'s stack' if r.reader == 'strict' else 'reads its own return address'
        es = sorted({e for e, *_ in r.acc})
        for s_entry, tgt in stub_target.items():
            if tgt == r.entry:
                st = entry[s_entry]
                find(lvl, 'STUB-READER', f'{r.disp()} at {loc24(r.entry, bankarea)} {what} (entry offsets {",".join("%+d" % e for e in es)}) and has the bank stub {st.name} at C:{s_entry:04X}: every call through the stub puts the 2-byte switch-back address in between', r)
        for i, how, note in r.refs:
            if note == 'common->banked':
                find(lvl, 'COMMON-DIRECT-READER', f'{loc(i, bankarea)} {i.mod}: common code "{i.text}" jumps to banked address {r.entry & 0xFFFF:04X} which is {r.disp()} in bank {r.entry >> 16} only if that bank is mapped', r)
            elif how == 'jump':
                if i.rt is not None and i.rt.ctx == 'isr' and r.ctx == 'isrtail': continue
                find(lvl, 'TAILJUMP-READER', f'{loc(i, bankarea)} {i.mod}: "{i.text}" jumps into {r.disp()}, which {what}', r)
            elif i.rt is not None and i.rt.kind == 'ol':
                find(lvl, 'OUTLINED-CALL-READER', f'{loc(i, bankarea)} {i.rt.name}: calls {r.disp()} from inside an outlined block; {r.disp()} {what} and sees the block\'s return address', r)
        name = r.name
        at = [x for x in imm_refs.get(name, []) if not (x[0] == 'rtk_stubs')]
        if at:
            r.addr_taken = at
            find(lvl, 'ADDR-TAKEN-READER', f'{r.disp()} {what} and its address is taken at {at[0][0]}.rst:{at[0][1]} "{at[0][3]}" (+{len(at)-1} more): an indirect call cannot be checked', r)

    # stack-data call sites
    sites = []
    site_bytes = {id(ci): n for ci, n, r in cleanup_sites}
    # FRAME-MISMATCH: every direct call of a caller-stack reader must pass at least as many stack bytes as the
    # reader reads below its return address (E = -2 .. -(n+1) are the n pushed bytes)
    for r in readers:
        if r.reader != 'strict' or r.ctx != 'normal': continue
        es = [e for e, *_ in r.acc]
        if not es: continue
        need = max(0, -min(es) - 1)
        for i, how, note in r.refs:
            if how != 'call' or note or (i.rt is not None and i.rt.kind == 'ol'): continue
            got = site_bytes.get(id(i), 0)
            if got < need:
                find('FAIL', 'FRAME-MISMATCH', f'{loc(i, bankarea)} {i.rt.disp() if i.rt else i.mod}: "{i.text}" passes {got} stack bytes, but {r.disp()} reads {need} bytes below its return address (entry offsets {",".join("%+d" % e for e in sorted(set(es)))})', r)
    for ci, n, r in cleanup_sites:
        t24, tr = resolve(ci)
        row = {'site': loc(ci, bankarea), 'module': ci.mod, 'caller': r.disp(), 'bytes': n, 'call': ci.text}
        if isinstance(t24, tuple) or t24 is None:
            row['how'] = 'unresolved'; find('FAIL', 'INDIRECT-STACKARG', f'{row["site"]} {r.disp()}: passes {n} stack bytes to an address the gate cannot resolve: {ci.text}', r)
        elif t24 in stub_target:
            callee = entry.get(stub_target[t24]); ret = (ci.addr & 0xFFFF) + len(ci.b)
            row['how'] = 'STUB'; row['callee'] = callee.disp() if callee else '?%06X' % stub_target[t24]
            pt = pushed_type(r, ci)
            eff = effect(ret, pt)
            row['effect'] = eff
            find('FAIL', 'STUB-STACKARG', f'{row["site"]} {r.disp()} passes {n} bytes on the stack to {row["callee"]} through the bank stub {tr.name if tr else "?"} (bank {bank_of(ci.addr)} -> {stub_target[t24] >> 16}): the callee finds [type][ret lo][ret hi] where it expects its data. Return address {ret:04X}: {eff}', callee)
        elif t24 in trampolines:
            row['how'] = 'INDIRECT'; find('FAIL', 'INDIRECT-STACKARG', f'{row["site"]} {r.disp()} passes {n} stack bytes through an indirect call ({ci.text}): the callee is not known statically', r)
        else:
            row['how'] = 'direct'; row['callee'] = tr.disp() if tr else '?%06X' % t24
            if tr is not None and tr.reader is None:
                find('WARN', 'UNREAD-STACKARG', f'{row["site"]} {r.disp()} passes {n} stack bytes to {tr.disp()}, which does not read them through SP', r)
            if tr is not None and tr.mod != ci.mod and bank_of(tr.entry) != 'C':
                row['note'] = f'different modules in the same bank {bank_of(tr.entry)}: correct only while bankplace keeps them together (re-checked every build)'
        sites.append(row)

    # outlined-block stack balance
    olb = [r for r in routines if r.kind == 'ol']
    ol_pushpop = 0
    for r in olb:
        pp = sum(1 for i in r.ins if i.b[0] in (0xC0, 0xD0)); ol_pushpop += pp
        if r.irregular or (r.ins and r.ins[-1].depth != 0 and r.ins[-1].b[0] in (0x22, 0x02)):
            find('FAIL', 'OUTLINED-STACK', f'{r.mod}/{r.name}: push/pop not balanced inside the block ({r.irregular or "depth at the end %d" % r.ins[-1].depth})', r)

    # allowlist
    allow = {}
    if a.allow and os.path.exists(a.allow):
        for ln, line in enumerate(open(a.allow), 1):
            line = line.split('#', 1)[0].strip()
            if not line: continue
            p = line.split(None, 3)
            if len(p) < 3: print(f'sp_gate: bad allowlist line {ln}'); return 2
            allow[p[1]] = (p[0], p[2], p[3] if len(p) > 3 else '', ln)
    used = set(); out_f = []
    for lvl, rule, text, rt in F:
        if rt is not None and rt.name in allow and lvl in ('FAIL', 'WARN'):
            kind, sk, why, ln = allow[rt.name]
            cur = skel([i.b for i in rt.ins])
            if sk == cur and (kind == 'ok' or (kind == 'diag' and rule in ('STUB-READER', 'OUTLINED-CALL-READER', 'TAILJUMP-READER', 'COMMON-DIRECT-READER', 'ADDR-TAKEN-READER', 'FRAME-MISMATCH'))):
                used.add(rt.name); out_f.append(('ALLOWED', rule, text + f'  [allowlist line {ln}: {kind}: {why}]', rt)); continue
            if sk != cur and rt.name not in used:
                used.add(rt.name)
                out_f.append(('FAIL', 'ALLOW-STALE', f'allowlist line {ln} for {rt.name} was audited for skeleton {sk}, the code is now {cur}: re-audit', rt))
        out_f.append((lvl, rule, text, rt))
    for nm, (kind, sk, why, ln) in allow.items():
        if nm not in used:
            out_f.append(('WARN', 'ALLOW-UNUSED', f'allowlist line {ln} ({kind} {nm}) matches no finding in this image (other build variant, or remove it)', None))
    F = out_f

    # ---------------------------------------------------------------- report
    nfail = sum(1 for f in F if f[0] == 'FAIL'); nwarn = sum(1 for f in F if f[0] == 'WARN')
    for row in spacc:
        if row[3] == 'pending':
            r = row[1].rt
            row_v = 'FAIL' if any(f[3] is r and f[0] == 'FAIL' for f in F) else ('WARN' if any(f[3] is r and f[0] == 'WARN' for f in F) else 'ok')
            cls = {'strict': 'caller-stack reader', 'retaddr': 'return-address reader', 'isrframe': 'interrupt-frame reader', None: 'no stack access'}[r.reader]
            spacc[spacc.index(row)] = (row[0], row[1], cls + '; ' + row[2], row_v)
    o = []
    o.append(f'sp_gate: {L}  image {os.path.basename(image)} sha256 {hashlib.sha256(open(image, "rb").read()).hexdigest()[:8]}  bankarea 0x{bankarea:X}')
    o.append(f'inputs: {len(rsts)} listings, {len(ins_all)} instructions, {len(routines)} routines ({len(olb)} outlined blocks, {len(stub_target)} bank stubs, {len(nolist)} unlisted library routines: {", ".join(r.name for r in nolist)})')
    o.append(f'RESULT: {"FAIL" if nfail else "PASS"}  ({nfail} failures, {nwarn} warnings, {sum(1 for f in F if f[0] == "ALLOWED")} allowlisted)')
    o.append('')
    for lvl in ('FAIL', 'WARN', 'ALLOWED'):
        for f in F:
            if f[0] == lvl:
                sk = f' [skel {skel([i.b for i in f[3].ins])}]' if f[3] is not None and lvl != 'ALLOWED' else ''
                o.append(f'{lvl} {f[1]}: {f[2]}{sk}')
    o.append('')
    o.append('== every instruction that names SP (decoded from the bytes)')
    cnt = collections.Counter(r[0] for r in spacc)
    o.append('   ' + ', '.join(f'{k} {v}' for k, v in sorted(cnt.items())))
    for cls, i, det, v in sorted(spacc, key=lambda x: (x[0] != 'READ', x[1].addr)):
        if cls == 'CLEANUP': continue
        o.append(f'   {v:12s} {cls:12s} {loc(i, bankarea):8s} {i.rt.disp() if i.rt else "?":58s} {i.text:22s} {det}')
    o.append(f'   (+ {cnt["CLEANUP"]} CLEANUP instructions, listed per call site below)')
    o.append('')
    o.append('== call sites that pass data on the stack (caller pushes, calls, removes after the call)')
    for s in sites:
        o.append(f'   {s["how"]:8s} {s["site"]:8s} {s["caller"]:62s} -> {s.get("callee", "?"):55s} {s["bytes"]} B  {s.get("effect", "")}{s.get("note", "")}')
    o.append('')
    o.append('== routines whose code depends on the stack below their entry SP')
    for r in sorted(readers, key=lambda r: (r.reader, r.disp())):
        es = sorted({e for e, *_ in r.acc})
        callers = collections.Counter()
        for i, how, note in r.refs:
            st = 'via-outlined' if (i.rt is not None and i.rt.kind == 'ol') else how
            callers[st] += 1
        stubs = [entry[s].name for s, t in stub_target.items() if t == r.entry]
        for s_, t in stub_target.items():
            if t == r.entry: callers['via-stub'] += len(entry[s_].refs)
        o.append(f'   {r.reader:9s} {r.ctx:8s} {loc24(r.entry, bankarea):8s} {r.disp():60s} E={",".join("%+d" % e for e in es) or "-"}'
                 f' depth-ok={"no (" + r.irregular + ")" if r.irregular else "yes"} refs={dict(callers)} stubs={stubs or "-"} addr-taken={len(r.addr_taken)} skel={skel([i.b for i in r.ins])}')
    o.append('')
    irr = [r for r in routines if r.irregular]
    o.append(f'== routines whose push depth the control-flow walk cannot follow: {len(irr)} (only an error when the routine also reads the stack: {sum(1 for r in irr if r.acc)})')
    for r in irr[:20]: o.append(f'   {loc24(r.entry, bankarea):8s} {r.disp():60s} {r.irregular}')
    o.append(f'== outlined blocks: {len(olb)}; SP accesses inside: {sum(1 for x in spacc if x[0] == "OUTLINED-SP")}; push/pop inside: {ol_pushpop} (balance checked per block)')
    o.append(f'== interrupt handlers (vector table): ' + ', '.join(f'{v:02X}->{entry[t].disp()}' for t, v in sorted(isr.items(), key=lambda x: x[1])))
    o.append(f'== ISR tails (entered only by LJMP from a handler epilogue at depth 0): ' + (', '.join(r.disp() for r in routines if r.ctx == 'isrtail') or '-'))
    rep = '\n'.join(o) + '\n'
    if a.out: open(a.out, 'w').write(rep)
    print(rep, end='')
    if a.json:
        json.dump({'result': 'FAIL' if nfail else 'PASS',
                   'findings': [(f[0], f[1], f[2], f[3].name if f[3] is not None else None,
                                 skel([i.b for i in f[3].ins]) if f[3] is not None else None) for f in F],
                   'sites': sites, 'readers': [{'routine': r.disp(), 'label': r.name, 'entry': loc24(r.entry, bankarea), 'class': r.reader,
                                                'ctx': r.ctx, 'E': sorted({e for e, *_ in r.acc}), 'skel': skel([i.b for i in r.ins])} for r in readers],
                   'sp': [(c, loc(i, bankarea), i.rt.disp() if i.rt else None, i.text, d, v) for c, i, d, v in spacc]},
                  open(a.json, 'w'), indent=1)
    return 1 if nfail else 0

COND = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF,
        0xD5, 0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF}

def rel_target(i):
    """target address (24-bit, same bank) of a relative / absolute jump inside the routine, else None"""
    b = i.b; op = b[0]; nxt = i.addr + len(b)
    if op == 0x80 or op in (0x40, 0x50, 0x60, 0x70) or 0xD8 <= op <= 0xDF:
        return (i.addr & ~0xFFFF) | ((nxt + sx(b[1])) & 0xFFFF)
    if op in (0x10, 0x20, 0x30, 0xD5) or 0xB4 <= op <= 0xBF:
        return (i.addr & ~0xFFFF) | ((nxt + sx(b[2])) & 0xFFFF)
    if op == 0x02: return (i.addr & ~0xFFFF) | (b[1] << 8 | b[2])
    if (op & 0x1F) == 0x01: return (i.addr & ~0xFFFF) | (((nxt & 0xF800) | ((op & 0xE0) << 3) | b[1]) & 0xFFFF)
    return None

def sp_delta(r, k):
    i = r.ins[k]; op = i.b[0]
    if op == 0xC0: return 1
    if op == 0xD0: return -1
    if i.b == b'\x15\x81': return -1
    if i.b == b'\x05\x81': return 1
    if op == 0xF5 and i.b[1] == SPADDR and k >= 2 and r.ins[k-2].b == b'\xe5\x81' and r.ins[k-1].b[0] == 0x24:
        return sx(r.ins[k-1].b[1])
    return 0

def cfg_depth(r):
    """walk the routine's control flow from the entry; i.depth = push depth before the instruction.
    r.irregular is set when two paths reach an instruction with different depths, a ret/reti runs at a depth
    other than 0, or a pop goes below the entry depth (the routine pops its own return address)."""
    if not r.ins: return
    at = {i.addr: k for k, i in enumerate(r.ins)}
    depth = [None] * len(r.ins)
    work = [(0, 0)]; mn = 0
    while work:
        k, d = work.pop()
        while k is not None and k < len(r.ins):
            if depth[k] is not None:
                if depth[k] != d and r.irregular is None:
                    r.irregular = f'paths meet with depths {depth[k]} and {d} at {r.ins[k].addr & 0xFFFF:04X}'
                break
            depth[k] = d; i = r.ins[k]; op = i.b[0]
            nd = d + sp_delta(r, k); mn = min(mn, nd)
            if op in (0x22, 0x32):
                if d != 0 and r.irregular is None:
                    r.irregular = f'{"ret" if op == 0x22 else "reti"} at depth {d} ({i.addr & 0xFFFF:04X})'
                break
            if op == 0x73:                       # jmp @a+dptr: the jump table follows (ljmp/sjmp/ajmp entries)
                j = k + 1
                while j < len(r.ins) and (r.ins[j].b[0] in (0x02, 0x80) or (r.ins[j].b[0] & 0x1F) == 0x01):
                    work.append((j, nd)); j += 1
                break
            t = rel_target(i)
            if t is not None:
                if t in at: work.append((at[t], nd))
                if op in COND: k += 1; d = nd; continue
                break                            # unconditional jump (or a tail jump out of the routine)
            k += 1; d = nd
    for i, d in zip(r.ins, depth): i.depth = d
    r.min_depth = mn
    if mn < 0 and r.irregular is None:
        r.irregular = f'pops below its entry depth (min {mn})'

def pushed_type(r, ci):
    """value of the last byte pushed before the call (the generic pointer type byte for a struct return)"""
    k = r.ins.index(ci); a = None; last = None
    for i in r.ins[max(0, k - 12):k]:
        if i.b[0] == 0xE4: a = 0
        elif i.b[0] == 0x74: a = i.b[1]
        elif i.b == b'\xc0\xe0': last = a
    return last

def effect(ret, ptype):
    """what SDCC's _gptrput does with a pointer read 2 bytes too high: DPL = type byte, DPH = ret lo, B = ret hi"""
    hi, lo = ret >> 8, ret & 0xFF
    t = 0 if ptype is None else ptype
    if hi & 0x80: return f'B={hi:02X} = CODE pointer -> SDCC _gptrput loops at SJMP $ (hang); another compiler may drop the write instead (result never written)'
    if hi & 0x40 and hi & 0x20: return f'B={hi:02X} = PDATA pointer -> writes the page offsets {t:02X}.. (silent corruption, result never written)'
    if hi & 0x40: return f'B={hi:02X} = IDATA pointer -> writes IDATA {t:02X}.. (register bank 0 if 00; silent corruption)'
    return f'B={hi:02X} = XDATA pointer -> writes XDATA {lo:02X}{t:02X}.. (silent corruption, result never written)'

def loc24(a, bankarea):
    return ('C:%04X' % a) if (a < 0x10000 and (a & 0xFFFF) < bankarea) else '%X:%04X' % (a >> 16, a & 0xFFFF)

def loc(i, bankarea): return loc24(i.addr, bankarea)

def dis_text(b):
    op = b[0]
    if op == 0xE5 and b[1] == SPADDR: return 'mov a,sp'
    if 0xA8 <= op <= 0xAF and b[1] == SPADDR: return f'mov r{op - 0xA8},sp'
    return 'db ' + ' '.join('%02X' % x for x in b)

if __name__ == '__main__':
    sys.exit(main())
