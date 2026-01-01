#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_colour_curves.py [--check] [--nodes CURVE] [--ig CURVE] [--latch CURVE]

The computed tone-map curves of the output gamma table (design:hdr, spec/video/hdr.md "Colour stages") from
spec/colour/curves.tsv (and the table format of spec/colour/pipe.tsv) into ip/colour/colour_curves.c and .h
and tests/host/colour_curve_vectors.h.

Every curve maps the stage input code x of node k (x = k * gamma_node_step, 12 bits) to a 12-bit output code:
  E = min(x / curve_in_full, 1)                                   the signal value
  pq:  BT.2390 EETF in the PQ domain (source peak tone_src_peak, target tone_panel_peak, black 0), then the PQ
       EOTF: L in cd/m2; Y = (L / tone_panel_peak) ^ (1 / tone_panel_gamma)
  hlg: the inverse HLG OETF per channel, the HLG system gamma of a tone_panel_peak display applied per
       channel (Ys taken as the channel itself): Y = E_scene ^ (gamma / tone_panel_gamma)
  out = round(Y * curve_out_full), clamped to 0..4095
A knot is kept every curve_knot_step nodes; the C table holds the knot-to-knot steps, one byte each (the first byte
= the knot of node 0). colour_gamma_curve() rebuilds node k = K[j] + ((K[j + 1] - K[j]) * f + step / 2) / step
(j = k / step, f = k % step) and writes it as a node value out * 4 (14 bits). The generator refuses a curve that
falls, steps more than curve_delta_max per knot, or whose interpolated nodes miss the exact curve by more than
curve_interp_tol.
The linear-light chain (design:hdr) has its own pair of tables per curve, stored in the same C file:
  input gamma: node i at input x = i * ig_grid_step (the end node at ig_end_input), E = x / curve_in_full;
       pq: min(L / tone_src_peak, 1), L the PQ EOTF; hlg: the inverse HLG OETF (scene light, past 1 on the end
       node); times lin_ig_out_full,
       stored times ig_scale_fine / ig_scale_mid / 1 by the two thresholds (each the last node that fits 12 bits in
       its scale), packed as the port takes it (two nodes in three bytes, the pad node 0), then the thresholds
  output gamma: from linear light y / lin_ig_out_full: pq: the BT.2390 EETF and the panel encoding, hlg: the system
       gamma and the panel encoding; the latch words (14 bits) at the pcm_latch_seg* positions, then knots from node
       lin_og_first_node, every lin_og_knot_step nodes up to lin_og_split_node and every curve_knot_step after it
       (steps of one byte, the first knot apart), rebuilt as above by colour_gamma_lin(); the nodes below are 0
The colour preset sRGB (design:colour "Colour presets") has the same pair in ip/colour/colour_srgb.c and .h: the input
gamma decodes sRGB (srgb_*), the output gamma is the panel encoding alone, (y / lin_ig_out_full) ^ (1 / tone_panel_gamma).
Its latch words are stored as steps of one byte, its knots 2, 4 and 16 nodes apart, flat from linear light 1.0 on; the
nodes between keep two more bits (14-bit node values, colour_srgb_load()).
The gamma choices (gamma_choice_*, design:colour "Gamma") are in the same files. G is the wanted light law of the
picture, E ^ gamma or the sRGB decoding; the choice gamma_choice_mid is the panel as it is:
  under every preset but sRGB: an output gamma table alone, code E to G(E) ^ (1 / gamma_choice_mid), nodes 0 .. 1024 as
       steps 1, 2, 4 or 16 nodes apart, the widest that keep curve_interp_tol; none for gamma_choice_mid
  under the preset sRGB: the input gamma G in place of the sRGB decoding, the rest of its chain as it is
  a cut map for each such table: the gain stage is before it, so a channel's cut c / 256 becomes the cut m / 256 with
       table(1 - m / 256) = 1 - c / 256: white keeps its colour
--check compares the committed files with a fresh generation (whitespace ignored). The host-test vectors (a few
node values and a hash of all nodes, tests/host/colour_curve_vectors.h) come from the same computation.
--nodes CURVE prints the 1025 node values (14 bits) colour_gamma_curve() writes for CURVE (pq or hlg), or
colour_gamma_lin() for pq_lin or hlg_lin, colour_srgb_load() for srgb_lin, one per line: the input of the D CRC models (bench expectations, emu2).
--nodes also takes g20, g24 and gsrgb (the tables alone); --ig g20_lin, g22_lin and g24_lin; --cuts prints the
256 bytes of a cut map (g20, g24, gsrgb).
--ig CURVE prints the 197 bytes of colour_ig_lin() (the 195 stream bytes, the low and the high threshold) and
--latch CURVE the 74 latch words of colour_gamma_lin(), one per line, for pq_lin, hlg_lin or srgb_lin.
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
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import target  # noqa: E402
from silmalib import values  # noqa: E402

SPEC = os.path.join('spec', 'colour', 'curves.tsv')
PIPE = os.path.join('spec', 'colour', 'pipe.tsv')
CURVES = ('pq', 'hlg')
LIN = tuple(c + '_lin' for c in CURVES)
SRGB = 'srgb'
GAMMAS = (('g20', 'gamma_choice_low'), ('g22', 'gamma_choice_mid'), ('g24', 'gamma_choice_high'))
TABLES = ('g20', 'g24', 'gsrgb')     # the choices with an output gamma table alone, in the order of enum colour_form_tables
HDR = CURVES                          # the HDR signals: chains with an output gamma of their own, in images with the setting HDR
SRGB_GUARD = 'SILMA_IP_COLOUR_COLOUR_SRGB_H'
HDR_C = '// SPDX-License-Identifier: GPL-2.0-or-later\n/* Copyright (C) 2026 The Silma authors */\n'
HDR_H = '/* SPDX-License-Identifier: GPL-2.0-or-later */\n/* Copyright (C) 2026 The Silma authors */\n'
GUARD = 'SILMA_IP_COLOUR_COLOUR_CURVES_H'
OPS = {ast.Add: operator.add, ast.Sub: operator.sub, ast.Mult: operator.mul, ast.Div: operator.truediv}


def die(msg):
    sys.exit('gen_colour_curves: ' + msg)


def rows(path):
    with open(os.path.join(ROOT, path), newline='') as f:
        r = [x for x in csv.reader((ln for ln in f if not ln.startswith('#')), delimiter='\t') if x]
    if not r or r[0][:4] != ['name', 'value', 'unit', 'meaning']:
        die('%s: header must start name, value, unit, meaning' % path)
    return r[1:]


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
        for n, r in enumerate(rows(path), 2):
            if len(r) < 4:
                die('%s row %d: 4 columns' % (path, n))
            env[r[0]] = evaluate(r[1], env, '%s row %d' % (path, n))
    need = ('curve_knot_step', 'curve_knots', 'curve_delta_max', 'curve_in_full', 'curve_out_full',
            'curve_interp_tol', 'curve_dbg_tol', 'gamma_nodes', 'gamma_node_step', 'lin_ig_out_full', 'lin_og_first_node',
            'lin_og_split_node', 'lin_og_knot_step', 'lin_og_steps_lo', 'lin_og_steps', 'srgb_div', 'srgb_break',
            'srgb_ofs', 'srgb_power', 'srgb_og_split1', 'srgb_og_split2', 'gamma_part_words') + tuple(k for _, k in GAMMAS)
    for k in need:
        if k not in env:
            die('%s: no row %s' % (SPEC, k))
    return env


