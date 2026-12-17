#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_memory.py MAP --budget BUDGET_TOML --margins MARGIN_TSV [--variant NAME] [--json OUT] [--report OUT]
gate_memory.py --summary [VARIANT=]BUILD_DIR... --budget BUDGET_TOML --margins MARGIN_TSV [--json OUT] [--line-variants V,...]

Memory budget of one linked build (gate `memory`, run_gates.sh) or of several builds side by side (--summary; the
CI scripts run it after the builds, so a variant whose link failed is shown too: the linker writes the map before
tools/linkcheck.py refuses the image). Per area of the linker map (spec/build/memory_margin.tsv, docs/banking.md):

  iram     direct IRAM: the end of register bank 0, DSEG, OSEG, the bit bytes, ISEG, IABS, DABS against
           budget.toml [data] limit_end (0x80; 0x80-0xFF is the stack)
  main     the main area (every relocatable code area but HICODE and BANKn: HOME, CSEG, CONST, GSINIT, ...) against
           [areas] main_end (0x6FFF; the sector 0x7000 holds only the boot marker)
  hicode   the area HICODE against [areas] hicode_end (0xFDFF)
  bank1-5  the areas BANK1-BANK5 against [areas] bank<n>_end
  xdata    the linker XRAM (XSEG, XISEG, PSEG) against 0xE800 + [xram] limit_bytes - 1

