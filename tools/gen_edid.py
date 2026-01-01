#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_edid.py - the board's EDID description and the image's EDID table as generated files.

For the first board of hw/tested.conf (the others: tools/first_edid.py --full). Reads spec/edid.tsv (one row per member of struct edid_cfg of lib/edid_gen.h: member path, value,
meaning) and makes edid_cfg.c in build/board/<board>/ (tools/board_files.py): one named constant per value with its
meaning, and the struct initializer built from those names only. lib/edid_gen.c makes the 256 EDID bytes from the
struct; the host test tests/host/test_edid_gen.c compares them with spec/edid_m0.hex. Beside it
edid_bytes.c, the 256-byte table the image serves, from spec/edid_m0.hex. The member order, kinds and
array sizes are read from struct edid_cfg of lib/edid_gen.h (no hand copy). --check compares the
files with a fresh generation, and the SHA-256 that spec/edid_m0.md states with the bytes. For another panel than the board's own the same files,
the hex files too, go into the folder of the pair (tools/target.py pair_dir).

The hex files stand in the tree and are written here too (make edid): spec/edid_m0.hex and spec/edid_bob.hex (an image with bob) are the
bytes that tools/edid_values.py works out from the same rows and from the panel the board is built with. A derived
value is a formula in edid_cfg.c (a panel limit by its PANEL_POLICY_ name), so the host test compares two workings.
edid_feat.c holds the audio blocks that an image can add to that table (lib/edid_feat.h), from the row
edid_audio of spec/audio/offer.tsv; none for a board with audio = none. tools/first_edid.py makes that file for the images with the frame
memory of another board (gen_feat(), followed()).
"""
import argparse
import csv
import hashlib
import math
import os
import re
import sys
import textwrap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_files  # noqa: E402
import edid_values as ev  # noqa: E402
import gen_consts  # noqa: E402
import target  # noqa: E402
from silmalib import values as panel_values  # noqa: E402

BOARD = target.board()
SPEC = ev.SPEC
PAIR_DIR = target.pair_dir(ROOT, target.load(ROOT))
OWN = PAIR_DIR == target.made_dir(BOARD)        # the board's own panel: its hex files stand in spec/
OUT = PAIR_DIR + '/edid_cfg.c'
# the image's EDID table: the bytes of the spec byte image (spec/edid_m0.md: 'the bytes in the image equal
# edid_m0.hex'), made here from the description; lib/edid_gen.c makes the same bytes on the host
# (tests/host/test_edid_gen.c), so the image carries the table, not the generator (beta-2 space work: about 3 KB of
# code in every variant)
# a bob image (POLICY_BOB of lib/policy_limits.h, design:interlace) lists the six interlaced VICs: its own byte image
POLICY_HDR = 'lib/policy_limits.h'


def bob_image():
    m = re.search(r'^#define POLICY_BOB (\d+)', open(os.path.join(ROOT, POLICY_HDR)).read(), re.M)
    return bool(m and int(m.group(1)))


HEX_M0, HEX_BOB = ('spec' if OWN else PAIR_DIR) + '/edid_m0.hex', ('spec' if OWN else PAIR_DIR) + '/edid_bob.hex'
HEX_FILE = HEX_BOB if bob_image() else HEX_M0
SPEC_HEX = HEX_FILE if OWN else os.path.basename(HEX_FILE)      # as the table names it: tools/gen_pair.py works in a folder of a made-up name
DOC = 'spec/edid_m0.md'       # states the SHA-256 of the bytes of HEX_M0
OUT_BYTES = PAIR_DIR + '/edid_bytes.c'
OUT_FEAT = PAIR_DIR + '/edid_feat.c'
FEAT_HEADER = 'lib/edid_feat.h'
AUDIO_SPEC = 'spec/audio/offer.tsv'     # row edid_audio: lpcm_2ch_<rates in kHz>_<bits>
# short audio descriptor of LPCM (rates and sample sizes are bit masks), block tags in bits 7:5
SAD_RATE = {'32': 1, '44': 2, '48': 4, '88': 8, '96': 16, '176': 32, '192': 64}
SAD_BITS = {'16': 1, '20': 2, '24': 4}
# 7.5.13 and 7.5.5: the blocks of the setting HDR (spec/video/hdr.md)
TAG_EXTENDED, TAG_VENDOR = 7, 3
EXT_HDR_STATIC, HDR_EOTFS, HDR_TYPE_1 = 6, 1 << 0 | 1 << 2 | 1 << 3, 1 << 0
LUM_ONE, LUM_STEPS, LUM_MIN_FULL = 50, 32, 255          # max = 50 x 2 ^ (code / 32) cd/m2, min = max x (code / 255) ^ 2 / 100
EXT_COLORIMETRY, COLOR_BT2020_RGB, COLOR_BT2020_YCC = 5, 1 << 7, 1 << 6
SAD_LPCM_2CH = 1 << 3 | 1      # coding type 1 (LPCM), channel count - 1
SPEAKER_FL_FR = 1              # speaker allocation: front left / right
TAG_AUDIO, TAG_VIDEO, TAG_SPEAKER = 1, 2, 4
CTA_BASIC_AUDIO = 0x40         # CTA flags byte: the sink takes basic audio
CTA_YCC = 1 << 5 | 1 << 4      # CTA flags byte: YCbCr 4:4:4 and 4:2:2 (design:ycc)
CTA_AT, CTA_DTD, CTA_FIRST = 128, 2, 4
VRR_SPAN = 11                  # Hz; Linux takes a display for variable only with more than 10 Hz between the two rates
EDID_HDMI_OPT = 6              # lib/edid_feat.h: the options byte of the HDMI vendor block
HEX_ROW = 16   # bytes per line of the hex files
EDID_ROW = 8  # bytes per table row (fits the 100-column limit with the offset comment)
HEADER = 'lib/edid_gen.h'  # struct edid_cfg: member order, kinds and array sizes are read from here
COMMENT_ONE_LINE = 90  # longest note on one comment line (column limit 100 of .clang-format)
CHROMA_X_UNIT = 10000  # EDID_CHROMA_X_UNIT of lib/edid_gen.h: chroma:X is passed as X x 10000 (checked below)
MEMBER = re.compile(r'^\s*(char|uint8_t|uint16_t|struct\s+(\w+))\s+(\w+)(?:\[(\w+)\])?;', re.M)
HDEFINE = re.compile(r'^#define\s+(\w+)(\()?\s*(?:(0[xX][0-9A-Fa-f]+|\d+)[uU]?\b)?', re.M)
HEX_HEAD = {
    HEX_M0: ['# Silma M0 EDID, 256 bytes (base block + CTA-861 extension). Rationale: spec/edid_m0.md'],
    HEX_BOB: ['# Silma EDID of a bob image (POLICY_BOB 1, design:interlace), 256 bytes: spec/edid_m0.hex plus the six '
              'interlaced', '# VICs 5, 20, 6, 7, 21, 22 in the video data block (vics.12-17 of ' + SPEC + ')'],
}
HEAD = [
    '// SPDX-License-Identifier: GPL-2.0-or-later',
    '/* Copyright (C) 2026 The Silma authors */',
    '/*',
    ' * Generated by tools/gen_edid.py from %s: do not edit.' % SPEC,
    ' * %s HDMI EDID description (M0): every value with its meaning; the meaning per' % BOARD.upper(),
    ' * byte in spec/edid_m0.md. The bytes lib/edid_gen.c makes from it must equal spec/edid_m0.hex (host',
    ' * test tests/host/test_edid_gen.c).',
    ' */',
    '#include "board.h"',
    '#include "panel_policy.h"',
    '',
]
BYTES_HEAD = [
    '// SPDX-License-Identifier: GPL-2.0-or-later',
    '/* Copyright (C) 2026 The Silma authors */',
    '/*',
    ' * Generated by tools/gen_edid.py from %s: do not edit.' % SPEC_HEX,
    ' * %s HDMI EDID as the image serves it (base block + CTA-861 extension); the meaning' % BOARD.upper(),
    ' * per byte in spec/edid_m0.md. lib/edid_gen.c makes the same bytes from the description',
    ' * of edid_cfg.c (host test tests/host/test_edid_gen.c); the image carries this table only.',
    ' */',
    '#include "board.h"',
    '',
]
FEAT_HEAD = [
    '// SPDX-License-Identifier: GPL-2.0-or-later',
    '/* Copyright (C) 2026 The Silma authors */',
    '/*',
    ' * Generated by tools/gen_edid.py from %s (row edid_audio): do not edit.' % AUDIO_SPEC,
    ' * The audio, HDR and AMD VRR blocks that ip/ddc/ddc_feat.c can add to the EDID table of',
    ' * edid_bytes.c (lib/edid_feat.h).',
    ' */',
    '#include "board.h"',
    '',
]


def die(msg):
    sys.exit('gen_edid: ' + msg)


def cname(path):
    return 'EDID_' + re.sub(r'\W', '_', path).upper()


def read_rows(path):
    rows = {}
    with open(path) as f:
        for r in csv.DictReader((ln for ln in f if not ln.startswith('#')), delimiter='\t'):
            if r['path'] in rows:
                die('%s: duplicate path %s' % (path, r['path']))
            rows[r['path']] = r
    for p, v in ev.own_words(ROOT, BOARD, {p: r['value'] for p, r in rows.items()}).items():
        rows[p]['value'] = v
    return rows


def panel_rows(rows, macros):
    """the rows with what tools/edid_fit.py changes for a panel of another size"""
    out = dict(rows)
    for p, v in ev.fitted(ROOT, image(macros)).items():
        if v is None:
            out.pop(p, None)
        else:
            out[p] = {'path': p, 'value': v, 'source': '', 'meaning': 'fitted to the panel by tools/edid_fit.py'}
    return out


def header_macros(text):
    """{name: value or None} of the #defines of lib/edid_gen.h (None: not a plain number)"""
    return {m.group(1): None if m.group(2) or not m.group(3) else int(m.group(3), 0) for m in HDEFINE.finditer(text)}


