#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""tools/gen_pd_cfg.py: the committed board/pcb800869/pd_cfg.c holds exactly the values of spec/dp/pd_cfg.tsv, field
by field in the order of struct pd_cfg (lib/pd.h); the pin letters become the PD_PIN_* names whose bits lib/pd.h
defines; bad rows (a current off the 10 mA step or above 3 A, a deprecated pin letter, a missing field, a
short hex id) are refused."""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_pd_cfg  # noqa: E402

fails = []


def check(cond, what):
    if not cond:
        fails.append(what)


def pin_bits():
    """PD_PIN_<letter> -> bit, from lib/pd.h"""
    h = open(os.path.join(ROOT, 'lib/pd.h')).read()
    return {m.group(1): int(m.group(2), 16) for m in re.finditer(r'#define PD_PIN_([A-Z])\s+0x([0-9A-Fa-f]+)u', h)}


def fields_of(c_text):
    """.field = expression pairs of the committed initializer, comments dropped, the file's #defines replaced"""
    text = re.sub(r'/\*.*?\*/', '', c_text, flags=re.S)
    defs = dict(re.findall(r'#define\s+(\w+)\s+(\S+)', text))
    body = text[text.index('board_pd_cfg = {'):]
    return [(f, defs.get(e.strip(), e)) for f, e in re.findall(r'\.(\w+)\s*=\s*([^,]+),', body)]


bits = pin_bits()
revs = {'PD_REV_' + m.group(1): int(m.group(2))
        for m in re.finditer(r'#define PD_REV_(\d+)\s+(\d+)u', open(os.path.join(ROOT, 'lib/pd.h')).read())}
check(revs == {'PD_REV_20': 1, 'PD_REV_30': 2}, 'the header codes of the revisions: %s' % revs)
check(set(bits) == set(gen_pd_cfg.PINS), 'lib/pd.h names the pins %s (%s)' % (gen_pd_cfg.PINS, sorted(bits)))


def number(expr):
    expr = expr.strip()
    if expr.startswith('PD_PIN_'):
        return sum(bits[p.strip()[len('PD_PIN_'):]] for p in expr.split('|'))
    if expr in revs:
        return revs[expr]
    return int(expr.rstrip('u'), 0)


spec_rows = gen_pd_cfg.read_rows(os.path.join(ROOT, gen_pd_cfg.SPEC))
committed = fields_of(open(os.path.join(ROOT, gen_pd_cfg.OUT_C)).read())
check([f for f, _ in committed] == list(gen_pd_cfg.FIELDS), 'committed fields in struct order: %s' % committed)
h = open(os.path.join(ROOT, 'lib/pd.h')).read()
struct = re.search(r'struct pd_cfg \{(.*?)\};', h, re.S).group(1)
check(re.findall(r'\b(\w+);', struct) == list(gen_pd_cfg.FIELDS), 'FIELDS = the members of struct pd_cfg')
for (f, expr), r in zip(committed, spec_rows):
    v = r['value'].strip()
    want = sum(bits[p] for p in v.split()) if f == 'pins' else \
        revs['PD_REV_' + v.replace('.', '')] if f == 'rev' else int(v, 0)
    check(number(expr) == want, '%s: committed %s = spec %s' % (f, expr, v))
pins = number(dict(committed)['pins'])
check(pins & bits['C'] and not pins & bits['D'], 'four lanes offered (C), no USB 3 pin assignment (D): the board')

GOOD = {'snk_ma': '500', 'vid': '0x0000', 'pid': '0x0000', 'bcd': '0x0000', 'hpd_ms': '135', 'ama': '0x09',
        'rev': '2.0', 'pins': 'C E'}
# (field, value, what, word of the expected refusal); the first case changes nothing and must be taken
for field, val, what, word in ((None, None, 'the good rows', None),
                               ('snk_ma', '505', 'a current off the 10 mA step', 'snk_ma'),
                               ('snk_ma', '3100', 'more than 3 A', 'snk_ma'),
                               ('pins', 'A C', 'a deprecated pin letter', 'pins'),
                               ('pins', 'C C', 'a repeated pin letter', 'pins'),
                               ('vid', '0x12', 'a short vendor id', 'vid'),
                               ('hpd_ms', '1001', 'a hold time above a second', 'hpd_ms'),
                               ('ama', '0x009', 'a long adapter object', 'ama'),
                               ('rev', '3.1', 'a revision without a code', 'rev'),
                               ('pins', 'MISSING', 'a missing field', 'fields'),
                               ('pid', 'SHORT', 'a short row', 'columns')):
    p = os.path.join(os.environ.get('TMPDIR', '/tmp'), 'test_gen_pd_cfg_%d.tsv' % os.getpid())
    with open(p, 'w') as fh:
        fh.write('\t'.join(gen_pd_cfg.COLS) + '\n')
        for f in gen_pd_cfg.FIELDS:
            mine = f == field
            if mine and val == 'MISSING':
                continue
            cells = [f, val if mine and val != 'SHORT' else GOOD[f], 'm', '']
            fh.write('\t'.join(cells[:3] if mine and val == 'SHORT' else cells) + '\n')
    try:
        gen_pd_cfg.read_rows(p)
        if word is not None:
            fails.append('refuses %s' % what)
    except SystemExit as e:
        if word is None or word not in str(e.code):
            fails.append('%s: refusal %r (want one naming %s)' % (what, e.code, word))
    finally:
        os.remove(p)

if fails:
    print('test_gen_pd_cfg: FAIL\n  ' + '\n  '.join(fails))
    sys.exit(1)
print('test_gen_pd_cfg: PASS (%d fields, pins 0x%02X)' % (len(committed), pins))
