#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_colour_matrices.py [--check] [--show]

The computed preset matrices of the 3x3 colour matrix stage (design:colour "Preset matrices") from
spec/colour/matrices.tsv (and the matrix format of spec/colour/pipe.tsv) into ip/colour/colour_matrices.c and .h and
tests/host/colour_matrix_vectors.h; and the channel gains of the colour presets into ip/colour/colour_presets.h.

Every matrix preset is the linear-light RGB to RGB matrix of a source colour space to the panel primaries:
  N(P, W) = the RGB to XYZ matrix of primaries P (CIE 1931 xy) whose white W has Y = 1
  A(Ws, Wd) = B^-1 diag(B Wd / B Ws) B, B the Bradford matrix: the source white to the panel white
  M = N(panel)^-1 A(Ws, Wp) N(source)
so M (1, 1, 1) = (1, 1, 1): greys pass and the white point stays the gain stage's. A half preset is I + h (M - I).
The stage computes R' = R + round(RR R + RG G + RB B): the stored coefficients are M - I as
12-bit two's complement codes at the finest scale (srgb_preci) whose codes all fit; each coefficient is rounded to
the nearest code and the rounding error of a row goes to its diagonal, so the codes of a row sum to 0 and a grey
stays exact. The generator refuses a preset whose stored coefficient misses the exact one by more than mtx_coef_tol
codes.
A colour preset (Neutral, Warm, Cool) is three channel gains on signal codes: g = N(panel)^-1 W (W the XYZ of the preset
white: D65 or a point of the CIE daylight locus), divided by the largest, to the power 1 / panel gamma. The header holds
the part each channel loses, 1 - g in 1 / mtx_cut_one, to the nearest step.
The colour preset sRGB is a matrix behind the input gamma, in linear light: N(panel)^-1 N(sRGB, D65), all of it divided by
its largest row sum, so white comes out as the light of D65 on the panel with the strongest channel full. No Bradford
adaptation and no gains: the white is exact at every grey. Its port bytes and scale go to colour_presets.h (ip/colour/sathue.c).
Saturation s and hue h turn the picture by M = L + s cos h (I - L) + s sin h K: L = the BT.709 luma (spec/colour/luma.tsv)
in every row, K = a quarter turn of (Cb, Cr). colour_presets.h holds L, I, K, the same behind the matrix of the preset sRGB,
and the sine and cosine of every hue step; ip/colour/sathue.c forms the codes of a setting, sathue() here does the same.
--check compares the committed files with a fresh generation (whitespace ignored). --show prints each matrix, its
codes and the port bytes.
"""
import argparse
import ast
import csv
import math
import operator
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'style'))
import cfmt  # noqa: E402

SPEC = os.path.join('spec', 'colour', 'matrices.tsv')
PIPE = os.path.join('spec', 'colour', 'pipe.tsv')
LUMA = os.path.join('spec', 'colour', 'luma.tsv')
HDR_C = '// SPDX-License-Identifier: GPL-2.0-or-later\n/* Copyright (C) 2026 The Silma authors */\n'
HDR_H = '/* SPDX-License-Identifier: GPL-2.0-or-later */\n/* Copyright (C) 2026 The Silma authors */\n'
GUARD = 'SILMA_IP_COLOUR_COLOUR_MATRICES_H'
OPS = {ast.Add: operator.add, ast.Sub: operator.sub, ast.Mult: operator.mul, ast.Div: operator.truediv}
CH = 'RGB'
# (scale name, row of its code of 1.0), finest first
SCALES = (('S0_011', 'mtx_one_s0_011'), ('S0_11', 'mtx_one_s0_11'), ('S1_10', 'mtx_one_s1_10'),
          ('S2_9', 'mtx_one_s2_9'))
# (enum suffix, source primaries prefix, share of the full matrix or None, comment)
PRESETS = (('SRGB', 'mtx_bt709', None, 'sRGB / BT.709 primaries (D65) to the panel primaries'),
           ('UHD', 'mtx_bt2020', None, 'BT.2020 (UHD) primaries (D65) to the panel primaries'),
           ('UHD_HALF', 'mtx_bt2020', 'mtx_half_mix', 'half of the BT.2020 (UHD) matrix, for signal codes'))


def die(msg):
    sys.exit('gen_colour_matrices: ' + msg)


def rows(path):
    """the rows of a constants table after its header; the generator reads only name and value, so a copy of the
    table without the evidence column (source) reads the same"""
    with open(os.path.join(ROOT, path), newline='') as f:
        r = [x for x in csv.reader((ln for ln in f if not ln.startswith('#')), delimiter='\t') if x]
    if not r or r[0][:3] != ['name', 'value', 'unit']:
        die('%s: header must start name, value, unit' % path)
    return r[1:], len(r[0])


def evaluate(text, env, where):
    """a number or an expression of numbers and names (+ - * /); 'expr:' prefix allowed"""
    if text.startswith('expr:'):
        text = text[5:]

    def ev(n):
        if isinstance(n, ast.Expression):
            return ev(n.body)
        if isinstance(n, ast.Constant) and isinstance(n.value, (int, float)):
            return n.value
        if isinstance(n, ast.Name):
            if n.id not in env:
                die('%s: unknown name %s' % (where, n.id))
            return env[n.id]
        if isinstance(n, ast.BinOp) and type(n.op) in OPS:
            return OPS[type(n.op)](ev(n.left), ev(n.right))
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, ast.USub):
            return -ev(n.operand)
        die('%s: %r is not a number expression' % (where, text))
    try:
        return ev(ast.parse(text.strip(), mode='eval'))
    except SyntaxError:
        die('%s: %r does not parse' % (where, text))


def load():
    env = {}
    for path in (PIPE, SPEC):
        table, width = rows(path)
        for n, r in enumerate(table, 2):
            if len(r) < width:
                die('%s row %d: %d columns' % (path, n, width))
            env[r[0]] = evaluate(r[1], env, '%s row %d' % (path, n))
    return env


def mmul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def mvec(a, v):
    return [sum(a[i][k] * v[k] for k in range(3)) for i in range(3)]


def minv(m):
    (a, b, c), (d, e, f), (g, h, i) = m
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    if abs(det) < 1e-12:
        die('singular matrix')
    return [[(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
            [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
            [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]]


def xyz(x, y):
    return [x / y, 1.0, (1 - x - y) / y]


def npm(p, pre, white):
    """RGB to XYZ of the primaries pre_rx .. pre_by with the white (x, y) at Y = 1"""
    cols = [xyz(p['%s_%sx' % (pre, c)], p['%s_%sy' % (pre, c)]) for c in 'rgb']
    m = [[cols[j][i] for j in range(3)] for i in range(3)]
    s = mvec(minv(m), xyz(*white))
    return [[m[i][j] * s[j] for j in range(3)] for i in range(3)]


def bradford(p, ws, wd):
    b = [[p['mtx_brad_%d%d' % (i, j)] for j in (1, 2, 3)] for i in (1, 2, 3)]
    cs, cd = mvec(b, xyz(*ws)), mvec(b, xyz(*wd))
    d = [[cd[i] / cs[i] if i == j else 0.0 for j in range(3)] for i in range(3)]
    return mmul(minv(b), mmul(d, b))


def exact(p, pre, mix):
    """the exact linear-light matrix of one preset"""
    d65 = (p['mtx_d65_x'], p['mtx_d65_y'])
    wp = (p['mtx_panel_wx'], p['mtx_panel_wy'])
    m = mmul(minv(npm(p, 'mtx_panel', wp)), mmul(bradford(p, d65, wp), npm(p, pre, d65)))
    if mix:
        h = p[mix]
        m = [[(1.0 if i == j else 0.0) + h * (m[i][j] - (1.0 if i == j else 0.0)) for j in range(3)]
             for i in range(3)]
    return m


def code(p, m):
    """(scale name, code of 1.0, 3x3 codes of M - I, largest miss in codes)"""
    lo, hi, tol = int(p['mtx_code_min']), int(p['mtx_code_max']), p['mtx_coef_tol']
    for name, key in SCALES:
        one = int(p[key])
        d = [[(m[i][j] - (1.0 if i == j else 0.0)) * one for j in range(3)] for i in range(3)]
        c = [[int(math.floor(v + 0.5)) for v in r] for r in d]
        for i in range(3):
            c[i][i] -= sum(c[i])
        if any(not lo <= v <= hi for r in c for v in r):
            continue
        miss = max(abs(c[i][j] - d[i][j]) for i in range(3) for j in range(3))
        if miss > tol:
            die('a coefficient at %s misses by %.3f codes (tolerance %s)' % (name, miss, tol))
        return name, one, c, miss
    die('a coefficient does not fit the widest scale')


def build(p):
    return [(suf, pre, mix, cmt, exact(p, pre, mix)) + code(p, exact(p, pre, mix))
            for suf, pre, mix, cmt in PRESETS]


def port_bytes(p, c):
    """the 24 bytes of one load: nine coefficients high byte first, then three zero offset words"""
    sign, lo_shift = int(p['matrix_coef_sign']), int(p['matrix_coef_lo_shift'])
    hi_mask, hi_pos = int(p['matrix_coef_hi_mask']), int(p['matrix_coef_hi_pos'])
    out = []
    for r in c:
        for v in r:
            w = v & 0xFFFF
            out += [((w & hi_mask) << hi_pos) | (1 if w & sign else 0), (w >> lo_shift) & 0xFF]
    return out + [0] * 6


def stage(p, c, one, rgb):
    """the stage on a 12-bit pixel: each product cut to 1 / matrix_ig_prod_step code
    , the sum rounded half up once, clamp, no offset"""
    top, cut = int(p['matrix_out_max']), int(p['matrix_ig_prod_step'])
    out = []
    for i in range(3):
        s = sum(c[i][j] * rgb[j] * cut // one for j in range(3))
        out.append(max(0, min(top, rgb[i] + (2 * s + cut) // (2 * cut))))
    return out


def selfcheck(p, res):
    for suf, _, _, _, m, _, one, c, _ in res:
        for i in range(3):
            if abs(sum(m[i]) - 1.0) > 1e-9:
                die('%s: row %d sums to %.9f' % (suf, i, sum(m[i])))
        for g in (0, 1, 2048, 4080, 4095):
            if stage(p, c, one, [g, g, g]) != [g, g, g]:
                die('%s: grey %d does not pass' % (suf, g))


def daylight(p, cct):
    """CIE 1931 (x, y) of the daylight locus at a colour temperature"""
    k = 'mtx_day_a%d' if cct <= p['mtx_day_split'] else 'mtx_day_b%d'
    x = sum(p[k % n] / cct ** n for n in range(4))
    return x, p['mtx_day_y2'] * x * x + p['mtx_day_y1'] * x + p['mtx_day_y0']


def whites(p):
    """(name, white or None, comment) in the order of the setting (spec/settings/values.tsv colour)"""
    warm, cool = p['mtx_warm_cct'], p['mtx_cool_cct']
    return (('NATIVE', None, 'the panel as it is: no channel is cut'),
            ('NEUTRAL', (p['mtx_d65_x'], p['mtx_d65_y']), 'D65, the white of sRGB (6500 K)'),
            ('WARM', daylight(p, warm), 'daylight locus, %d K' % warm),
            ('COOL', daylight(p, cool), 'daylight locus, %d K' % cool),
            ('SRGB', None, 'sRGB in linear light (ip/colour/srgb.h), no gain cut'))


def srgb(p, pre='mtx_bt709'):
    """(exact matrix, scale name, port bytes) of the colour preset sRGB, or of other primaries: D65 stays D65"""
    d65 = (p['mtx_d65_x'], p['mtx_d65_y'])
    m = mmul(minv(npm(p, 'mtx_panel', (p['mtx_panel_wx'], p['mtx_panel_wy']))), npm(p, pre, d65))
    top = max(sum(r) for r in m)
    m = [[v / top for v in r] for r in m]
    for name, key in SCALES if pre != 'mtx_bt709' else SCALES[:1]:
        one = int(p[key])
        c = [[int(math.floor((m[i][j] - (i == j)) * one + 0.5)) for j in range(3)] for i in range(3)]
        if all(p['mtx_code_min'] <= v <= p['mtx_code_max'] for r in c for v in r):
            break
    else:
        die('the matrix of %s does not fit its scales' % pre)
    if max(sum(r) for r in c) != 0:
        die('the sRGB preset: white of the strongest channel is not full')
    return m, name, port_bytes(p, c)


def cuts(p, white):
    """what each channel loses, in 1 / mtx_cut_one"""
    if white is None:
        return [0, 0, 0]
    g = mvec(minv(npm(p, 'mtx_panel', (p['mtx_panel_wx'], p['mtx_panel_wy']))), xyz(*white))
    if min(g) <= 0:
        die('a preset white lies outside the panel gamut')
    one = p['mtx_cut_one']
    c = [int(math.floor(one * (1.0 - (v / max(g)) ** (1.0 / p['mtx_panel_gamma'])) + 0.5)) for v in g]
    if max(c) > 0xFF:
        die('a preset cut does not fit a byte')
    return c


def temps(p):
    """(value of the first row, the cuts of every colour temperature the request 0x0C gives)"""
    base, inc, lo, hi = (int(p['mtx_temp_' + k]) for k in ('base', 'inc', 'min', 'max'))
    if lo < 4000 or (lo - base) % inc or (hi - base) % inc or (hi - base) // inc > 0xFF:
        die('the colour temperatures of the request do not fit their steps')
    return (lo - base) // inc, [cuts(p, daylight(p, t)) for t in range(lo, hi + 1, inc)]


def preset_temp(p, white):
    """the request value whose white lies nearest to a preset's (CIE 1960 u, v)"""
    def uv(c):
        d = -2 * c[0] + 12 * c[1] + 3
        return 4 * c[0] / d, 6 * c[1] / d
    base, inc = int(p['mtx_temp_base']), int(p['mtx_temp_inc'])
    u, v = uv(white)
    near = min(range(int(p['mtx_temp_min']), int(p['mtx_temp_max']) + 1, inc),
               key=lambda t: math.hypot(uv(daylight(p, t))[0] - u, uv(daylight(p, t))[1] - v))
    return (near - base) // inc


