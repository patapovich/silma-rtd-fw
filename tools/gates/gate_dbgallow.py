#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_dbgallow.py GEN_DIR OBJ_DIR LINK_DIR SPEC_DIR --chip CHIP [--debug 0|1] [--lab 0|1] [--dp 0|1]
[--xram FIRST:LAST] [--report OUT]

The debug slave's allowlists (spec/chip/rl6492/debug/debug_peek_allow.tsv, spec/chip/rl6492/debug/debug_poke_allow.tsv, generated into
GEN_DIR/dbg_tables.json by tools/gen_debug_tables.py) against the recovery rules, on every build. The checks do not
trust the allowlists' own refuse rows:
  PO-NW     a poke-allowed address is the target of a never-write rule (GEN_DIR/nw_rules.json, any
            kind, any value): never-write registers are never poke targets. One exception, in LAB builds only (--lab 1):
            the registers of rule M1B.LAB.HDCP (nw_rules.json 'lab_hdcp'), each under its own value mask and behind
            its gate, and only against the one never-write rule it names
  PO-XRAM   a poke-allowed address lies in the linker XRAM window (--xram): SDCC's large model keeps parameters and
            locals there (register addresses and values on their way to a write)
  PO-REG    a poke-allowed register (outside XDATA RAM D700-DFFF) that is not a register row of
            spec/chip/<chip>/regs.tsv, or that comes from an allow row wider than one register
  PK-RANGE  a peek-allowed address outside XDATA RAM (D700-DFFF, --xram), the MCU registers (FD00-FFFF) and the
            scaler pages that spec/chip/<chip>/regs.tsv specifies (a read of a page whose power domain is off may stall
            the bus cycle, open fact OF-VCCKOFF); this also refuses the DDC RAM window E000-E7FF
  PK-GATE   a peek- or poke-allowed address on a page that no M0 row of the register table (spec/chip/<chip>/
            regs.tsv, column use) specifies, without a gate (GA, TX or DCLK: spec/edp/debug_panel.md); the power-group controls P0_09, P0_F0
            and P0_F1 are always on (they switch group A) and need none, and neither do the clock and crystal
            controls P80_06, P80_0E, P80_0F (page 80 lies outside the power groups; row PK.P80.CLK, round 3)
  PK-TC     the gate TC (0x08, the USB-C / DP receiver block up; spec/dp/README.md "Debug peek"): an entry with TC in a
            build that is not DEBUG DP (--debug 1 --dp 1), or off the pages 66, 7F, B7, 1C, 0B, B5, or on a poke entry; a
            peek-allowed address on those pages without TC or not a register row of spec/chip/rl6492/regs.tsv; a
            DEBUG DP build whose tables were generated without --dp (or the reverse)
  PK-REFUSE a refuse row of the peek allowlist whose addresses are still allowed (generator check)
  PK-TRAIL  a row of spec/release_state_trail.tsv (the read-only state trail of release images, user decision
            2026-12-11) that is not plain RAM (D700-DFFF) or not wholly inside ONE ungated peek table entry: every
            build, release first, must serve any peek or burst of it (a burst must lie inside one entry)
  IMG       the tables in the linked image (peek_tab, and poke_tab in DEBUG builds, read from the .ihx at the
            addresses of the .rst listings) differ from the generated sets (with their gate bytes); a release image
            that has a poke_tab
LAB builds (--lab 1; spec/edp/lab.md, rule M1A.LAB with its interpretation in GEN_DIR/nw_rules.json 'lab'): every row
of the LAB write table (C5 23, the only register writes a LAB command can ask for) is checked, and the table in the
image must be the generated one:
  LC-*      the LAB CDR sweep table (spec/chip/rl6492/debug/video/lab_write_cdr.tsv, C5 35 / 36; rule M1B.LAB.CDR, nw_rules.json
            'lab_cdr'): a row off pages 1D / 02 (LC-PAGE), on a never-write target (LC-NW), not a regs.tsv row
            (LC-REG), a register the rule never allows or outside the registers it allows on that page (LC-ONLY),
            a mask over a forbidden bit (LC-BITS)
  LW-PAGE   a row outside the pages 9C, 9D, 38, 55, or with another gate than its page's (TX for 9C/9D, GA for 38/55)
  LW-NW     a row on a never-write target (any rule of GEN_DIR/nw_rules.json, any kind)
  LW-REG    a row that is not a register row of spec/chip/<chip>/regs.tsv
  LW-ONLY   a row on page 9C outside the HPD block, on page 38 other than P38_D4, on page 55 other than P55_00/P55_73,
            or on a register the rule never allows (the AUX start and request ports, the AUX flags and interrupt
            enables, the HPD interrupt enables, P38_D5 with the CMU watchdog enable)
  LW-BITS   a row whose mask holds a bit the rule never allows (the CMU power and pad power bits of P55_00, the CMU
            mode bits of P55_73, the ready bit of P38_D4, the AUX swing P9D_61 bits 7:4, P9D_F5 bit 7, P9D_F7 bit 7)
  LW-POKE   a poke-allowed address in the LAB block D8C0-D8FF
  LW-IMG    lab_tab in the image differs from the generated table; with --lab 0: an image that has a lab_tab