def check_peak(p):
    """the panel peak stands in two files: the curves of every board, and the panel file of the first board, for its EDID"""
    first = target.own_panel(ROOT, target.first_board(ROOT))
    light = values.measured_light(values.read(ROOT, 'panel', first))
    if light and light[0] != p['tone_panel_peak']:
        die('tone_panel_peak is not the white of [measured light] of hw/panels/%s.conf' % first)


class Model:
    def __init__(self, p):
        self.p = p

    def pq_inv(self, lum):
        p = self.p
        y = (lum / p['pq_peak']) ** p['pq_m1']
        return ((p['pq_c1'] + p['pq_c2'] * y) / (1 + p['pq_c3'] * y)) ** p['pq_m2']

    def pq_eotf(self, e):
        p = self.p
        q = e ** (1 / p['pq_m2'])
        return p['pq_peak'] * (max(q - p['pq_c1'], 0.0) / (p['pq_c2'] - p['pq_c3'] * q)) ** (1 / p['pq_m1'])

    def pq(self, e):
        """BT.2390 EETF (black 0) toward the panel peak, then the panel encoding"""
        p = self.p
        ew = self.pq_inv(p['tone_src_peak'])
        max_lum = self.pq_inv(p['tone_panel_peak']) / ew
        ks = 1.5 * max_lum - 0.5
        e1 = min(e / ew, 1.0)
        if e1 < ks:
            e2 = e1
        else:
            t = (e1 - ks) / (1 - ks)
            e2 = ((2 * t ** 3 - 3 * t ** 2 + 1) * ks + (t ** 3 - 2 * t ** 2 + t) * (1 - ks)
                  + (-2 * t ** 3 + 3 * t ** 2) * max_lum)
        lum = self.pq_eotf(e2 * ew)
        return min(lum / p['tone_panel_peak'], 1.0) ** (1 / p['tone_panel_gamma'])

    def hlg_scene(self, e):
        """inverse HLG OETF: scene light 0..1"""
        p = self.p
        if e <= 0.5:
            return e * e / 3
        return (math.exp((e - p['hlg_c']) / p['hlg_a']) + p['hlg_b']) / 12

    def hlg(self, e):
        """inverse HLG OETF, the system gamma of a tone_panel_peak display per channel, the panel encoding"""
        return self.hlg_og(self.hlg_scene(e))

    def pq_ig(self, e):
        """PQ code to linear light, 1.0 = tone_src_peak"""
        return min(self.pq_eotf(e) / self.p['tone_src_peak'], 1.0)

    def hlg_ig(self, e):
        """HLG code to linear scene light, carried on past 1.0 for the end node"""
        return self.hlg_scene(e)

    def pq_og(self, y):
        """linear light (1.0 = tone_src_peak) through the tone map and the panel encoding"""
        return self.pq(self.pq_inv(y * self.p['tone_src_peak']))

    def hlg_og(self, s):
        """scene light through the system gamma and the panel encoding"""
        p = self.p
        lw = p['tone_panel_peak'] / p['hlg_gamma_ref']
        if p['hlg_gamma_lo'] <= p['tone_panel_peak'] <= p['hlg_gamma_hi']:
            gam = p['hlg_gamma_nominal'] + p['hlg_gamma_slope'] * math.log10(lw)
        else:
            gam = p['hlg_gamma_nominal'] * p['hlg_gamma_kappa'] ** math.log2(lw)
        return min(s, 1.0) ** (gam / p['tone_panel_gamma'])

    def srgb_ig(self, e):
        """sRGB code to linear light, carried on past 1.0 for the end node"""
        p = self.p
        if e <= p['srgb_break']:
            return e / p['srgb_div']
        return ((e + p['srgb_ofs']) / (1 + p['srgb_ofs'])) ** p['srgb_power']

    def g20_ig(self, e):
        return e ** self.p['gamma_choice_low']

    def g22_ig(self, e):
        return e ** self.p['gamma_choice_mid']

    def g24_ig(self, e):
        return e ** self.p['gamma_choice_high']

    def code_og(self, y):
        """linear light back to the sRGB signal value: the inverse of srgb_ig()"""
        p = self.p
        if y <= p['srgb_break'] / p['srgb_div']:
            return y * p['srgb_div']
        return min((1 + p['srgb_ofs']) * y ** (1 / p['srgb_power']) - p['srgb_ofs'], 1.0)

    def table(self, name, e):
        """signal value to panel code of a gamma choice without the linear-light chain"""
        light = (self.srgb_ig if name == 'gsrgb' else getattr(self, name + '_ig'))(e)
        return min(light, 1.0) ** (1 / self.p['gamma_choice_mid'])

    def srgb_og(self, y):
        """linear light to the panel encoding"""
        return min(y, 1.0) ** (1 / self.p['tone_panel_gamma'])


def exact(p, curve):
    """the 12-bit output code of every node"""
    f = getattr(Model(p), curve)
    out = []
    for k in range(int(p['gamma_nodes'])):
        e = min(k * p['gamma_node_step'] / p['curve_in_full'], 1.0)
        out.append(max(0, min(4095, int(math.floor(f(e) * p['curve_out_full'] + 0.5)))))
    return out