def gen_temps(p):
    """the defines of the colour temperature request"""
    first, rows_ = temps(p)
    panel, d65 = (p['mtx_panel_wx'], p['mtx_panel_wy']), (p['mtx_d65_x'], p['mtx_d65_y'])
    near = [preset_temp(p, w or (d65 if n == 'SRGB' else panel)) for n, w, _ in whites(p)]
    return ('/*\n * the colour temperature request (VCP 0x0C): value v = COLOUR_TEMP_BASE K + v x COLOUR_TEMP_INC; the\n'
            ' * cuts of the values COLOUR_TEMP_MIN .. COLOUR_TEMP_MAX (R G B, daylight locus), the value nearest to D65\n'
            ' * and the one nearest to the white of each preset\n */\n'
            '#define COLOUR_TEMP_BASE %du\n#define COLOUR_TEMP_INC %du\n#define COLOUR_TEMP_D65 %du\n#define COLOUR_TEMP_MIN %du\n#define COLOUR_TEMP_MAX %du\n'
            '#define COLOUR_TEMP_CUTS { %s }\n#define COLOUR_PRESET_TEMPS { %s }' % (
                p['mtx_temp_base'], p['mtx_temp_inc'], preset_temp(p, d65), first, first + len(rows_) - 1,
                ', '.join('{ %s }' % ', '.join('%du' % v for v in r) for r in rows_),
                ', '.join('%du' % v for v in near)))


