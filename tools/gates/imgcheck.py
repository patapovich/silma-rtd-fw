#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""imgcheck.py - post-link gates on the linked image (sdld -u .rst listings, .noi, .ihx).

  G1 vector table: 0x0000 = ljmp <reset label> (--reset-label, default __sdcc_gsinit_startup); entry n at
     0x0003+8n = ljmp to the handler of vector n (--cinfo DIR: *.ci.json {"isr": {"function": n}}, written by
     tools/gates/threads.py from the vector table source);
     unused entries below the highest vector, and all up to --vectors N entries, = reti; handlers linked in common
  G2 crt0: with --startup-prefix HEX the startup code must begin with exactly these bytes (Silma: clr P3.7 (VBUS switch off, BL-087), then the code
     bank register written 0 first, the bank control and pin 23 = the VBUS switch driven off); otherwise __sdcc_gsinit_startup starts (with --pbank XFR: after
     'mov dptr,#XFR / clr a / movx @dptr,a',
     bank 0 selected first) with the IDATA clear and the clear of the configured XRAM window (exact bytes),
     and lies in common; with --pbank the DATA bank shadow (--bank-shadow, _B_CUR) must lie in the cleared
     IDATA range, so it reads 0 = the bank register after the clear
  G3 boot chain (banked image): __sdcc_program_startup calls the first chain function directly;
     every chain function lies in common or bank 0 (--boot-place 0) / common (C); in each chain
     function, the code before the call of the next chain function (for the last one: before the
     write to the bank-enable XFR, e.g. 0xFFFC) calls no inter-bank stub, and every function it
     calls (transitively) calls no stub and lies in common or bank 0
  G4 common purity (banked): no instruction or table in common references a code label that is
     linked in a bank (the only exceptions: the stubs themselves, and the boot call of G3)
  G5 interrupt closure (banked): every function reachable from an interrupt handler by direct calls
     and jumps lies in common and no stub is called (the handlers never switch banks)
  G6 internal stack: longest path of pushes and return addresses per thread (2 B per call, 4 B through
     an inter-bank stub, 2 B for the interrupt; indirect calls = the deepest address-taken function);
     main + the two deepest handlers (two priority levels) must fit from the stack start to 0xFF, below the
     IDATA area (ISEG, s_ISEG .. s_ISEG + l_ISEG - 1, when it holds bytes), with --stack-margin bytes free; with
     --idata-margin N, the worst case + the IDATA bytes must leave N bytes of the upper IRAM (stack start to 0xFF)
     free (margin rule of budget.toml [stack])