def interp(knots, step, nodes):
    out = []
    for k in range(nodes):
        j, f = divmod(k, step)
        v = knots[j]
        if f:
            v += ((knots[j + 1] - knots[j]) * f + step // 2) // step
        out.append(v)
    return out


def build(p):
    """{curve: (deltas, knots, nodes12, max_err)}"""
    step, nk, nodes = int(p['curve_knot_step']), int(p['curve_knots']), int(p['gamma_nodes'])
    if (nk - 1) * step + 1 != nodes:
        die('curve_knots %d x step %d does not cover %d nodes' % (nk, step, nodes))
    res = {}
    for c in CURVES:
        ex = exact(p, c)
        knots = [ex[j * step] for j in range(nk)]
        deltas = [knots[0]] + [knots[j] - knots[j - 1] for j in range(1, nk)]
        bad = [j for j, d in enumerate(deltas) if not 0 <= d <= p['curve_delta_max']]
        if bad:
            die('curve %s: knot %d steps by %d (0..%d)' % (c, bad[0], deltas[bad[0]], p['curve_delta_max']))
        got = interp(knots, step, nodes)
        err = max(abs(a - b) for a, b in zip(got, ex))
        if err > p['curve_dbg_tol']:
            die('curve %s: an interpolated node misses the curve by %d codes (tolerance %d)' % (
                c, err, p['curve_dbg_tol']))
        res[c] = (deltas, knots, got, err)
    return res


def half_up(v):
    return int(math.floor(v + 0.5))


def lin_ig(p, curve):
    """the input gamma load of a linear-light curve: the packed stream bytes, then the two thresholds"""
    f = getattr(Model(p), curve + '_ig')
    top = int(p['ig_node_max'])
    n = int(p['ig_nodes'])
    ys = [f(i * p['ig_grid_step'] / p['curve_in_full']) * p['lin_ig_out_full'] for i in range(n)]
    if any(b < a for a, b in zip(ys, ys[1:])):
        die('curve %s: the input gamma falls' % curve)
    lo, hi = (max(i for i in range(n - 1) if half_up(ys[i] * p[s]) <= top) for s in ('ig_scale_fine', 'ig_scale_mid'))
    t = [half_up(y * (p['ig_scale_fine'] if i <= lo else p['ig_scale_mid'] if i <= hi else 1))
         for i, y in enumerate(ys)] + [0] * int(p['ig_pad_nodes'])
    if max(t) > top:
        die('curve %s: an input gamma node over %d' % (curve, top))
    out = []
    for a, b in zip(t[0::2], t[1::2]):
        out += [a >> 4, (a & 15) << 4 | b >> 8, b & 0xFF]
    return out + [lo, hi]


def latch_pos(p):
    """the latch word positions in 12-bit input codes (pcm_latch_seg*)"""
    unit = 1 << int(p['pcm_latch_pos_frac_bits'])
    edge = [0] + [int(p['pcm_latch_seg%d_start' % k]) for k in range(1, 5)] + [int(p['pcm_latch_end']) * unit]
    pos = [x / unit for k in range(5) for x in range(edge[k], edge[k + 1], int(p['pcm_latch_seg%d_step' % k]))]
    if len(pos) != p['pcm_latch_nodes']:
        die('the latch segments hold %d words, not pcm_latch_nodes' % len(pos))
    return pos


def lin_og(p, curve):
    """(latch words 14 bits, first knot, steps, nodes12, max_err) of a linear-light curve"""
    f = getattr(Model(p), curve + '_og')
    first, split, last = int(p['lin_og_first_node']), int(p['lin_og_split_node']), int(p['gamma_nodes']) - 1
    fine, step = int(p['lin_og_knot_step']), int(p['curve_knot_step'])
    scale = 1 << (int(p['gamma_out_bits']) - int(p['gamma_in_bits']))

    def out(x, mul):
        return min(half_up(f(x / p['lin_ig_out_full']) * p['curve_out_full'] * mul), 4096 * mul - 1)
    latch = [out(x, scale) for x in latch_pos(p)]
    ex = [out(k * p['gamma_node_step'], 1) for k in range(last + 1)]
    lo, hi = ex[first:split + 1:fine], ex[split::step]
    knots = lo + hi[1:]
    steps = [b - a for a, b in zip(knots, knots[1:])]
    if (split - first) % fine or (last - split) % step or len(steps) != p['lin_og_steps']:
        die('curve %s: %d knot steps, lin_og_steps %d' % (curve, len(steps), p['lin_og_steps']))
    if not all(0 <= d <= p['curve_delta_max'] for d in steps):
        die('curve %s_lin: a knot steps outside 0..%d' % (curve, p['curve_delta_max']))
    got = [0] * first + interp(lo, fine, split - first) + interp(hi, step, last - split + 1)
    err = max(abs(a - b) for a, b in zip(got[first:], ex[first:]))
    if err > p['curve_dbg_tol']:
        die('curve %s_lin: an interpolated node misses the curve by %d codes (tolerance %d)' % (
            curve, err, p['curve_dbg_tol']))
    return latch, knots[0], steps, got, err


def build_lin(p):
    """{curve: (input gamma bytes, output gamma tuple of lin_og())}"""
    return {c: (lin_ig(p, c), lin_og(p, c)) for c in CURVES}


LATCH_FRAC = 2      # bits of an output gamma word below the 12-bit code
FIRST_NODE = 8      # lin_og_first_node of the sRGB table, those below are 0


def srgb_segments(p):
    """[(steps, nodes a step)] of the output curve of the preset sRGB from node lin_og_first_node"""
    full, last = int(p['lin_ig_out_full'] // p['gamma_node_step']), int(p['gamma_nodes']) - 1
    edge = [int(p['lin_og_first_node']), int(p['srgb_og_split1']), int(p['srgb_og_split2']), full, last]
    seg = []
    for a, b, n in zip(edge, edge[1:], (2, 4, 16, 8)):
        if (b - a) % n or full * p['gamma_node_step'] != p['lin_ig_out_full']:
            die('the sRGB knots do not meet node %d' % b)
        seg.append(((b - a) // n, n))
    return seg


def srgb_og(p):
    """(latch steps, first knot, segments, knot steps, latch words, 14-bit nodes) of the preset sRGB"""
    g, frac = Model(p).srgb_og, int(p['gamma_out_bits']) - int(p['gamma_in_bits'])

    def out(x, mul):
        return half_up(g(x / p['lin_ig_out_full']) * p['curve_out_full'] * mul)
    latch = [out(x, 1 << frac) for x in latch_pos(p)]
    lsteps = [latch[0]] + [b - a for a, b in zip(latch, latch[1:])]
    k = int(p['lin_og_first_node'])
    first = knot = out(k * p['gamma_node_step'], 1)
    steps, nodes = [], [0] * k
    for count, n in srgb_segments(p):
        for _ in range(count):
            k += n
            d = out(k * p['gamma_node_step'], 1) - knot
            steps.append(d)
            # sixteenths of a code: a step of up to 16 nodes divides without a rest, rounded to a quarter code
            nodes += [(knot * 16 + d * (16 // n) * j + 2) >> 2 for j in range(n)]
            knot += d
    nodes.append(knot << frac)
    if latch[0] != 0 or frac != LATCH_FRAC or p['lin_og_first_node'] != FIRST_NODE:
        die('the sRGB latch does not start at 0 in quarter codes')
    if not all(0 <= d <= p['curve_delta_max'] for d in lsteps + steps):
        die('the sRGB output curve steps outside 0..%d' % p['curve_delta_max'])
    err = max(abs(v / 4 - g(i * p['gamma_node_step'] / p['lin_ig_out_full']) * p['curve_out_full'])
              for i, v in enumerate(nodes) if i >= p['lin_og_first_node'])
    if err > p['curve_interp_tol']:
        die('a node of the sRGB output curve misses it by %.2f codes' % err)
    return lsteps, first, srgb_segments(p), steps, latch, nodes


def choice_nodes(p, name):
    """(parts as srgb_parts(), 14-bit nodes) of the output gamma table of a gamma choice"""
    m, full, last = Model(p), int(p['curve_out_full'] // p['gamma_node_step']), int(p['gamma_nodes']) - 1

    def out(k):
        return m.table(name, k * p['gamma_node_step'] / p['curve_in_full']) * p['curve_out_full']
    runs, nodes, k, knot = [], [], 0, 0
    while k < full:
        for n in (16, 4, 2, 1):
            d = half_up(out(k + n)) - knot if not k % n and k + n <= full else -1
            got = [(knot * 16 + d * (16 // n) * j + 2) >> 2 for j in range(n)]
            if 0 <= d <= p['curve_delta_max'] and all(abs(v / 4 - out(k + j)) <= p['curve_interp_tol'] for j, v in enumerate(got)):
                break
        else:
            die('gamma table %s: no step fits at node %d' % (name, k))
        if not runs or runs[-1][0] != n or (len(runs[-1][3]) + 1) * n > p['gamma_part_words']:
            runs.append((n, 0, 16 // n, []))
        runs[-1][3].append(d)
        nodes += got
        k, knot = k + n, knot + d
    if knot != p['curve_out_full']:
        die('gamma table %s: white is %d' % (name, knot))
    nodes += [knot << LATCH_FRAC] * (last - full + 1)
    # flat from white on, with the pad word
    return [(n, len(d), s, d) for n, _, s, d in runs] + [(last - full + 2, 1, 0, [0])], nodes


def factors(target, one):
    """(scale, step), one byte each, whose product is nearest to target sixteenths of a code; scale is a multiple of one"""
    return min(((s, half_up(target / s)) for s in range(one, 256, one) if half_up(target / s) <= 255),
               key=lambda x: (abs(x[0] * x[1] - target), x[0]))


def hdr_og(p, curve):
    """(parts of the table, of the latch, latch words, 14-bit nodes) of the output gamma of an HDR signal, as srgb.c streams them"""
    f, first, last = getattr(Model(p), curve + '_og'), int(p['lin_og_first_node']), int(p['gamma_nodes']) - 1
    tol = p['curve_interp_tol']

    def out(x):
        return f(x / p['lin_ig_out_full']) * p['curve_out_full']

    def node(k):
        return out(k * p['gamma_node_step'])

    def word(acc):
        return (acc + 2) >> 2
    acc, nodes = 0, [0] * first
    s, d = factors(node(first) * 16, 1)
    table, runs, k = [(first - 1, 1, 0, [0]), (1, 1, s, [d])], [], first
    acc = s * d
    while k < last:
        for n in (16, 8, 4, 2, 1):
            scale = max(1, 16 // n)
            d = half_up((node(k + n) * 16 - acc) / (n * scale)) if not k % n and k + n <= last else -1
            got = [word(acc + d * scale * j) for j in range(n)]
            if 0 <= d <= 255 and all(abs(v / 4 - node(k + j)) <= tol for j, v in enumerate(got)) \
                    and abs((acc + d * scale * n) / 16 - node(k + n)) <= tol / 2:
                break
        else:
            die('HDR table %s: no step fits at node %d' % (curve, k))
        if not runs or runs[-1][0] != n or (len(runs[-1][3]) + 1) * n > p['gamma_part_words']:
            runs.append((n, 0, scale, []))
        runs[-1][3].append(d)
        nodes += got
        k, acc = k + n, acc + d * scale * n
    nodes.append(word(acc))
    # the last node, then the pad word
    table += [(n, len(d), s, d) for n, _, s, d in runs] + [(2, 1, 0, [0])]
    latch, runs, acc = [], [], 0
    pos = latch_pos(p)
    if out(0) > tol or pos[0] != 0:
        die('HDR table %s: the latch does not start at 0' % curve)
    for i, x in enumerate(pos):
        latch.append(word(acc))
        if abs(latch[-1] / 4 - out(x)) > tol:
            die('HDR table %s: latch word %d misses' % (curve, i))
        if i + 1 == len(pos):
            break
        want = out(pos[i + 1]) * 16 - acc
        s = runs[-1][2] if runs and 0 <= half_up(want / runs[-1][2]) <= 255 else 4 if want <= 4 * 255 else factors(want, 4)[0]
        if not runs or runs[-1][2] != s:
            runs.append((1, 0, s, []))
        runs[-1][3].append(max(0, half_up(want / s)))
        acc += s * runs[-1][3][-1]
    return table, [(1, len(d), s, d) for _, _, s, d in runs] + [(1, 1, 0, [0])], latch, nodes


def code_og(p):
    """(parts of the table, of the latch, latch words, nodes) of the signal code at each output gamma place behind the sRGB input
    gamma, in sixteenths of a 12-bit code = 1 / 256 of an 8-bit level: where svc_calib's curves are read (design:colour "Calibrated")"""
    g, first, last = Model(p).code_og, int(p['lin_og_first_node']), int(p['gamma_nodes']) - 1
    full, tol = int(p['lin_ig_out_full'] // p['gamma_node_step']), p['curve_interp_tol'] * 8

    def out(x):
        return g(x / p['lin_ig_out_full']) * p['curve_out_full'] * 16

    def node(k):
        return out(k * p['gamma_node_step'])
    s, acc = factors(node(first), 1)
    table, runs, k, nodes = [(first - 1, 1, 0, [0]), (1, 1, s, [acc])], [], first, [0] * first
    acc *= s
    while k < full:
        for n, scale in ((16, 1), (8, 1), (4, 1), (4, 4), (2, 1), (2, 8), (1, 1), (1, 16)):
            d = half_up((node(k + n) - acc) / (n * scale)) if not k % n and k + n <= full else -1
            got, end = [acc + d * scale * j for j in range(n)], acc + d * scale * n
            if 0 <= d <= 255 and all(abs(v - node(k + j)) <= tol for j, v in enumerate(got)) \
                    and (end == p['curve_out_full'] * 16 if k + n == full else abs(end - node(k + n)) <= tol):
                break
        else:
            die('the code curve: no step fits at node %d' % k)
        if not runs or runs[-1][0] != n or runs[-1][2] != scale:
            runs.append((n, 0, scale, []))
        runs[-1][3].append(d)
        nodes += got
        k, acc = k + n, end
    nodes += [acc] * (last - full + 1)
    table += [(n, len(d), s, d) for n, _, s, d in runs] + [(last - full + 2, 1, 0, [0])]
    latch, steps = [0], []
    for x in latch_pos(p)[1:]:
        steps.append(half_up(out(x)) - latch[-1])
        latch.append(latch[-1] + steps[-1])
    if not all(0 <= d <= 255 for d in steps):
        die('the code curve steps outside a byte in the latch')
    return table, [(1, len(steps), 1, steps), (1, 1, 0, [0])], latch, nodes


def gamma_cuts(p, name):
    """the cut before the table that leaves white as the cut c / 256 behind it"""
    m, res = Model(p), []
    for c in range(256):
        lo, hi = 0.0, 1.0
        for _ in range(50):
            mid = (lo + hi) / 2
            lo, hi = (mid, hi) if m.table(name, mid) < 1 - c / 256 else (lo, mid)
        res.append(min(255, half_up(256 * (1 - hi))))
    return res


# the input gamma streams: a node's step grows by code - IG_LESS; IG_NEW = the step itself follows, 12 bits
IG_LESS, IG_NEW = 1, 15
IG_WRAP = 1 << 12


def ig_pack(ig):
    """lin_ig()'s bytes as srgb.c unpacks them: codes of 4 bits, the high half first, then the two thresholds"""
    codes, v, d = [], 0, 0
    nodes = [n for a, b, c in zip(ig[0:-2:3], ig[1:-2:3], ig[2:-2:3]) for n in (a << 4 | b >> 4, (b & 15) << 8 | c)]
    for n in nodes:
        step = (n - v) % IG_WRAP
        grow = (step - d + IG_LESS) % IG_WRAP
        codes += [grow] if grow < IG_NEW else [IG_NEW, step >> 8, step >> 4 & 15, step & 15]
        v, d = n, step
    codes += [0] * (len(codes) % 2)
    return [a << 4 | b for a, b in zip(codes[0::2], codes[1::2])] + ig[-2:]


def cut_steps(cuts):
    """gamma_cuts() as the cuts past which the map runs one ahead, and one behind (two lists)"""
    d = [b - a for a, b in zip(cuts, cuts[1:])]
    if cuts[0] != 0 or min(d) < 0 or max(d) > 2:
        die('a cut map with a step the lists cannot hold')
    return [[i for i, x in enumerate(d) if x == s] for s in (2, 0)]


def cut_rows(cuts):
    """{table: its two lists}, all filled up to one length with 255, which no cut is past"""
    r = {c: cut_steps(v) for c, v in cuts.items()}
    n = max(len(x) for v in r.values() for x in v)
    return n, {c: [x + [255] * (n - len(x)) for x in v] for c, v in r.items()}


def c_lines(vals, fmt):
    return '\n'.join('\t' + ' '.join(fmt % v + ',' for v in vals[i:i + 16]) for i in range(0, len(vals), 16)).rstrip(',')


OG_OPEN = {'table': 'COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL | COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_ON'}
OG_OPEN['latch'] = OG_OPEN['table'] + ' | COLOR_GAMMA_CTRL_GAMMA_SRAM_LATCH_SEL_LATCH'


def srgb_parts(og):
    """(parts of the table, of the latch) as srgb.c streams them: (words a step, steps, scale, steps' bytes)"""
    if og[1] % 2:
        die('the first sRGB knot is odd')
    table, k = [(FIRST_NODE - 1, 1, 0, [0]), (1, 1, 32, [og[1] // 2])], 0
    for c, n in og[2]:
        for m in ([c // 2, c - c // 2] if n == 16 else [c]):       # the long part in two: 2 ms a part at most
            table.append((n, m, 16 // n, og[3][k:k + m]))
            k += m
    return table + [(2, 1, 0, [0])], [(1, len(og[0]) - 1, 16 >> LATCH_FRAC, og[0][1:]), (1, 1, 0, [0])]


def stream(groups):
    """the C lines and the size of an output gamma stream: groups of (name, parts); the first byte is the size"""
    size = 1 + sum(4 + n for _, parts in groups for _, n, _, _ in parts)
    if size >= 0xFE:
        die('an output gamma stream of %d bytes' % size)
    return size, '\t/* bytes */\n\t%du,\n' % size + ',\n'.join(
        '\t/* %s, %d x %d words */\n\t%s, %du, %du, %du,\n%s' % (
            name, n, words, OG_OPEN[name] if k == 0 else '0u', words, scale, n, c_lines(steps, '%du'))
        for name, parts in groups for k, (words, n, scale, steps) in enumerate(parts))


def hdr_groups(h):
    return [('table', h[0]), ('latch', h[1])]


def ig_kinds(igs):
    """the names of the input gammas every image has, and of those with an HDR input"""
    return [c for c in igs if c not in HDR], HDR


def gen_srgb_h(p, igs, og, tabs, cuts, hdr, code):
    """igs: {name: lin_ig()} of the input gammas in their order, tabs: {name: choice_nodes()}"""
    table, latch = srgb_parts(og)
    sizes = [stream([('table', table), ('latch', latch)])[0]] + [stream([('table', tabs[c][0])])[0] for c in TABLES]
    hsizes = [stream(hdr_groups(hdr[c]))[0] for c in HDR]
    csize = stream(hdr_groups(code))[0]
    sh = [half_up(p[k] * 100) - 100 for _, k in GAMMAS]
    return (HDR_H + '/*\n * Generated by tools/gen_colour_curves.py from spec/colour/curves.tsv; do not edit.\n'
            ' * The curves of the colour preset sRGB and of the gamma choices (design:colour "Colour presets",\n'
            ' * "Gamma") as ip/colour/srgb.c loads them: input gamma streams (code to linear light), output\n'
            ' * gamma streams (to the panel code): latch words and table nodes as steps of one byte.\n */\n'
            '#ifndef %s\n#define %s\n\n#include <stdint.h>\n\n#include "ip/colour/colour_pipe.h"\n'
            '#include "ip/colour/colour_curves.h" /* enum colour_curve */\n#include "lib/calib_image.h"\n#include "lib/colour_image.h"\n'
            '#include "port/compiler.h"\n\n'
            '/* the gamma choices: the light law of the picture (spec/colour/curves.tsv gamma_choice_*) */\n'
            'enum colour_gamma_choice {\n\tCOLOUR_GAMMA_NATIVE, /* no table: the panel, under the preset sRGB its sRGB decoding */\n'
            '\tCOLOUR_GAMMA_LOW, /* %s */\n\tCOLOUR_GAMMA_MID, /* %s, the panel\'s own: no table but under the preset sRGB */\n'
            '\tCOLOUR_GAMMA_HIGH, /* %s */\n\tCOLOUR_GAMMA_SRGB, /* the sRGB decoding */\n\tCOLOUR_GAMMA_CHOICES,\n};\n\n'
            '/* the high byte of VCP 0x72 for the power laws: gamma x 100 - 100 (spec/ddcci/README.md "Gamma") */\n'
            '#define COLOUR_GAMMA_LOW_VCP %du\n#define COLOUR_GAMMA_MID_VCP %du\n#define COLOUR_GAMMA_HIGH_VCP %du\n\n'
            '/* what the stages hold: an output gamma table alone, or the chain of the preset sRGB */\n'
            'enum colour_form_tables {\n\tCOLOUR_TABLES_NONE,\n\tCOLOUR_TABLES_LOW, /* gamma tables alone */\n\tCOLOUR_TABLES_HIGH,\n'
            '\tCOLOUR_TABLES_SRGB,\n\tCOLOUR_TABLES_CAL_A, /* a stored table alone, one code for each of its two places */\n'
            '\tCOLOUR_TABLES_CAL_B,\n\tCOLOUR_TABLES_LIGHT, /* the first one with the matrix in linear light */\n'
            '\t/* a stored table with a matrix, as CAL_A and CAL_B */\n\tCOLOUR_TABLES_CAL_MX_A = COLOUR_TABLES_LIGHT,\n'
            '\tCOLOUR_TABLES_CAL_MX_B,\n\tCOLOUR_TABLES_CHAIN, /* the preset sRGB with its own decoding, then the other laws */\n'
            '\tCOLOUR_TABLES_CHAIN_LOW,\n\tCOLOUR_TABLES_CHAIN_MID,\n\tCOLOUR_TABLES_CHAIN_HIGH,\n'
            '\tCOLOUR_TABLES_HDR, /* the chain of an HDR signal (design:hdr): PQ */\n'
            '\tCOLOUR_TABLES_HLG = COLOUR_TABLES_HDR + COLOUR_CURVE_HLG,\n\tCOLOUR_TABLES_FORMS,\n};\n\n'
            '#define COLOUR_TABLES_ALONE (COLOUR_TABLES_CAL_A - COLOUR_TABLES_LOW)\n'
            '/* the forms this image has */\n#if SILMA_HDR_IN\n#define COLOUR_TABLES_END COLOUR_TABLES_FORMS\n#else\n'
            '#define COLOUR_TABLES_END COLOUR_TABLES_HDR\n#endif\n'
            '#define COLOUR_TABLES_CHAINS (COLOUR_TABLES_END - COLOUR_TABLES_CHAIN)\n\n'
            '/* bytes of an input gamma load */\n'
            '#define SRGB_IG_STREAM ((COLOUR_IG_NODES + COLOUR_IG_PAD_NODES) / COLOUR_IG_PACK_NODES * '
            'COLOUR_IG_PACK_BYTES)\n'
            '/* bytes of the longest output gamma stream */\n#define SRGB_OG_MAX %du\n\n'
            '/*\n * the input gammas: a code of 4 bits for each node, the high half of a byte first, then in whole bytes\n'
            ' * the last nodes in the fine and the middle scale. A node is the one before plus a step, which grows by the code less\n'
            ' * SRGB_IG_LESS; behind the code SRGB_IG_NEW three more hold the 12 bits of the step itself. The sums\n'
            ' * wrap at 12 bits.\n */\n#define SRGB_IG_LESS %du\n#define SRGB_IG_NEW %du\n'
            '%s#if SILMA_HDR_IN\n%s#endif\n'
            '/*\n * the output gammas: the size of the stream, then parts: the control byte that opens the port (0 = it\n'
            ' * goes on), words a step, the sixteenths of a 12-bit code a word grows by for each unit of a step,\n'
            ' * the count of steps, the steps. A table with its pad word starts at 0, so does the latch after it\n'
            ' * (spec/colour/curves.tsv lin_og_first_node, pcm_latch_*): the chain, then the tables alone\n */\n'
            '%s#if SILMA_HDR_IN\n%s#endif\n\n'
            '/*\n * where a stored table with a matrix is read: a stream as above, but its values are sixteenths of a\n'
            ' * 12-bit signal code of the sRGB law, so the high byte is the point of the table\n */\n'
            '#if SILMA_CALIB\nextern const uint8_t CODE code_og[%du];\n#endif\n\n'
            '/*\n * The cut of a gain before a table alone that leaves white as another cut behind it, both in\n'
            ' * 1 / COLOUR_PRESET_CUT_ONE: that other cut, one more for each entry of the first list it is past,\n'
            ' * one less for each of the second. 255 fills a list up.\n */\n'
            '#define GAMMA_CUT_STEPS %du\n'
            'extern const uint8_t CODE gamma_cut[COLOUR_TABLES_ALONE][2][GAMMA_CUT_STEPS];\n\n#endif /* %s */\n'
            % (SRGB_GUARD, SRGB_GUARD, *[p[k] for _, k in GAMMAS], *sh, max(sizes + hsizes + [csize]), IG_LESS, IG_NEW,
               *[''.join('extern const uint8_t CODE %s_ig[%du];\n' % (c, len(ig_pack(igs[c]))) for c in k) for k in ig_kinds(igs)],
               ''.join('extern const uint8_t CODE %s_og[%du];\n' % (c, n) for c, n in zip((SRGB,) + TABLES, sizes)),
               ''.join('extern const uint8_t CODE %s_og[%du];\n' % (c, n) for c, n in zip(HDR, hsizes)), csize, cut_rows(cuts)[0], SRGB_GUARD))


def gen_srgb_c(igs, og, tabs, cuts, hdr, code):
    table, latch = srgb_parts(og)
    ogs = [(SRGB, [('table', table), ('latch', latch)])] + [(c, [('table', tabs[c][0])]) for c in TABLES]
    igt = [''.join('const uint8_t CODE %s_ig[%du] = {\n%s\n};\n\n' % (c, len(ig_pack(igs[c])), c_lines(ig_pack(igs[c]), '0x%02Xu')) for c in k)
           for k in ig_kinds(igs)]
    return (HDR_C + '/*\n * Generated by tools/gen_colour_curves.py from spec/colour/curves.tsv; do not edit.\n'
            ' * The curves of the colour preset sRGB and of the gamma choices (ip/colour/colour_srgb.h).\n */\n\n'
            '#include "chip_fields.h"\n#include "ip/colour/colour_srgb.h"\n#include "ip/colour/srgb.h"\n\n#if COLOUR_SRGB_IMAGE\n'
            '%s#if SILMA_HDR_IN\n%s#endif\n\n%s#if SILMA_HDR_IN\n%s#endif\n\n#if SILMA_CALIB\nconst uint8_t CODE code_og[%du] = {\n%s\n};\n#endif\n\n'
            'const uint8_t CODE gamma_cut[COLOUR_TABLES_ALONE][2][GAMMA_CUT_STEPS] = {\n%s\n};\n#endif /* COLOUR_SRGB_IMAGE */\n'
            % (*igt,
               ''.join('const uint8_t CODE %s_og[%du] = {\n%s\n};\n\n' % ((c,) + stream(g)) for c, g in ogs),
               ''.join('const uint8_t CODE %s_og[%du] = {\n%s\n};\n\n' % ((c,) + stream(hdr_groups(hdr[c]))) for c in HDR), *stream(hdr_groups(code)),
               ',\n'.join('\t/* %s */\n\t{\n%s\n\t}' % (
                   c, ',\n'.join('\t{ %s }' % ', '.join('%du' % v for v in x) for x in cut_rows(cuts)[1][c])) for c in TABLES)))


def gen_srgb_vec(igs, og, tabs, hdr, code):
    return (HDR_H + '/*\n * Generated by tools/gen_colour_curves.py from spec/colour/curves.tsv; do not edit.\n'
            ' * Host-test vectors of colour_srgb_load(): FNV-1a 32 hashes of the input gamma streams, the latch\n'
            ' * words and the table nodes (words: two bytes each, low byte first), and a few nodes.\n */\n'
            '#ifndef SILMA_TESTS_HOST_COLOUR_SRGB_VECTORS_H\n#define SILMA_TESTS_HOST_COLOUR_SRGB_VECTORS_H\n\n'
            'static const uint32_t srgb_vec_ig_fnv[%d] = { %s };\n'
            '/* the two thresholds behind each */\nstatic const uint8_t srgb_vec_ig_last[%d][2] = { %s };\n'
            '#define SRGB_VEC_LATCH_FNV 0x%08Xu\n#define SRGB_VEC_NODE_FNV 0x%08Xu\n'
            '/* parts of the output gamma load */\n#define SRGB_VEC_PARTS %du\n'
            '#define SRGB_VEC_NODE8 %du\n#define SRGB_VEC_NODE500 %du\n#define SRGB_VEC_NODE_ONE %du\n'
            '/* the tables alone: the hash of the nodes, the parts, node 512 */\n'
            'static const uint32_t gamma_vec_fnv[%d] = { %s };\n'
            'static const uint8_t gamma_vec_parts[%d] = { %s };\n'
            'static const uint16_t gamma_vec_node512[%d] = { %s };\n'
            '/* the HDR chains: the hashes of the latch and of the nodes, the parts */\n'
            'static const uint32_t hdr_vec_latch_fnv[%d] = { %s };\n'
            'static const uint32_t hdr_vec_node_fnv[%d] = { %s };\n'
            'static const uint8_t hdr_vec_parts[%d] = { %s };\n'
            '/* the places of a stored table with a matrix: the hashes of its latch and of its nodes */\n'
            '#define CODE_VEC_LATCH_FNV 0x%08Xu\n#define CODE_VEC_NODE_FNV 0x%08Xu\n\n'
            '#endif /* SILMA_TESTS_HOST_COLOUR_SRGB_VECTORS_H */\n'
            % (len(igs), ', '.join('0x%08Xu' % fnv8(v[:-2]) for v in igs.values()),
               len(igs), ', '.join('{ %du, %du }' % tuple(v[-2:]) for v in igs.values()), fnv(og[4]), fnv(og[5]),
               sum(map(len, srgb_parts(og))), og[5][8], og[5][500], og[5][1000],
               len(TABLES), ', '.join('0x%08Xu' % fnv(tabs[c][1]) for c in TABLES),
               len(TABLES), ', '.join('%du' % len(tabs[c][0]) for c in TABLES),
               len(TABLES), ', '.join('%du' % tabs[c][1][512] for c in TABLES),
               len(HDR), ', '.join('0x%08Xu' % fnv(hdr[c][2]) for c in HDR),
               len(HDR), ', '.join('0x%08Xu' % fnv(hdr[c][3]) for c in HDR),
               len(HDR), ', '.join('%du' % (len(hdr[c][0]) + len(hdr[c][1])) for c in HDR),
               fnv(code[2]), fnv(code[3])))


def gen_lin_h(p):
    """the part of colour_curves.h for the linear-light chain"""
    return ('/*\n * The linear-light chain (design:hdr), rows in the order of enum colour_curve: the input gamma\n'
            ' * load of colour_ig_lin() and the output gamma of colour_gamma_lin(), the latch words and the\n'
            ' * knots from node COLOUR_LIN_FIRST_NODE (the first knot, then steps as above), one every\n'
            ' * COLOUR_LIN_KNOT_STEP nodes for COLOUR_LIN_STEPS_LO steps, then every\n'
            ' * COLOUR_CURVE_KNOT_STEP nodes.\n */\n'
            '/* packed stream bytes of one input gamma load */\n'
            '#define COLOUR_LIN_IG_STREAM ((COLOUR_IG_NODES + COLOUR_IG_PAD_NODES) / COLOUR_IG_PACK_NODES * '
            'COLOUR_IG_PACK_BYTES)\n'
            '/* the stream, then the low and the high threshold */\n'
            '#define COLOUR_LIN_IG_BYTES (COLOUR_LIN_IG_STREAM + 2u)\n'
            '/* first table node (spec/colour/curves.tsv lin_og_first_node) */\n'
            '#define COLOUR_LIN_FIRST_NODE (COLOUR_PCM_LATCH_END / COLOUR_GAMMA_NODE_STEP)\n'
            '/* nodes between two of the first knots (spec/colour/curves.tsv lin_og_knot_step) */\n'
            '#define COLOUR_LIN_KNOT_STEP %du\n'
            '/* steps of COLOUR_LIN_KNOT_STEP nodes (lin_og_steps_lo) */\n'
            '#define COLOUR_LIN_STEPS_LO %du\n'
            '/* all steps of one curve (lin_og_steps) */\n'
            '#define COLOUR_LIN_STEPS %du\n\n'
            'extern const uint8_t CODE colour_lin_ig[COLOUR_CURVES][COLOUR_LIN_IG_BYTES];\n'
            'extern const uint16_t CODE colour_lin_latch[COLOUR_CURVES][COLOUR_PCM_LATCH_NODES];\n'
            'extern const uint16_t CODE colour_lin_first[COLOUR_CURVES];\n'
            'extern const uint8_t CODE colour_lin_steps[COLOUR_CURVES][COLOUR_LIN_STEPS];\n\n'
            % (int(p['lin_og_knot_step']), int(p['lin_og_steps_lo']), int(p['lin_og_steps'])))


def gen_h(p):
    out = (HDR_H + '/*\n * Generated by tools/gen_colour_curves.py from spec/colour/curves.tsv; do not edit.\n'
            ' * Computed tone-map curves of the output gamma table (design:hdr): one knot every\n'
            ' * COLOUR_CURVE_KNOT_STEP nodes, stored as knot-to-knot steps of the 12-bit output code, one\n'
            ' * byte each (the first byte is the knot of node 0); ip/colour/colour.c colour_gamma_curve()\n'
            ' * rebuilds the nodes between the knots.\n */\n'
            '#ifndef %s\n#define %s\n\n#include <stdint.h>\n\n#include "ip/colour/colour_pipe.h"\n'
            '#include "port/compiler.h"\n\n'
            '/* nodes between two knots (spec/colour/curves.tsv curve_knot_step) */\n'
            '#define COLOUR_CURVE_KNOT_STEP %du\n'
            '/* knots of one curve (spec/colour/curves.tsv curve_knots) */\n'
            '#define COLOUR_CURVE_KNOTS ((COLOUR_GAMMA_NODES - 1u) / COLOUR_CURVE_KNOT_STEP + 1u)\n\n'
            '/* the curves, in the order of the rows of colour_curve_steps[] */\n'
            'enum colour_curve {\n\tCOLOUR_CURVE_PQ,  /* PQ (ST 2084) through the BT.2390 tone map */\n'
            '\tCOLOUR_CURVE_HLG, /* HLG (BT.2100) with the system gamma of the panel peak */\n'
            '\tCOLOUR_CURVES,\n};\n\n'
            'extern const uint8_t CODE colour_curve_steps[COLOUR_CURVES][COLOUR_CURVE_KNOTS];\n\n@LIN@#endif /* %s */\n'
            % (GUARD, GUARD, int(p['curve_knot_step']), GUARD))
    return out.replace('@LIN@', gen_lin_h(p))


def c_rows(vals, fmt, what):
    """one row of a table per curve, 16 values a line: vals = {curve: list}, what = {curve: comment}"""
    parts = []
    for c in CURVES:
        lines = [' '.join(fmt % v + ',' for v in vals[c][i:i + 16]) for i in range(0, len(vals[c]), 16)]
        parts.append('\t/* %s */\n\t{\n\t\t%s\n\t}' % (what[c], '\n\t\t'.join(lines).rstrip(',')))
    return ',\n'.join(parts)


def gen_lin_c(lin):
    ig = c_rows({c: lin[c][0] for c in CURVES}, '0x%02Xu',
                {c: '%s: thresholds %d, %d' % (c.upper(), lin[c][0][-2], lin[c][0][-1]) for c in CURVES})
    la = c_rows({c: lin[c][1][0] for c in CURVES}, '%du', {c: c.upper() for c in CURVES})
    st = c_rows({c: lin[c][1][2] for c in CURVES}, '%du',
                {c: '%s: interpolated nodes within %d code(s) of the curve' % (c.upper(), lin[c][1][4])
                 for c in CURVES})
    return ('\n/* the linear-light chain: the input gamma stream and thresholds */\n'
            'const uint8_t CODE colour_lin_ig[COLOUR_CURVES][COLOUR_LIN_IG_BYTES] = {\n%s\n};\n\n'
            '/* the latch words of its output gamma (14 bits) */\n'
            'const uint16_t CODE colour_lin_latch[COLOUR_CURVES][COLOUR_PCM_LATCH_NODES] = {\n%s\n};\n\n'
            '/* the knot at node COLOUR_LIN_FIRST_NODE (12-bit output code) */\n'
            'const uint16_t CODE colour_lin_first[COLOUR_CURVES] = { %s };\n\n'
            '/* the steps from it */\n'
            'const uint8_t CODE colour_lin_steps[COLOUR_CURVES][COLOUR_LIN_STEPS] = {\n%s\n};\n'
            % (ig, la, ', '.join('%du' % lin[c][1][1] for c in CURVES), st))


def gen_c(p, res, lin):
    parts = []
    for c in CURVES:
        deltas, knots, _, err = res[c]
        lines = ['\t/* %s: last knot %d, interpolated nodes within %d code(s) of the curve */' % (
            c.upper(), knots[-1], err), '\t{']
        for i in range(0, len(deltas), 16):
            lines.append('\t\t/* knots %d-%d */' % (i, min(i + 15, len(deltas) - 1)))
            lines.append('\t\t' + ' '.join('%du,' % d for d in deltas[i:i + 16]))
        lines[-1] = lines[-1].rstrip(',')
        lines.append('\t},')
        parts.append('\n'.join(lines))
    body = '\n'.join(parts).rstrip(',')
    return (HDR_C + '/*\n * Generated by tools/gen_colour_curves.py from spec/colour/curves.tsv; do not edit.\n'
            ' * Knot-to-knot steps of the computed tone-map curves (12-bit output codes).\n */\n\n'
            '#include "ip/colour/colour_curves.h"\n\n'
            'const uint8_t CODE colour_curve_steps[COLOUR_CURVES][COLOUR_CURVE_KNOTS] = {\n%s\n};\n' % body
            + gen_lin_c(lin))


SPOTS = (0, 1, 2, 3, 4, 5, 6, 7, 8, 63, 64, 65, 127, 128, 129, 255, 256, 257, 511, 512, 513, 640, 700, 760, 767, 768,
         769, 1015, 1016, 1017, 1018, 1019, 1020, 1021, 1022, 1023, 1024)


LIN_SPOTS = (0, 7, 8, 9, 10, 11, 12, 37, 38, 39, 40, 41, 42, 43, 44, 45, 255, 256, 257, 512, 768, 1020, 1021, 1023,
             1024)


def fnv(nodes):
    """FNV-1a 32 over the node values, two bytes each, low byte first"""
    h = 0x811C9DC5
    for v in nodes:
        for b in (v & 0xFF, v >> 8):
            h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


def fnv8(data):
    """FNV-1a 32 over bytes"""
    h = 0x811C9DC5
    for b in data:
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


def gen_vec(p, res, lin):
    shift = int(p['gamma_out_bits']) - int(p['gamma_in_bits'])
    nodes = {c: [v << shift for v in res[c][2]] for c in CURVES}
    lnodes = {c: [v << shift for v in lin[c][1][3]] for c in CURVES}
    lspots = ',\n'.join('\t{ %s }' % ', '.join('%du' % lnodes[c][k] for k in LIN_SPOTS) for c in CURVES)
    spots = ',\n'.join('\t{ %s }' % ', '.join('%du' % nodes[c][k] for k in SPOTS) for c in CURVES)
    return (HDR_H + '/*\n * Generated by tools/gen_colour_curves.py from spec/colour/curves.tsv; do not edit.\n'
            ' * Host-test vectors of colour_gamma_curve(): the node values (14 bits) the generator computes\n'
            ' * for a few nodes, and an FNV-1a 32 hash over all 1025 nodes (two bytes each, low byte first).\n'
            ' */\n#ifndef SILMA_TESTS_HOST_COLOUR_CURVE_VECTORS_H\n#define SILMA_TESTS_HOST_COLOUR_CURVE_VECTORS_H\n\n'
            '#define CURVE_VEC_SPOTS %du\n\n'
            'static const uint16_t curve_vec_k[CURVE_VEC_SPOTS] = { %s };\n\n'
            'static const uint16_t curve_vec_node[%d][CURVE_VEC_SPOTS] = {\n%s\n};\n\n'
            'static const uint32_t curve_vec_fnv[%d] = { %s };\n\n'
            '/*\n * colour_gamma_lin(): nodes, their hash and the hash of the latch words; colour_ig_lin(): the\n'
            ' * hash of the stream bytes and the two thresholds\n */\n'
            '#define LIN_VEC_SPOTS %du\n'
            '/* linear light 1.0 on the 12-bit scale (spec/colour/curves.tsv lin_ig_out_full) */\n'
            '#define LIN_VEC_ONE %du\n\n'
            'static const uint16_t lin_vec_k[LIN_VEC_SPOTS] = { %s };\n\n'
            'static const uint16_t lin_vec_node[%d][LIN_VEC_SPOTS] = {\n%s\n};\n\n'
            'static const uint32_t lin_vec_fnv[%d] = { %s };\n\n'
            'static const uint32_t lin_vec_latch_fnv[%d] = { %s };\n\n'
            'static const uint32_t lin_vec_ig_fnv[%d] = { %s };\n\n'
            '#endif /* SILMA_TESTS_HOST_COLOUR_CURVE_VECTORS_H */\n'
            % (len(SPOTS), ', '.join('%du' % k for k in SPOTS), len(CURVES), spots, len(CURVES),
               ', '.join('0x%08Xu' % fnv(nodes[c]) for c in CURVES),
               len(LIN_SPOTS), int(p['lin_ig_out_full']), ', '.join('%du' % k for k in LIN_SPOTS), len(CURVES), lspots,
               len(CURVES), ', '.join('0x%08Xu' % fnv(lnodes[c]) for c in CURVES),
               len(CURVES), ', '.join('0x%08Xu' % fnv(lin[c][1][0]) for c in CURVES),
               len(CURVES), ', '.join('0x%08Xu' % fnv8(lin[c][0]) for c in CURVES)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if the committed files are stale')
    ap.add_argument('--nodes', choices=CURVES + LIN + (SRGB + '_lin',) + TABLES, help='print the node values (14 bits) of one curve')
    ap.add_argument('--ig', choices=LIN + (SRGB + '_lin',) + tuple(c + '_lin' for c, _ in GAMMAS), help='print the input gamma bytes of one linear-light curve')
    ap.add_argument('--latch', choices=LIN + (SRGB + '_lin',), help='print the latch words of one linear-light curve')
    ap.add_argument('--hdr', choices=[c + k for c in HDR for k in ('_latch', '_nodes')], help='print the words of the output gamma of an HDR chain')
    ap.add_argument('--cuts', choices=TABLES, help='print the cut map of one gamma table')
    a = ap.parse_args()
    p = load()
    check_peak(p)
    res = build(p)
    lin = build_lin(p)
    igs = {c: lin_ig(p, c) for c in (SRGB,) + tuple(g for g, _ in GAMMAS) + HDR}
    hdr = {c: hdr_og(p, c) for c in HDR}
    code = code_og(p)
    sig, sog = igs[SRGB], srgb_og(p)
    tabs = {c: choice_nodes(p, c) for c in TABLES}
    if a.hdr:
        sys.stdout.write(''.join('%d\n' % v for v in hdr[a.hdr[:-6]][2 if a.hdr.endswith('_latch') else 3]))
        return
    if a.cuts or a.nodes in TABLES or (a.ig and a.ig[:-len('_lin')] in igs and a.ig not in LIN):
        sys.stdout.write(''.join('%d\n' % v for v in (
            gamma_cuts(p, a.cuts) if a.cuts else tabs[a.nodes][1] if a.nodes else igs[a.ig[:-len('_lin')]])))
        return
    if SRGB + '_lin' in (a.ig, a.latch, a.nodes):
        sys.stdout.write(''.join('%d\n' % v for v in (sig if a.ig else sog[4] if a.latch else sog[5])))
        return
    if a.ig or a.latch:
        ig, og = lin[(a.ig or a.latch)[:-len('_lin')]]
        sys.stdout.write(''.join('%d\n' % v for v in (ig if a.ig else og[0])))
        return
    if a.nodes:
        shift = int(p['gamma_out_bits']) - int(p['gamma_in_bits'])
        sys.stdout.write(''.join('%d\n' % (v << shift) for v in (
            lin[a.nodes[:-len('_lin')]][1][3] if a.nodes in LIN else res[a.nodes][2])))
        return
    cuts = {c: gamma_cuts(p, c) for c in TABLES}
    files = cfmt.format_generated({'ip/colour/colour_curves.h': gen_h(p),
                                   'ip/colour/colour_curves.c': gen_c(p, res, lin),
                                   'tests/host/colour_curve_vectors.h': gen_vec(p, res, lin),
                                   'ip/colour/colour_srgb.h': gen_srgb_h(p, igs, sog, tabs, cuts, hdr, code),
                                   'ip/colour/colour_srgb.c': gen_srgb_c(igs, sog, tabs, cuts, hdr, code),
                                   'tests/host/colour_srgb_vectors.h': gen_srgb_vec(igs, sog, tabs, hdr, code)},
                                  'gen_colour_curves')
    n = sum(len(res[c][0]) + len(lin[c][0]) + 2 * len(lin[c][1][0]) + 2 + len(lin[c][1][2]) for c in CURVES)
    if a.check:
        bad = [k for k, t in files.items()
               if not os.path.exists(os.path.join(ROOT, k)) or cfmt.squash(open(os.path.join(ROOT, k)).read()) != cfmt.squash(t)]
        if bad:
            die('stale: %s (run: make curves)' % ', '.join(bad))
        print('gen_colour_curves: %d curves, %d table bytes: fresh' % (len(CURVES), n))
        return
    for k, t in files.items():
        with open(os.path.join(ROOT, k), 'w') as f:
            f.write(t)
    print('gen_colour_curves: wrote %s, %d table bytes; max interpolation error %s' % (
        ', '.join(files), n, ', '.join('%s %d' % (c, max(res[c][3], lin[c][1][4])) for c in CURVES)))


if __name__ == '__main__':
    main()
