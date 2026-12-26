#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_consts.py - named constants of spec rows as generated C headers.

A constant that code needs from a spec table is never typed again in C: each job below names a spec table, the rows
it takes and the header it writes. Every row becomes one '#define' with its meaning on the comment line above it.
Two table forms are read:
  - spec/panel/<panel>.tsv: path, value, meaning ('#' lines are comments); only plain numbers are taken;
  - spec/video/disp_timing.tsv: name, value, unit, meaning; the unit (ms, us, ...) ends the C name.
A value is a plain number or 'expr:<formula>' over earlier rows of the same table (+ - * / and integer factors,
'/' = integer division). A formula row is written as the C expression of the named inputs (the value it gives
is on the comment line) and every step must fit 32 bits.
The output goes through the pinned formatter (tools/style/cfmt.py); --check formats a fresh generation the same way
and compares bytes (whitespace-free compare only when no formatter is reachable, with a note).
"""
import argparse
import ast
import csv
import os
import re
import sys
import textwrap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from style import cfmt  # noqa: E402
import target  # noqa: E402

T = target.load(ROOT)
PANEL_TSV = 'spec/panel/%s.tsv' % T.panel


def panel_name():
    """maker and type of the panel: the first item of the '#@ identity:' line of its table"""
    with open(os.path.join(ROOT, PANEL_TSV)) as f:
        m = re.search(r'^#@ identity: ([^,\n]+),', f.read(), re.M)
    if not m:
        sys.exit('gen_consts: %s has no line "#@ identity: <maker and type>, ..."' % PANEL_TSV)
    return m.group(1)


COMMENT_ONE_LINE = 90         # longest note on one comment line (column limit 100 of .clang-format)
U32_TOP = 0xFFFF              # values above this get the UL suffix (SDCC int is 16 bits)
NO_UNIT = '-'
NUMBER = re.compile(r'^(0[xX][0-9A-Fa-f]+|\d+)$')
EXPR = 'expr:'
U32_END = 1 << 32             # a formula step must stay below this (unsigned long of SDCC)
OPS = {ast.Add: '+', ast.Sub: '-', ast.Mult: '*', ast.Div: '/'}
RANK = {ast.Add: 1, ast.Sub: 1, ast.Mult: 2, ast.Div: 2}   # C precedence: parentheses only where needed

# (spec table, rows (regular expression over the row key), header, name prefix, unit suffix by key, guard,
#  wide = every value UL (factors of 32-bit products; SDCC int is 16 bits), purpose)
JOBS = [
    ('spec/chip/%s/dpll_fit.tsv' % T.chip, r'dpll_icp_(mul_[abc]|div_[ab]|step|offset)|dpll_ipi_lim[123]',
     'chip/%s/chip_dpll_fit.h' % T.chip, 'CHIP_', {'dpll_ipi_lim1': 'KHZ', 'dpll_ipi_lim2': 'KHZ', 'dpll_ipi_lim3': 'KHZ'},
     'CHIP_%s_CHIP_DPLL_FIT_H' % T.chip.upper(), True,
     'Display PLL analog code fit of the chip (ip/dpll/dpll_fit.c uses it; the panel profile derives its\n'
     ' * free-run codes from the same names through chip: rows).'),
    ('spec/chip/%s/learn_grid.tsv' % T.chip, r'learn_(icp|kp|le)_(lo|mid|hi)', 'chip/%s/chip_learn_grid.h' % T.chip, 'CHIP_', {},
     'CHIP_%s_CHIP_LEARN_GRID_H' % T.chip.upper(), False,
     'Knob values of the CDR / EQ learning grid of the chip receiver PHY (ip/hdmi_rx maps a grid cell to them,\n'
     ' * design:cdr-learning).'),
    ('spec/video/disp_timing.tsv', r'\w+', 'svc/disp_timing.h', '', {}, 'SVC_DISP_TIMING_H', False,
     'Timing and value choices of the display path services (svc_disp, svc_panel).'),
    ('spec/video/rx_timing.tsv', r'\w+', 'svc/rx_timing.h', '', {}, 'SVC_RX_TIMING_H', False,
     'Timing choices of the receiver service (svc_hdmi): glitch class, timing-change debounce, link-quality\n'
     ' * monitor.'),
    ('spec/video/lq_limits.tsv', r'\w+', 'lib/lq_limits.h', 'LQ_', {}, 'LIB_LQ_LIMITS_H', False,
     'Class and limiter choices of the link-quality rule (lib/link_quality).'),
    ('spec/video/learn_limits.tsv', r'\w+', 'lib/learn_limits.h', 'LEARN_', {}, 'LIB_LEARN_LIMITS_H', False,
     'Grid, score and cache choices of the CDR / EQ learning (lib/cdr_learn, design:cdr-learning).'),
    ('spec/video/policy_limits.tsv', r'\w+', 'lib/policy_limits.h', 'POLICY_', {}, 'LIB_POLICY_LIMITS_H', True,
     'Chip and scaler limits, decision ids and search rules of the line-buffer mode policy (lib/mode_policy).'),
    ('spec/panel/%s_policy.tsv' % T.panel, r'\w+', 'panel/%s_policy.h' % T.panel, 'PANEL_POLICY_', {},
     'PANEL_%s_POLICY_H' % T.panel.upper(), True,
     'Mode policy limits of the %s panel, one set per confidence tier (lib/mode_policy reads them\n'
     ' * through board_panel.h of the board, design:panel-limits).' % panel_name()),
    ('spec/colour/dither.tsv', r'\w+', 'ip/colour/colour_dither.h', 'DITHER_', {}, 'IP_COLOUR_COLOUR_DITHER_H', False,
     'D-domain dither setting codes (ip/colour/dither.c, design:dither).'),
    ('spec/colour/range.tsv', r'\w+', 'ip/colour/colour_range.h', 'RANGE_', {}, 'IP_COLOUR_COLOUR_RANGE_H', True,
     'Input RGB quantization range settings and the limited -> full expansion codes (ip/colour, design:range).'),
    ('spec/colour/luma.tsv', r'\w+', 'ip/colour/colour_luma.h', 'LUMA_', {}, 'IP_COLOUR_COLOUR_LUMA_H', True,
     'Coefficients of the luma form of an RGB picture (ip/colour/csc.c, design:colour "Sharpness").'),
    ('spec/colour/ycc.tsv', r'\w+', 'ip/colour/colour_ycc.h', 'YCC_', {}, 'IP_COLOUR_COLOUR_YCC_H', True,
     'Coefficients of a YCbCr input (ip/colour/csc.c, design:ycc).'),
    ('spec/colour/sharp.tsv', r'\w+', 'ip/colour/colour_sharp.h', 'SHARP_', {}, 'IP_COLOUR_COLOUR_SHARP_H', False,
     'Codes and gains of the Sharpness setting (ip/colour/sharp.c, design:colour "Sharpness").'),
    ('spec/colour/contrast.tsv', r'\w+', 'ip/colour/colour_contrast.h', 'CONTRAST_', {}, 'IP_COLOUR_COLOUR_CONTRAST_H', False,
     'The Contrast setting as gain code (ip/colour/contrast.c, design:colour "Contrast").'),
    ('spec/colour/pipe.tsv', r'\w+', 'ip/colour/colour_pipe.h', 'COLOUR_', {}, 'IP_COLOUR_COLOUR_PIPE_H', False,
     'Number formats of the display colour stages (ip/colour): output gamma table, gain and offset codes.'),
    ('spec/video/avi_fields.tsv', r'\w+', 'svc/avi_fields.h', 'AVI_', {}, 'SVC_AVI_FIELDS_H', False,
     'AVI InfoFrame fields of CTA-861 the receiver service reads (svc_hdmi: colour format, pixel repetition, picture aspect).'),
    ('spec/video/hr_disp.tsv', r'\w+', 'svc/hr_disp.h', 'HR_DISP_', {}, 'SVC_HR_DISP_H', False,
     'HR block offsets of the display fields (debug-port contract; svc/svc_disp_dbg.c writes them).'),
    ('spec/video/hr_lq.tsv', r'\w+', 'svc/hr_lq.h', 'HR_LQ_', {}, 'SVC_HR_LQ_H', False,
     'HR block offsets of the link-quality fields (debug-port contract; the receiver service debug hooks write them).'),
    ('spec/video/hr_lab.tsv', r'\w+', 'svc/hr_lab.h', 'HR_LAB_', {}, 'SVC_HR_LAB_H', False,
     'HR block LAB fields: the page-1D sweep write export and its status codes (debug-port contract, LAB builds).'),
    ('spec/video/hr2.tsv', r'\w+', 'svc/hr2.h', 'HR2_', {}, 'SVC_HR2_H', False,
     'HR2 block offsets and flag bits: glitch and link-quality detail (debug-port contract, export only).'),
    ('spec/video/lab_tcrc.tsv', r'\w+', 'svc/lab_tcrc.h', 'LAB_TCRC_', {}, 'SVC_LAB_TCRC_H', False,
     'TMDS CRC-48 export block offsets, state codes and wait choices (debug-port contract, LAB builds).'),
    ('spec/video/lab_ring.tsv', r'\w+', 'svc/lab_ring.h', 'LAB_RING_', {}, 'SVC_LAB_RING_H', False,
     'Receiver event ring offsets, kinds and arming choices (debug-port contract, LAB builds).'),
    ('spec/core_test.tsv', r'\w+', 'ip/core/core_test_blk.h', 'CORE_TEST_', {}, 'IP_CORE_CORE_TEST_BLK_H', False,
     '8051 core test export block offsets, state codes, test numbers and the T2 safe list (debug-port contract,\n'
     ' * DEBUG builds, spec/core_test.md).'),
    ('spec/power/pwr_timing.tsv', r'\w+', 'svc/pwr_timing.h', 'PWR_', {}, 'SVC_PWR_TIMING_H', False,
     'Timing choices of the M2 power policy (svc_hdmi: no signal -> power saving, spec/power/power.md).'),
    ('spec/power/hr_pwr.tsv', r'\w+', 'svc/hr_pwr.h', 'HR_PWR_', {}, 'SVC_HR_PWR_H', False,
     'HR block offsets of the power-saving fields (debug-port contract; svc_hdmi writes them, spec/power/power.md).'),
    ('spec/cec/timing.tsv', r'\w+', 'hal/cec_timing.h', 'CEC_', {}, 'HAL_CEC_TIMING_H', False,
     'Times and limits of the CEC bit engine (hal/cec_isr.h, spec/cec/README.md).'),
    ('spec/cec/messages.tsv', r'\w+', 'lib/cec_words.h', 'CEC_M_', {}, 'LIB_CEC_WORDS_H', False,
     'CEC messages the display knows as a TV (lib/cec_tv.c, spec/cec/README.md "The display as a TV").'),
    ('spec/update/format.tsv', r'\w+', 'lib/upd_fmt.h', 'UPD_', {}, 'LIB_UPD_FMT_H', False,
     'Firmware update formats: image header, package, LZSS records, boot record log (spec/update/package.md,\n'
     ' * spec/update/boot.md).'),
    ('spec/update/protocol.tsv', r'\w+', 'lib/upd_proto.h', 'UPP_', {}, 'LIB_UPD_PROTO_H', False,
     'Firmware update protocol on DDC/CI: framing, VCP codes, commands, status offsets, states, errors\n'
     ' * (spec/update/protocol.md).'),
    ('spec/board/%s_update.tsv' % T.board, r'\w+', 'board/%s/upd_layout.h' % T.board, 'UPDL_', {},
     'BOARD_%s_UPD_LAYOUT_H' % T.board.upper(), True,
     'Flash layout of the firmware update on %s: loader, live slot, staging slots, boot record log\n'
     ' * (spec/update/layout.md); the allow lists of the loader and the updater.' % T.board.upper()),
]


def die(msg):
    sys.exit('gen_consts: ' + msg)


def rows_of(path):
    """[(key, value, unit, meaning)] of a spec table in file order"""
    with open(os.path.join(ROOT, path)) as f:
        lines = [ln for ln in f.read().splitlines() if ln and not ln.startswith('#')]
    out = []
    for r in csv.DictReader(lines, delimiter='\t'):
        key = r.get('path') or r.get('name')
        out.append((key, r['value'], (r.get('unit') or NO_UNIT).strip(), (r['meaning'] or '').strip()))
    return out


def formula(spec, key, text, names, lit):
    """(C expression, integer value) of an expr: formula over the rows above; every step fits 32 bits"""
    def walk(n):
        if isinstance(n, ast.BinOp) and type(n.op) in OPS:
            (lt, lv), (rt, rv) = walk(n.left), walk(n.right)
            v = {ast.Add: lv + rv, ast.Sub: lv - rv, ast.Mult: lv * rv,
                 ast.Div: lv // rv if rv else -1}[type(n.op)]
            if not 0 <= v < U32_END:
                die('%s: %s: formula step %s %s %s leaves 32 bits' % (spec, key, lt, OPS[type(n.op)], rt))
            return '%s %s %s' % (wrap(n.left, lt, n.op, False), OPS[type(n.op)], wrap(n.right, rt, n.op, True)), v
        if isinstance(n, ast.Constant) and type(n.value) is int:
            return '%d%s' % (n.value, lit), n.value
        if isinstance(n, ast.Name) and n.id in names:
            return names[n.id]
        die('%s: %s: formula part %s is no row above, integer or + - * /' % (spec, key, ast.dump(n)))

    def wrap(n, t, op, right):
        """a child in parentheses when C would bind it otherwise (lower rank, or same rank on the right)"""
        if not isinstance(n, ast.BinOp):
            return t
        lower = RANK[type(n.op)] < RANK[type(op)] or (right and RANK[type(n.op)] == RANK[type(op)])
        return '(%s)' % t if lower else t
    try:
        tree = ast.parse(text, mode='eval').body
    except SyntaxError:
        die('%s: %s: formula does not parse: %s' % (spec, key, text))
    return walk(tree)


def gen(job):
    spec, pick, header, prefix, units, guard, wide, purpose = job
    sel = re.compile(r'^(%s)$' % pick)
    body = []
    names = {}                # key -> (C name, value) of the rows above, for formulas
    for key, value, unit, meaning in rows_of(spec):
        if not sel.match(key):
            continue
        suffix = units.get(key) or ('' if unit == NO_UNIT else unit)
        name = prefix + key.upper() + ('_' + suffix.upper() if suffix else '')
        lit = 'UL' if wide else 'u'
        if value.startswith(EXPR):
            text, num = formula(spec, key, value[len(EXPR):].strip(), names, lit)
            text, shown = '(%s)' % text, ' (= %d)' % num
        elif NUMBER.match(value):
            num, shown = int(value, 0), ''
            text = value + ('UL' if wide or num > U32_TOP else 'u')
        else:
            die('%s: %s: not a plain number or expr: (%s)' % (spec, key, value))
        names[key] = (name, num)
        note = textwrap.wrap('%s%s (%s %s)' % (meaning, shown, spec, key), COMMENT_ONE_LINE)
        body.append('/* %s */' % note[0] if len(note) == 1 else '/*\n * ' + '\n * '.join(note) + '\n */')
        body.append('#define %s %s' % (name, text))
    if not body:
        die('%s: no row matches %s' % (spec, pick))
    return ('/* SPDX-License-Identifier: GPL-2.0-or-later */\n'
            '/* Generated by tools/gen_consts.py from %s: do not edit (make consts) */\n'
            '/*\n * %s\n */\n#ifndef %s\n#define %s\n\n%s\n\n#endif\n'
            % (spec, purpose, guard, guard, '\n'.join(body)))


def squash(t):
    return re.sub(r'\s+', '', t)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if a committed header is stale')
    a = ap.parse_args()
    texts = {job[2]: gen(job) for job in JOBS}
    if a.check:
        try:
            fresh = cfmt.format_files(texts)
            stale = [n for n, t in fresh.items() if not os.path.exists(os.path.join(ROOT, n)) or
                     open(os.path.join(ROOT, n)).read() != t]
        except cfmt.NoFormatter as e:
            print('gen_consts: no formatter (%s): whitespace-free compare' % e, file=sys.stderr)
            stale = [n for n, t in texts.items() if not os.path.exists(os.path.join(ROOT, n)) or
                     squash(open(os.path.join(ROOT, n)).read()) != squash(t)]
        if stale:
            die('stale: %s (run: make consts)' % ' '.join(stale))
        print('gen_consts: %d headers fresh' % len(texts))
        return
    for n, t in cfmt.format_generated(texts, 'gen_consts').items():
        with open(os.path.join(ROOT, n), 'w') as f:
            f.write(t)
        print('gen_consts: wrote %s' % n)


if __name__ == '__main__':
    main()
