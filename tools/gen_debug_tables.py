#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_debug_tables.py SPEC_DIR OUT_DIR [--lab] [--dp] [--ir] [--vga]

Turns the debug slave's allowlists into the tables of its INT1 handler (kernel/isr_exint1.c):
  spec/chip/rl6492/debug/debug_peek_allow.tsv + spec/chip/rl6492/debug/edp/debug_peek_allow_panel.tsv  -> peek_tab: ranges a peek or burst may read
                                                                    (release and DEBUG builds)
  spec/chip/rl6492/debug/debug_poke_allow.tsv + spec/chip/rl6492/debug/edp/debug_poke_allow_panel.tsv  -> poke_tab: ranges and value masks the DEBUG poke
                                                                    may write
SPEC_DIR is spec/, or spec/chip/<chip>/debug/ for a chip with lists of its own, or spec/first/ for a first image.
Outputs OUT_DIR/dbg_tables.h (the C tables) and OUT_DIR/dbg_tables.json (the same sets, for gate dbgallow and the
host test).
--lab (LAB builds only, SILMA_LAB=1; spec/edp/lab.md): the poke rows of spec/chip/rl6492/debug/edp/debug_poke_allow_lab.tsv join the
poke rows (its refuse row cuts the LAB block D8C0-D8FF out of the poke scratch), and spec/chip/rl6492/debug/edp/debug_lab_write_allow.tsv
becomes lab_tab: one entry per row, address (hi, lo), mask, mode (0 rmw, 1 w1c), gate (GA 0x01, TX 0x02), used by the
INT1 first check and the panel service's second check of C5 23; spec/chip/rl6492/debug/video/lab_write_cdr.tsv (design:lab-sweep, design:cdr-learning)
becomes lab_cdr_tab: one entry per page-1D register, (lo, mask, rule, restore), the C5 35 write table of the CDR
sweep. Without --lab none of these files is read and the header has no LAB part.
--dp (DEBUG DP builds only, DEBUG=1 DP=1; spec/dp/README.md "Debug peek"): the peek rows of spec/chip/rl6492/debug/dp/debug_peek_allow_dp.tsv
join the peek rows: the USB-C and DP receiver pages 66, 7F, B7, 1C, 0B, B5 behind the gate TC (0x08, in force once the DP
service has the USB-C group and the receive PHY group up). Without --dp the file is not read and no entry has TC.
--ir (the images with the infrared decoder: DEBUG, not LAB, not DP; spec/ir/README.md): the peek rows of
spec/chip/rl6492/debug/ir/debug_peek_allow_ir.tsv join the peek rows; the other images keep their table as it is.
--vga (DEBUG images with the analog input, VGA=1; spec/vga/README.md "On a board"): the rows of vga/debug_peek_allow_vga.tsv join the peek
rows, and vga/debug_poke_allow_vga.tsv opens single registers of that input which the refuse row of page 00 closes in every other image.