def image(macros, ilace=0, fast=0):
    """@macros with what an image shows: @ilace interlaced formats, @fast those of 70 to 75 Hz (it uses a frame memory)"""
    return dict(macros, EDID_ILACE_ON=ilace, EDID_FAST_ON=fast)


def struct_members(text, name):
    m = re.search(r'^struct %s \{(.*?)^\};' % name, text, re.M | re.S)
    if not m:
        die('%s: no struct %s' % (HEADER, name))
    return MEMBER.findall(m.group(1))


def layout(text):
    """[(member, kind, count)] of struct edid_cfg: kind 'v' value, 's' characters, 'a' array of values, or the
    member list of a struct array"""
    macros, out = header_macros(text), []
    for typ, sub, member, count in struct_members(text, 'edid_cfg'):
        n = 1 if not count else int(count, 0) if count[0].isdigit() else macros.get(count)
        if n is None:
            die('%s: array size %s of %s is no number' % (HEADER, count, member))
        kind = [m for _, _, m, _ in struct_members(text, sub)] if sub else 's' if typ == 'char' else \
            'a' if count else 'v'
        out.append((member, kind, n))
    if macros.get('EDID_CHROMA_X_UNIT') != CHROMA_X_UNIT:
        die('%s: EDID_CHROMA_X_UNIT is not %d' % (HEADER, CHROMA_X_UNIT))
    return out, macros