Exit 1 on any failure.
"""
import csv, json, os, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asmscan

RAM_POKE = (0xD700, 0xDFFF)
GATE_FREE = (0x0009, 0x00F0, 0x00F1,    # power-group controls: always on (spec/edp/power_domain.md)
             0x8006, 0x800E, 0x800F)    # clock and crystal controls, outside the power groups (PK.P80.CLK, round 3)
LAB_BLOCK = (0xD8C0, 0xD8FF)
XFR = (0xFD00, 0xFFFF)
GATE_TC = 0x08                          # tools/gen_debug_tables.py GATES['TC'], kernel/isr_exint1.c GATE_TC
TC_PAGES = (0x66, 0x7F, 0xB7, 0x1C, 0x0B, 0xB5)   # USB-C CC, VBUS ADC, DP AUX, D0 PHY digital, DP lane logic, DP stream (spec/chip/rl6492/debug/dp/debug_peek_allow_dp.tsv)


def ihx_bytes(path):
    mem, base = {}, 0
    for ln in open(path):
        ln = ln.strip()
        if not ln.startswith(':'):
            continue
        b = bytes.fromhex(ln[1:])
        n, a, t = b[0], (b[1] << 8) | b[2], b[3]
        if t == 0:
            for k in range(n):
                mem[base + a + k] = b[4 + k]
        elif t == 4:
            base = ((b[4] << 8) | b[5]) << 16
    return mem


def spec_regs(spec, chip):
    """register addresses, scaler pages of the register table, and the pages no M0 row specifies (spec/chip/<chip>/
    regs.tsv, column use: a page only the M1a or M1b rows name is behind a power-group gate)"""
    xd, pages, m0pages = set(), set(), set()
    for r in csv.DictReader(open(os.path.join(spec, 'chip', chip, 'regs.tsv'), newline=''), delimiter='\t'):
        if r['page'] == 'SFR':
            continue
        try:
            v = int(r['addr'], 16)
        except (KeyError, ValueError, TypeError):
            continue
        xd.add(v)
        if r['page'] not in ('MCU', 'XDATA'):
            pages.add(v >> 8)
            if 'm0' in r['use'].split(','):
                m0pages.add(v >> 8)
    return xd, pages, pages - m0pages


def spans(addrs):
    out = []
    for a in sorted(addrs):
        if out and a == out[-1][1] + 1:
            out[-1][1] = a
        else:
            out.append([a, a])
    return out


def fmt(lo, hi):
    return '0x%04X' % lo if lo == hi else '0x%04X-0x%04X' % (lo, hi)


def lab_cdr_check(tabs, nwj, nw, regs, errs, info):
    """LC-*: every row of the LAB CDR sweep table (spec/chip/rl6492/debug/video/lab_write_cdr.tsv, rule M1B.LAB.CDR)"""
    rule = nwj.get('lab_cdr')
    if not rule:
        errs.append('LC-PAGE   GEN_DIR/nw_rules.json has no LAB CDR section (rule M1B.LAB.CDR)')
        return
    if 'lab_cdr_rows' not in tabs:
        errs.append('LC-IMG    --lab 1 but the tables have no LAB CDR table')
        return
    for r in tabs['lab_cdr_rows']:
        a, m, k = r['addr'], r['mask'], r['key']
        if '%02X' % (a >> 8) not in rule['pages']:
            errs.append('LC-PAGE   %s: 0x%04X is not on page %s' % (k, a, ', '.join(rule['pages'])))
        for nr in nw:
            if nr['kind'] != 'sfrbit' and nr['first'] <= a <= nr['last']:
                errs.append('LC-NW     %s: 0x%04X is a never-write target (%s, kind %s)' % (k, a, nr['key'], nr['kind']))
        if a not in regs:
            errs.append('LC-REG    %s: 0x%04X is not a register row of the chip\'s regs.tsv' % (k, a))
        if any(lo <= a <= hi for lo, hi in rule['never']):
            errs.append('LC-ONLY   %s: 0x%04X is a register no LAB CDR row may name' % (k, a))
        only = rule.get('only', {}).get('%02X' % (a >> 8))
        if only is not None and not any(lo <= a <= hi for lo, hi in only):
            errs.append('LC-ONLY   %s: 0x%04X is outside the registers a LAB CDR row may name on page %02X' % (k, a, a >> 8))
        for ba, bm in rule['bits']:
            if ba == a and m & bm:
                errs.append('LC-BITS   %s: mask 0x%02X of 0x%04X holds 0x%02X' % (k, m, a, m & bm))
    info.append('LAB CDR sweep table: %d rows, all on %s' % (len(tabs['lab_cdr_rows']), ', '.join(rule['pages'])))


def main():
    args = sys.argv[1:]
    opt = lambda k, d=None: args[args.index(k) + 1] if k in args else d
    pos = [x for i, x in enumerate(args) if not x.startswith('--') and (i == 0 or not args[i - 1].startswith('--'))]
    gen, obj, link, spec = pos[:4]
    debug = opt('--debug', '0') == '1'
    lab = opt('--lab', '0') == '1'
    dp = opt('--dp', '0') == '1'
    xf, xl = (int(x, 0) for x in opt('--xram', '0xE800:0xFCFF').split(':'))
    report = opt('--report')
    chip = opt('--chip')
    if not chip:
        sys.exit('gate_dbgallow: --chip CHIP names the register table spec/chip/<chip>/regs.tsv')
    tabs = json.load(open(os.path.join(gen, 'dbg_tables.json')))
    nwj = json.load(open(os.path.join(gen, 'nw_rules.json')))
    nw = nwj['rules']
    regs, pages, gated_pages = spec_regs(spec, chip)
    errs, info = [], []

    poke, poke_gate = {}, {}
    for f, l, m, g in tabs['poke']:
        for a in range(f, l + 1):
            poke[a] = m
            poke_gate[a] = g
    peek, peek_gate = set(), {}
    for f, l, g in tabs['peek']:
        peek.update(range(f, l + 1))
        for a in range(f, l + 1):
            peek_gate[a] = g

    # M1B.LAB.HDCP: address -> (value mask, the never-write rule it opens), LAB builds only
    lab_open, lab_gate = {}, None
    if lab and nwj.get('lab_hdcp'):
        lab_open = {a: (m, k) for a, m, k in nwj['lab_hdcp']['pokes']}
        lab_gate = tabs['gates'][nwj['lab_hdcp']['gate']]

    def opened(a, key):
        m, k = lab_open.get(a, (0, None))
        return k == key and poke[a] & ~m == 0 and poke_gate[a] == lab_gate

    # PO-NW: one line per never-write rule and address span it shares with the poke set
    for r in nw:
        if r['kind'] == 'sfrbit':
            continue
        hit = [a for a in range(r['first'], r['last'] + 1) if a in poke and not opened(a, r['key'])]
        for lo, hi in spans(hit):
            errs.append('PO-NW     poke allowed at %s, a never-write target (%s, kind %s)' % (fmt(lo, hi), r['key'], r['kind']))
    # PO-XRAM
    for lo, hi in spans(a for a in poke if xf <= a <= xl):
        errs.append('PO-XRAM   poke allowed at %s, inside the linker XRAM window 0x%04X-0x%04X' % (fmt(lo, hi), xf, xl))
    # PO-REG
    for lo, hi in spans(a for a in poke if not (RAM_POKE[0] <= a <= RAM_POKE[1]) and not (xf <= a <= xl)):
        for a in range(lo, hi + 1):
            if a not in regs:
                errs.append('PO-REG    poke allowed at 0x%04X, which is not a register row of the chip\'s regs.tsv' % a)
    for r in tabs['poke_rows']:
        if r['kind'] != 'allow' or RAM_POKE[0] <= r['first'] and r['last'] <= RAM_POKE[1]:
            continue
        if r['first'] != r['last']:
            errs.append('PO-REG    allow row %s spans %s: a register row names one register' % (
                r['key'], fmt(r['first'], r['last'])))
    # PK-RANGE
    def peek_ok(a):
        if any(lo <= a <= hi for lo, hi in (RAM_POKE, (xf, xl))) or XFR[0] <= a <= XFR[1]:
            return True
        return a < 0xD700 and (a >> 8) in pages
    for lo, hi in spans(a for a in peek if not peek_ok(a)):
        errs.append('PK-RANGE  peek allowed at %s: not RAM, an MCU register or a scaler page of the chip\'s regs.tsv' % fmt(lo, hi))
    # PK-GATE: group-A pages only behind a gate
    for what, gates in (('peek', peek_gate), ('poke', poke_gate)):
        bad = [a for a, g in gates.items() if a < 0xD700 and (a >> 8) in gated_pages and a not in GATE_FREE and g == 0]
        for lo, hi in spans(bad):
            errs.append('PK-GATE   %s allowed at %s without a gate: a page no M0 register row names (group A)' % (
                what, fmt(lo, hi)))
    # PK-TC: the USB-C / DP receiver pages only in DEBUG DP builds, only behind TC, only their register rows
    tc_build = debug and dp
    if bool(tabs.get('dp_build')) != tc_build:
        errs.append('PK-TC     tables generated %s --dp for a %s build' % (
            'with' if tabs.get('dp_build') else 'without', 'DEBUG DP' if tc_build else 'non-DEBUG-DP'))
    tc_addr = [a for a, g in peek_gate.items() if g & GATE_TC]
    if not tc_build:
        for lo, hi in spans(tc_addr):
            errs.append('PK-TC     peek at %s behind TC in a build that is not DEBUG DP' % fmt(lo, hi))
    for lo, hi in spans(a for a in tc_addr if a >= 0xD700 or (a >> 8) not in TC_PAGES):
        errs.append('PK-TC     peek at %s behind TC: off the pages %s' % (
            fmt(lo, hi), ', '.join('%02X' % p for p in TC_PAGES)))
    for lo, hi in spans(a for a, g in poke_gate.items() if g & GATE_TC):
        errs.append('PK-TC     poke at %s behind TC: TC gates peeks only' % fmt(lo, hi))
    on_tc = [a for a in peek if a < 0xD700 and (a >> 8) in TC_PAGES]
    for lo, hi in spans(a for a in on_tc if not peek_gate[a] & GATE_TC):
        errs.append('PK-TC     peek at %s without the gate TC (USB-C / DP receiver page)' % fmt(lo, hi))
    for lo, hi in spans(a for a in on_tc if a not in regs):
        errs.append('PK-TC     peek at %s: not a register row of the chip\'s regs.tsv' % fmt(lo, hi))
    if on_tc:
        info.append('TC pages: %d addresses in %d spans, all behind TC' % (len(on_tc), len(spans(on_tc))))
    # PK-REFUSE
    for r in tabs['peek_rows']:
        if r['kind'] == 'refuse':
            for lo, hi in spans(a for a in range(r['first'], r['last'] + 1) if a in peek):
                errs.append('PK-REFUSE refuse row %s: %s still allowed' % (r['key'], fmt(lo, hi)))

    # PK-TRAIL: the release state trail is readable in every build
    for r in csv.DictReader(open(os.path.join(spec, 'release_state_trail.tsv'), newline=''), delimiter='\t'):
        space, _, rng = r['target'].partition(':')
        lo, _, hi = rng.partition('..')
        lo, hi = int(lo, 16), int(hi, 16)
        if space != 'XDATA' or not (RAM_POKE[0] <= lo <= hi <= RAM_POKE[1]):
            errs.append('PK-TRAIL  %s: %s is not plain RAM %s' % (r['key'], r['target'], fmt(*RAM_POKE)))
        elif not any(f <= lo and hi <= l and g == 0 for f, l, g in tabs['peek']):
            errs.append('PK-TRAIL  %s: %s is not inside one ungated peek entry' % (r['key'], fmt(lo, hi)))
        else:
            info.append('state trail %s %s readable' % (r['key'], fmt(lo, hi)))

    # LAB write table (C5 23) and the LAB block
    if lab and not tabs.get('lab_build'):
        errs.append('LW-IMG    --lab 1 but the tables were generated without --lab')
    if not lab and tabs.get('lab'):
        errs.append('LW-IMG    a LAB write table was generated for a build without LAB')
    rule = nwj.get('lab')
    if lab:
        if not rule:
            errs.append('LW-PAGE   GEN_DIR/nw_rules.json has no LAB section (rule M1A.LAB)')
            rule = {'pages': {}, 'only': {}, 'never': [], 'bits': []}
        for r in tabs.get('lab_rows', []):
            a, m, k = r['addr'], r['mask'], r['key']
            pg = '%02X' % (a >> 8)
            want = rule['pages'].get(pg)
            if want is None:
                errs.append('LW-PAGE   %s: 0x%04X is on page %s (only %s)' % (k, a, pg, ', '.join(sorted(rule['pages']))))
            elif r['gate'] != tabs['gates'][want]:
                errs.append('LW-PAGE   %s: 0x%04X has gate 0x%02X, page %s needs %s' % (k, a, r['gate'], pg, want))
            for nr in nw:
                if nr['kind'] != 'sfrbit' and nr['first'] <= a <= nr['last']:
                    errs.append('LW-NW     %s: 0x%04X is a never-write target (%s, kind %s)' % (k, a, nr['key'], nr['kind']))
            if a not in regs:
                errs.append('LW-REG    %s: 0x%04X is not a register row of the chip\'s regs.tsv' % (k, a))
            if pg in rule['only'] and not any(lo <= a <= hi for lo, hi in rule['only'][pg]):
                errs.append('LW-ONLY   %s: 0x%04X is outside the registers page %s may name' % (k, a, pg))
            if any(lo <= a <= hi for lo, hi in rule['never']):
                errs.append('LW-ONLY   %s: 0x%04X is a register no LAB row may name (%s)' % (k, a, rule.get('key')))
            for ba, bm in rule['bits']:
                if ba == a and m & bm:
                    errs.append('LW-BITS   %s: mask 0x%02X of 0x%04X holds 0x%02X, which no LAB row may write' % (
                        k, m, a, m & bm))
        for lo, hi in spans(a for a in poke if LAB_BLOCK[0] <= a <= LAB_BLOCK[1]):
            errs.append('LW-POKE   poke allowed at %s, the LAB block (row PO.NO.LABBLK)' % fmt(lo, hi))
        info.append('LAB write table: %d rows, all on %s' % (len(tabs.get('lab_rows', [])),
                                                             ', '.join(sorted(rule['pages']))))
        lab_cdr_check(tabs, nwj, nw, regs, errs, info)

    # IMG: the tables in the image
    mem = ihx_bytes(os.path.join(link, 'silma.ihx'))
    rst = asmscan.load_rst_syms(obj)
    where = {}
    for mod, d in rst.items():
        for sym in ('_peek_tab', '_poke_tab', '_lab_tab'):
            if sym in d:
                where.setdefault(sym, []).append((mod, d[sym]))
    want = {'_peek_tab': [b for f, l, g in tabs['peek'] for b in (f >> 8, f & 0xFF, l >> 8, l & 0xFF, g)],
            '_poke_tab': [b for f, l, m, g in tabs['poke'] for b in (f >> 8, f & 0xFF, l >> 8, l & 0xFF, m, g)],
            '_lab_tab': [b for a, m, mo, g in tabs.get('lab', []) for b in (a >> 8, a & 0xFF, m, mo, g)]}
    for sym in ('_peek_tab', '_poke_tab', '_lab_tab'):
        locs = where.get(sym, [])
        if sym == '_poke_tab' and not debug:
            if locs:
                errs.append('IMG       release image has %s (%s): release builds have no poke' % (sym, locs[0][0]))
            continue
        if sym == '_lab_tab' and not lab:
            if locs:
                errs.append('LW-IMG    image without LAB has %s (%s)' % (sym, locs[0][0]))
            continue
        if len(locs) != 1:
            errs.append('%s %s found %d times in the listings (expected once, in %s)' % (
                'LW-IMG   ' if sym == '_lab_tab' else 'IMG      ', sym, len(locs),
                'svc_svc_lab' if sym == '_lab_tab' else 'kernel_isr_exint1'))
            continue
        mod, at = locs[0]
        got = [mem.get(at + k) for k in range(len(want[sym]))]
        if got != want[sym]:
            errs.append('%s %s at 0x%04X (%s) differs from the generated table' % (
                'LW-IMG   ' if sym == '_lab_tab' else 'IMG      ', sym, at, mod))
        info.append('%s at 0x%04X, %d bytes, equal to the generated table' % (sym, at, len(want[sym])))

    info.append('peek: %d ranges, %d addresses; poke: %d ranges, %d addresses (%s build)' % (
        len(tabs['peek']), len(peek), len(tabs['poke']), len(poke), ('DEBUG' if debug else 'release') +
        (' LAB' if lab else '')))
    out = errs + ['INFO ' + i for i in info]
    if report:
        open(report, 'w').write('\n'.join(out) + '\n')
    for l in out:
        print(l)
    print('# gate_dbgallow: %d peek ranges, %d poke ranges, %d failures' % (len(tabs['peek']), len(tabs['poke']), len(errs)))
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
