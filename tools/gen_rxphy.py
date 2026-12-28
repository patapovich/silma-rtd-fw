#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_rxphy.py - the band rows of the receiver PHY lock as a chip table (INTERFACES L8).

Reads spec/chip/<chip>/band_rows.tsv (one row per writable field of a band-row register: struct member, read-back flag,
one value per band column: value name, number, =Bn copy or @name derived), band_cols.tsv (band row index, band
edges and per-band constants of every band column) and band_derive.tsv (formulas of the rate values from the band
edges, checked against the values of its expect column), takes the field rows of
spec/chip/<chip>/regs.tsv, and writes chip/rl6492/rxphy_bands.h and .c:

  struct rxphy_band       one member per band-dependent register (column member), table rxphy_bands[]
  struct rxphy_check      every band-independent register (empty member): low byte, read-back mask, value,
                          table rxphy_row_check[] (read back after the lock)

Every value is composed of named field values (<FIELD>_<NAME> of fields.h) or reg_fval(FIELD, <name>) (hal/reg.h:
compile-time range and access check); a mask is the union of its fields' _MASK names. No number of the table is
bare: a derived value is the formula macro of band_derive.tsv over named per-band inputs (RXPHY_CMU_N(RXPHY_B1_CMU_M)
via RXPHY_B1_CMU_N, STATIC_ASSERT against the value computed here, RXPHY_B1_CMU_N_GEN), a plain number of
band_rows.tsv is the header constant <FIELD>_AT_<band> (a copied band reuses the name). A register without field
rows stays a whole byte and says so. Every row carries its spec key. The output goes through the pinned clang-format when
it is on the PATH (version of toolchain.lock); --check compares the committed files with a fresh generation,
whitespace and macro line continuations ignored, so the check does not need the formatter (the style gate checks
the layout).
"""
import argparse
import ast
import csv
import math
import os
import re
import subprocess
import sys
import textwrap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import target  # noqa: E402
CHIP = target.load(ROOT).chip
GUARD = 'SILMA_CHIP_%s_' % CHIP.upper()
PINNED_CF = '19.1.7'
HDR = '// SPDX-License-Identifier: GPL-2.0-or-later\n/* Copyright (C) 2026 The Silma authors */\n'
HDR_H = '/* SPDX-License-Identifier: GPL-2.0-or-later */\n/* Copyright (C) 2026 The Silma authors */\n'


def die(msg):
    sys.exit('gen_rxphy: ' + msg)


def rows(path):
    with open(path, newline='') as f:
        lines = [ln for ln in f if ln.strip() and not ln.startswith('#')]
    return list(csv.DictReader(lines, delimiter='\t'))


def load_fields(regs_tsv):
    """register key -> dict(name, addr, fields={field key: (macro, hi, lo, access, {value: name})})"""
    regs = {}
    for r in rows(regs_tsv):
        if r['page'] != '1D' or not r['addr'].startswith('0x'):
            continue
        k = r['key']
        rk = '.'.join(k.split('.')[:2])
        e = regs.setdefault(rk, dict(name='', addr=int(r['addr'], 16), fields={}))
        if k.count('.') == 1:
            e['name'] = r['name']
        elif r['field']:
            hi, lo = (int(x) for x in r['bits'].split(':'))
            macro = '%s_%s' % (r['name'], re.sub(r'[^A-Za-z0-9]+', '_', k.split('.', 2)[2]).upper())
            names = {}
            for kv in filter(None, r['values'].split(';')):
                n, v = kv.split('=')
                names[n.strip()] = int(v, 0)
            e['fields'][k] = (macro, hi, lo, r['access'], names)
    return regs


SAFE_NODES = (ast.Expression, ast.BinOp, ast.UnaryOp, ast.IfExp, ast.Compare, ast.Name, ast.Load, ast.Constant,
              ast.Call, ast.Add, ast.Sub, ast.Mult, ast.Div, ast.FloorDiv, ast.Pow, ast.BitAnd, ast.RShift,
              ast.GtE, ast.Lt, ast.USub)


# plain band values as named constants of the header (name -> (value, comment)) and the derived values that land
# on a named field value (field, per-band name, named value): filled by cell(), emitted by gen_h() / gen_c()
CONSTS = {}
NAMECHK = []
CONSTRULES = set()    # band_derive.tsv names without inputs: one constant for all bands, named in the macros
COPS = {ast.Add: '+', ast.Sub: '-', ast.Mult: '*', ast.FloorDiv: '/', ast.BitAnd: '&', ast.RShift: '>>'}
CMPS = {ast.GtE: '>=', ast.Lt: '<'}
ANA_IDX = 0
ANA_COL = 'B4A'       # constant names of the analog-path values: the first row of path ANALOG
CHECK_COL = 2         # the check rows take their values from band column B3
LOG2_MAX = 7          # RXPHY_LOG2I covers 2^0 .. 2^7 (8-bit dividers)


def cexpr(n, name):
    """C text of a band_derive.tsv formula: unsigned long integer arithmetic, names as macro parameters"""
    if isinstance(n, ast.Expression):
        return cexpr(n.body, name)
    if isinstance(n, ast.Constant) and isinstance(n.value, int):
        v = n.value
        return ('0x%Xul' % v) if v > 15 and not v & (v + 1) else '%dul' % v
    if isinstance(n, ast.Name):
        return ('RXPHY_%s' % n.id.upper()) if n.id in CONSTRULES else '(%s)' % n.id
    if isinstance(n, ast.BinOp) and isinstance(n.op, ast.Pow):
        if not (isinstance(n.left, ast.Constant) and n.left.value == 2):
            die('band_derive.tsv %s: only 2 ** n is a power the C macro can write' % name)
        return '(1ul << %s)' % cexpr(n.right, name)
    if isinstance(n, ast.BinOp) and type(n.op) in COPS:
        return '(%s %s %s)' % (cexpr(n.left, name), COPS[type(n.op)], cexpr(n.right, name))
    if isinstance(n, ast.IfExp):
        return '(%s ? %s : %s)' % (cexpr(n.test, name), cexpr(n.body, name), cexpr(n.orelse, name))
    if isinstance(n, ast.Compare) and len(n.ops) == 1 and type(n.ops[0]) in CMPS:
        return '(%s %s %s)' % (cexpr(n.left, name), CMPS[type(n.ops[0])], cexpr(n.comparators[0], name))
    if isinstance(n, ast.Call) and getattr(n.func, 'id', '') == 'log2i' and len(n.args) == 1:
        return 'RXPHY_LOG2I(%s)' % cexpr(n.args[0], name)
    die('band_derive.tsv %s: %s has no C form (integer + - * // & >> 2** if-else log2i only)' % (name, ast.dump(n)))


def params(tree):
    """the names a formula reads, in the order of the text"""
    out = []
    for n in sorted((n for n in ast.walk(tree) if isinstance(n, ast.Name)), key=lambda n: n.col_offset):
        if n.id not in out and n.id not in CONSTRULES and n.id != 'log2i':
            out.append(n.id)
    return out


def bref(col, name, info):
    """C name of a formula input or derived value in band column col (a constant rule has one name for all bands)"""
    if name in info and not info[name]['params']:
        return 'RXPHY_%s' % name.upper()
    return 'RXPHY_%s_%s' % (col, name.upper())


def log2i(v):
    if v < 1 or v & (v - 1):
        die('log2i(%s): not a power of two' % v)
    return v.bit_length() - 1


def derive(spec, cols):
    """band_derive.tsv evaluated per band column: {col: {name: value}}, {name: (field, expr)}"""
    rules = rows(os.path.join(spec, 'chip', target.load(ROOT).chip, 'band_derive.tsv'))
    out, info = {}, {}
    for c in cols:
        # a row derives its rate values from the edges of its CMU rate band (band_cols.tsv rate_*), not its interval
        env = dict(f_lo_khz=int(round(float(c['rate_lo_mhz']) * 1000)),
                   f_hi_khz=int(round(float(c['rate_hi_mhz']) * 1000)),
                   fld_ref_count=int(c['fld_ref_count']))
        for r in rules:
            tree = ast.parse(r['expr'], mode='eval')
            for n in ast.walk(tree):
                if not isinstance(n, SAFE_NODES):
                    die('band_derive.tsv %s: %s not allowed' % (r['name'], type(n).__name__))
            v = eval(compile(tree, r['name'], 'eval'), {'__builtins__': {}, 'floor': math.floor, 'log2i': log2i},
                     env)
            v = int(v) if float(v).is_integer() else v
            env[r['name']] = v
            exp = dict(kv.split('=') for kv in filter(None, r['expect'].replace('-', '').split(';')))
            rb = c['rate_band']
            if rb in exp and int(exp[rb], 0) != v:
                die('band_derive.tsv %s: %s (rate band %s) gives %s, expected %s' % (r['name'], c['col'], rb, v, exp[rb]))
            info[r['name']] = dict(field=r['field'], expr=r['expr'], params=params(tree),
                                   c=cexpr(tree, r['name']))
            if not info[r['name']]['params']:
                CONSTRULES.add(r['name'])
        out[c['col']] = env
    return out, info


def cell(raw, fkey, f, col, cols_by, der, regrow):
    """(value, C expression) of one band_rows.tsv cell"""
    names = f[4] if f else {}
    if raw.startswith('=') and raw[1:] in cols_by:
        return cell(regrow[raw[1:]], fkey, f, raw[1:], cols_by, der, regrow)
    if raw.startswith('@'):
        v = der[col].get(raw[1:])
        if not isinstance(v, int):
            die('%s %s: no integer derived value %s' % (fkey, col, raw))
        dname = 'RXPHY_%s_%s' % (col, raw[1:].upper())
    elif raw in names:
        v = names[raw]
    elif re.fullmatch(r'0x[0-9A-Fa-f]+|[0-9]+', raw):
        v = int(raw, 0)
    else:
        die('%s %s: %r is neither a value name of regs.tsv, a number, =Bn nor @name' % (fkey, col, raw))
    if not f:
        return v, '0x%02Xu' % v
    if v > (1 << (f[1] - f[2] + 1)) - 1:
        die('%s %s: value %d does not fit the field' % (fkey, col, v))
    rev = {n_v: n for n, n_v in names.items()}
    # rule 4: a field with named values takes a name for every value (0 and 1 too); a multi-bit _sel / _en field
    # needs value names before it may carry a value
    if v not in rev and (names or (f[1] > f[2] and fkey.split('.')[-1].endswith(('_sel', '_en')))):
        die('%s: value %d of an enum-like field has no value name in regs.tsv' % (fkey, v))
    if v in rev:
        x = '%s_%s' % (f[0], rev[v])
        if raw.startswith('@'):
            NAMECHK.append((f[0], dname, x))
    elif raw.startswith('@'):
        x = 'reg_fval(%s, %s)' % (f[0], dname)
    else:
        # every plain number, 0 and 1 too, is a header constant (ratchet rawreg: no literal in a register call of
        # the table)
        x = '%s_AT_%s' % (f[0], col)
        CONSTS[x] = (v, '%s in %s' % (fkey, col))
        x = 'reg_fval(%s, %s)' % (f[0], x)
    return v, x


def build(spec):
    regs = load_fields(os.path.join(spec, 'chip', CHIP, 'regs.tsv'))
    cols = rows(os.path.join(spec, 'chip', target.load(ROOT).chip, 'band_cols.tsv'))
    cols.sort(key=lambda c: int(c['band_row']))
    if [int(c['band_row']) for c in cols] != list(range(len(cols))):
        die('band_cols.tsv: band rows must be 0..n-1')
    cols_by = {c['col']: c for c in cols}
    der, info = derive(spec, cols)
    ents = {}
    for r in rows(os.path.join(spec, 'chip', target.load(ROOT).chip, 'band_rows.tsv')):
        fkey = r['field']
        rk = '.'.join(fkey.split('.')[:2])
        if rk not in regs or not regs[rk]['name']:
            die('%s: no register row in regs.tsv' % fkey)
        reg = regs[rk]
        f = reg['fields'].get(fkey)
        if fkey != rk and (not f or f[3] not in ('RW', 'WO', 'RW4')):
            die('%s: not a writable field of regs.tsv' % fkey)
        if fkey == rk:
            # an address comes from the register model only: a whole byte is a field row too
            die('%s: list a field of the register (add a field row to regs.tsv if it has none)' % rk)
        e = ents.setdefault(rk, dict(addr=reg['addr'], name=reg['name'], key=rk, fn='', member=r['member'],
                                     parts=[], mask=[], seen=0))
        if r['function']:
            e['fn'] = r['function']
        if r['member'] != e['member']:
            die('%s: member differs between the field rows of one register' % fkey)
        vals = [cell(r[c['col']], fkey, f, c['col'], cols_by, der, r) for c in cols]
        ana = r['analog']
        if ana and r['member']:
            die('%s: an analog-path value on a band-dependent register (member %s)' % (fkey, r['member']))
        if ana == 'code':
            e.setdefault('code', []).append(f[0] + '_MASK')
            vals_a = None
        elif ana:
            vals_a = cell(ana, fkey, f, ANA_COL, cols_by, der, r)
        else:
            vals_a = vals[CHECK_COL]
        if ana:
            e['analog'] = True
        if not e['member'] and len({v[0] for v in vals}) != 1:
            die('%s: values differ between bands but the register has no member' % fkey)
        if f:
            m = ((1 << (f[1] - f[2] + 1)) - 1) << f[2]
            if e['seen'] & m:
                die('%s: field listed twice' % fkey)
            e['seen'] |= m
            if r['readback'] == 'yes':
                e['mask'].append(f[0] + '_MASK')
        e['parts'].append((fkey.split('.')[-1], vals))
        e.setdefault('aparts', []).append((fkey.split('.')[-1], vals_a, f[0] + '_MASK' if r['readback'] == 'yes' else ''))
    hi_on = [v for e in ents.values() for p in e['parts'] if e['key'] == 'P1D.35' and p[0] == 'cdr_div_hi'
             for v in p[1]]
    if any(der[c['col']].get('fld_cdr_div_hi') != hv[0] for c, hv in zip(cols, hi_on)):
        die('fld_cdr_div_hi of band_derive.tsv differs from P1D.35.cdr_div_hi of band_rows.tsv')
    paths = [c['path'] for c in cols]
    if set(paths) - {'CMU', 'ANALOG'} or paths != sorted(paths, key=lambda p: p == 'ANALOG'):
        die('band_cols.tsv path: CMU rows first, then ANALOG rows (%s)' % paths)
    band = [e for e in ents.values() if e['member']]
    check = [e for e in ents.values() if not e['member']]
    used = ' '.join(p[1][i][1] for e in band for p in e['parts'] for i in range(len(cols))) + ' ' + \
        ' '.join(p[1][CHECK_COL][1] for e in check for p in e['parts']) + ' ' + \
        ' '.join(analog_expr(e) for e in check if e.get('analog'))
    for n in [n for n in CONSTS if not re.search(r'\b%s\b' % n, used)]:
        del CONSTS[n]               # a check row reads one band column only
    return cols, band, check, (info, der)


def cmt(text, tabs):
    """a comment that fits 100 columns at the given tab depth: one line, or the block form of the style"""
    width = 100 - 8 * tabs
    pre = '\t' * tabs
    if len(text) + 6 <= width:
        return '%s/* %s */\n' % (pre, text)
    lines = textwrap.wrap(text, width - 3, break_on_hyphens=False)
    return '%s/*\n%s */\n' % (pre, ''.join('%s * %s\n' % (pre, ln) for ln in lines))


def reg_ref(e):
    return '%s_REG' % e['name']


def analog_expr(e):
    """whole byte on the analog-CDR path: the analog field values, the CMU value elsewhere; code fields left out"""
    return ' | '.join(p[1][1] for p in e['aparts'] if p[1] is not None)


def analog_mask(e):
    return ' | '.join(p[2] for p in e['aparts'] if p[2] and p[1] is not None)


def gen_rows(cols):
    """rxphy_rows.h: row count, lower edges and path split of the rate table, for chip_cfg.h (no includes)"""
    lo = ', '.join('%du' % int(round(float(c['f_lo_mhz']) * 10)) for c in cols)
    first = next((i for i, c in enumerate(cols) if c['path'] == 'ANALOG'), len(cols))
    edges = ', '.join('%s %s' % (c['col'], c['f_lo_mhz']) for c in cols)
    return ''.join([HDR_H, '/*\n * Generated by tools/gen_rxphy.py from band_cols.tsv; do not edit. Rows of the\n'
                    ' * receiver PHY rate table (edge intervals, lowest first).\n */\n',
                    '#ifndef %sRXPHY_ROWS_H\n#define %sRXPHY_ROWS_H\n\n' % (GUARD, GUARD),
                    '#define RXPHY_ROWS %du\n' % len(cols),
                    cmt('lower edge of every row in 100 kHz (MHz: %s)' % edges, 0),
                    '#define RXPHY_ROW_LO_100KHZ { %s }\n' % lo,
                    '/* first row on the analog-CDR path (band_cols.tsv path); rows below it use the CMU path */\n',
                    '#define RXPHY_ROW_ANALOG_FIRST %du\n\n' % first,
                    '#endif /* %sRXPHY_ROWS_H */\n' % GUARD])


def value_expr(e, i):
    return ' | '.join(p[1][i][1] for p in e['parts'])


def gen_formulas(cols, info, der):
    """header part: band inputs, formula macros, per-band derived names, generator values, plain band values"""
    o = [cmt('exact log2 of a power of two up to 2^%d (band_derive.tsv log2i); any other value gives 0xFF, which '
             'the STATIC_ASSERTs of rxphy_bands.c reject' % LOG2_MAX, 0),
         '#define RXPHY_LOG2I(v) (%s0xFFul%s)\n\n' % (''.join('(v) == %dul ? %dul : ' % (1 << k, k)
                                                          for k in range(LOG2_MAX + 1)), '')]
    inputs = ('f_lo_khz', 'f_hi_khz', 'fld_ref_count')
    for c in cols:
        o.append(cmt('%s inputs (band_cols.tsv): band edges %s-%s MHz in kHz (MHz x 1000) and the FLD reference '
                     'count; %s' % (c['col'], c['f_lo_mhz'], c['f_hi_mhz'], c['note']), 0))
        for n in inputs:
            o.append('#define %s %dul\n' % (bref(c['col'], n, info), der[c['col']][n]))
        o.append('\n')
    o.append(cmt('band formulas (band_derive.tsv): one macro per name, inputs as parameters; the comment '
                 'gives the formula in words', 0))
    for name, r in info.items():
        tgt = '' if r['field'] == '-' else ' -> %s' % r['field']
        o.append(cmt('%s = %s%s' % (name, r['expr'], tgt), 0))
        if r['params']:
            o.append('#define RXPHY_%s(%s) %s\n' % (name.upper(), ', '.join(r['params']), r['c']))
        else:
            o.append('#define RXPHY_%s %s\n' % (name.upper(), r['c']))
    for c in cols:
        o.append('\n' + cmt('%s derived values: the formulas over the %s inputs' % (c['col'], c['col']), 0))
        for name, r in info.items():
            if r['params']:
                d = '#define %s RXPHY_%s(%s)' % (bref(c['col'], name, info), name.upper(),
                                                ', '.join(bref(c['col'], p, info) for p in r['params']))
                head, val = d.split(' RXPHY_%s(' % name.upper())     # wrap a long one after its name
                o.append((d if len(d) <= 84 else '%s \\\n\tRXPHY_%s(%s' % (head, name.upper(), val)) + '\n')
    o.append('\n' + cmt('values the generator computed per band (checked against the expect column of '
                         'band_derive.tsv where it has one); rxphy_bands.c asserts each formula against them', 0))
    for c in cols:
        for name, r in info.items():
            if r['params']:
                o.append('#define %s_GEN 0x%02Xu\n' % (bref(c['col'], name, info), der[c['col']][name]))
    o.append('\n' + cmt('plain band values (band_rows.tsv numbers): <FIELD>_AT_<band> = the field value in that '
                         'band; a band that copies it (=B3) uses the same name. Unit of the time fields: not known '
                         'yet (codes as written)', 0))
    for n, (v, why) in CONSTS.items():
        o.append(cmt(why, 0) + '#define %s %s\n' % (n, ('0x%02Xu' % v) if v > 9 else '%du' % v))
    return ''.join(o) + '\n'


def gen_h(cols, band, check, info_der):
    o = [HDR_H, '/*\n * Generated by tools/gen_rxphy.py from band_rows.tsv, band_cols.tsv, band_derive.tsv\n'
         ' * and spec/chip/' + CHIP + '/regs.tsv; do not edit. Band rows of the receiver PHY lock (chip table,\n'
         ' * INTERFACES L8): the rate bytes of every band row and the band-independent bytes that are\n'
         ' * read back after the lock (seq/rx_phy_lock.tsv).\n */\n',
         '#ifndef %sRXPHY_BANDS_H\n#define %sRXPHY_BANDS_H\n\n' % (GUARD, GUARD),
         '#include "port/compiler.h"\n#include "chip/%s/fields.h"\n#include "chip/%s/rxphy_rows.h"\n'
         '#include "hal/reg.h"\n\n' % (CHIP, CHIP),
         '#define RXPHY_BAND_ROWS  RXPHY_ROWS /* band rows 0..%d of lib/tmds_rate */\n' % (len(cols) - 1),
         '#define RXPHY_CHECK_ROWS %du\n' % len(check),
         '/* bytes the analog-CDR path changes on top of the row (rows from RXPHY_ROW_ANALOG_FIRST) */\n',
         '#define RXPHY_ANALOG_ROWS %du\n' % sum(1 for e in check if e.get('analog')),
         '/* page of every band-row register */\n#define RXPHY_PAGE (%s & 0xFF00u)\n\n' % reg_ref(band[0])]
    o.append(gen_formulas(cols, *info_der))
    o.append('/* read-back masks of the band-dependent bytes (band_rows.tsv readback) */\n')
    for e in band:
        o.append('#define RXPHY_BAND_%s_RW (%s)\n' % (e['member'].upper(), ' | '.join(e['mask'])))
    o.append('\n/* band-dependent bytes of one band row */\nstruct rxphy_band {\n')
    for e in band:
        o.append(cmt(e['fn'], 1) + '\tuint8_t %s; /* %s %s */\n' % (e['member'], e['key'], e['name']))
    o.append('};\n\n/* one band-independent byte, read back under its rw mask */\nstruct rxphy_check {\n'
             '\tuint8_t reg; /* low byte of a register of page RXPHY_PAGE */\n\tuint8_t rw_mask;\n'
             '\tuint8_t value;\n};\n\n')
    o.append('extern const struct rxphy_band CODE rxphy_bands[RXPHY_BAND_ROWS];\n'
             'extern const struct rxphy_check CODE rxphy_row_check[RXPHY_CHECK_ROWS];\n'
             'extern const struct rxphy_check CODE rxphy_analog[RXPHY_ANALOG_ROWS];\n\n'
             '#endif /* %sRXPHY_BANDS_H */\n' % GUARD)
    return ''.join(o)


def gen_c(cols, band, check, info_der):
    info, der = info_der
    o = [HDR, '/*\n * Generated by tools/gen_rxphy.py from band_rows.tsv, band_cols.tsv, band_derive.tsv\n'
         ' * and spec/chip/rl6492/regs.tsv; do not edit. Every value is a named register field value or\n'
         ' * reg_fval(FIELD, n); each row gives its spec key.\n *\n * Derived values (spec/chip/rl6492/band_derive.tsv):\n']
    for name, r in info.items():
        o.append(' *   %s = %s%s\n' % (name, r['expr'], '' if r['field'] == '-' else ' -> ' + r['field']))
    o.append(' */\n\n#include "chip/%s/rxphy_bands.h"\n\n' % CHIP +
             'const struct rxphy_band CODE rxphy_bands[RXPHY_BAND_ROWS] = {\n')
    for i, c in enumerate(cols):
        o.append(cmt('%s, band row %s, %s-%s MHz' % (c['col'], c['band_row'], c['f_lo_mhz'], c['f_hi_mhz']), 1) +
                 '\t{\n')
        for e in band:
            o.append(cmt('%s %s' % (e['member'], e['key']), 2) +
                     '\t\t%s,\n' % value_expr(e, i))
        o.append('\t},\n')
    o.append('};\n\nconst struct rxphy_check CODE rxphy_row_check[RXPHY_CHECK_ROWS] = {\n')
    for e in check:
        o.append(cmt('%s %s: %s' % (e['key'], e['name'], e['fn']), 1) +
                 '\t{\n\t\t(uint8_t)%s,\n\t\t%s,\n\t\t%s,\n\t},\n' % (reg_ref(e), ' | '.join(e['mask']),
                                                                      value_expr(e, CHECK_COL)))
    o.append('};\n\n' + cmt('analog-CDR path (band_rows.tsv column analog): written over the row and read back under '
                             'the mask; the VCO band (P1D.33.band) is the lock step\'s fine-tune result, not a table '
                             'value.', 0) +
             'const struct rxphy_check CODE rxphy_analog[RXPHY_ANALOG_ROWS] = {\n')
    for e in check:
        if not e.get('analog'):
            continue
        o.append(cmt('%s %s: %s' % (e['key'], e['name'], e['fn']), 1) +
                 '\t{\n\t\t(uint8_t)%s,\n\t\t%s,\n\t\t%s,\n\t},\n' % (reg_ref(e), analog_mask(e), analog_expr(e)))
    o.append('};\n\n/* each formula macro of rxphy_bands.h gives the value the generator computed (band_derive.tsv) */\n')
    for c in cols:
        for name, r in info.items():
            if r['params']:
                o.append('STATIC_ASSERT(%s == %s_GEN, "rxphy formula %s, band %s");\n' % (
                    bref(c['col'], name, info), bref(c['col'], name, info), name, c['col']))
    o.append('/* a derived value that lands on a named field value is that value */\n')
    for f, dname, named in NAMECHK:
        o.append('STATIC_ASSERT(reg_fval(%s, %s) == %s, "rxphy named %s");\n' % (f, dname, named, dname.lower()))
    return ''.join(o).replace('spec/chip/rl6492/', 'spec/chip/%s/' % CHIP)


def pinned_format(paths):
    try:
        v = subprocess.run(['clang-format', '--version'], capture_output=True, text=True).stdout
    except OSError:
        return False
    if PINNED_CF not in v:
        return False
    subprocess.run(['clang-format', '-i', '--style=file:' + os.path.join(ROOT, '.clang-format')] + paths,
                   check=True)
    return True


def squash(t):
    """text without the formatter's freedom: whitespace and macro line continuations"""
    return re.sub(r'\s+', '', t.replace('\\\n', ''))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--spec', default=os.path.join(ROOT, 'spec'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'chip', CHIP))
    ap.add_argument('--check', action='store_true', help='fail if the committed files are stale')
    a = ap.parse_args()
    cols, band, check, info = build(a.spec)
    global ANA_IDX
    ANA_IDX = [c['col'] for c in cols].index(ANA_COL)
    files = {'rxphy_rows.h': gen_rows(cols), 'rxphy_bands.h': gen_h(cols, band, check, info), 'rxphy_bands.c': gen_c(cols, band, check, info)}
    if a.check:
        bad = []
        for n, t in files.items():
            p = os.path.join(a.out, n)
            if not os.path.exists(p) or squash(open(p).read()) != squash(t):
                bad.append(n)
        if bad:
            die('stale: %s (run: make rxphy)' % ', '.join(bad))
        print('gen_rxphy: %d band rows x %d bytes, %d check rows: fresh' % (len(cols), len(band), len(check)))
        return
    paths = []
    for n, t in files.items():
        p = os.path.join(a.out, n)
        with open(p, 'w') as f:
            f.write(t)
        paths.append(p)
    print('gen_rxphy: wrote %s (%s)' % (', '.join(files),
                                        'pinned clang-format' if pinned_format(paths) else 'NOT formatted'))


if __name__ == '__main__':
    main()