def char(c):
    return "'\\n'" if c == '\n' else "'%s'" % c.replace("'", "\\'")


def limit_macros(path):
    """row name -> C name of the panel's policy limits (tools/gen_consts.py: prefix, key, unit)"""
    jobs = [j for j in gen_consts.JOBS if j[0] == path]
    if not jobs:
        die('%s is no table of tools/gen_consts.py' % path)
    prefix = jobs[0][3]
    out = {}
    with open(os.path.join(ROOT, path)) as f:
        for ln in f:
            col = ln.split('\t')
            if not ln.startswith('#') and len(col) > 2 and col[0] != 'name':
                out[col[0]] = prefix + col[0].upper() + ('' if col[2] == '-' else '_' + col[2].upper())
    return out


def text(row, n):
    """the characters of a str: value; the monitor name is padded as EDID asks: 0x0A, then spaces"""
    t = row['value'][len('str:'):]
    if len(t) < n:
        t = t + '\n' + ' ' * (n - len(t) - 1)
    if len(t) != n:
        die('%s: %d characters, the member has %d' % (row['path'], len(t), n))
    return '{ ' + ', '.join(char(c) for c in t) + ' }'


def number(path, v):
    """an integer as C text, normalised (decimal, or upper-case hex with the digits as written)"""
    try:
        n = int(v, 0)
    except ValueError:
        die('%s: value %s is no integer' % (path, v))
    return '0x%0*Xu' % (len(v) - 2, n) if v[:2].lower() == '0x' else '%du' % n


