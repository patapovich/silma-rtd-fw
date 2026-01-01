# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""edid_values.py - the numbers of a board's EDID description and the EDID bytes they make (design:edid-caps).

values() resolves every row of spec/edid.tsv to an integer (str: rows stay text). The list is the same for every board; the
product code, the name, the options of the HDMI block and its fastest TMDS clock (value `monitor`) are the board's own, from spec/monitors.tsv. An expr: row is a formula over
  - other rows of the same file (dtd.0.h_active) and macros of lib/edid_gen.h,
  - panel.NAME: a number that the panel's file hw/panels/<panel>.conf gives (PANEL of tools/silmalib/values.py),
  - limit.NAME: a row of the panel's mode policy limits spec/video/panel_limits.tsv, with the number of the same file,
so a new panel or a moved panel limit moves the EDID with it. <panel> is the one the image is built for
(tools/target.py). Formulas are parsed with ast over a small grammar (+ - * | and the formula macros of
lib/edid_gen.h, FUNCS here); no bare numbers: a number gets a row of its own.

encode() makes the 256 bytes. It is written from the layout tables of spec/edid_m0.md, on its own, not after
lib/edid_gen.c. tools/gen_edid.py writes the same formulas as C expressions; the host test
tests/host/test_edid_gen.c lets the compiler work them out, makes the bytes with the C generator and compares, so an
error in one of the two (a formula or the layout) shows. Used by tools/gen_edid.py and
tests/host/test_refresh_caps.py."""
import ast
import csv
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import edid_fit  # noqa: E402
import target  # noqa: E402
from silmalib import conf, values as panel_values  # noqa: E402

SPEC = 'spec/edid.tsv'        # the list, for every board
MONITORS = 'spec/monitors.tsv'  # product code, name and HDMI limits of each board
OWN = {'product': 'product', 'name': 'name', 'hdmi_options': 'hdmi_options', 'hdmi_max_tmds_5mhz': 'max_tmds_5mhz'}     # row of the list: column of MONITORS
BLOCK = 128                   # bytes of one EDID block
DESC = 18                     # bytes of one descriptor
NAME = re.compile(r'[A-Za-z_]\w*(?:\.\w+)*')


def die(msg):
    sys.exit('gen_edid: ' + msg)


# the formula macros of lib/edid_gen.h with the same names (units: see there)
FUNCS = {
    'EDID_PICK': lambda on, a, b: a if on else b,
    'EDID_MM_TO_CM': lambda mm: (mm + 5) // 10,
    'EDID_LETTER_MM': lambda w_mm, ha, va: (w_mm * va + ha // 2) // ha,
    'EDID_UM_TO_MM': lambda um: (um + 500) // 1000,
    'EDID_PCLK_10KHZ': lambda h_total, v_total, hz: (h_total * v_total * hz + 5000) // 10000,
    'EDID_H_TOTAL': lambda pclk_10khz, v_total, hz: (pclk_10khz * 10000 + v_total * hz) // (v_total * hz) // 2 * 2,
    'EDID_RANGE_V_LO': lambda mhz: mhz // 1000,
    'EDID_RANGE_V_HI': lambda disp_khz, line_hz, dh, dv: min(disp_khz * 1000 // (dh * dv), line_hz // dv),
    'EDID_RANGE_H_HI': lambda line_hz: (line_hz + 999) // 1000,
    'EDID_RANGE_PCLK': lambda tmds_5mhz: (tmds_5mhz + 1) // 2,
}
BINOP = {ast.Add: lambda a, b: a + b, ast.Sub: lambda a, b: a - b, ast.Mult: lambda a, b: a * b,
         ast.BitOr: lambda a, b: a | b}


def value_column(path):
    """{path: value text} of the list (tools/gen_edid.py checks its rows)"""
    rows = {}
    with open(path) as f:
        for r in csv.DictReader((ln for ln in f if not ln.startswith('#')), delimiter='\t'):
            if r['path'] in rows:
                die('%s: duplicate path %s' % (path, r['path']))
            rows[r['path']] = r['value']
    return rows


def monitors(root):
    """{board: {row of the list: value text}} of spec/monitors.tsv"""
    with open(os.path.join(root, MONITORS), encoding='utf-8') as f:
        rows = list(csv.DictReader((ln for ln in f if not ln.startswith('#')), delimiter='\t'))
    out = {r['board']: {p: ('str:' if p == 'name' else '') + r[c] for p, c in OWN.items()} for r in rows}
    if len(out) != len(rows) or len({int(v['product'], 0) for v in out.values()}) != len(rows):
        die('%s: a board or a product code twice' % MONITORS)
    return out


def own_words(root, board, rows):
    """@rows {path: value text} with the board's own values where they say `monitor`"""
    own = monitors(root).get(board)
    marked = {p for p, v in rows.items() if v == 'monitor'}
    if marked != set(OWN):
        die('%s: the rows %s say monitor, and no other: %s' % (SPEC, ', '.join(OWN), ', '.join(sorted(marked))))
    return dict(rows, **own) if own else die('%s has no row for the board %s: a product code no other board has, and a name' % (MONITORS, board))


