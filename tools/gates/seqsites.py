#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""seqsites.py - the step tables of build/<v>/gen/seq_tables.json as write sites of the C functions that run them.

The register gates read the code's writes from the assembler; a step table is data, so its writes would be invisible
to them. This module gives every table row to the gates as a write of the function(s) that pass the table to seq_run
(spec/seq/README.md, "Step tables"):

  load(json_path, root)  -> (data, errs): the rows of gen_seq.py --json; errs when the file is missing, unreadable
                            or stale (the sha256 of an input recorded in it differs from the file in the tree)
  callers(ast_dir)       -> ({table: [module:function, ...]}, errs): the call-site scan on the typed ASTs of the
                            build's own compile; a seq_run call whose first argument names no table is an error
                            (the gate cannot attribute its writes)
  sites(data, calls)     -> one dict per row: table, step, key, addr, op, value / slot, mask, funcs (the callers;
                            empty while no code runs the table)

Every gate that takes --seq runs the table check; without it the seq_run allowlist entry is not valid.
"""
import glob
import hashlib
import json
import os
import re

SEQ_RUN = 'seq_run'
TABLE_SYM = re.compile(r'^_?seq_(\w+)$')
EMPTY = re.compile(r'^SEQ_CODE const uint8_t seq_(\w+)\[\] = \{ SEQ_OP_END \};$', re.M)


def sha256(path):
    with open(path, 'rb') as fh:
        return hashlib.sha256(fh.read()).hexdigest()


def load(path, root):
    if not path or not os.path.exists(path):
        return None, ['SEQ-MISSING %s does not exist: the step tables cannot be checked' % path]
    try:
        data = json.load(open(path))
    except ValueError as e:
        return None, ['SEQ-MISSING %s is not readable JSON (%s)' % (path, e)]
    errs = []
    inputs = data.get('inputs')
    if not inputs:
        errs.append('SEQ-STALE   %s records no input hashes' % path)
    for rel, h in sorted((inputs or {}).items()):
        p = os.path.join(root, rel)
        if not os.path.exists(p) or sha256(p) != h:
            errs.append('SEQ-STALE   %s: input %s changed after the tables were generated (make seq)' % (path, rel))
    return data, errs


def empty(root):
    """the tables that a stand-in of ip/ defines with nothing but the end mark: such a table writes nothing, so a call
    with it needs no row (a chip without a driver yet, docs/porting-guide.md)"""
    out = set()
    for p in glob.glob(os.path.join(root, 'ip', '*', '*.c')):
        with open(p, encoding='utf-8') as fh:
            out |= set(EMPTY.findall(fh.read()))
    return out


def callers(ast_dir, tables):
    import sdccast
    out, errs = {}, []
    for p in sorted(glob.glob(os.path.join(ast_dir, '*.ast'))):
        for f in sdccast.load(p):
            for n in sdccast.walk(f.root):
                if n.kind != 'CALL':
                    continue
                callee, args = sdccast.args_of_call(n)
                if callee is None or callee.sym not in (SEQ_RUN, '_' + SEQ_RUN):
                    continue
                names = set()
                for a in args[:1]:
                    for x in sdccast.walk(a):
                        m = TABLE_SYM.match(x.sym or '')
                        if x.kind == 'SYMBOL' and m and m.group(1) in tables:
                            names.add(m.group(1))
                if len(names) != 1:
                    errs.append('SEQ-CALL    %s:%s (%s): seq_run argument names %s, not one table of '
                                'seq_tables.json' % (f.module, f.name, sdccast.src(n) if hasattr(sdccast, 'src')
                                                     else n.line, ', '.join(sorted(names)) or 'no table'))
                    continue
                t = names.pop()
                fn = '%s:%s' % (f.module, f.name)
                if fn not in out.setdefault(t, []):
                    out[t].append(fn)
    return out, errs


def sites(data, calls):
    rows = []
    for t in data.get('tables', []):
        fs = sorted(calls.get(t['table'], []))
        for s in t['steps']:
            r = dict(s, table=t['table'], file=t.get('file', ''), funcs=fs)
            r['where'] = 'table %s step %s (spec/seq/%s.tsv, %s)' % (
                t['table'], s.get('step'), t.get('file', '?'), '/'.join(fs) or 'no caller yet')
            rows.append(r)
    return rows


def written(r):
    """(address, value or None, mask) of a row that writes; None for waits and polls"""
    if r['op'] in ('W', 'WP', 'RMW', 'RMWP'):
        return r['addr'], r.get('value') if r['op'] in ('W', 'RMW') else None, r.get('mask', 0xFF)
    return None


def table_args(argv):
    """--seq JSON [--ast DIR] [--root DIR] out of argv (removed); returns (json, ast_dir, root)"""
    got = {}
    for k in ('--seq', '--ast', '--root'):
        while k in argv:
            i = argv.index(k)
            got[k] = argv[i + 1]
            del argv[i:i + 2]
    return got.get('--seq'), got.get('--ast'), got.get('--root', '.')


def check(argv):
    """common entry for a gate: -> (rows, errs, active); active = --seq given (the table check runs)"""
    js, ast_dir, root = table_args(argv)
    if js is None:
        return [], [], False
    data, errs = load(js, root)
    if data is None:
        return [], errs, True
    tables = {t['table'] for t in data.get('tables', [])}
    calls, cerrs = callers(ast_dir, tables | empty(root)) if ast_dir else ({}, [])
    for r in sites(data, calls):
        if r.get('max_gap_us', '-') not in ('-', '', None) or r.get('atomic_group', '-') not in ('-', '', None):
            errs.append('SEQ-TIMING  %s: atomic_group %s / max_gap_us %s (a table gives no bound between steps)' % (
                r['where'], r.get('atomic_group'), r.get('max_gap_us')))
    return sites(data, calls), errs + cerrs, True