def chroma(path, v):
    """chroma:X -> EDID_CHROMA_CODE() of lib/edid_gen.h with X in units of 1/10000 (exact, else an error)"""
    x = round(float(v) * CHROMA_X_UNIT)
    if abs(x - float(v) * CHROMA_X_UNIT) > 1e-6 or not 0 <= x < CHROMA_X_UNIT:
        die('%s: chroma %s is not a coordinate with at most four decimals' % (path, v))
    return 'EDID_CHROMA_CODE(%du)' % x, 'edid.chroma = round(%s x 1024)' % v


class Gen:
    """the #defines (one per spec row) and the initializer of struct edid_cfg built from their names"""

    def __init__(self, rows, macros):
        self.rows, self.macros, self.defs, self.used = rows, macros, [], set()
        self.tables, self.profile = ev.panel_tables(ROOT), {}
        self.limits = limit_macros(gen_consts.PANEL_LIMITS)
        for p in rows:
            if cname(p) in macros:
                die('%s: name %s is a macro of %s' % (p, cname(p), HEADER))

    def expr(self, path, e):
        """an expr: value as C: names of other rows -> their constants, macros of lib/edid_gen.h as they are, panel.X
        -> a constant with the number of the panel profile, limit.X -> its macro of the panel's limits header"""
        def name(m):
            w = m.group(0)
            if w in self.rows and w != path:
                while self.rows[w]['value'].startswith('='):   # an =row has no constant of its own
                    w = self.rows[w]['value'][1:]
                return cname(w)
            if w in self.macros:
                return w
            n = ev.panel_value(path, w, self.tables)
            if n is None:
                die('%s: unknown name %s in expr:%s' % (path, w, e))
            if w.startswith('limit.'):
                return self.limits[w[len('limit.'):]]
            self.profile[w] = n
            return cname(w)
        return '(' + ev.NAME.sub(name, e) + ')'

    def profile_defs(self):
        """the constants of the panel profile that the formulas use"""
        out = []
        for w, n in self.profile.items():
            line = self.tables['panel'][w[len('panel.'):]]
            out += ['/* HW:[%s] %s = %s: %s of the panel */' % (line.part, line.line, line.raw, w[len('panel.'):]),
                    '#define %s %du' % (cname(w), n)]
        return out

    def define(self, path):
        r = self.rows[path]
        self.used.add(path)
        v = r['value']
        if v.startswith('='):
            if v[1:] not in self.rows:
                die('%s: unknown constant %s' % (path, v[1:]))
            return cname(v[1:])
        how = ''
        if v.startswith('chroma:'):
            val, how = chroma(path, v[len('chroma:'):])
        elif v.startswith('expr:'):
            val = self.expr(path, v[len('expr:'):].strip())
        else:
            val = number(path, v)
        note = '%s%s' % (r['meaning'], '; ' + how if how else '')
        if len(note) <= COMMENT_ONE_LINE:
            self.defs.append('/* %s */' % note)
        else:                          # checkpatch block comment form: the formatter would reflow it otherwise
            self.defs.extend(['/*'] + [' * ' + ln for ln in textwrap.wrap(note, COMMENT_ONE_LINE)] + [' */'])
        self.defs.append('#define %s %s' % (cname(path), val))
        return cname(path)

    def array(self, member, n):
        """the rows member.<index or name> in file order; numbered rows must count 0, 1, ..."""
        items = [p for p in self.rows if p.startswith(member + '.') and '.' not in p[len(member) + 1:]]
        idx = [p[len(member) + 1:] for p in items]
        if len(items) > n or (any(i.isdigit() for i in idx) and idx != [str(i) for i in range(len(idx))]):
            die('%s: rows %s do not fit %s[%d]' % (SPEC, ', '.join(idx), member, n))
        return '{ ' + ', '.join(self.define(p) for p in items) + ' }'

    def value(self, member, kind, n):
        if kind == 's':
            self.used.add(member)
            return text(self.rows[member], n)
        if kind == 'v':
            return self.define(member)
        if kind == 'a':
            return self.array(member, n)
        subs = []
        for i in range(n):
            p = '%s.%d' % (member, i)
            if any(k.startswith(p + '.') for k in self.rows):
                subs.append('{ ' + ', '.join(self.define('%s.%s' % (p, m)) for m in kind) + ' }')
        return '{ ' + ', '.join(subs) + ' }'     # one line: the formatter lays it out


