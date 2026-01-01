#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Gate ratchet: counts per file that may only go down (docs/architecture.md, "Checks").

Usage: gate_ratchet.py ROOT --kind rawreg|ifbody|layer [--counts FILE]
       gate_ratchet.py ROOT --write [--counts FILE]      (rewrite the count file from the tree)

Kinds (one gate each in tools/gates/run_gates.sh):
  rawreg  numeric literals (raw masks, values, addresses) in the arguments of the register calls of hal/reg.h (reg_rd,
          reg_wr, reg_upd, reg_set, reg_clr, reg_rd16be, reg_wr16be, reg_fval*, reg_frd, reg_fwr* (reg_fwr_name too),
          reg_clear, reg_ack_rb, reg_wr_byte); every hand-written C file and header. Not counted: the whole-byte literal
          VALUE of reg_wr / reg_wr16be / reg_set / reg_clr and the literal last argument of reg_upd, which
          the LITWRITE rule of the rules ratchet counts (WRITES); rawreg keeps what LITWRITE does not see (literal
          addresses, reg_upd masks, literals in field-level calls such as reg_fval / reg_fwr)
  ifbody  conditional lines (#if, #ifdef, #ifndef, #elif) inside a function body; every hand-written C file and header
  layer   in svc/ and lib/ only: reg_*() calls (column regcalls) and includes of chip/ other than chip/chip.h or of
          a chip-neutral chip header (chip_*.h) (column chipinc); the service and library layers do not touch
          registers. Column chipinc also counts, in every file outside chip/ and board/, an include that names a chip
          or a board (chip/<chip>/..., board/<board>/...): the core includes chip_fields.h, chip_sfr.h, chip_seq.h,
          chip_cfg.h, board.h through -Ichip/$(CHIP) -Iboard/$(BOARD) (review points 17, 18)
The count file (default tools/gates/ratchet.counts, TSV: file rawreg ifbody regcalls chipinc) lists every file with a
non-zero count; a file not listed has 0 in every column (a new file starts at 0).
Findings:
  RATCHET-GROW  a count is above the recorded one
  RATCHET-LOW   a count is below the recorded one: lower the file's row (gate_ratchet.py ROOT --write) so that the
                gain is locked; a converted file then has no row, i.e. it is locked at 0
  RATCHET-GONE  a recorded file no longer exists
Comments and string literals are ignored; preprocessor lines are not code for rawreg / layer calls.
Exit 1 on any finding.
"""
import argparse
import os
import re
import sys

# whole-byte literal writes (the LITWRITE rule of the rules ratchet): counted there, not here
LIT = r'(?:\([\w\s*]+\)\s*)?(0[xX][0-9A-Fa-f]+|\d+)[uUlL]*'
WRITES = [(re.compile(r'\breg_(wr|wr16be|set|clr)\s*\(\s*([^,()]+?)\s*,\s*' + LIT + r'\s*\)'), 2, 3),
          (re.compile(r'\breg_(upd)\s*\(\s*([^,()]+?)\s*,[^,()]*(?:\([^()]*\)[^,()]*)*,\s*' + LIT + r'\s*\)'), 2, 3)]

DIRS = ('board', 'chip', 'hal', 'ip', 'kernel', 'lib', 'panel', 'port', 'svc', 'ui')
COLS = ('rawreg', 'ifbody', 'regcalls', 'chipinc')
KIND_COLS = {'rawreg': ('rawreg',), 'ifbody': ('ifbody',), 'layer': ('regcalls', 'chipinc')}
REG_API = ('reg_rd', 'reg_wr', 'reg_upd', 'reg_set', 'reg_clr', 'reg_rd16be', 'reg_wr16be',
           'reg_fval', 'reg_fval_rt', 'reg_frd', 'reg_fwr', 'reg_fwr_rt', 'reg_fwr_name',
           'reg_clear', 'reg_ack_rb', 'reg_wr_byte')
API_CALL = re.compile(r'\b(?:' + '|'.join(REG_API) + r')\s*\(')
ANY_REG_CALL = re.compile(r'\breg_[A-Za-z0-9_]+\s*\(')
LITERAL = re.compile(r'(?<![A-Za-z0-9_])(?:0[xX][0-9A-Fa-f]+|[0-9]+)[uUlL]*(?![A-Za-z0-9_])')
COND = re.compile(r'^\s*#\s*(?:if|ifdef|ifndef|elif)\b')
CHIP_INC = re.compile(r'^\s*#\s*include\s*[<"]((?:chip|board)/[^">]+|chip_\w+\.h)[">]')
NAMED_INC = re.compile(r'(?:chip|board)/[^/]+/')
COMMENT_OR_STRING = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)


def strip(text):
    """Comments and strings blanked (newlines kept, so line numbers stay)."""
    return COMMENT_OR_STRING.sub(lambda m: re.sub(r'[^\n]', ' ', m.group(0)) if m.group(0)[0] in '/' else
                                 m.group(0)[0] + ' ' * (len(m.group(0)) - 2) + m.group(0)[-1], text)


def split_pp(code):
    """(code with preprocessor lines blanked, list of (line_no, pp_line, in_body)) after brace tracking."""
    out, pp = [], []
    depth, body, cont, last = 0, False, False, ''
    for no, line in enumerate(code.split('\n'), 1):
        if cont or line.lstrip().startswith('#'):
            if not cont:
                pp.append((no, line, depth > 0 and body))
            cont = line.rstrip().endswith('\\')
            out.append('')
            continue
        out.append(line)
        for ch in line:
            if ch == '{':
                if depth == 0:
                    body = last == ')'
                depth += 1
            elif ch == '}':
                depth = max(depth - 1, 0)
            if not ch.isspace():
                last = ch
    return '\n'.join(out), pp


def call_spans(code, pattern):
    """(start, end) of every call matching pattern, end after the closing parenthesis."""
    spans = []
    for m in pattern.finditer(code):
        i, d = m.end(), 1
        while i < len(code) and d:
            d += {'(': 1, ')': -1}.get(code[i], 0)
            i += 1
        spans.append((m.end(), i - 1))
    return spans


def count_file(path, rel):
    raw = open(path, encoding='utf-8', errors='replace').read()
    code, pp = split_pp(strip(raw))
    lits = set()
    for a, b in call_spans(code, API_CALL):
        lits.update(a + m.start() for m in LITERAL.finditer(code[a:b]))
    for rx, _, iv in WRITES:                     # LITWRITE's own: one gate per finding
        # an optional group that did not take part gives start -1: no literal of LITWRITE there
        lits.difference_update(m.start(iv) for m in rx.finditer(code) if m.start(iv) >= 0)
    c = {'rawreg': len(lits), 'ifbody': sum(1 for _, ln, inb in pp if inb and COND.match(ln)),
         'regcalls': 0, 'chipinc': 0}
    top = rel.split('/')[0]
    incs = [m.group(1) for m in (CHIP_INC.match(ln) for ln in raw.split('\n')) if m]
    if top not in ('chip', 'board'):
        c['chipinc'] = sum(1 for i in incs if NAMED_INC.match(i))
    if top in ('svc', 'lib'):
        c['regcalls'] = len(ANY_REG_CALL.findall(code))
        c['chipinc'] = sum(1 for i in incs if NAMED_INC.match(i) or (i[:6] != 'board/' and i != 'chip/chip.h'))
    return c


def scan(root):
    res = {}
    for d in DIRS:
        for dp, _dn, fn in os.walk(os.path.join(root, d)):
            for f in fn:
                if f.endswith(('.c', '.h')):
                    p = os.path.join(dp, f)
                    res[os.path.relpath(p, root)] = count_file(p, os.path.relpath(p, root))
    return res


def load(path):
    rec = {}
    for ln in open(path, encoding='utf-8'):
        if ln.strip() and not ln.startswith('#') and not ln.startswith('file\t'):
            f = ln.rstrip('\n').split('\t')
            rec[f[0]] = dict(zip(COLS, (int(x) for x in f[1:])))
    return rec


def write(path, res):
    with open(path, 'w', encoding='utf-8') as o:
        o.write('# Ratchet counts per file (tools/gates/gate_ratchet.py): a count may only go down; a file not listed\n'
                '# has 0 everywhere. Rewrite with: tools/gates/gate_ratchet.py . --write\n')
        o.write('file\t' + '\t'.join(COLS) + '\n')
        for f in sorted(res):
            if any(res[f].values()):
                o.write(f + '\t' + '\t'.join(str(res[f][k]) for k in COLS) + '\n')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('root')
    ap.add_argument('--kind', choices=sorted(KIND_COLS))
    ap.add_argument('--counts')
    ap.add_argument('--write', action='store_true')
    a = ap.parse_args()
    counts = a.counts or os.path.join(a.root, 'tools/gates/ratchet.counts')
    res = scan(a.root)
    if a.write:
        write(counts, res)
        print('# wrote %s' % counts)
        return 0
    if not a.kind:
        ap.error('--kind or --write')
    rec, bad, total = load(counts), 0, 0
    for f in sorted(set(res) | set(rec)):
        for k in KIND_COLS[a.kind]:
            want = rec.get(f, {}).get(k, 0)
            if f not in res:
                if want:
                    print('%s RATCHET-GONE %s recorded %d, file missing' % (f, k, want))
                    bad += 1
                continue
            have = res[f][k]
            total += have
            if have != want:
                print('%s RATCHET-%s %s %d, recorded %d' % (f, 'GROW' if have > want else 'LOW', k, have, want))
                bad += 1
    print('# %s: %d findings, total %s %d over %d files' % (a.kind, bad, '+'.join(KIND_COLS[a.kind]), total, len(res)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
