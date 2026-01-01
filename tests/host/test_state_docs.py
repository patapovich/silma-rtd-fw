#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Every state machine drawn in docs/ matches its code: each state constant of the header is in the
diagram, each state the code moves to through its state-change call has an arrow into it, each drawn
state has an arrow in and an arrow out (no dead end, no unreachable state), each event the
diagram names is an event of kernel/k.h, and each sub-step constant is named in the doc."""
import os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# diagram, header with the state constants, prefix, code, state-change call
MACHINES = [('docs/rx_states.md', 'svc/svc_hdmi_hr.h', 'RXS_', 'svc/svc_hdmi.c', 'rx_go'),
            ('docs/disp_states.md', 'svc/svc_disp_int.h', 'DS_', 'svc/svc_disp.c', 'disp_go')]
EVENTS = 'kernel/k.h'
# diagram, code with the sub-step constants, prefix pattern (every sub-step is named in the diagram)
SUBSTEPS = [('docs/rx_states.md', 'svc/svc_hdmi.c', r'RX[PVM]_')]
fails = 0


def body(rel):
    with open(os.path.join(ROOT, rel)) as f:
        return f.read()


for doc, hdr, pre, code, call in MACHINES:
    drawing = body(doc)
    consts = set(re.findall(r'#define\s+(%s[A-Z0-9_]+)\s' % pre, body(hdr)))
    shown = set(re.findall(r'\b(%s[A-Z0-9_]+)\b' % pre, drawing))
    arrows = set(re.findall(r'-->\s*(%s[A-Z0-9_]+)' % pre, drawing))
    moves = set(re.findall(r'\b%s\((%s[A-Z0-9_]+)' % (call, pre), body(code)))
    leaves = set(re.findall(r'(%s[A-Z0-9_]+)\s*-->' % pre, drawing))
    events = set(re.findall(r'#define\s+(EV_[A-Z0-9_]+)\s', body(EVENTS)))
    bad = ['state %s missing in %s' % (s, doc) for s in sorted(consts - shown)]
    bad += ['%s in %s is no state of %s' % (s, doc, hdr) for s in sorted(shown - consts)]
    bad += ['%s moves to %s, %s has no arrow into it' % (code, s, doc) for s in sorted(moves - arrows)]
    bad += ['%s: state %s has no arrow into it' % (doc, s) for s in sorted(consts - arrows)]
    bad += ['%s: state %s has no arrow out of it' % (doc, s) for s in sorted(consts - leaves)]
    bad += ['%s names %s, no event of %s' % (doc, e, EVENTS)
            for e in sorted(set(re.findall(r'\b(EV_[A-Z0-9_]+)\b', drawing)) - events)]
    for b in bad:
        print('FAIL: ' + b)
    fails += len(bad)
for doc, code, pre in SUBSTEPS:
    named = set(re.findall(r'\b(%s[A-Z0-9_]+)\b' % pre, body(doc)))
    for s in sorted(set(re.findall(r'#define\s+(%s[A-Z0-9_]+)\s' % pre, body(code))) - named):
        print('FAIL: sub-step %s of %s missing in %s' % (s, code, doc))
        fails += 1
# the panel step machine: its drawing is generated from the code and must not be stale
panel = subprocess.run([sys.executable, '-I', os.path.join(ROOT, 'tools', 'panel_states.py'), '--check'],
                       capture_output=True, text=True)
print(panel.stdout.strip())
fails += 0 if panel.returncode == 0 else 1
print('%s: test_state_docs (%d machines, %d failures)' % ('FAIL' if fails else 'PASS', len(MACHINES) + 1, fails))
sys.exit(1 if fails else 0)