def luma(p):
    """(L, K): the BT.709 luma in every row; a quarter turn of the colour differences as RGB to RGB"""
    env = {r[0]: r[1] for r in rows(LUMA)[0]}
    kr, kb = (float(env[k]) / float(env['scale']) for k in ('kr', 'kb'))
    kg, r_cr, b_cb = 1 - kr - kb, 2 * (1 - kr), 2 * (1 - kb)
    ycc = [[kr, kg, kb], [-kr / b_cb, -kg / b_cb, .5], [.5, -kg / r_cr, -kb / r_cr]]
    rgb = [[1, 0, r_cr], [1, -kb * b_cb / kg, -kr * r_cr / kg], [1, b_cb, 0]]
    return [ycc[0]] * 3, mmul(rgb, mmul([[0, 0, 0], [0, 0, -1], [0, 1, 0]], ycc))


def sathue_tables(p):
    """(the parts L, I, K on signal codes and behind the sRGB matrix, as codes; the sine and 1 - cosine of every hue
    step), all in 1 / mtx_one_s0_11"""
    if (p['mtx_sh_off'], p['mtx_sh_max'], p['mtx_sh_sat_max']) != (50, 100, 1.5):
        die('ip/colour/sathue.c takes the settings 0 .. 50 .. 100 as saturation 0 .. 1 .. 1.5')
    one = p['mtx_one_s0_11']
    lum, turn = luma(p)
    unit = [[float(i == j) for j in range(3)] for i in range(3)]

    def codes(m):
        return [[int(math.floor(v * one + 0.5)) for v in r] for r in m]
    full = srgb(p)[0]
    base = [[codes(m) for m in (lum, unit, turn)], [codes(mmul(full, m)) for m in (lum, unit, turn)]]
    if any(sum(r) != one for r in base[0][0]) or any(sum(r) for r in base[0][2]):
        die('saturation and hue: a rounded row does not keep a grey')
    steps = [math.radians(p['mtx_sh_hue_max']) * k / p['mtx_sh_off'] for k in range(int(p['mtx_sh_off']) + 1)]
    sine = [int(math.floor(math.sin(a) * one + 0.5)) for a in steps]
    drop = [int(math.floor((1 - math.cos(a)) * one / 2 + 0.5)) for a in steps]
    if max(drop) > 0xFF:
        die('saturation and hue: 1 - cosine does not fit a byte')
    return base, sine, drop


