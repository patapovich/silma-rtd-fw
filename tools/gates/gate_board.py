#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_board.py ROOT ASM_DIR NW_RULES_JSON NOI --board BOARD

The pins of the board (hw/boards/<board>.conf on the chip's spec/chip/<chip>/pins.tsv) against the generated code and the
never-write rules. The file itself is checked by tools/gen_board.py, which this gate loads it with.
  BD-FILE    the file breaks a rule of its own (gen_board.SpecError)
  BD-SAFE    gpio_safe_init writes other pins, other values or another order than the safe set-up of the file; or it writes a pin
             through an address or with a value the gate cannot follow
  BD-CRT0    crt0 writes a pin register to another value than its safe level or its function code, or a pin the file does not
             name; or the function of a pin before its level
  BD-RULE    a pin the firmware leaves alone (kind keep or -) that a rule lets it write, or a pin it sets whose function
             code, or safe level in the safe set-up, the rule of the register does not take
"""
import argparse
import json
import os
import re
import sys

sys.path[:0] = [os.path.dirname(os.path.dirname(os.path.abspath(__file__))), os.path.dirname(os.path.abspath(__file__))]
import asmscan  # noqa: E402
import gen_board  # noqa: E402

SAFE_FN = '_gpio_safe_init'
CRT0 = 'kernel_crt0'
FN_REGS = range(0x1000, 0x105E)
LEVEL_REGS = range(0xFE00, 0xFE49)
PORTS = {'P1': 0x90, 'P3': 0xB0}
BIT = {'clr': 0, 'c0': 0, 'setb': 1}      # what asmscan.track2 says of a write to one bit
BITS = tuple(BIT) + ('cpl', 'c?')


def sfr_place(name, bit):
    """('sfr', address, bit) of a port pin of the SFR space (_P3_7 or 0xB7 in a bit instruction), ('sfr', address, None) of
    a whole port (_P3 or 0xB0 in a byte instruction), else None"""
    m = re.fullmatch(r'_?(P[13])(?:_([0-7]))?', name)
    if m:
        return ('sfr', PORTS[m.group(1)], None if m.group(2) is None else int(m.group(2)))
    a = int(name, 16) if re.fullmatch(r'0x[0-9A-Fa-f]{2}', name) else 0
    if bit:
        return ('sfr', a & 0xF8, a & 7) if a & 0xF8 in PORTS.values() else None
    return ('sfr', a, None) if a in PORTS.values() else None


def one(vals):
    return next(iter(vals)) if vals is not None and len(vals) == 1 else None


def pin_writes(f, syms):
    """[(place, value or None, line)] of the writes of a function to pin registers, in the order of the code; place None:
    an address the gate cannot follow"""
    out = []
    for ev, i, t, v in asmscan.track2(f, syms):
        if ev == 'wr':
            if t.exact is not None:
                if t.exact in FN_REGS or t.exact in LEVEL_REGS:
                    out.append((('reg', t.exact), one(v), i))
            elif t.ranges is None or any(t.overlaps(r[0], r[-1]) for r in (FN_REGS, LEVEL_REGS)):
                out.append((None, one(v), i))
        elif ev == 'sfr':
            place = sfr_place(t, v in BITS)
            if place:
                out.append((place, BIT.get(v), i))
    return out


def text(place):
    if place is None:
        return 'an unknown address'
    if place[0] == 'reg':
        return '0x%04X' % place[1]
    return 'SFR 0x%02X' % place[1] + ('' if place[2] is None else '.%d' % place[2])


def wanted(pins):
    return [(p.level, p.safe, p.role) if what == 'level' else (('reg', p.fn_reg), p.fn, p.role)
            for _step, what, p in gen_board.safe_writes(pins)]


def check_safe(pins, writes):
    """the writes of gpio_safe_init against the steps of the file"""
    want = wanted(pins)
    for n in range(max(len(want), len(writes))):
        if n >= len(writes):
            return ['BD-SAFE   step %d (%s): %s = 0x%02X is not written' % (n + 1, want[n][2], text(want[n][0]), want[n][1])]
        place, v, i = writes[n]
        got = '%s = %s (line %d %s)' % (text(place), '?' if v is None else '0x%02X' % v, i.line, i.src or '')
        if n >= len(want):
            return ["BD-SAFE   a write the board's file has no step for: %s" % got]
        if (place, v) != want[n][:2]:
            return ["BD-SAFE   step %d (%s): %s = 0x%02X by the board's file, the code writes %s" % (
                n + 1, want[n][2], text(want[n][0]), want[n][1], got)]
    return []


def check_crt0(pins, writes):
    errs, seen = [], set()
    levels = {p.level: p for p in pins if p.safe is not None}
    fns = {('reg', p.fn_reg): p for p in pins if p.fn is not None}
    for place, v, i in writes:
        if place is None:
            continue
        p = levels.get(place) or fns.get(place)
        want = None if p is None else p.safe if place in levels else p.fn
        got = '%s = %s (line %d)' % (text(place), '?' if v is None else '0x%02X' % v, i.line)
        if want is None:
            errs.append("BD-CRT0   crt0 writes a pin the board's file gives no value: %s" % got)
        elif v != want:
            errs.append("BD-CRT0   %s: 0x%02X by the board's file, crt0 writes %s" % (p.role, want, got))
        elif place in fns and p.level and p.safe is not None and p.level not in seen:
            errs.append('BD-CRT0   %s: crt0 writes the function before the level: %s' % (p.role, got))
        seen.add(place)
    return errs


def rule_at(rules, a):
    hits = [r for r in rules if r['kind'] != 'sfrbit' and r['first'] <= a <= r['last']]
    return min(hits, key=lambda r: r['last'] - r['first']) if hits else None


def takes(rule, v):
    """may any function write value v by this rule"""
    if rule is None or '*' in rule['only_in']:
        return True
    return rule['kind'] == 'one_of' and (v in rule['values'] or '0x%02X' % v in rule['only_in'])


def check_rules(pins, rules):
    errs = []
    for p in pins:
        r = rule_at(rules, p.fn_reg)
        name = '0x%04X (%s)' % (p.fn_reg, p.role or 'no role')
        if p.kind in ('keep', '-'):
            # the hardware options of a LAB build have rules of their own on the AUX pins
            if r is None or (r['kind'] != 'refuse' and r['key'] != 'M1A.LABOPT'):
                errs.append('BD-RULE   %s: kind %s, but rule %s does not refuse a write' % (name, p.kind, r and r['key']))
        elif p.fn is not None and (r is None or not takes(r, p.fn)):
            errs.append('BD-RULE   %s: rule %s does not take 0x%02X' % (name, r and r['key'], p.fn))
        if p.level_step is not None and p.level[0] == 'reg' and not takes(rule_at(rules, p.level[1]), p.safe):
            errs.append('BD-RULE   %s: rule %s does not take the safe level %d of 0x%04X' % (
                name, rule_at(rules, p.level[1])['key'], p.safe, p.level[1]))
    return errs


def main():
    cli = argparse.ArgumentParser(prog='gate_board.py')
    cli.add_argument('root')
    cli.add_argument('asm_dir')
    cli.add_argument('rules')
    cli.add_argument('noi')
    cli.add_argument('--board', required=True)
    a = cli.parse_args()
    try:
        pins = gen_board.load(a.root, a.board)
    except (gen_board.SpecError, OSError) as e:
        sys.exit('BD-FILE   %s' % e)
    with open(a.rules, encoding='utf-8') as f:
        rules = json.load(f)['rules']
    syms, rst = asmscan.load_noi(a.noi), asmscan.load_rst_syms(a.asm_dir)
    funcs = asmscan.load(a.asm_dir)
    safe = [f for f in funcs if f.name == SAFE_FN]
    crt0 = [f for f in funcs if f.module == CRT0]
    if len(safe) != 1 or not crt0:
        sys.exit('BD-SAFE   the build has %d functions %s and %d of module %s' % (len(safe), SAFE_FN, len(crt0), CRT0))
    names = {f.module: dict(syms, **rst.get(f.module, {})) for f in safe + crt0}
    errs = check_safe(pins, pin_writes(safe[0], names[safe[0].module]))
    early = [w for f in crt0 for w in pin_writes(f, names[f.module])]
    errs += check_crt0(pins, early) + check_rules(pins, rules)
    if errs:
        sys.exit('\n'.join(errs))
    print("%s: %d pin registers, %d with a role; %d writes of the safe set-up and %d of crt0 as the board's file says" % (
        a.board, len(pins), sum(1 for p in pins if p.role), len(wanted(pins)), sum(1 for w in early if w[0])))


if __name__ == '__main__':
    main()