def board_rows(root, board):
    """{path: value text} of the list of a board"""
    return own_words(root, board, value_column(os.path.join(root, SPEC)))


def panel_tables(root, t=None):
    """{prefix: {name: Number}} of the panel names a formula may use: those of the panel the board is built with"""
    try:
        c = panel_values.read(root, 'panel', (t or target.load(root)).panel)
        return {'panel': panel_values.panel(c), 'limit': panel_values.limits(c)}
    except conf.ConfError as e:
        return die(str(e))


def panel_value(where, name, tables):
    """the value of panel.NAME / limit.NAME, or None for a name of another kind"""
    table, _, key = name.partition('.')
    if table not in tables or not key:
        return None
    if key not in tables[table]:
        die('%s: %s is no number of a panel file (tools/silmalib/values.py)' % (where, name))
    return tables[table][key].value


def formula(where, text, lookup):
    """the value of a formula; lookup(name) gives the value of a name"""
    names = []

    def slot(m):
        if m.group(0) in FUNCS:
            return m.group(0)
        names.append(m.group(0))
        return 'v_%d' % (len(names) - 1)

    def walk(n):
        if isinstance(n, ast.BinOp) and type(n.op) in BINOP:
            return BINOP[type(n.op)](walk(n.left), walk(n.right))
        if isinstance(n, ast.Name) and n.id not in FUNCS:
            return lookup(names[int(n.id[2:])])
        if isinstance(n, ast.Call) and isinstance(n.func, ast.Name) and n.func.id in FUNCS and not n.keywords:
            try:
                return FUNCS[n.func.id](*[walk(a) for a in n.args])
            except TypeError:
                die('%s: wrong number of arguments for %s' % (where, n.func.id))
        return die('%s: not allowed in a formula: %s' % (where, ast.dump(n)[:60]))

    if re.search(r'(?<![\w.])\d', text):
        die('%s: a number in expr:%s (give it a row of its own)' % (where, text))
    try:
        tree = ast.parse(NAME.sub(slot, text.strip()), mode='eval')
    except SyntaxError as e:
        die('%s: formula does not parse: %s' % (where, e.msg))
    return walk(tree.body)


def values(root, macros, t=None):
    """{path: integer, or the text of a str: row} of the EDID description of a board with its panel (t: tools/target.py)"""
    t = t or target.load(root)
    rows, tables = board_rows(root, t.board), panel_tables(root, t)
    changed = fitted(root, macros, t)
    return resolve(changed_rows(rows, changed), macros, tables) if changed else resolve(rows, macros, tables)


