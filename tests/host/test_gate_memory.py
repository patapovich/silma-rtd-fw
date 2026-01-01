#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gates/gate_memory.py (gate `memory`, spec/build/memory_margin.tsv) on made-up linker maps and
the real budget.toml and margin table: areas inside their limits with room pass; free bytes below an area's margin
are a WARN that passes; the IDATA area (ISEG from budget.toml [idata] start to 0xFF) has its own row and fails
when linked elsewhere; an area past its limit fails with the bytes over (the main area 23 B past 0x6EFF, HICODE
ending at 0x10046, IRAM past 0x7F, XDATA past 0xFCFF); a bank the build does not have is `none`; --summary reads
link/silma.map before out/silma.map, lists a build without a map as `nomap` without failing, names variants from
the directory or from VARIANT=DIR, refuses two directories of one variant, takes a bare -l1b directory as a variant
of its own on the L0 addresses (also under a name without l1b), and writes the table line and the JSON;
a margin table without a row for an area is refused; the IRAM table (--obj, --threads) lists every IRAM symbol of
the modules' assembler files (statics and compiler temporaries too) with size, kind, references and threads (banked
code = main), and --summary carries it from BUILD_DIR/gates/memory.json."""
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


def one(d, tag, changes, want_rc, want, more=()):
    a = dict(BASE)
    a.update(changes)
    m = os.path.join(d, tag, 'silma.map')
    mapfile(m, a)
    js = os.path.join(d, tag, 'm.json')
    rc, out = gate(m, '--json', js, '--variant', tag, *more)
    st = json.load(open(js))['areas'] if os.path.exists(js) else {}
    ok = rc == want_rc and all(st.get(k, {}).get(f) == v for k, f, v in want)
    check(tag, ok, 'rc %d\n%s\n%s' % (rc, out, json.dumps(st)))
    return st


with tempfile.TemporaryDirectory() as d:
    st = one(d, 'room', {}, 0, [('iram', 'status', 'OK'), ('main', 'free', 0x6EFF - 0x5FFF),
                                 ('bank2', 'status', 'none'), ('xdata', 'free', 5376 - 0x400)])
    check('room: all areas OK or none', all(v['status'] in ('OK', 'none') for v in st.values()), json.dumps(st))
    one(d, 'iram-warn', {'DSEG': (0x00, 0x76, 'REL,CON')}, 0, [('iram', 'free', 10), ('iram', 'status', 'WARN')])
    one(d, 'iram-over', {'DSEG': (0x00, 0x82, 'REL,CON')}, 1, [('iram', 'free', -2), ('iram', 'status', 'FAIL')])
    one(d, 'bits-room', {}, 0, [('bits', 'free', 128 - 88), ('bits', 'status', 'OK')])
    one(d, 'bits-warn', {'BSEG_BYTES': (0x20, 0x10, 'REL,CON')}, 0, [('bits', 'free', 0), ('bits', 'status', 'WARN')])
    one(d, 'idata-room', {'ISEG': (0xE8, 0x05, 'REL,CON')}, 0,
        [('idata', 'free', 0xFF - 0xEC), ('idata', 'status', 'OK'), ('iram', 'free', 0x7F - 0x5F)])
    one(d, 'idata-empty', {}, 0, [('idata', 'free', 0x100 - 0xE8), ('idata', 'last', None)])
    one(d, 'idata-warn', {'ISEG': (0xE8, 0x15, 'REL,CON')}, 0, [('idata', 'free', 3), ('idata', 'status', 'WARN')])
    one(d, 'idata-moved', {'ISEG': (0x80, 0x02, 'REL,CON')}, 1,
        [('idata', 'status', 'FAIL'), ('idata', 'start', '0x80'), ('idata', 'want_start', '0xE8')])
    one(d, 'main-over', {'CONST': (0x515E, 0x1DB9, 'REL,CON,CODE')}, 1, [('main', 'free', -23)])
    one(d, 'main-warn', {'CONST': (0x515E, 0x1C00, 'REL,CON,CODE')}, 0, [('main', 'status', 'WARN')])
    one(d, 'hicode-over', {'HICODE': (0x8000, 0x8047, 'REL,CON,CODE')}, 1,
        [('hicode', 'last', '0x10046'), ('hicode', 'free', 0xFDFF - 0x10046), ('hicode', 'status', 'FAIL')])
    one(d, 'bank5-over', {'BANK5': (0x58000, 0x7001, 'REL,CON,CODE')}, 1, [('bank5', 'free', -1)])
    # bank 6 (the M3 bank) is measured like the others (it was missing from the summary until 2026-12-18)
    one(d, 'bank6-room', {'BANK6': (0x68000, 0x2C00, 'REL,CON,CODE')}, 0,
        [('bank6', 'status', 'OK'), ('bank6', 'free', 0x6FDFF - 0x6ABFF)])
    one(d, 'bank6-over', {'BANK6': (0x68000, 0x7E01, 'REL,CON,CODE')}, 1, [('bank6', 'free', -1)])
    # bank 7 (layout L1b only, flash bank 8): measured on its layout L0 address like every l1b area; none in L0 links
    one(d, 'bank7-none', {}, 0, [('bank7', 'status', 'none')])
    one(d, 'bank7-room', {'BANK7': (0x78000, 0x2C00, 'REL,CON,CODE')}, 0,
        [('bank7', 'status', 'OK'), ('bank7', 'free', 0x7FDFF - 0x7ABFF)])
    one(d, 'bank7-over', {'BANK7': (0x78000, 0x7E01, 'REL,CON,CODE')}, 1, [('bank7', 'free', -1)])
    one(d, 'xdata-over', {'XSEG': (0xE800, 0x1501, 'REL,CON,XDATA')}, 1, [('xdata', 'status', 'FAIL')])
    # a chip with a smaller linker window (--xram): the window is the limit, not the budget; a larger one is not
    short, wide = ('--xram', '0xE800:0xF6FF'), ('--xram', '0xE800:0xFEFF')
    one(d, 'xram-short', {'XSEG': (0xE800, 0x0F00, 'REL,CON,XDATA')}, 0, [('xdata', 'free', 0)], short)
    one(d, 'xram-short-over', {'XSEG': (0xE800, 0x0F01, 'REL,CON,XDATA')}, 1, [('xdata', 'free', -1)], short)
    # the shared frames behind XSEG (tools/frame_overlay.py) count too
    for n, size, want in (('xframe-room', 0x40, 0), ('xframe-over', 0x41, 1)):
        one(d, n, {'XSEG': (0xE800, 0x0EC0, 'REL,CON,XDATA'), 'XFRAME': (0xF6C0, size, 'REL,OVR,XDATA')}, want,
            [('xdata', 'free', -want)], short)
    one(d, 'xram-wide-over', {'XSEG': (0xE800, 0x1501, 'REL,CON,XDATA')}, 1, [('xdata', 'free', -1)], wide)
    one(d, 'bank2-zero-margin', {'BANK2': (0x28000, 0x7E00, 'REL,CON,CODE')}, 0,
        [('bank2', 'status', 'OK'), ('bank2', 'free', 0x2FDFF - 0x2FDFF)])

    # --summary: link map first, out map second, a build without a map, VARIANT=DIR, the table line, the JSON
    b = os.path.join(d, 'build')
    good = dict(BASE)
    mapfile(os.path.join(b, 'pcb800869', 'out', 'silma.map'), good)
    lab = dict(BASE, CONST=(0x515E, 0x1DB9, 'REL,CON,CODE'))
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
          and 'main %d/nomap/-23!/' % (0x6EFF - 0x5FFF) in line and s.get('line') == line and s.get('status') == 'FAIL',
          line)
    rc, out = gate('--summary', os.path.join(b, 'pcb800869'), os.path.join(b, 'pcb800869-debug'))
    check('summary: nomap alone fails nothing', rc == 0, out)
    rc, out = gate('--summary', os.path.join(b, 'pcb800869'), 'release=' + os.path.join(d, 'img'))
    check('summary: two directories of one variant refused', rc != 0 and 'two build directories' in out, out)
    mapfile(os.path.join(b, 'pcb800869-dp', 'link', 'silma.map'), good)          # release DP (m4-29)
    mapfile(os.path.join(b, 'pcb800869-debug-dp', 'link', 'silma.map'), good)    # DEBUG DP
    js = os.path.join(d, 'sum_dp.json')
    rc, out = gate('--summary', os.path.join(b, 'pcb800869-debug-dp'), os.path.join(b, 'pcb800869-dp'), '--json', js)
    v = json.load(open(js)).get('variants', {}) if os.path.exists(js) else {}
    check('summary: release DP and DEBUG DP are two variants', rc == 0 and sorted(v) == ['dp', 'release-dp']
          and out.startswith('memory free B [dp/release-dp]: '), out)

    # layout l1b: a bare build directory is a variant of its own, its map read one bank down (layout_view.py), also
    # under a name that does not say l1b; a tried audio path keeps its name too
    up = {k: (a + 0x10000 if 'CODE' in fl and a >= 0x18000 else a, z, fl) for k, (a, z, fl) in good.items()}
    up['HICODE'] = (0x18000,) + good['HICODE'][1:]
    for nm in ('pcb800869-l1b', 'pcb800869-debug-dp-l1b', 'pcb800869-debug-l1b-audio-none'):
        mapfile(os.path.join(b, nm, 'link', 'silma.map'), up)
    mapfile(os.path.join(b, 'pcb800869-audio-none', 'link', 'silma.map'), good)
    js = os.path.join(d, 'sum_l1b.json')
    rc, out = gate('--summary', *[os.path.join(b, nm) for nm in (
        'pcb800869', 'pcb800869-l1b', 'pcb800869-debug-dp', 'pcb800869-debug-dp-l1b', 'pcb800869-audio-none',
        'pcb800869-debug-l1b-audio-none')], '--json', js)
    v = json.load(open(js)).get('variants', {}) if os.path.exists(js) else {}
    check('summary: bare l1b and audio directories are variants of their own', rc == 0 and sorted(v) == [
        'debug-l1b-audio-none', 'dp', 'dp-l1b', 'release', 'release-audio-none', 'release-l1b'], out)
    # the same free bytes, but bank 5 is whole there ([areas_l1b] of budget.toml)
    whole = {k: dict(a) for k, a in v.get('release', {}).get('areas', {}).items()}
    if whole:
        whole['bank5'].update(limit='0x5FDFF', **({'free': whole['bank5']['free'] + 0xE00} if 'free' in whole['bank5'] else {}))
    check('summary: a bare l1b directory has the free bytes of the same L0 link, bank 5 whole', len(v) == 6 and all(
        x['areas'] == (whole if 'l1b' in k else v['release']['areas']) for k, x in v.items()), json.dumps(v))
    js = os.path.join(d, 'sum_l1b2.json')
    rc, out = gate('--summary', 'mine=' + os.path.join(b, 'pcb800869-l1b'), '--json', js)
    v2 = json.load(open(js)).get('variants', {}) if os.path.exists(js) else {}
    check('summary: NAME=l1b directory is read as l1b', rc == 0 and bool(v) and v2.get('mine', {}).get('areas')
          == v['release-l1b']['areas'], out)

    # the IRAM table: two made-up modules, a thread map with an ISR
    obj = os.path.join(d, 'obj')
    os.makedirs(obj)
    open(os.path.join(obj, 'kernel_x.asm'), 'w').write(
        '\t.area DSEG    (DATA)\n_k_hot::\n\t.ds 2\n_k_req::\n\t.ds 1\n_x_stat:\n\t.ds 1\n'
        '\t.area BSEG    (BIT)\n_k_flag::\n\t.ds 1\n'
        '\t.area CSEG    (CODE)\n_isr_x:\n\tmov\ta,_k_hot\n\tmov\t_k_req,a\n'
        '_main_part:\n\tmov\ta,_k_req ; _k_hot only in this comment\n\tsetb\t_k_flag\n\tmov\t_x_stat,a\n')
    open(os.path.join(obj, 'lib_y.asm'), 'w').write(
        '\t.area DSEG    (DATA)\n_calc_sloc0_1_0:\n\t.ds 4\n\t.area ISEG    (DATA)\n_cold:\n\t.ds 3\n'
        '\t.area BANK5   (CODE)\n_calc:\n\tmov\t_calc_sloc0_1_0,r7\n\tmov\tr0,#_cold\n\tmov\t_k_req,a\n')
    thr = os.path.join(d, 'threads.json')
    json.dump({'threads_of': {'kernel_x:isr_x': ['isr_x'], 'kernel_x:main_part': ['main']}}, open(thr, 'w'))
    js = os.path.join(d, 'iram.json')
    rc, out = gate(os.path.join(b, 'pcb800869', 'out', 'silma.map'), '--obj', obj, '--threads', thr, '--json', js,
                   '--report', os.path.join(d, 'iram.txt'))
    rows = {r['symbol']: r for r in json.load(open(js)).get('iram', {}).get('rows', [])} if os.path.exists(js) else {}
    want = {'_k_hot': ('DSEG', 2, 'var', 1, ['isr_x'], True), '_k_req': ('DSEG', 1, 'var', 3, ['isr_x', 'main'], True),
            '_x_stat': ('DSEG', 1, 'var', 1, ['main'], False), '_k_flag': ('BSEG', 1, 'var', 1, ['main'], False),
            '_calc_sloc0_1_0': ('DSEG', 4, 'temp', 1, ['main'], False), '_cold': ('ISEG', 3, 'var', 1, ['main'], False)}
    got = {k: (r['area'], r['size'], r['kind'], r['refs'], r['threads'], r['isr']) for k, r in rows.items()}
    check('iram table: rows, sizes, kinds, refs, threads (banked = main)', got == want, json.dumps(got))
    check('iram table: summary line', '# IRAM symbols: DSEG 8 B (4 named, 4 compiler temporaries), OSEG 0 B before '
          'overlay, 1 bits, ISEG 3 B; 3 B named by interrupt handlers' in out, out)
    os.makedirs(os.path.join(b, 'pcb800869', 'gates'), exist_ok=True)
    os.replace(js, os.path.join(b, 'pcb800869', 'gates', 'memory.json'))
    js = os.path.join(d, 'sum2.json')
    gate('--summary', os.path.join(b, 'pcb800869'), '--json', js)
    check('summary: IRAM table carried', len(json.load(open(js))['variants']['release'].get('iram', {}).get('rows', []))
          == 6, open(js).read()[:300])

    # a margin table that lacks an area
    bad = os.path.join(d, 'bad.tsv')
    open(bad, 'w').write(''.join(ln for ln in open(MARGINS) if not ln.startswith('xdata\t')))
    rc, out = gate(os.path.join(b, 'pcb800869', 'out', 'silma.map'), margins=bad)
    check('margin table without an xdata row refused', rc != 0 and 'no row for xdata' in out, out)

print('test_gate_memory: %s' % ('PASS' if not fails else '%d FAIL' % fails))
sys.exit(1 if fails else 0)
