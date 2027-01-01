#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_memory.py MAP --budget BUDGET_TOML --margins MARGIN_TSV [--variant NAME] [--layout l0|l1b] [--json OUT] [--report OUT]
                [--obj OBJ_DIR [--threads THREADS_JSON]]
gate_memory.py --summary [VARIANT=]BUILD_DIR... --budget BUDGET_TOML --margins MARGIN_TSV [--json OUT] [--line-variants V,...]

Memory budget of one linked build (gate `memory`, run_gates.sh) or of several builds side by side (--summary; the
CI scripts run it after the builds, so a variant whose link failed is shown too: the linker writes the map before
tools/linkcheck.py refuses the image). Per area of the linker map (spec/build/memory_margin.tsv, docs/banking.md):

  iram     direct IRAM: the end of register bank 0, DSEG, OSEG, the bit bytes, IABS, DABS against
           budget.toml [data] limit_end (0x80; 0x80-0xFF is the stack, then the IDATA area)
  idata    indirect IRAM for cold variables: the area ISEG from budget.toml [idata] start against 0xFF (FAIL also
           when the linked ISEG does not start there: Makefile IDATA_LOC and the budget disagree)
  bits     bit variables, those of the functions' shared places included, in whole bytes (the area BSEG_BYTES), against
           [data] bits (the core has 128, internal RAM 0x20-0x2F); past it the linker stops with 'Could not get ...
           area BSEG_BYTES'
  main     the main area (every relocatable code area but HICODE and BANKn: HOME, CSEG, CONST, GSINIT, ...) against
           [areas] main_end (0x6EFF; the data of the panel, then the sector of the boot marker)
  hicode   the area HICODE against [areas] hicode_end (0xFDFF)
  bank1-7  the areas BANK1-BANK7 against [areas] bank<n>_end ([areas_l1b] in layout l1b)
  xdata    the linker XRAM (XSEG, XISEG, PSEG, the shared frames XFRAME of tools/frame_overlay.py) against the smaller of [xram] limit_bytes and the chip's window
           (--xram FIRST:LAST, default 0xE800:0xFCFF)