def fitted(root, macros, t=None):
    """{path: value text, None for a row that goes}: what the list has to say otherwise for the panel, {} when it holds as it
    is (tools/edid_fit.py). For the board's own panel it is the list of the board's own panel as it stands: a mistake in it is for the tests to find"""
    t = t or target.load(root)
    if t.panel == target.own_panel(root, t.board):
        return {}
    rows, tables = board_rows(root, t.board), panel_tables(root, t)
    with open(os.path.join(root, SPEC), encoding='utf-8') as f:
        size = edid_fit.drawn_for(f.read())
    try:
        out = edid_fit.fitted(root, resolve(rows, macros, tables), size,
                              *[{k: n.value for k, n in tables[name].items()} for name in ('panel', 'limit')])
    except edid_fit.FitError as e:
        return die('%s: %s' % (t.panel, e))
    return {p: None if v is None else str(v) for p, v in out.items()}


def changed_rows(rows, changed):
    """{path: value text} with the changes of fitted()"""
    out = dict(rows, **changed)
    return {p: v for p, v in out.items() if v is not None}


def resolve(rows, macros, tables):
    """the values of {path: value text}"""
    done, open_paths = {}, []

    def lookup(name):
        if name in rows:
            return get(name)
        n = panel_value(open_paths[-1], name, tables)
        if n is None:
            n = macros.get(name)
        return die('%s: unknown name %s' % (open_paths[-1], name)) if n is None else n

    def get(path):
        if path in done:
            return done[path]
        if path in open_paths:
            die('%s: formula loop' % path)
        open_paths.append(path)
        v = rows[path]
        if v.startswith('str:'):
            n = v[len('str:'):]
        elif v.startswith('chroma:'):
            unit, one = macros['EDID_CHROMA_X_UNIT'], macros['EDID_CHROMA_ONE']
            n = (round(float(v[len('chroma:'):]) * unit) * one + unit // 2) // unit
        elif v.startswith('='):
            n = lookup(v[1:])
        elif v.startswith('expr:'):
            n = formula(path, v[len('expr:'):], lookup)
        else:
            try:
                n = int(v, 0)
            except ValueError:
                die('%s: value %s is no integer' % (path, v))
        open_paths.pop()
        done[path] = n
        return n

    for p in rows:
        get(p)
    return done


def field(where, n, bits):
    if not 0 <= n < 1 << bits:
        die('%s: %d does not fit %d bits' % (where, n, bits))
    return n


def dtd(v, pre):
    """an 18-byte detailed timing descriptor"""
    def g(name, bits):
        return field('%s.%s' % (pre, name), v['%s.%s' % (pre, name)], bits)
    ha, hb, va, vb = g('h_active', 12), g('h_blank', 12), g('v_active', 12), g('v_blank', 12)
    hf, hs, vf, vs = g('h_front', 10), g('h_sync', 10), g('v_front', 6), g('v_sync', 6)
    hm, vm = g('h_mm', 12), g('v_mm', 12)
    out = list(g('pclk_10khz', 16).to_bytes(2, 'little'))
    for a, b in ((ha, hb), (va, vb)):
        out += [a % 256, b % 256, a // 256 * 16 + b // 256]
    out += [hf % 256, hs % 256, vf % 16 * 16 + vs % 16,
            hf // 256 * 64 + hs // 256 * 16 + vf // 16 * 4 + vs // 16]
    return out + [hm % 256, vm % 256, hm // 256 * 16 + vm // 256, 0, 0, g('flags', 8)]


def display_descriptor(tag, payload):
    """an 18-byte display descriptor: 00 00 00 tag 00 + 13 bytes, closed by 0A and filled with spaces"""
    body = list(payload)
    if len(body) < DESC - 5:
        body += [0x0A] + [0x20] * (DESC - 6 - len(body))
    if len(body) != DESC - 5:
        die('descriptor %02X: %d bytes' % (tag, len(body)))
    return [0, 0, 0, tag, 0] + body


def close(block):
    """the block filled with zeros, its checksum in the last byte"""
    if len(block) > BLOCK - 1:
        die('an EDID block of %d bytes does not fit' % (len(block) + 1))
    block = block + [0] * (BLOCK - 1 - len(block))
    return block + [-sum(block) % 256]


def standard_timing(v, k):
    """the two bytes of one standard timing; 01 01 = unused"""
    if not v.get(k + 'h_active'):
        return [1, 1]
    if v[k + 'h_active'] % 8:
        die('%sh_active: %d is no multiple of 8' % (k, v[k + 'h_active']))
    return [field(k + 'h_active', v[k + 'h_active'] // 8 - 31, 8),
            field(k + 'aspect', v[k + 'aspect'], 2) * 64 + field(k + 'refresh', v[k + 'refresh'] - 60, 6)]


def base_block(v):
    def b(name):
        return field(name, v[name], 8)
    maker = 0
    for c in v['mfg']:
        maker = maker * 32 + ord(c) - ord('A') + 1
    out = [0] + [0xFF] * 6 + [0] + list(maker.to_bytes(2, 'big')) + list(v['product'].to_bytes(2, 'little')) + [0] * 4
    out += [b(n) for n in ('week', 'year_since_1990', 'version', 'revision', 'input', 'h_cm', 'v_cm', 'gamma_code',
                           'features')]
    xy = [field(c, v['chroma.' + c], 10) for c in ('red_x', 'red_y', 'green_x', 'green_y', 'blue_x', 'blue_y',
                                                   'white_x', 'white_y')]
    for four in (xy[:4], xy[4:]):      # the low 2 bits of four codes per byte, the first on top
        out.append(four[0] % 4 * 64 + four[1] % 4 * 16 + four[2] % 4 * 4 + four[3] % 4)
    out += [c // 4 for c in xy]
    out += [b('established.%d' % i) for i in range(3)]
    for i in range(8):
        out += standard_timing(v, 'std.%d.' % i)
    out += dtd(v, 'dtd.0') + dtd(v, 'dtd.1')
    out += display_descriptor(0xFD, [b(n) for n in ('range_v_min', 'range_v_max', 'range_h_min', 'range_h_max',
                                                    'range_pclk_10mhz', 'range_timing')])
    out += display_descriptor(0xFC, v['name'].encode('ascii'))
    return close(out + [v.get('extensions', 1)])     # the CTA block, unless the description says none


HF_VRR_MIN_TOP, HF_VRR_MAX_LOW = 48, 100     # what the HDMI Forum block can say, Hz


def cta_block(v):
    def b(name):
        return field(name, v[name], 8)
    data = [2 * 32 + field('n_vics', v['n_vics'], 5)] + [b('vics.%d' % i) for i in range(v['n_vics'])]
    tmds = b('hdmi_max_tmds_5mhz')
    data += [3 * 32 + (7 if tmds else 5), 0x03, 0x0C, 0x00, b('hdmi_phys_a'), b('hdmi_phys_b')]
    data += [b('hdmi_options'), tmds] if tmds else []
    if v['amd_vrr_max_hz']:
        data += [3 * 32 + 8, 0x1A, 0x00, 0x00, 1, 1, b('amd_vrr_min_hz'), b('amd_vrr_max_hz'), 0]
    if v['hf_vrr_min_hz'] > HF_VRR_MIN_TOP or 0 < v['hf_vrr_max_hz'] < HF_VRR_MAX_LOW:
        die('hf_vrr_min_hz is at most %d, hf_vrr_max_hz 0 or at least %d' % (HF_VRR_MIN_TOP, HF_VRR_MAX_LOW))
    if v['hf_vrr_min_hz']:
        data += [3 * 32 + 10, 0xD8, 0x5D, 0xC4, 1, 0, 0, 0, 0, b('hf_vrr_min_hz'), b('hf_vrr_max_hz')]
    if v['video_caps']:
        data += [7 * 32 + 2, 0x00, b('video_caps')]
    out = [2, b('cta_revision'), 4 + len(data), b('cta_flags') + b('cta_native_dtds')] + data
    for i in range(v['n_cta_dtd']):
        out += dtd(v, 'cta_dtd.%d' % i)
    return close(out)


def encode(v):
    """the 256 EDID bytes (base block + CTA-861 extension) of the values"""
    return base_block(v) + cta_block(v)