def sathue(p, sat, hue, cut=(0, 0, 0), black=(0, 0, 0), chain=False):
    """the port bytes of a setting as ip/colour/sathue.c forms them: @cut the gain cuts of the white, @black the black
    levels less their zero (both in this matrix), @chain behind the input gamma with the matrix of the preset sRGB"""
    base, sine, drop = sathue_tables(p)
    lo, hi = int(p['mtx_code_min']), int(p['mtx_code_max'])
    s, h = (sat * 2 if sat <= 50 else sat + 50), abs(hue - 50)
    a, b = (s * (2048 - 2 * drop[h]) + 50) // 100, (s * sine[h] + 50) // 100
    if hue < 50:
        b = -b
    m, d, o = base[chain], [256 - c for c in cut], [[0] * 3 for _ in range(3)]
    for i in range(3):
        for j in range(3):
            v = ((2048 - a) * m[0][i][j] + a * m[1][i][j] + b * m[2][i][j] + 1024) >> 11
            v = v - 2048 * (i == j) if chain else (v * d[i] + 128) >> 8
            o[i][j] = max(lo, min(hi, v))
        if not chain:
            o[i][i] = max(lo, min(hi, 8 * d[i] - 2048 - sum(o[i][j] for j in range(3) if j != i)))
    out = port_bytes(p, o)[:18]
    for i in range(3):
        w = (black[i] << 2) & int(p['matrix_ofs_mask'])
        out += [w >> 8, w & 0xFF]
    return out