Exit 1 on any failure.
"""
import argparse, collections, glob, json, os, re, sys

CODE_AREAS = re.compile(r'^(HOME|GSINIT\d*|GSFINAL|CSEG|HICODE|CONST|XINIT|BANK\d+|RTKSTUB|RTKSW|CABS)$')
# code bank 1 (docs/banking.md): a __banked call is 'mov r0,#f / mov r1,#(f >> 8) / mov r2,#(f >> 16) /
# lcall sdcc_banked_call'; the trampoline holds 3 more bytes beyond the lcall for a moment (saved bank + target
# address) and 1 (the saved bank) while the callee runs
BANKED_CALL = 'sdcc_banked_call'
BANKED_LOAD = re.compile(r'^r([012]),#\(?([A-Za-z_]\w*)')
BANKED_TRANSIENT = 3
BANKED_HELD = 1
OPSYM = re.compile(r'(?<![\w$#.])([A-Za-z_][\w]*)')
CALLS = ('lcall', 'ljmp', 'acall', 'ajmp')


def read_ihx(path):
    mem, base = {}, 0
    for line in open(path):
        line = line.strip()
        if not line.startswith(':'):
            continue
        b = bytes.fromhex(line[1:])
        n, addr, typ = b[0], (b[1] << 8) | b[2], b[3]
        if typ == 0:
            for i, v in enumerate(b[4:4 + n]):
                mem[base + addr + i] = v
        elif typ == 4:
            base = ((b[4] << 8) | b[5]) << 16
        elif typ == 1:
            break
    return mem


def parse_rst(path):
    """records: (area, addr|None, bytes, text); text = source text after the line number"""
    recs, area = [], None
    for ln in open(path, encoding='latin1'):
        ln = ln.rstrip('\n')
        if len(ln) < 40:
            continue
        a, bts, lno, text = ln[6:12].strip(), ln[13:30].split(), ln[34:39].strip(), ln[40:]
        if not lno.isdigit():
            if a and re.fullmatch(r'[0-9A-F]{6}', a) and recs:
                recs[-1][2].extend(int(x, 16) for x in bts if re.fullmatch(r'[0-9A-F]{2}', x))
            continue
        m = re.match(r'^\s*\.area\s+(\w+)', text)
        if m:
            area = m.group(1); recs.append((area, None, [], text)); continue
        addr = int(a, 16) if re.fullmatch(r'[0-9A-F]{6}', a) else None
        recs.append((area, addr, [int(x, 16) for x in bts if re.fullmatch(r'[0-9A-F]{2}', x)], text))
    return recs


def load_listings(rst_dir):
    """labels {(module, label): (addr, area)}, glob_mod {global label: module}, funcs {(module, label):
    [(addr, bytes, op, operands, area)]} from the relocated .rst listings of one image"""
    labels = {}                 # (module, label) -> (addr, area)
    glob_mod = {}               # global label -> module
    funcs = collections.OrderedDict()   # (module, label) -> list of (addr, bytes, op, operands, area)
    for p in sorted(glob.glob(os.path.join(rst_dir, '*.rst'))):
        mod = os.path.basename(p)[:-4]
        recs = parse_rst(p)
        globls = set()
        for area, addr, b, text in recs:
            globls.update(re.findall(r'^\s*\.globl\s+(.*)$', text)[0].replace(',', ' ').split() if re.match(r'^\s*\.globl', text) else [])
        cur = None
        for area, addr, b, text in recs:
            if text.lstrip().startswith('.area'):
                cur = None; continue
            code = text.split(';')[0]
            m = re.match(r'^([A-Za-z_][\w]*)(::?)(.*)$', code)
            if m and addr is not None:
                lab = m.group(1)
                labels[(mod, lab)] = (addr, area)
                if m.group(2) == '::' or lab in globls:
                    glob_mod[lab] = mod
                if area and CODE_AREAS.match(area) and (lab.startswith('_') or m.group(2) == '::' or lab in globls or cur is None):
                    cur = (mod, lab); funcs.setdefault(cur, [])
                code = m.group(3)
            if not code.strip() or addr is None or cur is None:
                continue
            toks = code.split(None, 1)
            funcs[cur].append((addr, b, toks[0].lower(), toks[1] if len(toks) > 1 else '', area))
    return labels, glob_mod, funcs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--noi', required=True); ap.add_argument('--ihx', required=True); ap.add_argument('--rst', required=True)
    ap.add_argument('--cinfo', required=True); ap.add_argument('--xram', required=True)
    ap.add_argument('--bankarea', type=lambda x: int(x, 0), default=0); ap.add_argument('--banked', type=int, default=0)
    ap.add_argument('--boot-chain', default='main'); ap.add_argument('--boot-place', default='0')
    ap.add_argument('--bank-enable-xfr', type=lambda x: int(x, 0), default=0xFFFC)
    ap.add_argument('--idata', type=lambda x: int(x, 0), default=256)
    ap.add_argument('--pbank', type=lambda x: int(x, 0), default=None, help='G2: crt0 must write 0 to this XFR first')
    ap.add_argument('--bank-shadow', default='_B_CUR', help='G2 with --pbank: DATA shadow of the bank register')
    ap.add_argument('--isr-common', choices=['closure', 'handlers'], default='closure')
    ap.add_argument('--fixed', default='', help='LABEL@ADDR=HEXBYTES ...: a table that must be linked at ADDR (bank 0 '
                    'virtual address) with these bytes, e.g. _table@0x7000=55aa')
    ap.add_argument('--reset-label', default='__sdcc_gsinit_startup', help='G1: target of the reset vector')
    ap.add_argument('--vectors', type=int, default=0, help='G1: entries of the vector table the image must fill')
    ap.add_argument('--startup-prefix', default='', help='G2: hex bytes the startup code must begin with')
    ap.add_argument('--stack-start', type=lambda x: int(x, 0), default=None,
                    help='G6: first stack byte when the startup code sets SP itself (default: __start__stack)')
    ap.add_argument('--out', required=True)
    ap.add_argument('--prio', default='', help='interrupt priority modes "NAME:v,v;NAME:v": vectors that are high priority '
                    'in each IP setting the firmware uses (G6 then uses main + deepest low + deepest high per mode)')
    ap.add_argument('--stack-margin', type=int, default=0, help='G6: bytes that must stay free above the worst case')
    ap.add_argument('--idata-margin', type=int, default=None,
                    help='G6: bytes of the upper IRAM that must stay free beside the worst-case stack and the IDATA bytes')
    ap.add_argument('--stack-report', help='write the deepest stack path of main and of every handler')
    a = ap.parse_args()
    errs = collections.defaultdict(list)
    info = []
    mem = read_ihx(a.ihx)
    gaddr = {}
    for line in open(a.noi):
        m = re.match(r'^DEF\s+(\S+)\s+0x([0-9A-Fa-f]+)', line)
        if m:
            gaddr[m.group(1)] = int(m.group(2), 16)
    common = (lambda ad: ad < a.bankarea) if a.banked else (lambda ad: True)
    bank0 = lambda ad: ad < 0x10000

    labels, glob_mod, funcs = load_listings(a.rst)

    def resolve(mod, sym):
        if (mod, sym) in labels:
            return (mod, sym)
        if sym in glob_mod:
            return (glob_mod[sym], sym)
        return None

    def is_code(k):
        return k is not None and k in labels and labels[k][1] and CODE_AREAS.match(labels[k][1])

    def addr_of(k):
        return labels[k][0]

    def is_stub(k):
        return k is not None and (k[1].startswith('__tb_') or k[1].startswith('__rb_') or labels.get(k, (0, ''))[1] in ('RTKSTUB', 'RTKSW'))

    def callees(k):
        out = []
        for ad, b, op, opr, area in funcs.get(k, []):
            if op in CALLS:
                s = OPSYM.findall(opr)
                t = resolve(k[0], s[0]) if s else None
                if t is not None:
                    out.append((ad, t))
        return out

    # ---- G1 vector table
    isr = {}
    for p in glob.glob(os.path.join(a.cinfo, '*.ci.json')):
        for f, v in json.load(open(p)).get('isr', {}).items():
            isr[v] = f
    def ljmp_at(ad):
        if mem.get(ad) != 0x02:
            return None
        return (mem.get(ad + 1, 0) << 8) | mem.get(ad + 2, 0)
    gs = gaddr.get(a.reset_label)
    if gs is None or ljmp_at(0) != gs:
        errs['G1'].append('0x0000 is not ljmp %s (%s)' % (a.reset_label, hex(gs) if gs is not None else 'undefined'))
    for v in range(max(max(isr) + 1 if isr else 0, a.vectors)):
        ad = 3 + 8 * v
        if v in isr:
            t = gaddr.get('_' + isr[v])
            if t is None:
                errs['G1'].append('vector %d: handler _%s not linked' % (v, isr[v])); continue
            if ljmp_at(ad) != (t & 0xFFFF):
                errs['G1'].append('vector %d at 0x%04X: %s, expected ljmp _%s (0x%04X)' % (v, ad, bytes(mem.get(ad + i, 0) for i in range(3)).hex(), isr[v], t))
            elif not common(t):
                errs['G1'].append('vector %d: handler _%s at 0x%X is not in common' % (v, isr[v], t))
            else:
                info.append('vector %d @0x%02X -> _%s 0x%04X' % (v, ad, isr[v], t))
        elif mem.get(ad) != 0x32:
            errs['G1'].append('unused vector %d at 0x%04X is not reti' % (v, ad))

    rb = gaddr.get('sdcc_atomic_exchange_rollback_start')
    if rb is not None and rb % 8:
        errs['G1'].append('sdcc_atomic_exchange_rollback_start at 0x%04X is not 8-byte aligned' % rb)
    re_ = gaddr.get('sdcc_atomic_exchange_rollback_end')
    if rb is not None and re_ is not None and (rb >> 8) != (re_ >> 8):
        errs['G1'].append('rollback region 0x%04X-0x%04X crosses a 256-byte page' % (rb, re_))

    for item in a.fixed.split():
        lab, rest = item.split('@'); ad, hx = rest.split('=')
        ad = int(ad, 0); want = bytes.fromhex(hx)
        got = bytes(mem.get(ad + i, 0xFF) for i in range(len(want)))
        if lab not in gaddr:
            info.append('fixed %s: not in this build' % lab)
        elif gaddr[lab] != ad or got != want:
            errs['G1'].append('fixed table %s linked at 0x%X with %s, must be at 0x%X with %s' % (lab, gaddr[lab], got.hex(), ad, want.hex()))
        else:
            info.append('fixed table %s at 0x%04X = %s' % (lab, ad, got.hex()))

    # ---- G2 crt0
    lo, hi = [int(x, 0) for x in a.xram.split(':')]
    n = hi - lo + 1
    pre = [0x90, a.pbank >> 8, a.pbank & 0xFF, 0xE4, 0xF0] if a.pbank is not None else []
    exp = pre + [0x78, (a.idata - 1) & 0xFF, 0xE4, 0xF6, 0xD8, 0xFD, 0x90, lo >> 8, lo & 0xFF, 0x7F, n & 0xFF,
                 0x7E, (n >> 8) + (1 if n & 0xFF else 0), 0xF0, 0xA3, 0xDF, 0xFC, 0xDE, 0xFA]
    if a.startup_prefix and gs is not None:
        exp = list(bytes.fromhex(a.startup_prefix))
        got = [mem.get(gs + i) for i in range(len(exp))]
        if got != exp:
            errs['G2'].append('startup at 0x%04X: %s, expected %s' % (gs, bytes(x or 0 for x in got).hex(' '), bytes(exp).hex(' ')))
        else:
            info.append('crt0 at 0x%04X begins with %s' % (gs, bytes(exp).hex(' ')))
    elif gs is not None:
        got = [mem.get(gs + i) for i in range(len(exp))]
        if got != exp:
            errs['G2'].append('startup at 0x%04X: %s, expected %s' % (gs, bytes(x or 0 for x in got).hex(' '), bytes(exp).hex(' ')))
        elif not common(gs):
            errs['G2'].append('startup not in common')
        else:
            info.append('crt0 at 0x%04X: %sclears IDATA 0x01-0x%02X and XRAM 0x%04X-0x%04X (%d B)' % (
                gs, 'bank register 0x%04X = 0 first, ' % a.pbank if a.pbank is not None else '', a.idata - 1, lo, hi, n))
        if a.pbank is not None:
            sh = gaddr.get(a.bank_shadow)
            if sh is None:
                errs['G2'].append('bank shadow %s not linked' % a.bank_shadow)
            elif not (1 <= sh <= a.idata - 1):
                errs['G2'].append('bank shadow %s at 0x%X is outside the cleared IDATA 0x01-0x%02X' % (a.bank_shadow, sh, a.idata - 1))
            else:
                info.append('bank shadow %s at 0x%02X cleared with IDATA after the bank-0 select' % (a.bank_shadow, sh))

    # ---- G3 boot chain
    chain = a.boot_chain.split()
    allowed = (lambda ad: common(ad)) if a.boot_place.upper() == 'C' else (lambda ad: common(ad) or bank0(ad))
    if a.banked:
        ps = resolve(None, '__sdcc_program_startup') or next((k for k in labels if k[1] == '__sdcc_program_startup'), None)
        first = resolve(None, '_' + chain[0])
        if ps is None or first is None:
            errs['G3'].append('__sdcc_program_startup or _%s not found' % chain[0])
        else:
            cs = [t for _, t in callees(ps)]
            if not cs or cs[0] != first:
                errs['G3'].append('__sdcc_program_startup does not call _%s directly (calls %s)' % (chain[0], cs[:2]))
        pre_roots = []
        for i, f in enumerate(chain):
            k = resolve(None, '_' + f)
            if k is None:
                errs['G3'].append('boot chain function _%s not linked' % f); continue
            if not allowed(addr_of(k)):
                errs['G3'].append('boot chain function _%s at 0x%X is not in %s' % (f, addr_of(k), 'common' if a.boot_place.upper() == 'C' else 'common or bank 0'))
            body = funcs.get(k, [])
            stop = None
            if i + 1 < len(chain):
                nxt = resolve(None, '_' + chain[i + 1])
                for ad, t in callees(k):
                    if t == nxt:
                        stop = ad; break
                if stop is None:
                    errs['G3'].append('_%s does not call _%s' % (f, chain[i + 1]))
            else:
                hiB, loB = a.bank_enable_xfr >> 8, a.bank_enable_xfr & 0xFF
                for j, (ad, b, op, opr, area) in enumerate(body):
                    if b[:3] == [0x90, hiB, loB] and any(x[1][:1] == [0xF0] for x in body[j + 1:j + 4]):
                        stop = ad; break
                if stop is None:
                    errs['G3'].append('_%s does not write the bank-enable XFR 0x%04X' % (f, a.bank_enable_xfr))
            for ad, t in callees(k):
                if stop is not None and ad >= stop:
                    break
                if is_stub(t):
                    errs['G3'].append('_%s calls the inter-bank stub %s before the bank switch is enabled' % (f, t[1]))
                elif t != k:
                    pre_roots.append(t)
        seen, st = set(), list(pre_roots)
        while st:
            u = st.pop()
            if u in seen:
                continue
            seen.add(u)
            if is_stub(u):
                errs['G3'].append('stub %s reached before the bank switch is enabled' % u[1]); continue
            if u in labels and not allowed(addr_of(u)):
                errs['G3'].append('%s (called before the bank switch is enabled) at 0x%X is not in common/bank 0' % (u[1], addr_of(u)))
            st.extend(t for _, t in callees(u) if t != u)
        info.append('boot chain %s: before the bank enable %d functions reached, all in %s, no stub' % (
            ' -> '.join(chain), len(seen), 'common' if a.boot_place.upper() == 'C' else 'common/bank 0'))

    # ---- G4 common purity
    if a.banked:
        n4 = 0
        for k, body in funcs.items():
            for ad, b, op, opr, area in body:
                if not common(ad) or area in ('RTKSTUB',):
                    continue
                for s in OPSYM.findall(opr):
                    t = resolve(k[0], s)
                    if is_code(t) and not common(addr_of(t)):
                        if k[1] == '__sdcc_program_startup' and t[1] == '_' + chain[0]:
                            continue          # the boot call (G3)
                        errs['G4'].append('%s:%s at 0x%04X (%s %s) references %s linked in a bank at 0x%X' % (k[0], k[1], ad, op, opr, t[1], addr_of(t)))
                n4 += 1
        info.append('common purity: %d instructions/data lines in common checked' % n4)

    # ---- G5 interrupt closure (handlers mode: only the handlers must be in common; their banked
    # callees are entered through stubs, which G4 and rstcheck2 already guarantee)
    if a.banked and a.isr_common == 'handlers':
        for f in isr.values():
            k = resolve(None, '_' + f)
            if k and not common(addr_of(k)):
                errs['G5'].append('handler _%s at 0x%X is not in common' % (f, addr_of(k)))
        info.append('interrupt handlers: %d, all in common; banked code they call is entered through stubs' % len(isr))
    elif a.banked:
        roots = [resolve(None, '_' + f) for f in isr.values()]
        seen, st = set(), [r for r in roots if r]
        while st:
            u = st.pop()
            if u in seen:
                continue
            seen.add(u)
            if is_stub(u):
                errs['G5'].append('an interrupt handler reaches the inter-bank stub %s' % u[1]); continue
            if u in labels and not common(addr_of(u)):
                errs['G5'].append('%s (reached from an interrupt handler) at 0x%X is not in common' % (u[1], addr_of(u)))
            st.extend(t for _, t in callees(u) if t != u)
        info.append('interrupt closure: %d functions/blocks reached from %d handlers, all in common' % (len(seen), len(roots)))

    # ---- G6 internal stack: longest call path per thread (pushes, 2 B per call, 4 B through an
    # inter-bank stub, 2 B for the interrupt itself), worst case = main + the two deepest handlers
    # (two priority levels); must fit between the stack start and 0xFF
    addr_taken = set()
    for k, body in funcs.items():
        if is_stub(k):
            continue                          # a stub's 'mov r0,#<F' is the banked call itself, not a pointer
        for ad, b, op, opr, area in body:
            if op in CALLS or BANKED_LOAD.match(opr.replace(' ', '')):
                continue                      # 'mov r0..r2,#f' before 'lcall sdcc_banked_call' is a call of f
            for s_ in OPSYM.findall(opr):
                t = resolve(k[0], s_)
                if t in funcs and t != k and labels[t][1] and labels[t][1] != 'CONST':
                    addr_taken.add(t)
    ind_memo = {}
    ind_info = []

    def ind_targets(k):
        if k in ind_memo:
            return ind_memo[k]
        tabs = set()
        for ad, b, op, opr, area in funcs[k]:
            if op in CALLS:
                continue
            for s_ in re.findall(r'(?<![\w$.])([A-Za-z_]\w*)', opr):
                t = resolve(k[0], s_)
                if t in funcs and t != k and funcs[t] and all(r[2].startswith('.') for r in funcs[t]):
                    tabs.add(t)               # a code-space data table (only .db/.byte/.dw records)
        tg = set()
        for t in tabs:
            for ad, b, op, opr, area in funcs[t]:
                for s_ in re.findall(r'(?<![\w$.])([A-Za-z_]\w*)', opr):
                    u = resolve(t[0], s_)
                    if u in funcs and funcs[u] and not all(r[2].startswith('.') for r in funcs[u]):
                        tg.add(u)
        if not tg:
            tg = set(addr_taken)
            ind_info.append('indirect call in %s: no function table referenced, all %d address-taken functions' % (k[1], len(tg)))
        else:
            ind_info.append('indirect call in %s: %d targets from %s' % (k[1], len(tg), ', '.join(sorted(t[1] for t in tabs))))
        ind_memo[k] = tg
        return tg

    memo, onstack = {}, set()
    SW = 4                                   # __rb_call: switch-back address + target, then ret
    via = {}                                 # k -> (stack before the call, how, next function) on the deepest path

    def S(k):
        if k in memo:
            return memo[k]
        if k in onstack or k not in funcs:
            return 0
        onstack.add(k)
        d = mx = 0
        best = (0, 'pushes', None)
        btgt = None
        for ad, b, op, opr, area in funcs[k]:
            m_ = BANKED_LOAD.match(opr.replace(' ', '')) if op == 'mov' else None
            if m_ and m_.group(1) == '0':
                btgt = resolve(k[0], m_.group(2))
            if op == 'push':
                d += 1
                if d > mx:
                    mx = d; best = (d, 'pushes', None)
            elif op == 'pop':
                d = max(0, d - 1)
            elif op in CALLS:
                syms = OPSYM.findall(opr)
                t = resolve(k[0], syms[0]) if syms else None
                call = op in ('lcall', 'acall')
                nxt, how = None, op
                if t is None and syms and syms[0] in ('__sdcc_call_dptr', 'sdcc_call_dptr') or (call and not syms):
                    # sdcc_call_dptr = 'clr a / jmp @a+dptr': no stack of its own; the target returns to the caller.
                    # Targets: the functions listed in the code tables this function indexes (function-pointer
                    # tables), else every address-taken function.
                    cand = [(S(x), x) for x in ind_targets(k)] or [(0, None)]
                    sx, nxt = max(cand)
                    sub = sx; how = 'indirect'
                elif syms and syms[0] == BANKED_CALL:
                    # trampoline: saved bank + target address on top of the lcall (5 B for a moment), then the
                    # callee runs above the return address and the saved bank (docs/banking.md)
                    sub = max(BANKED_TRANSIENT, BANKED_HELD + (S(btgt) if btgt else 0)); nxt = btgt; how = 'banked'
                elif t is None:
                    sub = 3 if syms and syms[0] == 'sdcc_atomic_maybe_rollback' else 0
                elif is_stub(t):
                    tgt = None
                    for ad2, b2, op2, opr2, ar2 in funcs.get(t, []):
                        if op2 == 'mov' and opr2.replace(' ', '').startswith('r0,#'):
                            tgt = resolve(None, opr2.split('#', 1)[1].strip())
                    sub = max(SW, 2 + (S(tgt) if tgt else 0)); nxt = tgt; how = 'bank stub'
                elif t == k:
                    sub = 0
                else:
                    sub = S(t); nxt = t
                if d + (2 if call else 0) + sub > mx:
                    mx = d + (2 if call else 0) + sub
                    best = (d, how, nxt)
        onstack.discard(k)
        memo[k] = mx
        via[k] = best
        return mx

    def path(k):
        out = []
        seen = set()
        while k is not None and k not in seen:
            seen.add(k)
            d, how, nxt = via.get(k, (0, 'pushes', None))
            out.append('%s[+%d %s]' % (k[1], d, how))
            k = nxt
        return ' > '.join(out)
    sseg = a.stack_start if a.stack_start is not None else gaddr.get('__start__stack', gaddr.get('s_SSEG'))
    k_main = resolve(None, '_' + chain[0])
    st_main = 2 + S(k_main) if k_main else 0
    st_isr = sorted(((2 + S(resolve(None, '_' + f)), f) for f in isr.values() if resolve(None, '_' + f)), reverse=True)
    vec_of = {f: v for v, f in isr.items()}
    st_v = {vec_of[f]: x for x, f in st_isr}
    worst3 = st_main + sum(x for x, _ in st_isr[:2])
    # real interrupt priorities: two levels; per IP setting, a low-priority handler can be interrupted only by a
    # high-priority one, so the worst case is main + deepest low handler + deepest high handler
    modes = []
    for m in (a.prio or '').split(';'):
        if m.strip():
            nm, hs = m.split(':')
            modes.append((nm.strip(), {int(x) for x in hs.split(',') if x.strip()}))
    if modes:
        wl = []
        for nm, high in modes:
            lo_ = max([x for v, x in st_v.items() if v not in high] or [0])
            hi_ = max([x for v, x in st_v.items() if v in high] or [0])
            wl.append((st_main + lo_ + hi_, nm, lo_, hi_))
        worst, wmode, wlo, whi = max(wl)
        wtxt = 'worst case per interrupt priorities %s = %d B (mode %s: main %d + low %d + high %d); all-pairs bound %d B' % (
            '; '.join('%s high=%s' % (nm, sorted(h)) for nm, h in modes), worst, wmode, st_main, wlo, whi, worst3)
    else:
        worst = worst3
        wtxt = 'worst case main + 2 levels = %d B' % worst
    info.extend(ind_info)
    if a.stack_report:
        with open(a.stack_report, 'w') as o:
            o.write('main %d B: %s\n' % (st_main, path(k_main)))
            for x, f in st_isr:
                o.write('%s (vector %d) %d B: %s\n' % (f, vec_of[f], x, path(resolve(None, '_' + f))))
    if sseg is None:
        errs['G6'].append('stack start (__start__stack) not found')
    else:
        room = 0x100 - sseg
        i_s, i_l = gaddr.get('s_ISEG', 0), gaddr.get('l_ISEG', 0)
        info.append('stack: starts 0x%02X (%d B room); main %d B, handlers %s; %s -> margin %d B' % (
            sseg, room, st_main, ', '.join('%s %d' % (f, x) for x, f in st_isr), wtxt, room - worst))
        if worst + a.stack_margin > room:
            errs['G6'].append('worst-case stack %d B + required margin %d B exceeds the %d B above 0x%02X' % (worst, a.stack_margin, room, sseg))
        if i_l:
            info.append('IDATA: 0x%02X-0x%02X (%d B); upper IRAM free beside the worst-case stack: %d B' % (
                i_s, i_s + i_l - 1, i_l, room - worst - i_l))
            if i_s < sseg or sseg + worst > i_s:
                errs['G6'].append('worst-case stack 0x%02X-0x%02X runs into the IDATA area at 0x%02X' % (
                    sseg, sseg + worst - 1, i_s))
        if a.idata_margin is not None and worst + i_l + a.idata_margin > room:
            errs['G6'].append('worst-case stack %d B + IDATA %d B leave %d B of the %d B upper IRAM free, below the '
                              'margin %d B' % (worst, i_l, room - worst - i_l, room, a.idata_margin))

    with open(a.out, 'w') as o:
        for l in info:
            o.write(l + '\n')
        for g in ('G1', 'G2', 'G3', 'G4', 'G5', 'G6'):
            o.write('%s: %d violations\n' % (g, len(errs[g])))
            for e in errs[g][:20]:
                o.write('   ' + e + '\n')
    print('imgcheck: ' + '; '.join('%s %d' % (g, len(errs[g])) for g in ('G1', 'G2', 'G3', 'G4', 'G5', 'G6')) +
          ' | ' + ' | '.join(info[-3:]))
    if any(errs.values()):
        print(open(a.out).read())
        sys.exit(1)


if __name__ == '__main__':
    main()
