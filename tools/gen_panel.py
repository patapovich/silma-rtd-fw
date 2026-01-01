#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_panel.py - a panel profile as a generated table.

Reads spec/edp/panel_profile.tsv and the chip's own rows in spec/chip/<chip>/panel_profile.tsv (one row per value of
struct panel_profile of lib/panel.h, plus the named inputs of the formulas: path, value, meaning; an
'#@ formulas:' header line names their documents) and writes panel_profile.c into the folder of the pair
(tools/target.py pair_dir: build/board/<board>/ for the board's own panel, tools/board_files.py). A row with the value `panel` or `board` takes its
number from the file of the panel or of the board (hw/, tools/silmalib/values.py). The C file has one named constant per
value with its meaning, a derived value as its formula in C (a macro of the named inputs and the helpers
of lib/panel_expr.h, exact unsigned long long math folded by the compiler) followed by a STATIC_ASSERT against the
value computed here, and the
struct initializer built from those names only. A row with the value limit:NAME takes the number of the row NAME of
spec/video/panel_limits.tsv. In the image the struct is a block of data at a fixed place (spec/edp/panel_block.md): its size and its
sum are made here. Formulas are parsed with ast over a small grammar (no eval of file
text); every intermediate is checked to stay in 0 .. 2^64 - 1, so the C expression is exact. The transmitter's drive bytes are
those of one level ('#@ drive_for:' of the chip's rows): a pair that asks for another level stops here. The host test
tests/host/test_panel_profile.c computes the derived values again. The member order, kinds and array sizes are read
from struct panel_profile of lib/panel.h (no hand copy); reg: names are checked against chip/<chip>/fields.h, chip: names against
chip/<chip>/chip_dpll_fit.h.
--check compares the file with a fresh generation. --accept-sum NUMBER prints the sum of the block with the id NUMBER in its last
place (make ACCEPT_ID=, tools/target.py accept).
"""
import argparse
import ast
import csv
import os
import re
import sys
import textwrap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_files  # noqa: E402
import target  # noqa: E402
from silmalib import conf, values  # noqa: E402

TARGET = target.load(ROOT)
SPEC = 'spec/edp/panel_profile.tsv'
CHIP_SPEC = 'spec/chip/%s/panel_profile.tsv'
OUT = os.path.join(target.pair_dir(ROOT, TARGET), 'panel_profile.c')
HEADER = 'lib/panel.h'      # struct panel_profile: member order, kinds and array sizes are read from here
FIELDS = 'chip/%s/fields.h' % TARGET.chip
CHIPFIT = 'chip/%s/chip_dpll_fit.h' % TARGET.chip  # chip: rows (tools/gen_consts.py)
CHIPDEFINE = re.compile(r'^#define\s+(CHIP_\w+)\s+(\d+)UL$', re.M)
COMMENT_ONE_LINE = 90         # longest note on one comment line (column limit 100 of .clang-format)
LIMITS = 'spec/video/panel_limits.tsv'
MEMBER = re.compile(r'^\s*(uint8_t|uint16_t|uint32_t|struct \w+)\s+(\w+)(?:\[([^\]]+)\])?;', re.M)
NOT_LEARNER = re.compile(r'^#ifndef SILMA_LEARN$(.*?)^#endif$', re.M | re.S)    # members of the block in an image only
ID_LEN = 4                  # PANEL_ID_LEN of lib/panel.h
BEHIND_IDS = 3              # bytes of the block behind the ids: `fill` and the sum
MADE = ('size', 'sum')      # members without a row: they follow from the others
HDEFINE = re.compile(r'^#define\s+(\w+)\s+(0[xX][0-9A-Fa-f]+|\d+)[uU]?\b', re.M)
META = re.compile(r'^#@\s*(\w+):\s*(.*?)\s*$')
LIMIT = {'uint8_t': 0xFF, 'uint16_t': 0xFFFF}
WIDE = 1 << 64                # unsigned long long: the C formulas are exact while every intermediate stays below
LIMIT['uint32_t'] = 0xFFFFFFFF                              # the clocks and rates of the limits
WIDTH = {'uint8_t': 1, 'uint16_t': 2, 'uint32_t': 4}        # sdcc for this MCU: low byte first, no gaps
BYTE_BITS = 8
HELPERS = {                   # name: (arguments, value, C macro of lib/panel_expr.h)
    'b0': (1, lambda x: x & ((1 << BYTE_BITS) - 1), 'PANEL_B0'),
    'b1': (1, lambda x: (x >> BYTE_BITS) & ((1 << BYTE_BITS) - 1), 'PANEL_B1'),
    'b2': (1, lambda x: (x >> (2 * BYTE_BITS)) & ((1 << BYTE_BITS) - 1), 'PANEL_B2'),
    'rdiv': (2, lambda a, b: (a + a + b) // (b + b), 'PANEL_RDIV'),
    'cdiv': (2, lambda a, b: (a + b - 1) // b, 'PANEL_CDIV'),
}
BINOP = {ast.Add: '+', ast.Sub: '-', ast.Mult: '*', ast.FloorDiv: '/', ast.Mod: '%', ast.LShift: '<<',
         ast.RShift: '>>', ast.BitAnd: '&', ast.BitOr: '|'}
CMPOP = {ast.Eq: '==', ast.LtE: '<=', ast.Lt: '<'}


def die(msg):
    sys.exit('gen_panel: ' + msg)


def cname(path):
    """PANEL_<PATH>; a designated slot 'member.PANEL_<SLOT>_IDX' names itself PANEL_<SLOT>"""
    m = re.match(r'^\w+\.PANEL_(\w+)_IDX$', path)
    return 'PANEL_' + (m.group(1) if m else re.sub(r'\W', '_', path).upper())


def binop(op, a, b, where):
    if op in (ast.FloorDiv, ast.Mod) and b == 0:
        die('%s: division by zero' % where)
    if op in (ast.LShift, ast.RShift) and b >= 64:
        die('%s: shift by %d' % (where, b))
    fn = {ast.Add: lambda: a + b, ast.Sub: lambda: a - b, ast.Mult: lambda: a * b, ast.FloorDiv: lambda: a // b,
          ast.Mod: lambda: a % b, ast.LShift: lambda: a << b, ast.RShift: lambda: a >> b, ast.BitAnd: lambda: a & b,
          ast.BitOr: lambda: a | b}
    n = fn[op]()
    if not 0 <= n < WIDE:
        die('%s: intermediate %d leaves 0 .. 2^64 - 1 (the C formula would not be exact)' % (where, n))
    return n


def calc(node, name, where, formula=True):
    """(value, C text) of an expression node; name(word) -> (value, C text). Formula grammar: + - * // % << >> & |,
    one comparison == <= <, the helpers, names, the numbers 0 and 1. Header grammar (formula=False): + - * / and
    any integer, no helpers."""
    t = type(node)
    if t is ast.Expression:
        return calc(node.body, name, where, formula)
    if t is ast.Constant and type(node.value) is int:
        if formula and node.value not in (0, 1):
            die('%s: a number other than 0 / 1 in a formula (give it a row of its own)' % where)
        return node.value, '%dull' % node.value
    if t is ast.Name:
        return name(node.id)
    if t is ast.BinOp and (type(node.op) in BINOP or (not formula and type(node.op) is ast.Div)):
        op = ast.FloorDiv if type(node.op) is ast.Div else type(node.op)
        (a, ca), (b, cb) = calc(node.left, name, where, formula), calc(node.right, name, where, formula)
        return binop(op, a, b, where), '(%s %s %s)' % (ca, BINOP[op], cb)
    if t is ast.Compare and formula and len(node.ops) == 1 and type(node.ops[0]) in CMPOP:
        (a, ca), (b, cb) = calc(node.left, name, where), calc(node.comparators[0], name, where)
        v = {ast.Eq: a == b, ast.LtE: a <= b, ast.Lt: a < b}[type(node.ops[0])]
        return int(v), '(%s %s %s)' % (ca, CMPOP[type(node.ops[0])], cb)
    if t is ast.Call and formula and type(node.func) is ast.Name and node.func.id in HELPERS and not node.keywords:
        argc, fn, macro = HELPERS[node.func.id]
        if len(node.args) != argc:
            die('%s: %s takes %d arguments' % (where, node.func.id, argc))
        args = [calc(x, name, where) for x in node.args]
        return fn(*[v for v, _ in args]), '%s(%s)' % (macro, ', '.join(c for _, c in args))
    die('%s: %s is not allowed in a formula' % (where, ast.dump(node)[:60]))


def parse(text, where):
    try:
        return ast.parse(text, mode='eval')
    except SyntaxError as e:
        die('%s: formula does not parse: %s' % (where, e.msg))


def read_spec(path, root=ROOT, t=TARGET):
    """(rows by path in file order, meta lines)"""
    rows, meta = {}, {}
    with open(path) as f:
        lines = f.read().splitlines()
    for ln in lines:
        m = META.match(ln)
        if m:
            meta[m.group(1)] = m.group(2)
    try:
        have = {'panel': values.panel(values.read(root, 'panel', t.panel)),
                'board': values.board(values.read(root, 'board', t.board))}
        lines, _ = values.fill(os.path.relpath(path, root), [ln for ln in lines if ln and not ln.startswith('#')], have)
    except (conf.ConfError, ValueError) as e:
        die(str(e))
    for r in csv.DictReader(lines, delimiter='\t'):
        p = r['path']
        if p in rows:
            die('%s: duplicate path %s' % (path, p))
        if not (r['meaning'] or '').strip():
            die('%s: %s has no meaning' % (path, p))
        rows[p] = r
    return rows, meta


def limit_rows(root, t):
    """{name: row} of the limits table with the numbers of the panel's file"""
    lines = [ln for ln in read(os.path.join(root, LIMITS)).splitlines() if ln and not ln.startswith('#')]
    try:
        lines, _ = values.fill(LIMITS, lines, {'panel': values.limits(values.read(root, 'panel', t.panel))})
    except (conf.ConfError, ValueError) as e:
        die(str(e))
    return {r['name']: r for r in csv.DictReader(lines, delimiter='\t')}


def take_limits(rows, limits):
    """the rows with the value limit:NAME, with the number and the source of that row; those of an id take their byte of it"""
    for p, r in rows.items():
        if not r['value'].startswith('limit:'):
            continue
        name = r['value'].split(':', 1)[1]
        if name not in limits:
            die('%s: %s has no row %s' % (p, LIMITS, name))
        n = int(limits[name]['value'], 0)
        if p.startswith('id.'):
            n = n.to_bytes(ID_LEN, 'big')[int(p.split('.')[1]) % ID_LEN]
        rows[p] = dict(r, value=str(n), source=limits[name].get('source') or r.get('source'))


def profile(root=ROOT, t=TARGET):
    """the rows of the pair: the common ones and the chip's, those of the two files with their number"""
    chip_spec = CHIP_SPEC % t.chip
    rows, meta = read_spec(os.path.join(root, SPEC), root, t)
    own, own_meta = read_spec(os.path.join(root, chip_spec), root, t)
    twice = [p for p in own if p in rows]
    if twice:
        die('%s: %s is a row of %s too' % (chip_spec, ', '.join(twice), SPEC))
    rows.update(own)
    take_limits(rows, limit_rows(root, t))
    for k, path, m in (('formulas', SPEC, meta), ('drive_for', chip_spec, own_meta)):
        if k not in m:
            die('%s: no "#@ %s:" header line' % (path, k))
    for part in own_meta['drive_for'].split(','):
        w, _, want = part.strip().partition(' ')
        if w not in rows or int(rows[w]['value'], 0) != int(want, 0):
            die('%s + %s ask for %s %s; the chip\'s drive bytes are known for %s only (%s)' % (
                t.board, t.panel, w, rows.get(w, {}).get('value'), own_meta['drive_for'], chip_spec))
    return rows, meta


def macros(text):
    return {m.group(1): int(m.group(2), 0) for m in HDEFINE.finditer(text)}


def layout(text, hmac, struct='panel_profile', learner=False):
    """[(member, type, count or None)] of a struct of the header; learner: without the members that only an image has"""
    m = re.search(r'^struct %s \{(.*?)^\}' % struct, text, re.M | re.S)
    if not m:
        die('%s: no struct %s' % (HEADER, struct))

    def name(w):
        if w not in hmac:
            die('%s: array size names %s, no number macro' % (HEADER, w))
        return hmac[w], w

    out = []
    for typ, member, count in MEMBER.findall(NOT_LEARNER.sub('', m.group(1)) if learner else m.group(1)):
        n = None
        if count:
            where = '%s: array size of %s' % (HEADER, member)
            n = calc(parse(re.sub(r'(\d)[uU]\b', r'\1', count), where), name, where, formula=False)[0]
        out.append((member, typ, n))
    return out


def crc16(data):
    """CRC-16/CCITT-FALSE, the one of lib/settings_log.c"""
    c = 0xFFFF
    for x in data:
        c ^= x << 8
        for _ in range(8):
            c = (c << 1 ^ 0x1021 if c & 0x8000 else c << 1) & 0xFFFF
    return c


class Gen:
    """one pass: the #defines (one per spec row, the inputs of a formula defined before it) and the initializer of
    struct panel_profile built from their names"""

    def __init__(self, rows, hmac, fmac):
        self.rows, self.hmac, self.fmac = rows, hmac, fmac
        self.defs, self.names, self.vals, self.busy, self.refs = [], {}, {}, set(), set()
        for p in rows:
            if cname(p) in hmac:
                die('%s: name %s is a macro of %s' % (p, cname(p), HEADER))

    def note(self, text):
        if len(text) <= COMMENT_ONE_LINE:
            self.defs.append('/* %s */' % text)
        else:                          # checkpatch block comment form: the formatter would reflow it otherwise
            self.defs.extend(['/*'] + [' * ' + ln for ln in textwrap.wrap(text, COMMENT_ONE_LINE)] + [' */'])

    def ref(self, path, w):
        """(value, C name) of the row w named in the formula or alias of row path"""
        if w == path or w not in self.rows or '.' in w or w in HELPERS:
            die('%s: unknown name %s' % (path, w))
        self.refs.add(w)
        c = self.define(w)
        return self.vals[w], c

    def define(self, path, limit=None):
        """the C name of a row, defined once; a #define with its source and meaning for every row but reg: / chip:"""
        if path not in self.names:
            if path in self.busy:
                die('%s: formula loop' % path)
            self.busy.add(path)
            self.names[path] = self.emit(path)
        n = self.vals[path]
        if limit is not None and not 0 <= n <= limit:
            die('%s: value %d does not fit its member' % (path, n))
        return self.names[path]

    def emit(self, path):
        r, v = self.rows[path], self.rows[path]['value']
        if v.startswith(('reg:', 'chip:')):
            w = v.split(':', 1)[1]
            if w not in self.fmac:
                die('%s: %s is no number of %s or %s' % (path, w, FIELDS, CHIPFIT))
            self.vals[path] = self.fmac[w]
            return w
        if v.startswith('='):
            self.vals[path] = self.ref(path, v[1:])[0]
            return self.names[v[1:]]
        if v.startswith('expr:'):
            e = v[len('expr:'):].strip()
            n, text = calc(parse(e, path), lambda w: self.ref(path, w), path)
            self.note('%s: %s' % (e, r['meaning']))
            self.defs.append('#define %s %s' % (cname(path), text))
            self.defs.append('STATIC_ASSERT(%s == %dull, "%s: value of gen_panel");' % (cname(path), n, cname(path)))
        else:
            try:
                n = int(v, 0)
            except ValueError:
                die('%s: value %s is no integer' % (path, v))
            if not 0 <= n < WIDE:
                die('%s: value %d out of range' % (path, n))
            self.note(r['meaning'])
            self.defs.append('#define %s %sull' % (cname(path), '0x%0*X' % (len(v) - 2, n) if v[:2].lower() == '0x'
                                                     else '%d' % n))
        self.vals[path] = n
        return cname(path)

    def array(self, member, typ, n):
        """the rows member.<index or slot name> in file order; numbered rows count 0, 1, ...; slot names designate"""
        items = [p for p in self.rows if p.startswith(member + '.')]
        idx = [p[len(member) + 1:] for p in items]
        if len(items) != n:
            die('%d rows for %s[%d]' % (len(items), member, n))
        if all(i.isdigit() for i in idx):
            if idx != [str(i) for i in range(n)]:
                die('rows %s do not count 0..%d' % (', '.join(idx), n - 1))
            return '{ ' + ', '.join(self.define(p, LIMIT[typ]) for p in items) + ' }'
        if any(i not in self.hmac for i in idx) or sorted(self.hmac[i] for i in idx) != list(range(n)):
            die('slots %s of %s are not the slots 0..%d of %s' % (', '.join(idx), member, n - 1, HEADER))
        return '{ ' + ', '.join('[%s] = %s' % (i, self.define(p, LIMIT[typ])) for i, p in zip(idx, items)) + ' }'


    def fields(self, text, struct='panel_profile', prefix='', learner=False):
        """[(row, type)] in the order of the bytes; a member without a row (size, sum) by its name"""
        out = []
        for m, typ, n in layout(text, self.hmac, struct, learner):
            at = prefix + m
            if typ.startswith('struct '):
                for i in range(n):
                    out += self.fields(text, typ.split()[1], '%s.%d.' % (at, i))
            elif n is None:
                out.append((at, typ))
            else:
                paths = [p for p in self.rows if p.startswith(at + '.')]
                if paths and not paths[0].rsplit('.', 1)[1].isdigit():      # named slots
                    paths.sort(key=lambda p: self.hmac[p.rsplit('.', 1)[1]])
                out += [(p, typ) for p in paths]
        return out

    def data(self, text, learner=False):
        """the bytes of the struct as the compiler lays them out, size and sum too"""
        fields = self.fields(text, learner=learner)
        size, out = sum(WIDTH[typ] for _, typ in fields), b''
        for p, typ in fields:
            if p in MADE:
                n = size if p == 'size' else crc16(out)
            else:
                self.define(p, LIMIT[typ])
                n = self.vals[p]
            out += n.to_bytes(WIDTH[typ], 'little')
        return out


CHIP_MAX = re.compile(r'^#define CHIP_DCLK_MAX_KHZ (\d+)UL$', re.M)
FLOOR_OFF_MS, FLOOR_LIGHT_MS, CEIL_WAIT_MS, TOTAL_MAX, DCLK_MIN_KHZ = 500, 50, 5000, 8191, 25000    # those of svc/svc_panel_data.c


def refused(v, clock_max):
    """what the image finds wrong with the values v {row: number} at its start (svc/svc_panel_data.c), '' when nothing: a build
    stops for it, and not the device"""
    waits = [v[k] for k in ('t_vcc_settle', 't_hpd_timeout', 't_lt_after_hpd', 't_bl_after_video', 't_video_after_bl_off',
                            't_vcc_after_idle', 't_vcc_off_min')]
    if waits[6] < FLOOR_OFF_MS:
        return 'the supply returns after %d ms, at least %d are needed' % (waits[6], FLOOR_OFF_MS)
    if min(waits[3:5]) < FLOOR_LIGHT_MS:
        return 'backlight and picture lie %d ms apart, at least %d are needed' % (min(waits[3:5]), FLOOR_LIGHT_MS)
    if max(waits) > CEIL_WAIT_MS:
        return 'a wait of %d ms, at most %d are taken' % (max(waits), CEIL_WAIT_MS)
    if v['lanes'] not in (1, 2, 4) or v['link_rate'] not in (0x06, 0x0A) or v['bpc'] not in (6, 8, 10):
        return 'lanes %d, lane speed code 0x%02X, %d bits per colour' % (v['lanes'], v['link_rate'], v['bpc'])
    for d in 'hv':
        total, active, start = (v['%s_%s' % (d, k)] for k in ('total', 'active', 'start'))
        if total > TOTAL_MAX or not 0 < active < total or start > total - active:
            return '%s: a picture of %d from %d on in a total of %d' % (d.upper(), active, start, total)
    khz = int.from_bytes(bytes(v['freerun_khz.%d' % i] for i in range(3)), 'big')
    if not DCLK_MIN_KHZ <= khz <= clock_max:
        return 'a display clock of %d kHz, not within %d .. %d' % (khz, DCLK_MIN_KHZ, clock_max)
    for i in range(2):
        low, high, dh = (v['tier.%d.%s' % (i, k)] for k in ('dclk_min_khz', 'dclk_max_khz', 'dh_max'))
        if not DCLK_MIN_KHZ <= low <= high or not v['dh_min'] <= dh <= TOTAL_MAX:
            return 'the limits of tier %d: clock %d .. %d kHz, h total %d .. %d' % (i, low, high, v['dh_min'], dh)
    if v['dh_min'] <= v['h_active'] or min(v['dv_min_full'], v['dv_min_win']) <= v['v_active'] or not v['dh_mult']:
        return 'the shortest totals %d x %d are not above the picture' % (v['dh_min'], min(v['dv_min_full'], v['dv_min_win']))
    return ''


def with_id(data, number):
    """the block with one more id, in the last place, and its new sum"""
    at = len(data) - BEHIND_IDS - ID_LEN
    data = data[:at] + number.to_bytes(ID_LEN, 'big') + data[at + ID_LEN:-2]
    return data + crc16(data).to_bytes(2, 'little')


def start(header_text, fields_text):
    """(generator with the rows of the pair, meta, whether the chip's fit is used)"""
    rows, meta = profile()
    hmac = macros(header_text)
    fmac = macros(fields_text)
    fit = any(r['value'].startswith('chip:') for r in rows.values())
    if fit:
        fmac.update({m.group(1): int(m.group(2)) for m in CHIPDEFINE.finditer(read(os.path.join(ROOT, CHIPFIT)))})
    return Gen(rows, hmac, fmac), meta, fit


ACCEPT = 'SILMA_ACCEPT_ID'


def gen(header_text, fields_text):
    """the generated C file of the pair"""
    g, meta, fit = start(header_text, fields_text)
    rows, hmac, body = g.rows, g.hmac, []
    whole = g.data(header_text)
    why = refused(g.vals, int(CHIP_MAX.search(read(os.path.join(ROOT, 'chip', TARGET.chip, 'chip_cfg.h'))).group(1)))
    if why:
        die('the image would not take these data (spec/edp/panel_block.md): ' + why)
    for m, typ, n in layout(header_text, hmac):
        if m == 'size':
            body.append('\t.size = sizeof(struct panel_profile),')
        elif m == 'sum':
            body += ['#ifdef ' + ACCEPT, '\t.sum = SILMA_ACCEPT_SUM,', '#else', '\t.sum = 0x%04Xu,' % int.from_bytes(whole[-2:], 'little'),
                     '#endif']
        elif typ.startswith('struct '):
            body.append('\t.%s = {' % m)
            for i in range(n):
                body += ['\t\t{'] + ['\t\t\t.%s = %s,' % (k, g.define('%s.%d.%s' % (m, i, k), LIMIT[t]))
                                    for k, t, _ in layout(header_text, hmac, typ.split()[1])] + ['\t\t},']
            body.append('\t},')
        elif m == 'id':
            ids = [g.define('id.%d' % i, LIMIT[typ]) for i in range(n)]
            more = ['(%s >> %d) & 0xFFu' % (ACCEPT, 8 * i) for i in reversed(range(ID_LEN))]
            body += ['\t.id = { ' + ', '.join(ids[:-ID_LEN]) + ',', '#ifdef ' + ACCEPT, '\t\t' + ', '.join(more), '#else',
                     '\t\t' + ', '.join(ids[-ID_LEN:]), '#endif', '\t},']
        elif n is not None:
            body.append('\t.%s = %s,' % (m, g.array(m, typ, n)))
        elif m in rows:
            body.append('\t.%s = %s,' % (m, g.define(m, LIMIT[typ])))
        else:
            die('no row for member %s' % m)
    members = set(p.split('.')[0] for p in rows if '.' in p) | set(m for m, _, _ in layout(header_text, hmac))
    stale = sorted(p for p in rows if p not in g.names or ('.' not in p and p not in members and p not in g.refs))
    if stale:
        die('rows no member or formula uses: %s' % ', '.join(stale))
    head = [
        '// SPDX-License-Identifier: GPL-2.0-or-later',
        '/* Copyright (C) 2026 The Silma authors */',
        '/*',
        ' * Generated by tools/gen_panel.py from the files of the panel and the board in hw/ and from',
        ' * %s and %s: do not edit.' % (SPEC, CHIP_SPEC % TARGET.chip),
    ] + [' * ' + ln for ln in textwrap.wrap(
        'Profile of the panel. Derived values as formulas of named inputs (%s), each with a static check of the '
        'generator value.' % meta['formulas'],
        COMMENT_ONE_LINE)] + [
        ' */',
    ] + ['#include "chip_dpll_fit.h"'] * fit + [
        '#include "chip_fields.h"',
        '#include "lib/panel.h"',
        '#include "lib/panel_expr.h"',
        '',
    ]
    return '\n'.join(head + g.defs + ['', 'STATIC_ASSERT(sizeof(struct panel_profile) == %du, "size of the block");' % len(whole), '',
                                      '/* the last id and the sum are other ones with make ACCEPT_ID= (design:panel-id) */',
                                      'const struct panel_profile CODE PLACED_AT(PANEL_BLOCK_AT) panel = {'] + body + ['};', ''])


def read(path):
    with open(path) as f:
        return f.read()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if the file is not as it would be made')
    ap.add_argument('--accept-sum', metavar='NUMBER', help='print the sum of the block with this id in its last place')
    a = ap.parse_args()
    texts = read(os.path.join(ROOT, HEADER)), read(os.path.join(ROOT, FIELDS))
    if a.accept_sum:
        print('0x%04Xu' % int.from_bytes(with_id(start(*texts)[0].data(texts[0]), int(a.accept_sum.rstrip('UL'), 0))[-2:], 'little'))
        return
    text = gen(*texts)
    board_files.put('gen_panel', ROOT, {OUT: text}, a.check)


if __name__ == '__main__':
    main()