def gen(rows, header_text):
    lay, macros = layout(header_text)
    g = Gen(rows, macros)
    for p in rows:
        if not any(p == m or p.startswith(m + '.') for m, _, _ in lay):
            g.define(p)                # a named constant used by '=name' or expr:
    body = ['\t.%s = %s,' % (m, g.value(m, k, n)) for m, k, n in lay]   # designated: the member names itself
    missing = set(rows) - g.used
    if missing:
        die('rows that are no member: %s' % ', '.join(sorted(missing)))
    return '\n'.join(HEAD + g.profile_defs() + g.defs + ['', 'const struct edid_cfg CODE board_edid_cfg = {'] + body +
                     ['};', ''])


def hex_text(rel, data):
    """a spec byte image: comment lines, then 'OFF: b0 b1 ...' lines"""
    rows = ['%02X: %s' % (o, ' '.join('%02X' % b for b in data[o:o + HEX_ROW])) for o in range(0, len(data), HEX_ROW)]
    return '\n'.join(HEX_HEAD[rel] + ['# generated by tools/gen_edid.py from %s and the panel tables (make edid)' % SPEC,
                                       '# offset: 16 bytes'] + rows + [''])


def gen_bytes(data):
    """edid_bytes.c: the image's EDID table, eight bytes per row, the row's offset in the comment"""
    rows = ['\t%s /* %02X */' % (' '.join('0x%02X,' % b for b in data[o:o + EDID_ROW]), o)
            for o in range(0, len(data), EDID_ROW)]
    return '\n'.join(BYTES_HEAD + ['const uint8_t CODE board_edid[EDID_SIZE] = {'] + rows + ['};', ''])


def luminance(t):
    """the three luminance bytes of the HDR static metadata block for the panel of the target @t: desired largest, largest of a whole frame
    (the same: a backlight without zones) and smallest; none for a panel without a meter reading in its file"""
    light = panel_values.measured_light(panel_values.read(ROOT, 'panel', t.panel))
    if light is None:
        return []
    top = round(LUM_STEPS * math.log2(light[0] / LUM_ONE))
    low = round(LUM_MIN_FULL * math.sqrt(100 * light[1] / (LUM_ONE * 2 ** (top / LUM_STEPS))))
    if not (0 < top <= 0xFF and 0 < low <= 0xFF):       # 0 = not said
        die('the measured light of the panel %s does not fit the EDID bytes' % t.panel)
    return [top, top, low]


