#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Gate seqlint: the sequence tables spec/chip/<chip>/seq/*.tsv are machine-readable (spec/chip/seq.md).

Usage: gate_seqlint.py SPEC_DIR [--allow FILE]

Checks, per table:
  SEQ-HDR    the header is exactly the fifteen columns of spec/chip/seq.md
  SEQ-COLS   every row has fifteen fields
  SEQ-STEP   step ids are a number with an optional letter suffix, and unique in the file
  SEQ-OP     the op is one of the operations of spec/chip/seq.md
  SEQ-CTX    ctx is main, isr or any
  SEQ-GAP    max_gap_us is '-' or a positive number
  SEQ-GROUP  atomic_group is '-' or a lower-case name, and the steps of one group are consecutive
  SEQ-ACCESS a NOTE or CALL row, or any note, contains a register access in step syntax (an op followed by a
             register, or 'mask 0x.. value 0x..'): such an access must be a step of its own
  SEQ-TIME   a note states a timing bound in free text ('a few microseconds', 'back to back', 'within 5 us'):
             it belongs in atomic_group / max_gap_us (a deadline counted from reset, 'within 500 ms of reset', is
             no gap between steps and stays text)
Findings listed in --allow FILE ('file#step CODE reason', one per line) are reported as WAIVED.
Exit 1 on any other finding.
"""
import glob
import os
import re
import sys

COLS = ('step', 'op', 'target', 'mask', 'value', 'wait', 'value_kind', 'name', 'note',
        'atomic_group', 'max_gap_us', 'ctx', 'key', 'param', 'err')
OPS = {'W', 'RMW', 'SFR', 'SFRBIT', 'R', 'POLL', 'WAIT', 'FILL', 'COPY', 'CHECK', 'CAL', 'LOOP', 'CALL', 'NOTE',
       'PORT', 'AUXW', 'AUXR'}
CTX = {'main', 'isr', 'any'}
STEP = re.compile(r'^\d+[a-z]*$')
GROUP = re.compile(r'^[a-z][a-z0-9_]*$')
REG = r'(?:P[0-9A-F]{2}_[0-9A-F]{2}|P[0-9A-F]{2}:0x[0-9A-Fa-f]{4}|MCU:0x[0-9A-Fa-f]{4})'
ACCESS = re.compile(r'\b(?:RMW|W|POLL|SFRBIT)\s+' + REG + r'|\bmask 0x[0-9A-Fa-f]{2} value 0x[0-9A-Fa-f]{2}')
TIME = re.compile(r'\ba few (?:micro|milli)seconds\b|\bback to back\b|\bwithout a gap\b'
                  r'|\bwithin \d+(?:\.\d+)? ?(?:us|ms) of (?:the )?(?:previous|next|step)', re.I)


def lint(path):
    errs = []
    f = os.path.basename(path)
    rows = [ln.rstrip('\n').split('\t') for ln in open(path, encoding='utf-8')]
    if not rows or tuple(rows[0]) != COLS:
        return ['SEQ-HDR    %s: header is not the %d columns of spec/chip/seq.md' % (f, len(COLS))]
    seen = set()
    groups = {}
    prev_group = None
    for n, r in enumerate(rows[1:], 2):
        if not any(c.strip() for c in r):
            continue
        where = '%s:%d' % (f, n)
        if len(r) != len(COLS):
            errs.append('SEQ-COLS   %s: %d fields, want %d' % (where, len(r), len(COLS)))
            continue
        d = dict(zip(COLS, r))
        where = '%s#%s' % (f, d['step'])
        if not STEP.match(d['step']):
            errs.append('SEQ-STEP   %s: step id is not a number with an optional letter' % where)
        elif d['step'] in seen:
            errs.append('SEQ-STEP   %s: step id used twice' % where)
        seen.add(d['step'])
        if d['op'] not in OPS:
            errs.append('SEQ-OP     %s: unknown op %r' % (where, d['op']))
        if d['ctx'] not in CTX:
            errs.append('SEQ-CTX    %s: ctx %r is not main, isr or any' % (where, d['ctx']))
        g = d['max_gap_us']
        if g != '-' and not (re.match(r'^\d+(\.\d+)?$', g) and float(g) > 0):
            errs.append('SEQ-GAP    %s: max_gap_us %r is not - or a positive number' % (where, g))
        a = d['atomic_group']
        if a != '-':
            if not GROUP.match(a):
                errs.append('SEQ-GROUP  %s: atomic_group %r is not a lower-case name' % (where, a))
            elif a in groups and prev_group != a:
                errs.append('SEQ-GROUP  %s: steps of atomic group %s are not consecutive' % (where, a))
            groups[a] = True
        prev_group = a
        texts = [('note', d['note'])]
        if d['op'] in ('NOTE', 'CALL'):
            texts.append(('target', d['target']))
        for col, t in texts:
            m = ACCESS.search(t)
            if m:
                errs.append('SEQ-ACCESS %s: register access in the %s text (%r): make it a step' % (where, col,
                                                                                                    m.group(0)))
        m = TIME.search(d['note'])
        if m:
            errs.append('SEQ-TIME   %s: timing bound in free text (%r): use atomic_group / max_gap_us' % (where,
                                                                                                         m.group(0)))
    return errs


def load_allow(path):
    allow = {}
    for ln in open(path, encoding='utf-8'):
        ln = ln.strip()
        if ln and not ln.startswith('#'):
            key, code, reason = ln.split(None, 2)
            allow[(key, code)] = reason
    return allow


def main():
    args = sys.argv[1:]
    allow = {}
    if len(args) == 3 and args[1] == '--allow':
        allow = load_allow(args[2])
        args = args[:1]
    if len(args) != 1:
        sys.exit(__doc__)
    files = sorted(f for f in glob.glob(os.path.join(args[0], 'chip', '*', 'seq', '*.tsv')) if not re.search(r'/tables(_\w+)?\.tsv$', f))
    if not files:
        sys.exit('seqlint: no tables under %s/chip/*/seq' % sys.argv[1])
    errs = []
    for p in files:
        errs += lint(p)
    bad = []
    used = set()
    for e in errs:
        code, key = e.split()[0], e.split()[1].rstrip(':')
        if (key, code) in allow:
            used.add((key, code))
            print('WAIVED ' + e)
        else:
            bad.append(e)
            print(e)
    for k in sorted(set(allow) - used):
        bad.append('SEQ-ALLOW  %s %s: waiver without a finding (remove it)' % k)
        print(bad[-1])
    print('seqlint: %d tables, %d findings, %d waived' % (len(files), len(bad), len(used)))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
