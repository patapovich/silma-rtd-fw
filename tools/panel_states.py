#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Generate (--write) or check (--check, default) the drawn part of docs/panel_states.md.

The panel step machine (svc/svc_panel*.c) has its state numbers S_* in svc/svc_panel_int.h and one
step function per phase; pnl_main_step() dispatches on contiguous S_* ranges. This tool reads:
  - the S_* constants (name, value) of svc/svc_panel_int.h,
  - the phase ranges of pnl_main_step() ('if (pnl.step <= S_X) FUNC();', '== S_X', '>= S_X', the else branch),
  - every 'case S_X:' of the panel files and the states its code moves to: the S_* arguments of the
    state-change calls (CALLS) and 'pnl.step = S_X', also through the static helpers it calls,
and writes the phase table plus one mermaid diagram per phase between the markers of the document.
A move made outside any case (commands, faults, the period) starts at the node EXT.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DOC = 'docs/panel_states.md'
HDR = 'svc/svc_panel_int.h'
DISPATCH = 'svc/svc_panel.c'
BEGIN = '<!-- panel_states.py: generated from here, do not edit by hand -->'
END = '<!-- panel_states.py: generated up to here -->'
CALLS = ('pnl_go', 'pnl_wait_ms', 'pnl_wait_idle', 'pnl_aux_go', 'pnl_aux_w1', 'lane_write')
FUNC_RE = re.compile(r'^(?:static\s+)?(?:inline\s+)?[A-Za-z_][\w\s\*]*?\b(\w+)\s*\([^;]*$')


def read(rel):
    with open(os.path.join(ROOT, rel)) as f:
        return f.read()


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def functions(text):
    """name -> body text (function bodies start with '{' and end with '}' in column 0)."""
    out = {}
    lines = text.split('\n')
    i = 0
    while i < len(lines):
        m = FUNC_RE.match(lines[i])
        if m and not lines[i].startswith(('#', ' ', '\t')):
            j = i + 1
            while j < len(lines) and not lines[j].startswith(('{', '}')) and ';' not in lines[j]:
                j += 1
            if j < len(lines) and lines[j].startswith('{'):
                k = j
                while k < len(lines) and not lines[k].startswith('}'):
                    k += 1
                out[m.group(1)] = '\n'.join(lines[j:k + 1])
                i = k + 1
                continue
        i += 1
    return out


def call_args(text, start):
    """Text between the '(' at start and its matching ')'."""
    depth = 0
    for i in range(start, len(text)):
        if text[i] == '(':
            depth += 1
        elif text[i] == ')':
            depth -= 1
            if depth == 0:
                return text[start + 1:i]
    return text[start + 1:]


def direct_moves(text):
    moves = []
    for m in re.finditer(r'\b(%s)\s*\(' % '|'.join(CALLS), text):
        moves += re.findall(r'\b(S_[A-Z0-9_]+)\b', call_args(text, m.end() - 1))
    moves += re.findall(r'\bpnl\.step\s*=\s*(S_[A-Z0-9_]+)', text)
    return moves