For each: the last used byte, the last allowed byte and the free bytes between them. Status: FAIL when an area
ends past its limit (the link itself fails then: tools/linkcheck.py, the linker's own IRAM and XRAM checks), WARN
when the free bytes are below the area's margin of the margin table, OK otherwise; `none` for an area the build
does not have. Only FAIL makes the exit status 1: the margin is an early warning, not a limit.

--obj (run_gates.sh): the IRAM table of the build: every symbol the modules' assembler files (OBJ_DIR/*.asm) put in
direct or indirect IRAM (DSEG, OSEG, BSEG bits, ISEG, IABS, DABS), statics and the compiler's spill temporaries
(_<function>_slocN_..) included, with its size, module, kind (var = a named variable, temp = a compiler temporary),
the number of instruction lines that name it in all modules (a static count) and the threads whose functions name it
(threads.json of gate threads: main and the interrupt handlers; ISR = named by a handler's code). Written to the
report (one row per symbol) and the JSON ('iram'); stdout gets one summary line. --summary copies each build's IRAM
table from BUILD_DIR/gates/memory.json when it is there.

--summary reads BUILD_DIR/link/silma.map (else BUILD_DIR/out/silma.map, else BUILD_DIR/silma.map) of each build
directory (build/<board>[-debug][-lab][-dp][-xtal][-l1b][-audio-<name>]), names the variant from the directory
(release, debug, lab, dp = DEBUG DP, release-dp, xtal, debug-xtal, lab-xtal, each with the directory's -l1b and
-audio-<name>) or from a VARIANT=BUILD_DIR argument, reads a map as layout l1b when either name says so,
prints one table line (free bytes per area, variants in the order of --line-variants, default release, debug, lab,
dp, release-dp; w = WARN, ! = FAIL) and writes every variant to the JSON. A build directory without a map (the build
stopped before the link) is listed as `nomap` and fails nothing here: the build failure is reported by the build.
"""
import json, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import layout_view  # noqa: E402

try:
    import tomllib
except ImportError:          # Python < 3.11
    tomllib = None
XRAM_DEFAULT = '0xE800:0xFCFF'      # without --xram: the RL6492 window (spec/chip/rl6492/boot.tsv)

AREAS = ('iram', 'idata', 'bits', 'main', 'hicode', 'bank1', 'bank2', 'bank3', 'bank4', 'bank5', 'bank6', 'bank7', 'xdata')
SHORT = {'iram': 'IRAM', 'idata': 'IDATA', 'bits': 'bits', 'main': 'main', 'hicode': 'HICODE', 'bank1': 'B1', 'bank2': 'B2', 'bank3': 'B3',
         'bank4': 'B4', 'bank5': 'B5', 'bank6': 'B6', 'bank7': 'B7', 'xdata': 'XDATA'}
IRAM_AREAS = ('REG_BANK_0', 'REG_BANK_1', 'REG_BANK_2', 'REG_BANK_3', 'DSEG', 'OSEG', 'BSEG_BYTES', 'BIT_BANK', 'IABS',
              'DABS')
XRAM_AREAS = ('XSEG', 'XISEG', 'PSEG', 'XFRAME')
LINE_VARIANTS = ('release', 'debug', 'lab', 'dp', 'release-dp')
IRAM_SYM_AREAS = ('DSEG', 'OSEG', 'BSEG', 'ISEG', 'IABS', 'DABS')
CODE_AREA_RE = re.compile(r'^(CSEG|HOME|HICODE|GSINIT|GSFINAL|BANK\d+)$')
SLOC_RE = re.compile(r'_sloc\d+_\d+_\d+$')


def iram_table(obj, threads_path=None):
    """the IRAM symbols of the modules (OBJ/*.asm) with their size, kind, static reference count and threads"""
    syms, refs, users = [], {}, {}
    for f in sorted(os.listdir(obj)):
        if not f.endswith('.asm'):
            continue
        mod, area, label, fn = f[:-4], None, None, None
        for ln in open(os.path.join(obj, f), errors='replace'):
            m = re.match(r'\s*\.area\s+(\w+)', ln)
            if m:
                area, label = m.group(1), None
                continue
            m = re.match(r'^(\w+)(::?)\s*(;.*)?$', ln)
            if m:
                label = (m.group(1), m.group(2) == '::')
                if CODE_AREA_RE.match(area or ''):
                    fn = (m.group(1), area)
                continue
            m = re.match(r'\s*\.ds\s+(\d+)', ln)
            if m and area in IRAM_SYM_AREAS and label:
                syms.append({'symbol': label[0], 'area': area, 'size': int(m.group(1)), 'module': mod,
                             'global': label[1], 'kind': 'temp' if SLOC_RE.search(label[0]) else 'var'})
                label = None
                continue
            body = ln.split(';', 1)[0]
            if ln[:1] == '\t' and body.strip() and not body.strip().startswith('.'):
                for name in set(re.findall(r'\b(_\w+)\b', body)):
                    refs[name] = refs.get(name, 0) + 1
                    if fn:
                        users.setdefault(name, set()).add(('%s:%s' % (mod, fn[0][1:] if fn[0].startswith('_') else
                                                                     fn[0]), fn[1]))
    th = {}
    if threads_path and os.path.isfile(threads_path):
        th = json.load(open(threads_path)).get('threads_of', {})
    for r in syms:
        # a function outside the call graph of gate threads: banked code runs only in main (interrupt handlers
        # never switch banks, gate xbank), else unknown
        ts = sorted({t for u, a in users.get(r['symbol'], ())
                     for t in th.get(u, ['main'] if a.startswith('BANK') else ['?'])})
        r.update(refs=refs.get(r['symbol'], 0), threads=ts, isr=any(t not in ('main', '?') for t in ts))
    syms.sort(key=lambda r: (IRAM_SYM_AREAS.index(r['area']), r['kind'] != 'var', -r['size'], r['symbol']))
    return syms


def iram_totals(rows):
    t = {}
    for r in rows:
        k = '%s_%s' % (r['area'], r['kind'])
        t[k] = t.get(k, 0) + r['size']
    t['isr_bytes'] = sum(r['size'] for r in rows if r['isr'] and r['area'] != 'BSEG')
    return t


def iram_summary(t):
    return ('IRAM symbols: DSEG %d B (%d named, %d compiler temporaries), OSEG %d B before overlay, %d bits, '
            'ISEG %d B; %d B named by interrupt handlers' % (
                t.get('DSEG_var', 0) + t.get('DSEG_temp', 0), t.get('DSEG_var', 0), t.get('DSEG_temp', 0),
                t.get('OSEG_var', 0) + t.get('OSEG_temp', 0), t.get('BSEG_var', 0) + t.get('BSEG_temp', 0),
                t.get('ISEG_var', 0) + t.get('ISEG_temp', 0), t['isr_bytes']))


def iram_report(rows):
    out = ['', iram_summary(iram_totals(rows)), '%-5s %5s %-4s %-44s %-30s %5s %s' % (
        'area', 'size', 'kind', 'symbol', 'module', 'refs', 'threads')]
    for r in rows:
        out.append('%-5s %4d%s %-4s %-44s %-30s %5d %s' % (r['area'], r['size'], 'b' if r['area'] == 'BSEG' else 'B',
                                                         r['kind'], r['symbol'], r['module'], r['refs'],
                                                         ','.join(r['threads']) or '-'))
    return out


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


def limits(budget, xram=None):
    """area -> (first byte, last allowed byte) from budget.toml; banks only those the budget names; xram = FIRST:LAST,
    the linker XRAM window of the chip"""
    xf, xl = (int(x, 0) for x in (xram or XRAM_DEFAULT).split(':'))
    ar = budget['areas']
    lim = {'iram': (0, num(budget['data']['limit_end']) - 1), 'bits': (0, num(budget['data']['bits']) - 1), 'main': (0, num(ar['main_end'])),
           'hicode': (num(ar['hicode_start']), num(ar['hicode_end'])),
           'xdata': (xf, min(xl, xf + num(budget['xram']['limit_bytes']) - 1))}
    if 'idata' in budget:
        lim['idata'] = (num(budget['idata']['start']), 0xFF)
    for n in range(1, 8):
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


def measure(path, lim, marg, layout='l0'):
    """area -> dict(last, limit, free, margin, status) of one linker map (an l1b link on its L0 addresses,
    layout_view.py)"""
    ar = {k: (layout_view.logical(a, layout) if 'CODE' in fl else a, z, fl) for k, (a, z, fl) in map_areas(path).items()}
    ends = {}

    def last(names):
        e = [a + s - 1 for nm, (a, s, _) in ar.items() if nm in names and s]
        return max(e) if e else None

    ends['iram'] = last(IRAM_AREAS)
    ends['idata'] = last(('ISEG',))
    ends['bits'] = 8 * ar.get('BSEG_BYTES', (0, 0))[1] - 1
    ends['xdata'] = last(XRAM_AREAS)
    ends['hicode'] = last(('HICODE',))
    for n in range(1, 8):
        ends['bank%d' % n] = last(('BANK%d' % n,))
    ends['main'] = last([nm for nm, (a, s, fl) in ar.items() if 'REL' in fl and 'CODE' in fl
                         and nm != 'HICODE' and not re.match(r'^BANK\d+$', nm)])
    out = {}
    for a in AREAS:
        if a not in lim:
            continue
        lo, hi = lim[a]
        e = ends[a]
        if e is None and a not in ('iram', 'idata', 'main', 'xdata'):
            out[a] = {'status': 'none', 'limit': hi, 'margin': marg[a]}
            continue
        free = hi - (lo - 1 if e is None else e)
        st = 'FAIL' if free < 0 else 'WARN' if free < marg[a] else 'OK'
        out[a] = {'last': e, 'limit': hi, 'free': free, 'margin': marg[a], 'status': st}
        if a == 'idata' and e is not None and ar['ISEG'][0] != lo:
            out[a].update(status='FAIL', start=ar['ISEG'][0], want_start=lo)
    return out


def worst(stats):
    s = [v['status'] for v in stats.values()]
    return 'FAIL' if 'FAIL' in s else 'WARN' if 'WARN' in s else 'OK'


def jsonable(stats):
    return {a: {k: ('0x%X' % v if k in ('last', 'limit', 'start', 'want_start') and v is not None else v) for k, v in d.items()}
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
        if a == 'bits':
            out.append('%s %-7s %d in use of %d: %d free (margin %d)' % (word, a, d['last'] + 1, d['limit'] + 1, d['free'], d['margin']))
            continue
        out.append('%s %-7s last byte %s, limit 0x%X: %d bytes free (margin %d)%s' % (
            word, a, last, d['limit'], d['free'], d['margin'],
            '; linked from 0x%X, budget start 0x%X' % (d['start'], d['want_start']) if 'start' in d else ''))
    return out


def cell(d):
    if d is None or d['status'] == 'none':
        return '-'
    return '%d%s' % (d['free'], {'OK': '', 'WARN': 'w', 'FAIL': '!'}[d['status']])


def variant_of(dirname):
    """build directory name (pcb800869-debug-lab-xtal) -> variant name (lab-xtal); dp = DEBUG DP, release-dp; the
    flash layout and a tried audio path stay in the name (pcb800869-debug-dp-l1b -> dp-l1b)"""
    base, _, audio = os.path.basename(os.path.normpath(dirname)).partition('-audio-')
    parts = base.split('-')[1:]
    lab, dp, xtal, debug = 'lab' in parts, 'dp' in parts, 'xtal' in parts, 'debug' in parts
    v = 'lab' if lab else ('dp' if debug else 'release-dp') if dp else 'debug' if debug else 'release'
    if xtal:
        v = 'xtal' if v == 'release' else v + '-xtal'
    return v + ('-l1b' if 'l1b' in parts else '') + ('-audio-' + audio if audio else '')


def layout_of(variant, dirname):
    """flash layout of a --summary build: l1b when the variant's or the build directory's name has it (Makefile VARIANT)"""
    names = variant.split('-') + os.path.basename(os.path.normpath(dirname)).split('-')
    return 'l1b' if 'l1b' in names else 'l0'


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
    budget = tomllib.load(open(budget_p, 'rb'))
    lims = {y: limits(layout_view.budget_of(budget, y), opt('--xram')) for y in layout_view.LAYOUTS}
    marg = margins(marg_p)
    vals = {'--budget', '--margins', '--json', '--report', '--variant', '--line-variants', '--obj', '--threads', '--layout', '--xram'}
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
            st = measure(m, lims[layout_of(v, d)], marg, layout_of(v, d))
            vs[v] = {'dir': os.path.basename(os.path.normpath(d)), 'map': m, 'status': worst(st), 'areas': st}
            try:
                g = json.load(open(os.path.join(d, 'gates', 'memory.json')))
            except (OSError, ValueError):
                g = {}
            if 'iram' in g:
                vs[v]['iram'] = g['iram']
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
    layout = layout_view.layout_arg(argv)
    st = measure(pos[0], lims[layout], marg, layout)
    status = worst(st)
    lines = report_lines(st)
    variant = opt('--variant') or '?'
    rows = iram_table(opt('--obj'), opt('--threads')) if opt('--obj') else None
    if rows is not None:
        lines += iram_report(rows)
    if js:
        d = {'schema': 1, 'variant': variant, 'status': status, 'areas': jsonable(st)}
        if rows is not None:
            d['iram'] = {'totals': iram_totals(rows), 'rows': rows}
        open(js, 'w').write(json.dumps(d, indent=1, sort_keys=True) + '\n')
    if opt('--report'):
        open(opt('--report'), 'w').write('\n'.join(lines) + '\n')
    for ln in lines:
        if ln.startswith(('WARN', 'FAIL')):
            print(ln)
    if rows is not None:
        print('# ' + iram_summary(iram_totals(rows)))
    nw = sum(1 for d in st.values() if d['status'] == 'WARN')
    nf = sum(1 for d in st.values() if d['status'] == 'FAIL')
    free = ' '.join('%s %s' % (SHORT[a], cell(st[a])) for a in AREAS if a in st and st[a]['status'] != 'none')
    print('# gate_memory: %d over, %d below margin; free B: %s' % (nf, nw, free))   # run_gates.sh shows 140 chars
    sys.exit(1 if nf else 0)


if __name__ == '__main__':
    main()