def gen_sathue(p):
    """the defines of saturation and hue"""
    base, sine, drop = sathue_tables(p)
    parts = ', '.join('{ %s }' % ', '.join('{ %s }' % ', '.join('{ %s }' % ', '.join('%d' % v for v in r) for r in m)
                                          for m in f) for f in base)
    return ('/*\n * saturation and hue (design:colour "Saturation and hue"): the settings 0 .. COLOUR_SATHUE_MAX, no change\n'
            ' * at COLOUR_SATHUE_OFF; the matrices L (luma in every row), I and K (a quarter turn of the colour\n'
            ' * differences) on signal codes, then behind the matrix of COLOUR_PRESET_SRGB; the sine and half of\n'
            ' * 1 - cosine of each hue step from the middle; all in 1 / COLOUR_SATHUE_ONE\n */\n'
            '#define COLOUR_SATHUE_OFF %du\n#define COLOUR_SATHUE_MAX %du\n#define COLOUR_SATHUE_ONE %du\n'
            '#define COLOUR_SATHUE_SCALE COLOR_MATRIX_SCALE_SRGB_PRECI_S0_11\n'
            '#define COLOUR_SATHUE_BASE { %s }\n#define COLOUR_SATHUE_SINE { %s }\n#define COLOUR_SATHUE_DROP { %s }' % (
                p['mtx_sh_off'], p['mtx_sh_max'], p['mtx_one_s0_11'], parts,
                ', '.join('%du' % v for v in sine), ', '.join('%du' % v for v in drop)))