A row is 'allow' or 'refuse'; the allowed set is the union of the allow rows minus every refuse row. The M1a files
add a 'gate' column: '-' (always in force), 'GA', 'TX' or 'DCLK' (in force only while the panel service has that
bit set: display group A up, eDP transmitter clock on, DPLL running; spec/edp/debug_panel.md); the DP file adds 'TC'
(--dp). An address allowed by
several rows takes the least restrictive gate (the AND of their gate bits). Allowed ranges that touch are merged
when their gate (and, for pokes, their value mask) is the same. The handler accepts a read only if the whole range
lies inside one peek entry whose gate is in force, and a poke of v to a only if a lies inside such a poke entry and
v has no bit outside the entry's mask. Poke values: 'any' (mask 0xFF) or a list of values that is exactly the set
of a mask. This script checks only the form of the rows; the policy (never-write targets, the linker XRAM window,
specified scaler pages, gates on the group-A pages) is gate dbgallow's, so a bad row still builds and the gate
reports it."""
import csv, json, os, re, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import board_spec  # noqa: E402
import target  # noqa: E402

XRAM_LAST = board_spec.xram_link(target.ROOT, target.load().chip)[1]      # end of the RAM: the linker's window

TARGET = re.compile(r'^(MCU|P[0-9A-F]{2}|XDATA):0x([0-9A-F]{4})(?:\.\.0x([0-9A-F]{4}))?$')
COLS = ['key', 'kind', 'target', 'values', 'reason']
COLS_GATE = ['key', 'kind', 'target', 'values', 'gate', 'reason']
GATES = {'-': 0x00, 'GA': 0x01, 'TX': 0x02, 'DCLK': 0x04, 'TC': 0x08}


def mask_of(text, errs, key):
    """'any' -> 0xFF; '0x00, 0x01' -> the mask whose value set is exactly that list"""
    t = text.strip()
    if t == 'any':
        return 0xFF
    vals = {int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})\b', t)}
    if not vals:
        errs.append('%s: values %r: neither "any" nor a list of 0xNN values' % (key, text))
        return 0
    m = 0
    for v in vals:
        m |= v
    if {v for v in range(256) if v & (0xFF ^ m) == 0} != vals:
        errs.append('%s: values %r are not the value set of one mask (mask 0x%02X allows more)' % (key, text, m))
    return m


def read_rows(path, poke, errs, gated=False):
    rows = []
    name = os.path.basename(path)
    if gated and not os.path.exists(path):
        return rows
    with open(path) as fh:
        rd = csv.DictReader(fh, delimiter='\t')
        want = COLS_GATE if gated else COLS
        if rd.fieldnames != want:
            errs.append('%s: columns %r, expected %r' % (name, rd.fieldnames, want))
            return rows
        keys = set()
        for r in rd:
            k = '%s %s' % (name, r['key'])
            if r['key'] in keys:
                errs.append('%s: key used twice' % k)
            keys.add(r['key'])
            spans = []
            for tgt in r['target'].split(','):
                m = TARGET.match(tgt.strip())
                if not m:
                    errs.append('%s: cannot read the target %r' % (k, tgt.strip()))
                    continue
                space, first = m.group(1), int(m.group(2), 16)
                last = int(m.group(3), 16) if m.group(3) else first
                if last < first:
                    errs.append('%s: range ends before it starts' % k)
                if space.startswith('P') and (first >> 8 != int(space[1:], 16) or last >> 8 != int(space[1:], 16)):
                    errs.append('%s: %s is not on page %s' % (k, tgt.strip(), space))
                if space == 'MCU' and first < 0xFD00:
                    errs.append('%s: MCU register below FD00' % k)
                if space == 'XDATA' and not (board_spec.XDATA_FIRST <= first and last <= XRAM_LAST):
                    errs.append('%s: XDATA rows are RAM D700-%04X; registers are MCU: or Pxx:' % (k, XRAM_LAST))
                spans.append((first, last))
            if not spans:
                continue
            if r['kind'] not in ('allow', 'refuse'):
                errs.append('%s: kind %r (allow or refuse)' % (k, r['kind']))
            if not r['reason'].strip():
                errs.append('%s: a reason is required' % k)
            mask = 0xFF
            if poke and r['kind'] == 'allow':
                mask = mask_of(r['values'], errs, k)
            elif r['values'].strip() != '-':
                errs.append('%s: values must be "-" (only poke allow rows give values)' % k)
            gate = 0
            if gated:
                g = r['gate'].strip()
                if g not in GATES:
                    errs.append('%s: gate %r (one of %s)' % (k, g, ', '.join(sorted(GATES))))
                elif r['kind'] == 'refuse' and g != '-':
                    errs.append('%s: a refuse row has no gate' % k)
                gate = GATES.get(g, 0xFF)
            for first, last in spans:
                rows.append({'key': r['key'], 'kind': r['kind'], 'first': first, 'last': last, 'mask': mask,
                             'gate': gate, 'file': name})
    # a key names one row across the M0 and M1a files
    return rows


LAB_COLS = ['key', 'target', 'mask', 'mode', 'gate', 'reason']
LAB_MODES = {'rmw': 0, 'w1c': 1}
LAB_TARGET = re.compile(r'^P([0-9A-F]{2}):0x([0-9A-F]{4})$')
# LAB CDR sweep write table (spec/chip/rl6492/debug/video/lab_write_cdr.tsv, design:lab-sweep, design:cdr-learning): pages 1D (C5 35, receiver
# PHY) and 02 (C5 36, receiver MAC); rule codes in table order
LAB_CDR_COLS = ['key', 'target', 'name', 'mask', 'rule', 'restore', 'meaning']
LAB_CDR_RULES = {'mask': 0, 'one_only': 1, 'band0_near': 2, 'errcnt_pairs': 3}
LAB_CDR_PAGE_PHY = 0x1D              # C5 35 lo v
LAB_CDR_PAGE_MAC = 0x02              # C5 36 lo v
LAB_CDR_PAGES = (LAB_CDR_PAGE_PHY, LAB_CDR_PAGE_MAC)
LAB_CDR_RESTORE_SET = 0x80           # rule byte flag: the full PHY set rewrites the register (restore 'set')


def read_lab_cdr(path, errs):
    """the LAB CDR sweep write table: one page-1D or page-02 register per row (form only; the policy is gate
    dbgallow's)"""
    rows = []
    with open(path) as fh:
        rd = csv.DictReader((ln for ln in fh if not ln.startswith('#')), delimiter='\t')
        if rd.fieldnames != LAB_CDR_COLS:
            errs.append('lab_write_cdr.tsv: columns %r, expected %r' % (rd.fieldnames, LAB_CDR_COLS))
            return rows
        keys, addrs = set(), set()
        for r in rd:
            k = 'lab_write_cdr.tsv %s' % r['key']
            if r['key'] in keys:
                errs.append('%s: key used twice' % k)
            keys.add(r['key'])
            m = LAB_TARGET.match(r['target'].strip())
            if not m or int(m.group(1), 16) not in LAB_CDR_PAGES or int(m.group(2), 16) >> 8 != int(m.group(1), 16):
                errs.append('%s: target %r is not one register P1D:0x1DRR or P02:0x02RR' % (k, r['target']))
                continue
            a = int(m.group(2), 16)
            if a in addrs:
                errs.append('%s: register 0x%04X in two rows' % (k, a))
            addrs.add(a)
            try:
                mask = int(r['mask'], 16)
            except ValueError:
                errs.append('%s: mask %r' % (k, r['mask']))
                continue
            if not 0 < mask <= 0xFF:
                errs.append('%s: mask 0x%02X' % (k, mask))
            if r['rule'] not in LAB_CDR_RULES:
                errs.append('%s: rule %r (%s)' % (k, r['rule'], ', '.join(LAB_CDR_RULES)))
            restore = r['restore'].strip()
            if restore == 'set':
                rflag, rbyte = LAB_CDR_RESTORE_SET, 0
            elif re.match(r'^0x[0-9A-F]{2}$', restore):
                rflag, rbyte = 0, int(restore, 16)
            else:
                errs.append('%s: restore %r (set or 0xNN)' % (k, restore))
                continue
            if not r['name'].strip() or not r['meaning'].strip():
                errs.append('%s: name and meaning are required' % k)
            rows.append({'key': r['key'], 'addr': a, 'name': r['name'], 'mask': mask,
                         'rule': LAB_CDR_RULES.get(r['rule'], 0xFF) | rflag, 'restore': rbyte, 'restore_set': bool(rflag)})
    return rows


def read_lab(path, errs):
    """the LAB write table: one register per row (form only; the policy is gate dbgallow's)"""
    rows = []
    with open(path) as fh:
        rd = csv.DictReader(fh, delimiter='\t')
        if rd.fieldnames != LAB_COLS:
            errs.append('%s: columns %r, expected %r' % (os.path.basename(path), rd.fieldnames, LAB_COLS))
            return rows
        keys, addrs = set(), set()
        for r in rd:
            k = 'debug_lab_write_allow.tsv %s' % r['key']
            if r['key'] in keys:
                errs.append('%s: key used twice' % k)
            keys.add(r['key'])
            m = LAB_TARGET.match(r['target'].strip())
            if not m or int(m.group(2), 16) >> 8 != int(m.group(1), 16):
                errs.append('%s: target %r is not one scaler register Pxx:0xPPRR' % (k, r['target']))
                continue
            a = int(m.group(2), 16)
            if a in addrs:
                errs.append('%s: register 0x%04X in two rows' % (k, a))
            addrs.add(a)
            try:
                mask = int(r['mask'], 16)
            except ValueError:
                errs.append('%s: mask %r' % (k, r['mask']))
                continue
            if not 0 < mask <= 0xFF:
                errs.append('%s: mask 0x%02X' % (k, mask))
            if r['mode'] not in LAB_MODES:
                errs.append('%s: mode %r (rmw or w1c)' % (k, r['mode']))
            if r['gate'] not in ('GA', 'TX'):
                errs.append('%s: gate %r (GA or TX)' % (k, r['gate']))
            if not r['reason'].strip():
                errs.append('%s: a reason is required' % k)
            rows.append({'key': r['key'], 'addr': a, 'mask': mask, 'mode': LAB_MODES.get(r['mode'], 0xFF),
                         'gate': GATES.get(r['gate'], 0xFF)})
    return rows


def lab_cdr(w, com, rows):
    """the LAB CDR sweep table of dbg_tables.h (LAB builds only)"""
    w('\n#if SILMA_LAB\n')
    com('LAB CDR sweep write table (spec/chip/rl6492/debug/video/lab_write_cdr.tsv; LAB builds only): register page and lo, mask, '
        'rule, restore. C5 35 lo v (page LAB_CDR_PAGE_PHY) and C5 36 lo v (page LAB_CDR_PAGE_MAC): a row with that '
        'register, v under the mask after a fresh read, the rule passed (rule codes below; LAB_CDR_RESTORE_SET in '
        'the rule byte = the full PHY set rewrites the register, else the disarm writes the mask bits of the restore '
        'byte back). Defined once, in the module that defines SILMA_LAB_CDR_TAB_HERE.')
    defs = [('ENTRY_SIZE', '5u'), ('ENTRIES', '%du' % len(rows)), ('PAGE_PHY', '0x%02Xu' % LAB_CDR_PAGE_PHY),
            ('PAGE_MAC', '0x%02Xu' % LAB_CDR_PAGE_MAC)]
    defs += [('ROW_PAGE', '0u'), ('ROW_LO', '1u'), ('ROW_MASK', '2u'), ('ROW_RULE', '3u'),
             ('ROW_RESTORE', '4u')]   # the row layout below
    defs += [('RULE_' + nm.upper(), '%du' % v) for nm, v in LAB_CDR_RULES.items()]
    defs += [('RULE_CODE_MASK', '0x%02Xu' % (0xFF ^ LAB_CDR_RESTORE_SET)),
             ('RESTORE_SET', '0x%02Xu' % LAB_CDR_RESTORE_SET)]
    width = max(len(nm) for nm, _ in defs) + len('LAB_CDR_')     # clang-format aligns consecutive macros
    for nm, v in defs:
        w('#define %-*s %s\n' % (width, 'LAB_CDR_' + nm, v))
    w('extern const uint8_t CODE lab_cdr_tab[LAB_CDR_ENTRIES * LAB_CDR_ENTRY_SIZE];\n')
    w('#ifdef SILMA_LAB_CDR_TAB_HERE\n')
    com('One row per entry.')
    w('/* clang-format off */\n')
    w('const uint8_t CODE lab_cdr_tab[LAB_CDR_ENTRIES * LAB_CDR_ENTRY_SIZE] = {\n')
    names = {v: k for k, v in LAB_CDR_RULES.items()}
    for r in rows:
        w('\t0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu, /* %s %s %s restore %s */\n' % (
            r['addr'] >> 8, r['addr'] & 0xFF, r['mask'], r['rule'], r['restore'], r['key'], r['name'],
            names.get(r['rule'] & (0xFF ^ LAB_CDR_RESTORE_SET), '?'), 'set' if r['restore_set'] else '0x%02X' % r['restore']))
    w('};\n\n/* clang-format on */\n#endif\n#endif\n')


def allowed_set(rows):
    """address -> (mask, gate) of the allowed set (allow rows minus refuse rows); None if two allow rows give one
    address different value masks"""
    out = {}
    for r in rows:
        if r['kind'] == 'allow':
            for a in range(r['first'], r['last'] + 1):
                if a in out:
                    if out[a][0] != r['mask']:
                        return None
                    out[a] = (r['mask'], out[a][1] & r['gate'])
                else:
                    out[a] = (r['mask'], r['gate'])
    for r in rows:
        if r['kind'] == 'refuse':
            for a in range(r['first'], r['last'] + 1):
                out.pop(a, None)
    return out


def ranges(aset):
    """merged ranges [first, last, mask, gate], ascending"""
    out = []
    for a in sorted(aset):
        m, g = aset[a]
        if out and a == out[-1][1] + 1 and m == out[-1][2] and g == out[-1][3]:
            out[-1][1] = a
        else:
            out.append([a, a, m, g])
    return out


def main():
    args = [x for x in sys.argv[1:] if not x.startswith('--')]
    spec, out = args[0], args[1]
    lab = '--lab' in sys.argv
    dp = '--dp' in sys.argv
    ir = '--ir' in sys.argv
    vga = '--vga' in sys.argv
    errs = []
    if lab and dp:
        errs.append('--lab with --dp: a DP build is never a LAB build (spec/dp/README.md)')
    if ir and (lab or dp):
        errs.append('--ir with --lab or --dp: these images have no infrared decoder (spec/ir/README.md)')
    if vga and (lab or dp):
        errs.append('--vga with --lab or --dp: no such image has the analog input (spec/vga/README.md)')
    peek_rows = read_rows(os.path.join(spec, 'debug_peek_allow.tsv'), False, errs) + \
        read_rows(os.path.join(spec, 'edp', 'debug_peek_allow_panel.tsv'), False, errs, gated=True)
    if dp:
        p_dp = os.path.join(spec, 'dp', 'debug_peek_allow_dp.tsv')
        if not os.path.exists(p_dp):
            errs.append('--dp: %s is missing' % p_dp)
        peek_rows += read_rows(p_dp, False, errs, gated=True)
    if ir:
        peek_rows += read_rows(os.path.join(spec, 'ir', 'debug_peek_allow_ir.tsv'), False, errs, gated=True)
    poke_rows = read_rows(os.path.join(spec, 'debug_poke_allow.tsv'), True, errs) + \
        read_rows(os.path.join(spec, 'edp', 'debug_poke_allow_panel.tsv'), True, errs, gated=True)
    vga_rows = []
    if vga:
        peek_rows += read_rows(os.path.join(spec, 'vga', 'debug_peek_allow_vga.tsv'), False, errs, gated=True)
        vga_rows = read_rows(os.path.join(spec, 'vga', 'debug_poke_allow_vga.tsv'), True, errs, gated=True)
        if not vga_rows or any(r['kind'] != 'allow' for r in vga_rows):
            errs.append('--vga: %s: its rows, allow rows only' % os.path.join(spec, 'vga', 'debug_poke_allow_vga.tsv'))
    lab_rows, cdr_rows = [], []
    if lab:
        p_lab = os.path.join(spec, 'edp', 'debug_poke_allow_lab.tsv')
        if not os.path.exists(p_lab):
            errs.append('--lab: %s is missing' % p_lab)
        poke_rows += read_rows(p_lab, True, errs, gated=True)
        lab_rows = read_lab(os.path.join(spec, 'edp', 'debug_lab_write_allow.tsv'), errs)
        if len(lab_rows) > 255:
            errs.append('debug_lab_write_allow.tsv: more than 255 rows')
        cdr_rows = read_lab_cdr(os.path.join(spec, 'video', 'lab_write_cdr.tsv'), errs)
        if len(cdr_rows) > 255:
            errs.append('lab_write_cdr.tsv: more than 255 rows')
    # TC belongs to the DP peek file alone: no panel or LAB row, no poke row may carry it
    for rows, nm in ((peek_rows, 'peek'), (poke_rows, 'poke')):
        for r in rows:
            if r['gate'] != 0xFF and r['gate'] & GATES['TC'] and (nm == 'poke' or
                                                                 r['file'] != 'debug_peek_allow_dp.tsv'):
                errs.append('%s %s: gate TC only on peek rows of spec/chip/rl6492/debug/dp/debug_peek_allow_dp.tsv' % (
                    r['file'], r['key']))
    for rows, nm in ((peek_rows, 'peek'), (poke_rows + vga_rows, 'poke')):
        files = {}
        for r in rows:
            if files.setdefault(r['key'], r['file']) != r['file']:
                errs.append('%s allowlists: key %s used in two files' % (nm, r['key']))
    peek = allowed_set(peek_rows)
    poke = allowed_set(poke_rows)
    if poke is None:
        errs.append('debug_poke_allow.tsv: overlapping allow rows with different value masks')
    elif vga:                       # behind the refuse rows of the other files: this image has the driver of these registers
        opened = allowed_set(vga_rows)
        if opened is None or set(opened) & set(poke):
            errs.append('debug_poke_allow_vga.tsv: a register in two rows')
        else:
            poke.update(opened)
            poke_rows += vga_rows
    if errs:
        for e in errs:
            print('gen_debug_tables: ' + e, file=sys.stderr)
        sys.exit(1)
    pk = ranges(peek)
    po = ranges(poke)
    if len(pk) > 255 or len(po) > 255:
        sys.exit('gen_debug_tables: more than 255 table entries')
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'dbg_tables.json'), 'w') as fh:
        json.dump({'peek': [[f, l, g] for f, l, _, g in pk], 'poke': [[f, l, m, g] for f, l, m, g in po],
                   'gates': GATES, 'peek_rows': peek_rows, 'poke_rows': poke_rows, 'lab_build': lab, 'dp_build': dp,
                   'lab': [[r['addr'], r['mask'], r['mode'], r['gate']] for r in lab_rows], 'lab_rows': lab_rows,
                   'lab_modes': LAB_MODES,
                   'lab_cdr': [[r['addr'], r['mask'], r['rule'], r['restore']] for r in cdr_rows],
                   'lab_cdr_rows': cdr_rows, 'lab_cdr_rules': LAB_CDR_RULES,
                   'lab_cdr_restore_set': LAB_CDR_RESTORE_SET}, fh, indent=1)
    with open(os.path.join(out, 'dbg_tables.h'), 'w') as fh:
        w = fh.write

        def com(text, ind=''):
            """a comment in the kernel form, wrapped at 100 columns (the style gate checks generated headers)"""
            one = '%s/* %s */\n' % (ind, text)
            if len(one) - 1 + 7 * ind.count('\t') <= 100:
                w(one)
                return
            w(ind + '/*\n')
            cur = ind + ' *'
            for word in text.split():
                if len(cur) + 1 + len(word) + 7 * ind.count('\t') > 100:
                    w(cur + '\n')
                    cur = ind + ' *'
                cur += ' ' + word
            w(cur + '\n' + ind + ' */\n')

        w('/* SPDX-License-Identifier: GPL-2.0-or-later */\n')
        com('Generated by tools/gen_debug_tables.py from spec/chip/rl6492/debug/debug_peek_allow.tsv, spec/chip/rl6492/debug/debug_poke_allow.tsv and '
            'spec/chip/rl6492/debug/edp/debug_peek_allow_panel.tsv, spec/chip/rl6492/debug/edp/debug_poke_allow_panel.tsv%s.' % (
                ', spec/chip/rl6492/debug/dp/debug_peek_allow_dp.tsv' if dp else ''))
        w('#ifndef SILMA_GEN_DBG_TABLES_H\n#define SILMA_GEN_DBG_TABLES_H\n\n')
        com('the peek and poke tables belong to the INT1 handler only (the LAB table modules and the LAB table '
            'readers, SILMA_LAB_TAB_USER, skip them)')
        w('#if !defined(SILMA_LAB_TAB_HERE) && !defined(SILMA_LAB_CDR_TAB_HERE) && !defined(SILMA_LAB_TAB_USER)\n')
        gname = lambda g: '+'.join(n for n, b in sorted(GATES.items(), key=lambda x: x[1]) if b and g & b) or '-'
        com('peek and burst: the whole range a..e must lie inside one entry whose gate bits are all set (GA 0x01, '
            'TX 0x02, DCLK 0x04%s); first (hi, lo), last (hi, lo), gate' % (', TC 0x08' if dp else ''))
        w('#define PEEK_ENTRY_SIZE 5u\n#define PEEK_ENTRIES    %du\n' % len(pk))
        com('entry byte offsets (the INT1 handler\'s check, kernel/int1_peek.h)')
        w('#define PEEK_FIRST_HI 0u\n#define PEEK_FIRST_LO 1u\n#define PEEK_LAST_HI  2u\n'
          '#define PEEK_LAST_LO  3u\n#define PEEK_GATES    4u\n')
        com('One row per entry.')
        w('/* clang-format off */\n')
        w('static const uint8_t CODE peek_tab[PEEK_ENTRIES * PEEK_ENTRY_SIZE] = {\n')
        for f, l, _, g in pk:
            w('\t0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu,   /* %04X-%04X %s */\n' % (
                f >> 8, f & 0xFF, l >> 8, l & 0xFF, g, f, l, gname(g)))
        w('};\n\n/* clang-format on */\n#if SILMA_DEBUG\n')
        com('poke: a inside an entry whose gate bits are all set and no bit of v outside its mask; first (hi, lo), '
            'last (hi, lo), mask, gate')
        w('#define POKE_ENTRY_SIZE 6u\n#define POKE_ENTRIES    %du\n' % max(len(po), 1))
        com('One row per entry.')
        w('/* clang-format off */\n')
        w('static const uint8_t CODE poke_tab[POKE_ENTRIES * POKE_ENTRY_SIZE] = {\n')
        for f, l, m, g in po:
            w('\t0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu,   /* %04X-%04X mask %02X %s */\n' % (
                f >> 8, f & 0xFF, l >> 8, l & 0xFF, m, g, f, l, m, gname(g)))
        if not po:   # C has no empty table: an entry that holds no address (first above last)
            w('\t0xFFu, 0xFFu, 0x00u, 0x00u, 0x00u, 0x00u,   /* no poke allowed */\n')
        w('};\n\n/* clang-format on */\n#endif\n#endif\n')
        if lab:
            w('\n#if SILMA_LAB\n')
            com('LAB write table (spec/chip/rl6492/debug/edp/debug_lab_write_allow.tsv; LAB builds only): address (hi, lo), mask, mode, '
                'gate. C5 23 lo hi v: a row with that address, no bit of v outside the mask, the gate bits in force. '
                'The table is defined once, in the module that defines SILMA_LAB_TAB_HERE (svc/svc_lab.c).')
            w('#define LAB_ENTRY_SIZE 5u\n#define LAB_ENTRIES    %du\n' % len(lab_rows))
            w('#define LAB_MODE_RMW   0u\n#define LAB_MODE_W1C   1u\n')
            w('extern const uint8_t CODE lab_tab[LAB_ENTRIES * LAB_ENTRY_SIZE];\n')
            w('#ifdef SILMA_LAB_TAB_HERE\n')
            com('One row per entry.')
            w('/* clang-format off */\n')
            w('const uint8_t CODE lab_tab[LAB_ENTRIES * LAB_ENTRY_SIZE] = {\n')
            for r in lab_rows:
                w('\t0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu,   /* %s %04X mask %02X %s %s */\n' % (
                    r['addr'] >> 8, r['addr'] & 0xFF, r['mask'], r['mode'], r['gate'], r['key'], r['addr'], r['mask'],
                    'w1c' if r['mode'] else 'rmw', gname(r['gate'])))
            w('};\n\n/* clang-format on */\n#endif\n#endif\n')
            lab_cdr(w, com, cdr_rows)
        w('\n#endif\n')
    print('gen_debug_tables: %d peek entries, %d poke entries%s' % (
        len(pk), len(po), ', %d LAB rows, %d LAB CDR rows' % (len(lab_rows), len(cdr_rows)) if lab else ''))


if __name__ == '__main__':
    main()
