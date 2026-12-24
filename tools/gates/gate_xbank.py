#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_xbank.py --rst DIR --cinfo DIR --common-end ADDR [--layout l0|l1b] [--report OUT]

Code bank 1 rules (docs/banking.md, design:banking phase 2). The chip maps the whole 64 KB code space to one flash
bank (spec/image.md BK1-BK4): the common area 0x0000..ADDR is present in both banks, HICODE (bank 0 from 0x8000)
only while bank 0 is mapped, BANK1 code (linked at 0x18000) only while bank 1 is mapped. Checked on the relocated
listings of the image:
  X1 ENTRY     a banked function (one that returns with 'ljmp sdcc_banked_ret') is entered only through the
               trampoline: 'mov r0,#f' + 'lcall' (or a tail 'ljmp') 'sdcc_banked_call'; never by a direct
               call or jump
  X2 LOAD      a trampoline call names a banked function (a plain function would return into the trampoline frame)
  X3 BANK0     code outside a code bank (common area, HICODE or the other bank) names no label of bank 1 / 2 / 3 / 4
               (call, jump, constant or table address) except in the trampoline call of X2; bank 2 (the OSD data
               bank, linked at 0x28000) holds the tile data and the one banked function that reads it, bank 3
               (the second OSD data bank, 0x38000) the tile pool and its reader, bank 4 (0x48000) the tail of the pool
               and its reader, bank 5 (0x58000, up to 0x5EFFF) any code a module moves there
  X4 BANK1     code reached from bank 1 code by direct calls and jumps (bank 1 code and the common functions it
               calls) names no HICODE label: HICODE is not mapped while bank 1 is; no indirect call or jump in bank 1
               code except SDCC's switch jump whose case labels (both '.db' tables) are the function's own
  X5 ISR       every function an interrupt handler reaches by direct calls and jumps lies in the common area, and
               no handler reaches the trampoline (an interrupt can be taken with either bank mapped)
  X6 PLACE     no kernel or HAL module and no interrupt handler is linked in bank 1
  X7 BANKRD    no code reads the bank register FFFF (a MOVX read with DPTR = 0xFFFF, known from 'mov dptr,#'
               and 'inc dptr' in straight-line code): that read gives 0 while bank 1 is mapped (spec/image.md BK7,
               ); the trampoline keeps the mapped bank in the XDATA shadow _k_pbank, which
               sdcc_banked_call saves on the stack and sdcc_banked_ret restores (both routines must name it), so banked calls
               from bank 1 code (nested) are correct. 'movx a,@r0/@r1' is not followed (P2 unknown); Silma
               reads XFRs with MOVX @DPTR only
  X8 CALL0     layout l1b (spec/update/layout.md UP.R.CALL0): a banked function linked below 0x10000 (the main area:
               HICODE and the code banks lie at 0x18000 and up in l1b) is called with bank byte 0, which is the
               loader's bank in L1b; sdcc_banked_call must then map the home bank (layout_view.L1B_HOME_BANK) with
               'mov a,r2' / 'jnz' over the next 2 bytes / 'mov r2,#HOME_BANK' before its first MOVX write