def gen_presets(p):
    names = '\n'.join('\tCOLOUR_PRESET_%s, /* %s */' % (n, c) for n, _, c in whites(p))
    vals = '\n'.join('#define COLOUR_PRESET_CUT_%s { %s }' % (n, ', '.join('%du' % v for v in cuts(p, w)))
                     for n, w, _ in whites(p) if n != 'SRGB')
    one = int(p['mtx_cut_one'])
    if one != 256:
        die('mtx_cut_one is not 256 (ip/colour/contrast.c takes whole bytes)')
    m, scale, byts = srgb(p)
    mat = ('/*\n * the matrix of COLOUR_PRESET_SRGB (linear light, D65 kept) as the port of the matrix stage takes\n'
           ' * it, and its scale: rows %s\n */\n'
           '#define COLOUR_PRESET_SRGB_BYTES %du\n#define COLOUR_PRESET_SRGB_MATRIX { %s }\n'
           '#define COLOUR_PRESET_SRGB_SCALE COLOR_MATRIX_SCALE_SRGB_PRECI_%s' % (
               ' /\n * '.join(' '.join('%+.5f' % v for v in r) for r in m), len(byts),
               ', '.join('0x%02Xu' % b for b in byts), scale))
    m, scale, byts = srgb(p, 'mtx_bt2020')
    mat += ('\n\n/*\n * the same for an HDR signal (design:hdr): BT.2020 primaries in linear light, D65 kept: rows\n * %s\n */\n'
            '#define COLOUR_HDR_MATRIX { %s }\n#define COLOUR_HDR_SCALE COLOR_MATRIX_SCALE_SRGB_PRECI_%s' % (
                ' /\n * '.join(' '.join('%+.5f' % v for v in r) for r in m), ', '.join('0x%02Xu' % b for b in byts), scale))
    guard = 'SILMA_IP_COLOUR_COLOUR_PRESETS_H'
    return (HDR_H + '/*\n * Generated by tools/gen_colour_matrices.py from spec/colour/matrices.tsv; do not edit.\n'
            ' * The colour presets as channel gains on signal codes (design:colour "Colour presets"): what each\n'
            ' * channel (R, G, B) loses of its gain code. Computed from meter readings of one panel.\n */\n'
            '#ifndef %s\n#define %s\n\n'
            '/* the values of the stored setting colour (spec/settings/values.tsv) */\n'
            'enum colour_preset {\n%s\n\tCOLOUR_PRESETS,\n'
            '\t/* the gains and black levels of DDC/CI: the store rows gain_red .. */\n'
            '\tCOLOUR_PRESET_USER = COLOUR_PRESETS,\n'
            '\t/* the stored calibration table (lib/calib_image.h); no gain cut */\n'
            '\tCOLOUR_PRESET_CALIBRATED\n};\n\n'
            '/* a channel keeps gain code x (this - cut) / this; the cuts in the order of the gain port, R G B */\n#define COLOUR_PRESET_CUT_ONE %du\n#define COLOUR_PRESET_CHANNELS 3u\n%s\n\n%s\n\n%s\n\n%s\n\n#endif /* %s */\n'
            % (guard, guard, names, one, vals, gen_temps(p), mat, gen_sathue(p), guard))


def gen_h(res):
    items = '\n'.join('\tCOLOUR_MATRIX_PRESET_%s, /* %s */' % (r[0], r[3]) for r in res)
    return (HDR_H + '/*\n * Generated by tools/gen_colour_matrices.py from spec/colour/matrices.tsv; do not edit.\n'
            ' * Computed preset matrices of the colour matrix stage (design:colour "Preset matrices"):\n'
            ' * linear-light source primaries to the panel primaries, the panel white kept (every row sums\n'
            ' * to 1). Each preset holds the nine coefficient codes of the matrix minus the identity (16-bit\n'
            ' * two\'s complement, 12 bits used; R G B rows, R G B columns) and its srgb_preci scale.\n */\n'
            '#ifndef %s\n#define %s\n\n#include <stdint.h>\n\n#include "port/compiler.h"\n\n'
            '/* the presets, in the order of the rows of colour_matrix_preset_coef[] */\n'
            'enum colour_matrix_preset {\n%s\n\tCOLOUR_MATRIX_PRESETS,\n};\n\n'
            '/* coefficients of one preset: RR RG RB GR GG GB BR BG BB */\n'
            '#define COLOUR_MATRIX_PRESET_COEFS 9u\n\n'
            'extern const uint16_t CODE colour_matrix_preset_coef[COLOUR_MATRIX_PRESETS]'
            '[COLOUR_MATRIX_PRESET_COEFS];\n'
            'extern const uint8_t CODE colour_matrix_preset_scale[COLOUR_MATRIX_PRESETS];\n\n#endif /* %s */\n'
            % (GUARD, GUARD, items, GUARD))