def gen_feat(data, header, t, amd=None):
    """build/board/<board>/edid_feat.c of the target @t: the audio, HDR and AMD VRR blocks, placed after the video data block of the table
    @data; a board without audio gets no audio block; @amd: (lowest, highest) Hz of the AMD VRR block, None: as AUDIO_SPEC says"""
    silent, light = target.facts(ROOT, t.board).sound == 'none', luminance(t)
    rows = {r['item']: r['value'] for r in csv.DictReader(
        (ln for ln in open(os.path.join(ROOT, AUDIO_SPEC)) if not ln.startswith('#')), delimiter='\t')}
    m = re.fullmatch(r'lpcm_2ch((?:_\d+)+)', rows.get('edid_audio', ''))
    words = m.group(1)[1:].split('_') if m else []
    rates, bits = [w for w in words if w in SAD_RATE], [w for w in words if w in SAD_BITS]
    if not silent and (not rates or not bits or len(rates) + len(bits) != len(words) or len(set(words)) != len(words)):
        die('%s: edid_audio %r is not lpcm_2ch_<rates>_<bits>' % (AUDIO_SPEC, rows.get('edid_audio')))
    sad = [SAD_LPCM_2CH, sum(SAD_RATE[w] for w in rates), sum(SAD_BITS[w] for w in bits)]
    speaker = [SPEAKER_FL_FR, 0, 0]
    blk = [] if silent else [TAG_AUDIO << 5 | len(sad)] + sad + [TAG_SPEAKER << 5 | len(speaker)] + speaker
    room = header_macros(header)['EDID_FEAT_BLK_MAX']
    cta = data[CTA_AT:]
    at = CTA_FIRST
    while at < cta[CTA_DTD] and cta[at] >> 5 != TAG_VIDEO:
        at += 1 + (cta[at] & 0x1F)
    if at >= cta[CTA_DTD]:
        die('no video data block to put the audio blocks after')
    at += 1 + (cta[at] & 0x1F)
    if at + EDID_HDMI_OPT >= cta[CTA_DTD] or cta[at] >> 5 != TAG_VENDOR or cta[at + 1:at + 4] != [0x03, 0x0C, 0x00] or cta[at] & 0x1F < EDID_HDMI_OPT or cta[at + EDID_HDMI_OPT]:
        die('no HDMI block with an options byte of 0 right behind the video data block')
    if len(blk) > room or any(cta[-1 - len(blk):-1]):
        die('no room for %d bytes of audio blocks' % len(blk))
    # each block: its length is one byte more than the payload, the extended tag
    hdr = [b for ext, pay in ((EXT_HDR_STATIC, [HDR_EOTFS, HDR_TYPE_1] + light), (EXT_COLORIMETRY, [COLOR_BT2020_RGB | COLOR_BT2020_YCC, 0]))
           for b in [TAG_EXTENDED << 5 | (len(pay) + 1), ext] + pay]
    if len(hdr) > room or any(cta[-1 - len(blk) - len(hdr):-1]):
        die('no room for %d bytes of HDR blocks behind the audio blocks' % len(hdr))
    m = re.fullmatch(r'none|range_(\d+)_(\d+)', rows.get('edid_amd_vrr', 'none'))
    if not m or m.group(1) and not 0 < int(m.group(1)) < int(m.group(2)) < 256:
        die('%s: edid_amd_vrr is not none or range_<lowest>_<highest>' % AUDIO_SPEC)
    if amd is None and m.group(1):
        amd = int(m.group(1)), int(m.group(2))
    vrr = [TAG_VENDOR << 5 | 8, 0x1A, 0, 0, 1, 1, amd[0], amd[1], 0] if amd else []
    if len(vrr) > room or any(cta[-1 - len(blk) - len(hdr) - len(vrr):-1]):
        die('no room for %d bytes of the AMD VRR block behind the others' % len(vrr))
    out = []
    for name, flags, cmt, b in (
            ('EDID_FEAT_AUDIO', '0u,' if silent else '0x%02Xu, /* basic audio */' % CTA_BASIC_AUDIO,
             'no block: the board has no audio output' if silent else 'audio data block (LPCM, 2 channels), speaker allocation block', blk),
            ('EDID_FEAT_HDR', '0x%02Xu, /* YCbCr 4:4:4 and 4:2:2 */' % CTA_YCC,
             'HDR static metadata (gamma, PQ, HLG%s), colorimetry (BT.2020 RGB and YCbCr)' % ('; measured luminance' if light else ''), hdr),
            ('EDID_FEAT_VRR', '0u,', 'AMD VRR data block' if vrr else 'no block: only the hot-plug pulse of the setting', vrr)):
        out += ['\t/* %s */' % name, '\t{',
                '\t\t.at = 0x%02Xu, /* after the video data block */' % (CTA_AT + at),
                '\t\t.len = %du,' % len(b), '\t\t.flags = %s' % flags, '\t\t/* %s */' % cmt,
                '\t\t.blk = { %s },' % ', '.join('0x%02X' % x for x in b or [0]), '\t},']
    return '\n'.join(FEAT_HEAD + ['const struct edid_feat CODE board_edid_feat[EDID_FEATS] = {'] + out +
                     ['};', '', '/* the HDMI block stands behind the video data block */',
                      'const uint8_t CODE board_edid_hdmi_opt = 0x%02Xu;' % (CTA_AT + at + EDID_HDMI_OPT), ''])