def model():
    consts = [(n, int(v, 0)) for n, v in re.findall(r'#define\s+(S_[A-Z0-9_]+)\s+(\w+?)u?\b', read(HDR))]
    value = dict(consts)
    funcs = {}
    files = {}
    for fname in sorted(os.listdir(os.path.join(ROOT, 'svc'))):
        if fname.startswith('svc_panel') and fname.endswith('.c'):
            for fn, body in functions(strip_comments(read('svc/' + fname))).items():
                funcs[fn] = body
                files[fn] = 'svc/' + fname
    # phases from the dispatch chain of pnl_main_step()
    phases = []
    low = 0
    # a '==' test may list more named steps: pnl.step == S_A || pnl.step == S_B; a '>=' test takes the steps from its bound to the
    # last one, behind a switch of the chip: CHIP_X && pnl.step >= S_A
    for m in re.finditer(r'(?:if|else if)\s*\((?:CHIP_[A-Z0-9_]+\s*&&\s*)?pnl\.step\s*(<=|==|>=)\s*(S_[A-Z0-9_]+)((?:\s*\|\|\s*pnl\.step\s*==\s*S_[A-Z0-9_]+)*)\)'
                         r'\s*(?:\{[^}]*?)?(\w+)\(|else\s+(?!if\b)(\w+)\(',
                         funcs['pnl_main_step']):
        if m.group(5):
            top = max(v for _, v in consts)
            phases.append((m.group(5), [n for n, v in consts
                                        if low <= v <= top and n != 'S_REST' and not in_phase(phases, n)]))
            continue
        op, bound, more, fn = m.groups()[:4]
        if op == '==':
            phases.append((fn, [bound] + re.findall(r'S_[A-Z0-9_]+', more or '')))
            continue
        if op == '>=':
            phases.append((fn, [n for n, v in consts if v >= value[bound] and n != 'S_REST' and not in_phase(phases, n)]))
            continue
        phases.append((fn, [n for n, v in consts if low <= v <= value[bound] and n != 'S_REST' and not in_phase(phases, n)]))
        low = value[bound] + 1
    phases.append(('(rest: nothing to do)', ['S_REST']))
    # moves: per case label, through the static helpers
    memo = {}

    def moves_of(fn, seen):
        if fn in memo:
            return memo[fn]
        if fn in seen or fn not in funcs:
            return []
        seen = seen | {fn}
        body = funcs[fn]
        res = direct_moves(body)
        for callee in re.findall(r'\b(\w+)\s*\(', body):
            if callee in funcs and callee != fn and callee != 'pnl_main_step':
                res += moves_of(callee, seen)
        memo[fn] = res
        return res

    edges = set()
    cased = set()
    for fn, body in funcs.items():
        parts = re.split(r'\bcase\s+(S_[A-Z0-9_]+)\s*:', body)
        if len(parts) < 3:
            continue
        cased.add(fn)
        labels = []
        for i in range(1, len(parts), 2):
            labels.append(parts[i])
            seg = parts[i + 1]
            if not seg.strip():
                continue
            seg = re.split(r'\bdefault\s*:', seg)[0]
            targets = direct_moves(seg)
            for callee in re.findall(r'\b(\w+)\s*\(', seg):
                if callee in funcs and callee != 'pnl_main_step':
                    targets += moves_of(callee, set())
            for src in labels:
                for dst in targets:
                    edges.add((src, dst))
            labels = []
    # moves made outside every case: from EXT, unless the function is a step helper of a case
    reached = set()
    for fn in cased:
        for callee in re.findall(r'\b(\w+)\s*\(', funcs[fn]):
            reached.add(callee)
    changed = True
    while changed:
        changed = False
        for fn in list(reached):
            for callee in re.findall(r'\b(\w+)\s*\(', funcs.get(fn, '')):
                if callee in funcs and callee not in reached and callee != 'pnl_main_step':
                    reached.add(callee)
                    changed = True
    for fn, body in funcs.items():
        if fn in cased or fn in reached:
            continue
        for dst in direct_moves(body):
            edges.add(('EXT', dst))
    return consts, phases, edges, files


def in_phase(phases, name):
    return any(name in states for _, states in phases)


def render(consts, phases, edges, files):
    value = dict(consts)
    phase_of = {s: fn for fn, states in phases for s in states}
    out = [BEGIN, '', '## Phases', '',
           '| phase (step function) | file | states (number) |', '|---|---|---|']
    for fn, states in phases:
        where = files.get(fn, '-')
        out.append('| `%s` | %s | %s |' % (fn, where, ', '.join('`%s` (%d)' % (s, value[s]) for s in states)))
    out += ['', '## Phase graph', '', '```mermaid', 'stateDiagram-v2']
    pairs = sorted({(phase_of.get(a, 'EXT'), phase_of.get(b, '?')) for a, b in edges
                    if phase_of.get(a, 'EXT') != phase_of.get(b, '?')})
    alias = {fn: re.sub(r'\W.*', '', fn.strip('(')).upper() if fn.startswith('(') else fn for fn, _ in phases}
    alias['EXT'] = 'EXT'
    for fn, _ in phases:
        if fn.startswith('('):
            out.append('    state "%s" as %s' % (fn.strip('()'), alias[fn]))
    out.append('    state "commands, faults, period" as EXT')
    for a, b in pairs:
        out.append('    %s --> %s' % (alias[a], alias.get(b, b)))
    out += ['```']
    for fn, states in phases:
        mine = sorted((a, b) for a, b in edges if a in states or (a == 'EXT' and b in states))
        out += ['', '### %s' % fn, '', '```mermaid', 'stateDiagram-v2']
        for s in states:
            out.append('    %s' % s)
        for a, b in sorted(set(mine), key=lambda e: (value.get(e[0], -1), value.get(e[1], -1))):
            out.append('    %s --> %s' % (a, b))
        out += ['```']
    out += ['', END]
    return '\n'.join(out) + '\n'


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else '--check'
    text = render(*model())
    doc = read(DOC)
    if BEGIN not in doc or END not in doc:
        print('FAIL: %s has no generated section markers' % DOC)
        return 1
    head = doc[:doc.index(BEGIN)]
    tail = doc[doc.index(END) + len(END) + 1:]
    new = head + text + tail
    if mode == '--write':
        with open(os.path.join(ROOT, DOC) + '.tmp', 'w') as f:
            f.write(new)
        os.replace(os.path.join(ROOT, DOC) + '.tmp', os.path.join(ROOT, DOC))
        print('panel_states: wrote %s' % DOC)
        return 0
    if new != doc:
        print('FAIL: %s is stale: run python3 -I tools/panel_states.py --write' % DOC)
        return 1
    print('PASS: panel_states (%s matches the code)' % DOC)
    return 0


if __name__ == '__main__':
    sys.exit(main())