def gen_c(res):
    parts, scales = [], []
    for suf, _, _, _, m, scale, one, c, miss in res:
        lines = ['\t/* %s: scale %s (1.0 = %d codes), largest miss %.2f code */' % (suf, scale, one, miss), '\t{']
        for i in range(3):
            lines.append('\t\t/* %s row: %s */' % (CH[i], ' '.join('%+.5f' % v for v in m[i])))
            lines.append('\t\t' + ' '.join('0x%04Xu,' % (v & 0xFFFF) for v in c[i]))
        lines[-1] = lines[-1].rstrip(',')
        lines.append('\t},')
        parts.append('\n'.join(lines))
        scales.append('\tCOLOR_MATRIX_SCALE_SRGB_PRECI_%s, /* %s */' % (scale, suf))
    body = '\n'.join(parts).rstrip(',')
    return (HDR_C + '/*\n * Generated by tools/gen_colour_matrices.py from spec/colour/matrices.tsv; do not edit.\n'
            ' * Coefficient codes (the matrix minus the identity) and scales of the computed preset matrices;\n'
            ' * the comment of each row gives the exact linear-light matrix row.\n */\n\n'
            '#include "chip_fields.h"\n#include "ip/colour/colour_matrices.h"\n\n'
            'const uint16_t CODE colour_matrix_preset_coef[COLOUR_MATRIX_PRESETS][COLOUR_MATRIX_PRESET_COEFS] = {\n'
            '%s\n};\n\n'
            'const uint8_t CODE colour_matrix_preset_scale[COLOUR_MATRIX_PRESETS] = {\n%s\n};\n'
            % (body, '\n'.join(scales).rstrip(',')))


# 12-bit test pixels of the host vectors: primaries, secondaries, a grey and two mixed colours
PIXELS = ((4080, 0, 0), (0, 4080, 0), (0, 0, 4080), (4080, 4080, 0), (0, 4080, 4080), (4080, 0, 4080),
          (2048, 2048, 2048), (3000, 1200, 400), (400, 1600, 3600))


# settings of the saturation / hue vectors: saturation, hue, cuts, black levels less their zero, behind the sRGB matrix
TURNS = ((50, 75, (0, 0, 0), (0, 0, 0), False), (0, 50, (0, 0, 0), (0, 0, 0), False), (100, 50, (0, 0, 0), (0, 0, 0), False),
         (75, 25, (0, 26, 62), (0, 0, 0), False), (100, 100, (40, 21, 0), (0, 0, 0), False),
         (0, 0, (0, 48, 104), (10, -20, 127), False), (100, 50, (0, 48, 104), (-128, 5, 0), False),
         (100, 0, (255, 0, 128), (127, -128, 1), False), (51, 50, (0, 255, 0), (0, 0, 0), False),
         (75, 50, (0, 0, 0), (0, 0, 0), True), (0, 50, (0, 0, 0), (0, 0, 0), True),
         (100, 100, (0, 0, 0), (0, 0, 0), True), (49, 0, (0, 0, 0), (0, 0, 0), True))


def gen_turns(p):
    return ('/*\n * saturation and hue: the settings, the cuts, the black levels less their zero, whether behind the sRGB\n'
            ' * matrix, then the 24 port bytes\n */\n'
            '#define MTX_VEC_TURNS %du\n\nstatic const struct {\n\tuint8_t sat;\n\tuint8_t hue;\n\tuint8_t cut[3];\n'
            '\tint8_t black[3];\n\tuint8_t chain;\n\tuint8_t bytes[MTX_VEC_BYTES];\n} mtx_vec_turn[MTX_VEC_TURNS] = {\n%s\n};\n\n' % (
                len(TURNS), ',\n'.join('\t{ %du, %du, { %s }, { %s }, %du, { %s }, }' % (
                    s, h, ', '.join('%du' % v for v in c), ', '.join('%d' % v for v in b), ch,
                    ', '.join('0x%02Xu' % v for v in sathue(p, s, h, c, b, ch))) for s, h, c, b, ch in TURNS)))