def followed(v, limits):
    """(lowest, highest) whole Hz of the AMD VRR block, from the preferred timing of the EDID values @v (design:vrr, svc/svc_vrr.c): a
    source keeps the line rate and makes the V blank longer, up to the longest blank of one frame that the panel takes; None when that
    is no range. A lowest rate counts when its frame, in whole lines, is no longer than that. The highest one is stated VRR_SPAN above the
    lowest when the timing's own is nearer: no source goes above that one, whose blank it can only make longer"""
    line_hz = v['dtd.0.pclk_10khz'] * 10000 // (v['dtd.0.h_active'] + v['dtd.0.h_blank'])
    v_active = v['dtd.0.v_active']
    longest = v_active + limits['follow_vblank_max'] * line_hz // 1000000
    v_total = v_active + v['dtd.0.v_blank']
    lo, hi = line_hz // (longest + 1) + 1, (line_hz + v_total // 2) // v_total      # the timing's own in whole Hz: 59.998 is 60
    return (lo, max(hi, lo + VRR_SPAN)) if lo < hi else None


def edid_bytes(macros, bob, size):
    """the EDID of an image without (0) or with (1) bob"""
    data = ev.encode(ev.values(ROOT, image(macros, bob)))
    if len(data) != size:
        die('%d bytes, want %d' % (len(data), size))
    return data


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if a committed file is stale')
    a = ap.parse_args()
    if BOARD != target.first_board(ROOT):
        print('gen_edid: tools/first_edid.py --full makes the table of the board %s' % BOARD)
        return
    header_text = open(os.path.join(ROOT, HEADER)).read()
    macros = header_macros(header_text)
    size = macros['EDID_SIZE']         # the table size the C side declares (no hand copy)
    data = {HEX_M0: edid_bytes(macros, 0, size), HEX_BOB: edid_bytes(macros, 1, size)}
    hexes = {rel: hex_text(rel, d) for rel, d in data.items()}
    files = {OUT: gen(panel_rows(read_rows(os.path.join(ROOT, SPEC)), macros), header_text), OUT_BYTES: gen_bytes(data[HEX_FILE]),
             OUT_FEAT: gen_feat(data[HEX_FILE], open(os.path.join(ROOT, FEAT_HEADER)).read(), target.load(ROOT))}
    sha = hashlib.sha256(bytes(data[HEX_M0])).hexdigest()
    stated = not OWN or sha in open(os.path.join(ROOT, DOC)).read()     # the page describes the bytes of the own pair
    board_files.put('gen_edid', ROOT, dict(files, **hexes), a.check, 'edid')
    if a.check:
        if not stated:
            die('%s does not state the SHA-256 of the bytes, %s: update its byte tables and the SHA-256' % (DOC, sha))
        return
    print('gen_edid: SHA-256 of %s: %s: %s' % (HEX_M0, sha, 'not described by a page' if not OWN else 'stated in ' + DOC if stated else
                                               'NEW, update the byte tables and the SHA-256 of ' + DOC))


if __name__ == '__main__':
    main()