For each: the last used byte, the last allowed byte and the free bytes between them. Status: FAIL when an area
ends past its limit (the link itself fails then: tools/linkcheck.py, the linker's own IRAM and XRAM checks), WARN
when the free bytes are below the area's margin of the margin table, OK otherwise; `none` for an area the build
does not have. Only FAIL makes the exit status 1: the margin is an early warning, not a limit.

--summary reads BUILD_DIR/link/silma.map (else BUILD_DIR/out/silma.map, else BUILD_DIR/silma.map) of each build
directory (build/<board>[-debug][-lab][-dp][-xtal]), names the variant from the directory (release, debug, lab, dp,
xtal, debug-xtal, lab-xtal) or from a VARIANT=BUILD_DIR argument,
prints one table line (free bytes per area, variants in the order of --line-variants, default release, debug, lab,
dp; w = WARN, ! = FAIL) and writes every variant to the JSON. A build directory without a map (the build stopped
before the link) is listed as `nomap` and fails nothing here: the build failure is reported by the build.
"""
import json, os, re, sys

try:
    import tomllib
except ImportError:          # Python < 3.11
    tomllib = None

AREAS = ('iram', 'main', 'hicode', 'bank1', 'bank2', 'bank3', 'bank4', 'bank5', 'xdata')
SHORT = {'iram': 'IRAM', 'main': 'main', 'hicode': 'HICODE', 'bank1': 'B1', 'bank2': 'B2', 'bank3': 'B3',
         'bank4': 'B4', 'bank5': 'B5', 'xdata': 'XDATA'}
IRAM_AREAS = ('REG_BANK_0', 'REG_BANK_1', 'REG_BANK_2', 'REG_BANK_3', 'DSEG', 'OSEG', 'BSEG_BYTES', 'BIT_BANK', 'ISEG',
              'IABS', 'DABS')
XRAM_AREAS = ('XSEG', 'XISEG', 'PSEG')
LINE_VARIANTS = ('release', 'debug', 'lab', 'dp')


def map_areas(path):
    """name -> (address, size, flags): the largest entry of each area (the map lists an area once per module)"""
    out = {}
    lines = open(path, errors='replace').read().split('\n')
    for k, ln in enumerate(lines):
        if ln.startswith('Area') and k + 2 < len(lines):
            m = re.match(r'^(\S+)\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+=\s+(\d+)\. bytes \(([^)]*)\)', lines[k + 2])
            if m:
                a, s = int(m.group(2), 16), int(m.group(3), 16)
                if m.group(1) not in out or s > out[m.group(1)][1]:
                    out[m.group(1)] = (a, s, m.group(5).split(','))
    return out


def num(v):
    return int(v, 0) if isinstance(v, str) else int(v)


def limits(budget):
    """area -> (first byte, last allowed byte) from budget.toml; banks only those the budget names"""
    ar = budget['areas']
    lim = {'iram': (0, num(budget['data']['limit_end']) - 1), 'main': (0, num(ar['main_end'])),
           'hicode': (num(ar['hicode_start']), num(ar['hicode_end'])),
           'xdata': (0xE800, 0xE800 + num(budget['xram']['limit_bytes']) - 1)}
    for n in range(1, 6):
        if 'bank%d_end' % n in ar:
            lim['bank%d' % n] = (num(ar['bank%d_start' % n]), num(ar['bank%d_end' % n]))
    return lim


def margins(path):
    """area -> warn_free_bytes from the margin table (header row: area, warn_free_bytes, ...)"""
    rows = [ln.rstrip('\n').split('\t') for ln in open(path) if ln.strip()]
    head = rows[0]
    ia, iw = head.index('area'), head.index('warn_free_bytes')
    out = {}
    for r in rows[1:]:
        if r[ia] not in AREAS:
            raise SystemExit('gate_memory: %s: unknown area %r' % (path, r[ia]))
        out[r[ia]] = int(r[iw])
    missing = [a for a in AREAS if a not in out]
    if missing:
        raise SystemExit('gate_memory: %s: no row for %s' % (path, ', '.join(missing)))
    return out


def measure(path, lim, marg):
    """area -> dict(last, limit, free, margin, status) of one linker map"""
    ar = map_areas(path)
    ends = {}

    def last(names):
        e = [a + s - 1 for nm, (a, s, _) in ar.items() if nm in names and s]
        return max(e) if e else None

    ends['iram'] = last(IRAM_AREAS)
    ends['xdata'] = last(XRAM_AREAS)
    ends['hicode'] = last(('HICODE',))
    for n in range(1, 6):
        ends['bank%d' % n] = last(('BANK%d' % n,))
    ends['main'] = last([nm for nm, (a, s, fl) in ar.items() if 'REL' in fl and 'CODE' in fl
                         and nm != 'HICODE' and not re.match(r'^BANK\d+$', nm)])
    out = {}
    for a in AREAS:
        if a not in lim:
            continue
        lo, hi = lim[a]
        e = ends[a]
        if e is None and a not in ('iram', 'main', 'xdata'):
            out[a] = {'status': 'none', 'limit': hi, 'margin': marg[a]}
            continue
        free = hi - (lo - 1 if e is None else e)
        st = 'FAIL' if free < 0 else 'WARN' if free < marg[a] else 'OK'
        out[a] = {'last': e, 'limit': hi, 'free': free, 'margin': marg[a], 'status': st}
    return out


def worst(stats):
    s = [v['status'] for v in stats.values()]
    return 'FAIL' if 'FAIL' in s else 'WARN' if 'WARN' in s else 'OK'


def jsonable(stats):
    return {a: {k: ('0x%X' % v if k in ('last', 'limit') and v is not None else v) for k, v in d.items()}
            for a, d in stats.items()}


def report_lines(stats):
    out = []
    for a in AREAS:
        if a not in stats:
            continue
        d = stats[a]
        if d['status'] == 'none':
            out.append('INFO %-7s not in this build (limit 0x%X)' % (a, d['limit']))
            continue
        word = {'OK': 'INFO', 'WARN': 'WARN', 'FAIL': 'FAIL'}[d['status']]
        last = '-' if d['last'] is None else '0x%X' % d['last']
        out.append('%s %-7s last byte %s, limit 0x%X: %d bytes free (margin %d)' % (
            word, a, last, d['limit'], d['free'], d['margin']))
    return out


def cell(d):
    if d is None or d['status'] == 'none':
        return '-'
    return '%d%s' % (d['free'], {'OK': '', 'WARN': 'w', 'FAIL': '!'}[d['status']])


def variant_of(dirname):
    """build directory name (pcb800869-debug-lab-xtal) -> variant name (lab-xtal)"""
    parts = os.path.basename(os.path.normpath(dirname)).split('-')[1:]
    lab, dp, xtal = 'lab' in parts, 'dp' in parts, 'xtal' in parts
    v = 'lab' if lab else 'dp' if dp else 'debug' if 'debug' in parts else 'release'
    if xtal:
        v = 'xtal' if v == 'release' else v + '-xtal'
    return v


def table_line(vs, order):
    shown = [v for v in order if v in vs]
    cols = []
    for a in AREAS:
        cells = [cell(vs[v]['areas'].get(a)) if vs[v]['status'] != 'nomap' else 'nomap' for v in shown]
        if all(c == '-' for c in cells):
            continue
        cols.append('%s %s' % (SHORT[a], '/'.join(cells)))
    return 'memory free B [%s]: %s' % ('/'.join(shown), ' | '.join(cols))


def main():
    argv = sys.argv[1:]
    opt = lambda k: argv[argv.index(k) + 1] if k in argv else None
    if tomllib is None:
        sys.exit('gate_memory: Python 3.11+ (tomllib) needed')
    budget_p, marg_p = opt('--budget'), opt('--margins')
    if not budget_p or not marg_p:
        sys.exit(__doc__)
    lim = limits(tomllib.load(open(budget_p, 'rb')))
    marg = margins(marg_p)
    vals = {'--budget', '--margins', '--json', '--report', '--variant', '--line-variants'}
    pos = [x for i, x in enumerate(argv) if not x.startswith('--') and (i == 0 or argv[i - 1] not in vals)]
    js, name = opt('--json'), 'silma'
    if '--summary' in argv:
        order = (opt('--line-variants') or ','.join(LINE_VARIANTS)).split(',')
        vs = {}
        for arg in pos:
            v, d = arg.split('=', 1) if '=' in arg else (variant_of(arg), arg)
            if v in vs:
                sys.exit('gate_memory: two build directories of the variant %s' % v)
            m = next((p for p in (os.path.join(d, 'link', name + '.map'), os.path.join(d, 'out', name + '.map'),
                                  os.path.join(d, name + '.map')) if os.path.isfile(p)), None)
            if m is None:
                vs[v] = {'dir': os.path.basename(os.path.normpath(d)), 'status': 'nomap', 'areas': {}}
                continue
            st = measure(m, lim, marg)
            vs[v] = {'dir': os.path.basename(os.path.normpath(d)), 'map': m, 'status': worst(st), 'areas': st}
        allst = [x['status'] for x in vs.values()]
        status = 'FAIL' if 'FAIL' in allst else 'WARN' if 'WARN' in allst else 'OK'
        shown = [v for v in order if v in vs] or sorted(vs)
        line = table_line(vs, shown)
        order = order + sorted(v for v in vs if v not in order)
        if js:
            out = {'schema': 1, 'status': status, 'line': line, 'margins': marg,
                   'variants': {v: dict(x, areas=jsonable(x['areas'])) for v, x in vs.items()}}
            open(js + '.tmp', 'w').write(json.dumps(out, indent=1, sort_keys=True) + '\n')
            os.replace(js + '.tmp', js)
        print(line)
        for v in order:
            if v in vs:
                bad = ['%s %s' % (a, d['status']) for a, d in vs[v]['areas'].items() if d['status'] in ('WARN', 'FAIL')]
                print('  %-10s %-5s %s' % (v, vs[v]['status'], ', '.join(bad)))
        sys.exit(1 if status == 'FAIL' else 0)
    if len(pos) != 1:
        sys.exit(__doc__)
    st = measure(pos[0], lim, marg)
    status = worst(st)
    lines = report_lines(st)
    variant = opt('--variant') or '?'
    if js:
        open(js, 'w').write(json.dumps({'schema': 1, 'variant': variant, 'status': status, 'areas': jsonable(st)},
                                       indent=1, sort_keys=True) + '\n')
    if opt('--report'):
        open(opt('--report'), 'w').write('\n'.join(lines) + '\n')
    for ln in lines:
        if not ln.startswith('INFO'):
            print(ln)
    nw = sum(1 for d in st.values() if d['status'] == 'WARN')
    nf = sum(1 for d in st.values() if d['status'] == 'FAIL')
    free = ' '.join('%s %s' % (SHORT[a], cell(st[a])) for a in AREAS if a in st and st[a]['status'] != 'none')
    print('# gate_memory: %d over, %d below margin; free B: %s' % (nf, nw, free))   # run_gates.sh shows 140 chars
    sys.exit(1 if nf else 0)


if __name__ == '__main__':
    main()