def gen_vec(p, res):
    byts = ',\n'.join('\t{ %s }' % ', '.join('0x%02Xu' % b for b in port_bytes(p, r[7])) for r in res)
    outs = ',\n'.join('\t{ %s }' % ', '.join('{ %s }' % ', '.join('%du' % v for v in stage(p, r[7], r[6], px))
                                            for px in PIXELS) for r in res)
    pix = ', '.join('{ %s }' % ', '.join('%du' % v for v in px) for px in PIXELS)
    return (HDR_H + '/*\n * Generated by tools/gen_colour_matrices.py from spec/colour/matrices.tsv; do not edit.\n'
            ' * Host-test vectors of the preset matrices: the 24 port bytes of each load (nine coefficients\n'
            ' * high byte first, three zero offset words) and the stage output of a few 12-bit pixels\n'
            ' * (the matrix stage: the sum rounded half up once, clamped to 0 .. 4095).\n'
            ' */\n#ifndef SILMA_TESTS_HOST_COLOUR_MATRIX_VECTORS_H\n#define SILMA_TESTS_HOST_COLOUR_MATRIX_VECTORS_H\n\n'
            '#define MTX_VEC_PRESETS %du\n#define MTX_VEC_BYTES 24u\n#define MTX_VEC_PIXELS %du\n\n'
            'static const uint8_t mtx_vec_bytes[MTX_VEC_PRESETS][MTX_VEC_BYTES] = {\n%s\n};\n\n'
            'static const uint16_t mtx_vec_pixel[MTX_VEC_PIXELS][3] = { %s };\n\n'
            'static const uint16_t mtx_vec_out[MTX_VEC_PRESETS][MTX_VEC_PIXELS][3] = {\n%s\n};\n\n%s'
            '#endif /* SILMA_TESTS_HOST_COLOUR_MATRIX_VECTORS_H */\n'
            % (len(res), len(PIXELS), byts, pix, outs, gen_turns(p)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if the committed files are stale')
    ap.add_argument('--show', action='store_true', help='print the matrices, codes and port bytes')
    a = ap.parse_args()
    p = load()
    res = build(p)
    selfcheck(p, res)
    if a.show:
        for name, white, cmt in whites(p):
            print('colour preset %s (%s): cut %s / %d' % (name, cmt, cuts(p, white), p['mtx_cut_one']))
        m, scale, byts = srgb(p)
        print('colour preset SRGB: scale %s, rows %s' % (scale, m))
        print('  bytes ' + ' '.join('%02X' % b for b in byts))
        m, scale, byts = srgb(p, 'mtx_bt2020')
        print('HDR signal: scale %s, rows %s' % (scale, m))
        print('  bytes ' + ' '.join('%02X' % b for b in byts))
        for suf, _, _, cmt, m, scale, one, c, miss in res:
            print('%s (%s): scale %s, 1.0 = %d codes, largest miss %.3f code' % (suf, cmt, scale, one, miss))
            for i in range(3):
                print('  %s  %s' % (' '.join('%+.5f' % v for v in m[i]), ' '.join('%6d' % v for v in c[i])))
            print('  bytes ' + ' '.join('%02X' % b for b in port_bytes(p, c)))
        return
    files = cfmt.format_generated({'ip/colour/colour_matrices.h': gen_h(res),
                                   'ip/colour/colour_matrices.c': gen_c(res),
                                   'ip/colour/colour_presets.h': gen_presets(p),
                                   'tests/host/colour_matrix_vectors.h': gen_vec(p, res)},
                                  'gen_colour_matrices')
    if a.check:
        bad = [k for k, t in files.items()
               if not os.path.exists(os.path.join(ROOT, k)) or cfmt.squash(open(os.path.join(ROOT, k)).read()) != cfmt.squash(t)]
        if bad:
            die('stale: %s (run: make matrices)' % ', '.join(bad))
        print('gen_colour_matrices: %d presets: fresh' % len(res))
        return
    for k, t in files.items():
        with open(os.path.join(ROOT, k), 'w') as f:
            f.write(t)
    print('gen_colour_matrices: wrote %s; scales %s' % (', '.join(files), ', '.join(
        '%s %s' % (r[0], r[5]) for r in res)))


if __name__ == '__main__':
    main()
