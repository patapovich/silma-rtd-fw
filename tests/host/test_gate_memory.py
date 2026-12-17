#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gates/gate_memory.py (gate `memory`, spec/build/memory_margin.tsv) on made-up linker maps and
the real budget.toml and margin table: areas inside their limits with room pass; free bytes below an area's margin
are a WARN that passes; an area past its limit fails with the bytes over (the main area 23 B past 0x6FFF, HICODE
ending at 0x10046, IRAM past 0x7F, XDATA past 0xFCFF); a bank the build does not have is `none`; --summary reads
link/silma.map before out/silma.map, lists a build without a map as `nomap` without failing, names variants from
the directory or from VARIANT=DIR, refuses two directories of one variant, and writes the table line and the JSON;
a margin table without a row for an area is refused."""
import json, os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GATE = os.path.join(ROOT, 'tools', 'gates', 'gate_memory.py')
BUDGET = os.path.join(ROOT, 'budget.toml')
MARGINS = os.path.join(ROOT, 'spec', 'build', 'memory_margin.tsv')
fails = 0

# a build with room everywhere: IRAM to 0x5F, main area to 0x5FFF, HICODE to 0xBFFF, bank 1 and 5, XDATA 1 KB
BASE = {'REG_BANK_0': (0x00, 0x08, 'REL,OVR'), 'BSEG_BYTES': (0x20, 0x0B, 'REL,CON'), 'DSEG': (0x00, 0x60, 'REL,CON'),
        'OSEG': (0x58, 0x04, 'REL,OVR'), 'HOME': (0x80, 0xDE, 'REL,CON,CODE'), 'CSEG': (0x15E, 0x5000, 'REL,CON,CODE'),
        'CONST': (0x515E, 0xEA2, 'REL,CON,CODE'), 'VECTOR0': (0x0, 0x6, 'ABS,CON,CODE'),
        'HICODE': (0x8000, 0x4000, 'REL,CON,CODE'), 'BANK1': (0x18000, 0x4000, 'REL,CON,CODE'),
        'BANK5': (0x58000, 0x2000, 'REL,CON,CODE'), 'XSEG': (0xE800, 0x400, 'REL,CON,XDATA')}


def mapfile(path, areas):
    out = []
    for nm, (a, s, fl) in areas.items():
        out += ['Area                                    Addr        Size        Decimal Bytes (Attributes)',
                '--------------------------------        ----        ----        ------- ----- ------------',
                '%-32s    %08X    %08X =    %8d. bytes (%s)' % (nm, a, s, s, fl), '']
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, 'w').write('\n'.join(out))


def gate(*args, margins=MARGINS):
    p = subprocess.run([sys.executable, GATE] + list(args) + ['--budget', BUDGET, '--margins', margins],
                       capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + detail.replace('\n', '\n      ')))
    fails += 0 if ok else 1


def one(d, tag, changes, want_rc, want):
    a = dict(BASE)
    a.update(changes)
    m = os.path.join(d, tag, 'silma.map')
    mapfile(m, a)
    js = os.path.join(d, tag, 'm.json')
    rc, out = gate(m, '--json', js, '--variant', tag)
    st = json.load(open(js))['areas'] if os.path.exists(js) else {}
    ok = rc == want_rc and all(st.get(k, {}).get(f) == v for k, f, v in want)
    check(tag, ok, 'rc %d\n%s\n%s' % (rc, out, json.dumps(st)))
    return st


with tempfile.TemporaryDirectory() as d:
    st = one(d, 'room', {}, 0, [('iram', 'status', 'OK'), ('main', 'free', 0x6FFF - 0x5FFF),
                                 ('bank2', 'status', 'none'), ('xdata', 'free', 5376 - 0x400)])
    check('room: all areas OK or none', all(v['status'] in ('OK', 'none') for v in st.values()), json.dumps(st))
    one(d, 'iram-warn', {'DSEG': (0x00, 0x76, 'REL,CON')}, 0, [('iram', 'free', 10), ('iram', 'status', 'WARN')])
    one(d, 'iram-over', {'DSEG': (0x00, 0x82, 'REL,CON')}, 1, [('iram', 'free', -2), ('iram', 'status', 'FAIL')])
    one(d, 'main-over', {'CONST': (0x515E, 0x1EB9, 'REL,CON,CODE')}, 1, [('main', 'free', -23)])
    one(d, 'main-warn', {'CONST': (0x515E, 0x1D00, 'REL,CON,CODE')}, 0, [('main', 'status', 'WARN')])
    one(d, 'hicode-over', {'HICODE': (0x8000, 0x8047, 'REL,CON,CODE')}, 1,
        [('hicode', 'last', '0x10046'), ('hicode', 'free', 0xFDFF - 0x10046), ('hicode', 'status', 'FAIL')])
    one(d, 'bank5-over', {'BANK5': (0x58000, 0x7001, 'REL,CON,CODE')}, 1, [('bank5', 'free', -1)])
    one(d, 'xdata-over', {'XSEG': (0xE800, 0x1501, 'REL,CON,XDATA')}, 1, [('xdata', 'status', 'FAIL')])
    one(d, 'bank2-zero-margin', {'BANK2': (0x28000, 0x7E00, 'REL,CON,CODE')}, 0,
        [('bank2', 'status', 'OK'), ('bank2', 'free', 0x2FDFF - 0x2FDFF)])

    # --summary: link map first, out map second, a build without a map, VARIANT=DIR, the table line, the JSON
    b = os.path.join(d, 'build')
    good = dict(BASE)
    mapfile(os.path.join(b, 'pcb800869', 'out', 'silma.map'), good)
    lab = dict(BASE, CONST=(0x515E, 0x1EB9, 'REL,CON,CODE'))
    mapfile(os.path.join(b, 'pcb800869-debug-lab', 'link', 'silma.map'), lab)   # a failed link: map, no out/
    mapfile(os.path.join(b, 'pcb800869-debug-lab', 'out', 'silma.map'), good)   # stale out map: never read
    os.makedirs(os.path.join(b, 'pcb800869-debug', 'gates'))                    # stopped before the link
    mapfile(os.path.join(d, 'img', 'silma.map'), dict(BASE, DSEG=(0x00, 0x76, 'REL,CON')))
    js = os.path.join(d, 'sum.json')
    rc, out = gate('--summary', os.path.join(b, 'pcb800869'), os.path.join(b, 'pcb800869-debug'),
                   os.path.join(b, 'pcb800869-debug-lab'), 'dp=' + os.path.join(d, 'img'), '--json', js)
    s = json.load(open(js)) if os.path.exists(js) else {}
    v = s.get('variants', {})
    check('summary: exit 1 on the LAB main area past its limit', rc == 1, out)
    check('summary: link map before out map', v.get('lab', {}).get('areas', {}).get('main', {}).get('free') == -23,
          json.dumps(v.get('lab')))
    check('summary: no map = nomap', v.get('debug', {}).get('status') == 'nomap', json.dumps(v.get('debug')))
    check('summary: VARIANT=DIR', v.get('dp', {}).get('areas', {}).get('iram', {}).get('status') == 'WARN',
          json.dumps(v.get('dp')))
    line = out.split('\n')[0]
    check('summary: table line', line.startswith('memory free B [release/debug/lab/dp]: IRAM ')
          and 'main %d/nomap/-23!/' % (0x6FFF - 0x5FFF) in line and s.get('line') == line and s.get('status') == 'FAIL',
          line)
    rc, out = gate('--summary', os.path.join(b, 'pcb800869'), os.path.join(b, 'pcb800869-debug'))
    check('summary: nomap alone fails nothing', rc == 0, out)
    rc, out = gate('--summary', os.path.join(b, 'pcb800869'), 'release=' + os.path.join(d, 'img'))
    check('summary: two directories of one variant refused', rc != 0 and 'two build directories' in out, out)

    # a margin table that lacks an area
    bad = os.path.join(d, 'bad.tsv')
    open(bad, 'w').write(''.join(ln for ln in open(MARGINS) if not ln.startswith('xdata\t')))
    rc, out = gate(os.path.join(b, 'pcb800869', 'out', 'silma.map'), margins=bad)
    check('margin table without an xdata row refused', rc != 0 and 'no row for xdata' in out, out)

print('test_gate_memory: %s' % ('PASS' if not fails else '%d FAIL' % fails))
sys.exit(1 if fails else 0)
