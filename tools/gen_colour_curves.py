#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_colour_curves.py [--check] [--nodes CURVE]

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
--check compares the committed files with a fresh generation (whitespace ignored). The host-test vectors (a few
node values and a hash of all nodes, tests/host/colour_curve_vectors.h) come from the same computation.
--nodes CURVE prints the 1025 node values (14 bits) colour_gamma_curve() writes for CURVE (pq or hlg), one per
line: the input of the D CRC models (bench expectations, emu2).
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

SPEC = os.path.join('spec', 'colour', 'curves.tsv')
PIPE = os.path.join('spec', 'colour', 'pipe.tsv')
CURVES = ('pq', 'hlg')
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
            'curve_interp_tol', 'gamma_nodes', 'gamma_node_step')
    for k in need:
        if k not in env:
            die('%s: no row %s' % (SPEC, k))
    return env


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

    def hlg(self, e):
        """inverse HLG OETF, the system gamma of a tone_panel_peak display per channel, the panel encoding"""
        p = self.p
        if e <= 0.5:
            s = e * e / 3
        else:
            s = (math.exp((e - p['hlg_c']) / p['hlg_a']) + p['hlg_b']) / 12
        gam = p['hlg_gamma_nominal'] + p['hlg_gamma_slope'] * math.log10(p['tone_panel_peak'] / p['hlg_gamma_ref'])
        return min(s, 1.0) ** (gam / p['tone_panel_gamma'])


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
        if err > p['curve_interp_tol']:
            die('curve %s: an interpolated node misses the curve by %d codes (tolerance %d)' % (
                c, err, p['curve_interp_tol']))
        res[c] = (deltas, knots, got, err)
    return res


def gen_h(p):
    return (HDR_H + '/*\n * Generated by tools/gen_colour_curves.py from spec/colour/curves.tsv; do not edit.\n'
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
            'extern const uint8_t CODE colour_curve_steps[COLOUR_CURVES][COLOUR_CURVE_KNOTS];\n\n#endif /* %s */\n'
            % (GUARD, GUARD, int(p['curve_knot_step']), GUARD))


def gen_c(p, res):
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
            'const uint8_t CODE colour_curve_steps[COLOUR_CURVES][COLOUR_CURVE_KNOTS] = {\n%s\n};\n' % body)


SPOTS = (0, 1, 2, 3, 4, 5, 6, 7, 8, 63, 64, 65, 127, 128, 129, 255, 256, 257, 511, 512, 513, 640, 700, 760, 767, 768,
         769, 1015, 1016, 1017, 1018, 1019, 1020, 1021, 1022, 1023, 1024)


def fnv(nodes):
    """FNV-1a 32 over the node values, two bytes each, low byte first"""
    h = 0x811C9DC5
    for v in nodes:
        for b in (v & 0xFF, v >> 8):
            h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


def gen_vec(p, res):
    shift = int(p['gamma_out_bits']) - int(p['gamma_in_bits'])
    nodes = {c: [v << shift for v in res[c][2]] for c in CURVES}
    spots = ',\n'.join('\t{ %s }' % ', '.join('%du' % nodes[c][k] for k in SPOTS) for c in CURVES)
    return (HDR_H + '/*\n * Generated by tools/gen_colour_curves.py from spec/colour/curves.tsv; do not edit.\n'
            ' * Host-test vectors of colour_gamma_curve(): the node values (14 bits) the generator computes\n'
            ' * for a few nodes, and an FNV-1a 32 hash over all 1025 nodes (two bytes each, low byte first).\n'
            ' */\n#ifndef SILMA_TESTS_HOST_COLOUR_CURVE_VECTORS_H\n#define SILMA_TESTS_HOST_COLOUR_CURVE_VECTORS_H\n\n'
            '#define CURVE_VEC_SPOTS %du\n\n'
            'static const uint16_t curve_vec_k[CURVE_VEC_SPOTS] = { %s };\n\n'
            'static const uint16_t curve_vec_node[%d][CURVE_VEC_SPOTS] = {\n%s\n};\n\n'
            'static const uint32_t curve_vec_fnv[%d] = { %s };\n\n'
            '#endif /* SILMA_TESTS_HOST_COLOUR_CURVE_VECTORS_H */\n'
            % (len(SPOTS), ', '.join('%du' % k for k in SPOTS), len(CURVES), spots, len(CURVES),
               ', '.join('0x%08Xu' % fnv(nodes[c]) for c in CURVES)))


def squash(t):
    return re.sub(r'\s+', '', t)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if the committed files are stale')
    ap.add_argument('--nodes', choices=CURVES, help='print the node values (14 bits) of one curve')
    a = ap.parse_args()
    p = load()
    res = build(p)
    if a.nodes:
        shift = int(p['gamma_out_bits']) - int(p['gamma_in_bits'])
        sys.stdout.write(''.join('%d\n' % (v << shift) for v in res[a.nodes][2]))
        return
    files = cfmt.format_generated({'ip/colour/colour_curves.h': gen_h(p),
                                   'ip/colour/colour_curves.c': gen_c(p, res),
                                   'tests/host/colour_curve_vectors.h': gen_vec(p, res)},
                                  'gen_colour_curves')
    n = sum(len(res[c][0]) for c in CURVES)
    if a.check:
        bad = [k for k, t in files.items()
               if not os.path.exists(os.path.join(ROOT, k)) or squash(open(os.path.join(ROOT, k)).read()) != squash(t)]
        if bad:
            die('stale: %s (run: make curves)' % ', '.join(bad))
        print('gen_colour_curves: %d curves, %d table bytes: fresh' % (len(CURVES), n))
        return
    for k, t in files.items():
        with open(os.path.join(ROOT, k), 'w') as f:
            f.write(t)
    print('gen_colour_curves: wrote %s, %d table bytes; max interpolation error %s' % (
        ', '.join(files), n, ', '.join('%s %d' % (c, res[c][3]) for c in CURVES)))


if __name__ == '__main__':
    main()