Exit 1 on any failure."""
import argparse, glob, json, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from imgcheck import load_listings, CALLS, BANKED_CALL, BANKED_LOAD
import layout_view  # noqa: E402

BANKED_RET = 'sdcc_banked_ret'
BANKED_CALL_SYM = 'sdcc_banked_call'
BANK_SHADOW = '_k_pbank'
# every name in an operand, '#_table' (mov dptr,#_table) included
OPSYM = re.compile(r'(?<![\w$.])([A-Za-z_][\w]*)')
PBANK_SWITCH = 0xFFFF            # MCU.FFFF.PBANK_SWITCH
BANK = 0x10000
RESIDENT_MODULES = re.compile(r'^(kernel_|hal_|chip_)')


# SDCC's switch jump (genJumpTab, the form SDCC 4.6.5 emits for these listings): the low and the high bytes of
# the case address are read from two '.db' tables right after the jump, then 'jmp @a+dptr' with A = 0
JUMP_TAB = (('add', re.compile(r'^a,#\((\w+\$)-3-\.\)$')), ('movc', re.compile(r'^a,@a\+pc$')),
            ('mov', re.compile(r'^dpl,a$')), ('mov', re.compile(r'^a,')),
            ('add', re.compile(r'^a,#\((\w+\$)-3-\.\)$')), ('movc', re.compile(r'^a,@a\+pc$')),
            ('mov', re.compile(r'^dph,a$')), ('clr', re.compile(r'^a$')))


def jump_table(body, i):
    """None when the 'jmp @a+dptr' at body[i] is a switch jump whose every case address is a label of the same
    function (the low-byte and high-byte tables right after it, same length, same labels); else the reason"""
    if body[i][3].replace(' ', '') != '@a+dptr' or i < len(JUMP_TAB):
        return 'not a switch jump table'
    tabs = []
    for (op, rx), (_, _, o, p, _) in zip(JUMP_TAB, body[i - len(JUMP_TAB):i]):
        m = rx.match(p.replace(' ', '')) if o == op else None
        if not m:
            return 'not a switch jump table'
        tabs += m.groups()
    own = {o[:-1] for _, _, o, p, _ in body if o.endswith('$:')}
    j, rows = i + 1, []
    for t, shift in zip(tabs, ('', '>>8')):
        if j >= len(body) or body[j][2] != t + ':':
            return 'table %s does not follow the jump' % t
        j, col = j + 1, []
        while j < len(body) and body[j][2] == '.db':
            v = body[j][3].replace(' ', '')
            if shift and not v.endswith(shift):
                return 'high-byte row %s' % v
            col.append(v[:-len(shift)] if shift else v)
            j += 1
        rows.append(col)
    if not rows[0] or rows[0] != rows[1]:
        return 'low and high tables differ'
    bad = sorted(set(rows[0]) - own)
    return 'case labels outside the function: %s' % ', '.join(bad[:4]) if bad else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--rst', required=True)
    ap.add_argument('--layout', default='l0', choices=layout_view.LAYOUTS,
                    help='flash layout of the link (spec/update/layout.md; tools/gates/layout_view.py)')
    ap.add_argument('--cinfo', required=True)
    ap.add_argument('--common-end', required=True, type=lambda x: int(x, 0))
    ap.add_argument('--report')
    a = ap.parse_args()
    labels, glob_mod, funcs = load_listings(a.rst)
    errs, info = [], []

    def resolve(mod, sym):
        if (mod, sym) in labels:
            return (mod, sym)
        return (glob_mod[sym], sym) if sym in glob_mod else None

    def where(k):
        ad = labels[k][0]
        # 'bank1' (cold code) / 'bank2' (the OSD data bank and its reader, docs/banking.md "Bank 2") / 'bank3' (the tile pool bank, "Bank 3") / 'bank4' (its tail, "Bank 4") / 'bank5' ("Bank 5") / 'bank6' (M3, "Bank 6"): bank = ad >> 16
        ad = layout_view.logical(ad, a.layout)  # an l1b link on its L0 addresses (layout_view.py)
        return 'bank%d' % (ad >> 16) if ad >= BANK else ('common' if ad <= a.common_end else 'hicode')

    def is_code(k):
        return k in funcs and labels[k][1] not in (None, 'XSEG', 'DSEG', 'ISEG', 'BSEG', 'OSEG')

    banked = {k for k, body in funcs.items() if any(op == 'ljmp' and opr.strip() == BANKED_RET for _, _, op, opr, _ in body)}
    info.append('banked functions: %d (%s)' % (len(banked), ', '.join(sorted(k[1] for k in banked)[:12])))

    def refs(k):
        """(op, operand text, target key, is trampoline load) for every code label an instruction of k names"""
        body = funcs[k]
        for i, (ad, b, op, opr, area) in enumerate(body):
            if op.startswith('.'):
                syms = OPSYM.findall(opr)
            else:
                syms = OPSYM.findall(opr.split(',', 1)[1] if op == 'mov' and ',' in opr else opr)
            m = BANKED_LOAD.match(opr.replace(' ', '')) if op == 'mov' else None
            # SDCC ends a function with 'ljmp sdcc_banked_call' when the banked call is its last statement
            # (peephole 400.c): the trampoline sees the outer return address, so the tail jump is a call too
            tramp = bool(m) and any(o in CALLS and p.strip() == BANKED_CALL for _, _, o, p, _ in body[i + 1:i + 4])
            for s_ in syms:
                t = resolve(k[0], s_)
                if t is not None and t != k and is_code(t):
                    yield ad, op, opr, t, tramp

    for k in funcs:
        wk = where(k)
        for ad, op, opr, t, tramp in refs(k):
            wt = where(t)
            site = '%s:%s at 0x%05X "%s %s"' % (k[0], k[1], ad, op, opr)
            if t in banked and op in CALLS:
                errs.append('X1 ENTRY     %s enters the banked function %s directly' % (site, t[1]))
            if tramp and t not in banked:
                errs.append('X2 LOAD      %s: trampoline call of %s, which is not banked' % (site, t[1]))
            if wt.startswith('bank') and wk != wt and not tramp:
                errs.append('X3 BANK0     %s names the %s label %s' % (site, wt.replace('bank', 'bank '), t[1]))
        if wk.startswith('bank'):
            body = funcs[k]
            for i, (ad, b, op, opr, area) in enumerate(body):
                why = jump_table(body, i) if op == 'jmp' else None
                if (op == 'jmp' and why) or (op in ('lcall', 'acall') and 'sdcc_call_dptr' in opr):
                    errs.append('X4 BANK1     %s:%s at 0x%05X: indirect call or jump in %s code%s' % (
                        k[0], k[1], ad, wk.replace('bank', 'bank '), ' (%s)' % why if why else ''))

    def closure(roots):
        seen, todo = set(), list(roots)
        while todo:
            k = todo.pop()
            if k in seen or k not in funcs:
                continue
            seen.add(k)
            for ad, op, opr, t, tramp in refs(k):
                if op in CALLS and t not in banked:
                    todo.append(t)
        return seen

    b1 = [k for k in funcs if where(k).startswith('bank')]          # functions of banks 1 to 5
    for k in sorted(closure(b1)):
        for ad, op, opr, t, tramp in refs(k):
            if where(t) == 'hicode' and not tramp:
                errs.append('X4 BANK1     %s:%s at 0x%05X (reached from banked code) names the HICODE label %s' % (
                    k[0], k[1], ad, t[1]))
    for k, body in funcs.items():
        dptr = None
        for ad, b, op, opr, area in body:
            o = opr.replace(' ', '').lower()
            if op.endswith(':') or op in CALLS or op in ('ret', 'reti', 'jmp'):
                dptr = None
            elif op == 'mov' and o.startswith('dptr,#'):
                dptr = (b[1] << 8) | b[2] if len(b) == 3 and b[0] == 0x90 else None
            elif op == 'inc' and o == 'dptr':
                dptr = None if dptr is None else (dptr + 1) & 0xFFFF
            elif re.match(r'^(mov|pop|xch|xrl|orl|anl|add|addc|subb|inc|dec)$', op) and \
                    re.match(r'^(dpl|dph|dptr|0x82|0x83)\b', o):
                dptr = None
            elif op == 'movx' and o == 'a,@dptr' and dptr == PBANK_SWITCH:
                errs.append('X7 BANKRD    %s:%s at 0x%05X reads the bank register 0x%04X (reads 0 under bank 1, BK7); '
                            'use the shadow _k_pbank' % (k[0], k[1], ad, PBANK_SWITCH))
    if a.layout == 'l1b':
        low = sorted(k[1] for k in banked if labels[k][0] < BANK)
        body = funcs.get((glob_mod.get(BANKED_CALL_SYM), BANKED_CALL_SYM), [])
        seq = [list(b) for _, b, _, _, _ in body]
        want = [[0xEA], [0x70, 0x02], [0x7A, layout_view.L1B_HOME_BANK]]
        first_w = next((i for i, (_, _, op, opr, _) in enumerate(body)
                        if op == 'movx' and opr.replace(' ', '').lower().startswith('@dptr')), len(body))
        home = any(seq[i:i + 3] == want for i in range(min(first_w, len(seq))))
        if low and not body:
            errs.append('X8 CALL0     %d banked functions of the main area (%s) and no %s in the listings' % (
                len(low), ', '.join(low[:6]), BANKED_CALL_SYM))
        elif low and not home:
            errs.append('X8 CALL0     %d banked functions of the main area (%s) are called with bank 0 (the loader in '
                        'l1b) and %s does not map the home bank %d for it before its first MOVX write' % (
                            len(low), ', '.join(low[:6]), BANKED_CALL_SYM, layout_view.L1B_HOME_BANK))
        info.append('banked functions of the main area (called with bank byte 0; UP.R.CALL0): %d (%s)'
                    % (len(low), ', '.join(low[:12])))
    for name in (BANKED_CALL_SYM, BANKED_RET):
        k = (glob_mod.get(name), name)
        if k in funcs and not any(re.search(r'\b%s\b' % BANK_SHADOW, opr) for _, _, op, opr, _ in funcs[k]):
            errs.append('X7 BANKRD    %s does not keep the bank shadow %s' % (name, BANK_SHADOW))
    isr = {}
    for p in glob.glob(os.path.join(a.cinfo, '*.ci.json')):
        for f, v in json.load(open(p)).get('isr', {}).items():
            isr[v] = f
    roots = [resolve(None, '_' + f) for f in isr.values()]
    reach = closure([r for r in roots if r is not None])
    for k in sorted(reach):
        if where(k) != 'common':
            errs.append('X5 ISR       %s:%s at 0x%05X is reached from an interrupt handler outside the common area' % (
                k[0], k[1], labels[k][0]))
        for ad, b, op, opr, area in funcs[k]:
            if op in CALLS and opr.strip() == BANKED_CALL:
                errs.append('X5 ISR       %s:%s at 0x%05X reaches the bank trampoline from an interrupt handler' % (
                    k[0], k[1], ad))
    for k in b1:
        if RESIDENT_MODULES.match(k[0]) or k in roots:
            errs.append('X6 PLACE     %s:%s is linked in a code bank (kernel, HAL and handlers stay resident)' % k)
    info.append('bank 1 / 2 / 3 / 4 / 5 / 6 functions: %d / %d / %d / %d / %d / %d; reached from banked code: %d; reached from %d handlers: %d, all checked' % (
        sum(where(k) == 'bank1' for k in b1), sum(where(k) == 'bank2' for k in b1),
        sum(where(k) == 'bank3' for k in b1),
        sum(where(k) == 'bank4' for k in b1), sum(where(k) == 'bank5' for k in b1),
        sum(where(k) == 'bank6' for k in b1), len(closure(b1)), len(roots),
        len(reach)))
    text = '\n'.join(['gate_xbank: %s' % ('FAIL' if errs else 'PASS')] + ['FAIL ' + e for e in errs] +
                     ['INFO ' + i for i in info]) + '\n'
    if a.report:
        open(a.report, 'w').write(text)
    sys.stdout.write(text if errs else text.split('\n', 1)[0] + '\n')
    return 1 if errs else 0


if __name__ == '__main__':
    sys.exit(main())
