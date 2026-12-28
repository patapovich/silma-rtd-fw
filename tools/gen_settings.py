#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_settings.py - saved settings, the board's flash layout and the DDC/CI VCP list as generated C.

Reads spec/settings/values.tsv (index, range, default, save, VCP code of every saved value), spec/ddcci/vcp.tsv (the
VCP codes answered) and spec/board/<board>_flash_write.tsv (flash regions and part / write-window numbers of the
settings writer; its settings sectors and HDCP key range must match the board's flash map spec/board/<board>_flash.tsv
of tools/board_spec.py) and writes:
  lib/settings_values.h          SV_* indices, the range / default / save / VCP tables as CODE arrays (one row per
                                 index; index gaps and the bytes of 'retired' rows (save = retired: a value that is
                                 no longer kept) that no kept value took are reserved bytes: range, default and
                                 record byte the erased flash byte 0xFF, not saved; a retired row also gives
                                 SV_RETIRED_<NAME> and SV_RETIRED_<NAME>_MAX (its old range, for a migration)); the
                                 VCP rows of image = audio only in images with the audio output, image = hdmi only in
                                 images whose one input is HDMI, image = dp only in images with the DP receiver, image =
                                 colour only in images with the user colours (their codes without a value of values.tsv
                                 have no row), image = calib only in the capabilities string of images with the
                                 calibration table
  board/<board>/flash_layout.h   FLASH_* region starts and sizes, the allow list of the flash engine (FL.ALLOW, the
                                 regions with write = settings, table order = sector A, B, then those with
                                 write = calib) and the part numbers
Build errors: a duplicate index of two kept or two retired values, a duplicate name, an index above the values of a save (48), a default outside min..max, a VCP
code of values.tsv that vcp.tsv does not list (or the other way round for a 'rw' row), a settings region whose
size is not one sector, not exactly two settings regions, a settings region that overlaps another
region. --check compares the committed files with a fresh generation through the same formatter, whitespace ignored.
"""
import argparse
import csv
import itertools
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from style import cfmt  # noqa: E402
import board_spec  # noqa: E402
import target  # noqa: E402

VALUES = 'spec/settings/values.tsv'
VCP = 'spec/ddcci/vcp.tsv'
FLASH = 'spec/board/%s_flash_write.tsv'
OUT_VALUES = 'lib/settings_values.h'
OUT_VALUES_C = 'lib/settings_values.c'
OUT_FLASH = 'board/%s/flash_layout.h'
VALUES_MAX = 48       # SLOG_VALUES of lib/settings_log.h (checked against the header below)
RESERVED = 0xFF       # SLOG_ERASED of lib/settings_log.h: range, default and record byte of a reserved index
SECTORS = 2           # SLOG_SECTORS
LICENCE = ['/* SPDX-License-Identifier: GPL-2.0-or-later */', '/* Copyright (C) 2026 The Silma authors */']
# every board with a table of its own places; the board of this run (SILMA_BOARD) must have one
BOARDS = sorted({target.board()} | {f[:-len('_flash_write.tsv')] for f in os.listdir(os.path.join(ROOT, 'spec', 'board'))
                                    if f.endswith('_flash_write.tsv')})
LOADER = ('loader_unlock_sr1', 'loader_guard_bytes')     # both or none: a board without a loader
KEYMOVE = 'keymove_unlock_sr1'                           # the key move tool: with a loader and a key region only


def die(msg):
    sys.exit('gen_settings: ' + msg)


def rows(path):
    with open(os.path.join(ROOT, path), newline='') as f:
        lines = [ln for ln in f if not ln.startswith('#') and ln.strip()]
    return list(csv.DictReader(lines, delimiter='\t'))


def num(s):
    return int(s, 0)


def header_const(name):
    """a #define of lib/settings_log.h (no hand copy of the sizes)"""
    text = open(os.path.join(ROOT, 'lib/settings_log.h')).read()
    m = re.search(r'#define\s+%s\s+(\w+?)u?\b' % name, text)
    if not m:
        die('lib/settings_log.h: no %s' % name)
    return int(m.group(1), 0)


def values():
    """(kept values by index, retired values by index)"""
    seen_n, kept, retired = set(), {}, {}
    for r in rows(VALUES):
        i, n = num(r['index']), r['name']
        out = retired if r['save'] == 'retired' else kept
        if i in out or n in seen_n:
            die('%s: duplicate index %d or name %s' % (VALUES, i, n))
        if i >= VALUES_MAX:
            die('%s: %s: index %d above the values of a save (%d)' % (VALUES, n, i, VALUES_MAX))
        lo, hi, d = num(r['min']), num(r['max']), num(r['default'])
        if not lo <= d <= hi or hi > 0xFF:
            die('%s: %s: default %d outside %d..%d (or max above 255)' % (VALUES, n, d, lo, hi))
        if r['save'] not in ('yes', 'no', 'retired'):
            die('%s: %s: save must be yes, no or retired' % (VALUES, n))
        if r['save'] == 'retired' and r['ddc'] != '-':
            die('%s: %s: a retired value has no VCP code' % (VALUES, n))
        if cname(n) in {cname(x) for x in seen_n}:
            die('%s: %s gives the same C name as another value' % (VALUES, n))
        seen_n.add(n)
        out[i] = dict(name=n, lo=lo, hi=hi, d=d, save=r['save'] == 'yes',
                      ddc=None if r['ddc'] == '-' else num(r['ddc']), src=r['source'])
    return kept, retired


def vcps(vals):
    by_name = {v['name']: (i, v) for i, v in vals.items()}
    out, seen = [], {}
    for r in rows(VCP):
        code = num(r['vcp'])
        if r['image'] not in ('all', 'audio', 'hdmi', 'dp', 'colour', 'calib', 'vga'):
            die('%s: 0x%02X: image must be all, audio, hdmi, dp, colour, calib or vga' % (VCP, code))
        # an image is of the kind hdmi or dp (a second input), never both: a code may have a row for each
        kinds = {'hdmi', 'dp'} - {r['image']} if r['image'] in ('hdmi', 'dp') else set()
        if seen.get(code, set()) - kinds:
            die('%s: duplicate VCP code 0x%02X' % (VCP, code))
        seen.setdefault(code, set()).add(r['image'])
        audio, hdmi, dp, colour = (r['image'] == k for k in ('audio', 'hdmi', 'dp', 'colour'))
        if r['image'] == 'calib':
            # a table code (svc/svc_calib.c): listed, no row of the code table
            if (r['access'], r['codes']) != ('-', '-') or r['setting'] in by_name:
                die('%s: 0x%02X: a table code has no access, no codes and no setting' % (VCP, code))
            out.append(dict(code=code, name=r['name'], codes=[], audio=False, hdmi=False, dp=False, colour=False, calib=True,
                            row=False, live=[], index=None))
            continue
        if r['image'] == 'vga':
            # an adjustment of the analog input (svc/svc_vga.c): code of its own, no row of the code table
            if r['access'] != 'rw' or r['codes'] != '-' or r['setting'] in by_name:
                die('%s: 0x%02X: a code of image vga is rw, with no codes and no stored setting' % (VCP, code))
            out.append(dict(code=code, name=r['name'], codes=[], audio=False, hdmi=False, dp=False, colour=False, calib=False,
                            vga=True, mx=num(r['max']), row=False, live=[], index=None))
            continue
        if r['access'] not in (('rw', 'ro', 'wo') if colour else ('rw', 'ro')):
            die('%s: 0x%02X: access must be rw or ro (wo: image colour only)' % (VCP, code))
        if colour and r['codes'] != '-':
            die('%s: 0x%02X: a code of image colour has no list' % (VCP, code))
        if colour and r['setting'] not in by_name:
            # code of its own in svc/svc_ddcci.c and svc/svc_vcp.c, no row of the code table
            out.append(dict(code=code, name=r['name'], codes=[], audio=False, hdmi=False, dp=False, colour=True, calib=False,
                            row=False, live=[], index=None))
            continue
        if dp and (code != 0x60 or r['setting'] in by_name or r['max'] == '-'):
            die('%s: 0x%02X: image dp is for the input select 0x60 only: a max, no stored setting' % (VCP, code))
        if r['setting'] in by_name:
            i, v = by_name[r['setting']]
            if v['ddc'] != code:
                die('%s: 0x%02X: values.tsv %s has ddc %s' % (VCP, code, v['name'], v['ddc']))
            if r['max'] != '-' and num(r['max']) != v['hi']:
                die('%s: 0x%02X: max %s differs from values.tsv %s max %d' % (VCP, code, r['max'], v['name'], v['hi']))
            words = [] if r['codes'] == '-' else r['codes'].split()
            live = [int(c[1:], 16) for c in words if c.startswith('+')]
            codes = [int(c, 16) for c in words if not c.startswith('+')]
            if len(live) > 2 or len(set(live + codes)) != len(words) or (live and not codes) or words[len(codes):] != ['+%02X' % c for c in live]:
                die('%s: 0x%02X: at most two + codes, for the images of the kinds colour and calib, the last of a list' % (VCP, code))
            if codes and (len(codes) != v['hi'] + 1 or len(set(codes)) != len(codes)):
                die('%s: 0x%02X: one own code for each value 0..%d' % (VCP, code, v['hi']))
            out.append(dict(code=code, rw=r['access'] == 'rw', index=i, mx=v['hi'], name=r['name'], codes=codes,
                            audio=audio, hdmi=hdmi, dp=dp, colour=colour, calib=False, row=True, live=live))
        elif dp:
            # a list the service reads and sets itself (svc/svc_ddcci.c): the input select, no stored value
            # A/B: A in the images with the DP receiver, B in those with the analog input
            words = [c.split('/') for c in r['codes'].split()] if r['codes'] != '-' else []
            codes = [int(c[0], 16) for c in words]
            other = {n: int(c[1], 16) for n, c in enumerate(words) if len(c) == 2}
            if len(other) != 1 or max(len(c) for c in words) > 2 or set(other.values()) & set(codes):
                die('%s: 0x%02X: image dp needs one code A/B, B another code' % (VCP, code))
            if r['access'] != 'rw' or len(codes) != num(r['max']) + 1 or len(set(codes)) != len(codes):
                die('%s: 0x%02X: a code of image dp is rw, with one own code for each value 0..max' % (VCP, code))
            out.append(dict(code=code, rw=True, index=None, mx=num(r['max']), name=r['name'], codes=codes,
                            audio=False, hdmi=False, dp=True, colour=False, calib=False, row=True, live=[], other=other))
        else:
            if r['access'] == 'rw':
                die('%s: 0x%02X: a rw code needs a setting of values.tsv' % (VCP, code))
            out.append(dict(code=code, rw=False, index=None, mx=num(r['max']), name=r['name'], codes=[],
                            audio=audio, hdmi=hdmi, dp=dp, colour=False, calib=False, row=True, live=[]))
    for i, v in vals.items():
        if v['ddc'] is not None and v['ddc'] not in [x['code'] for x in out]:
            die('%s: %s: VCP 0x%02X not in %s' % (VALUES, v['name'], v['ddc'], VCP))
    return out


def comment(text, width=96):
    """a C comment on its own line(s), kernel block style when it does not fit one line"""
    if '*/' in text or '/*' in text:
        die('a source text holds a comment mark: %r' % text)
    if len(text) + 6 <= width:
        return ['/* %s */' % text]
    import textwrap
    return ['/*'] + [' * ' + ln for ln in textwrap.wrap(text, width - 3)] + [' */']


def of_image(vcp, audio, hdmi, colour, calib=False):
    """the codes an image answers: with / without the audio output, HDMI as the one input (else a second one too), the
    user colours, the calibration table"""
    return [v for v in vcp if not v.get('vga') and (audio or not v['audio']) and not v['dp' if hdmi else 'hdmi'] and (colour or not v['colour'])
            and (calib or not v['calib'])]


def caps(vcp, audio, hdmi, colour, calib):
    """the capabilities string of such an image, SV_CAPS_VGA inside it (a C string between two others)"""
    codes = ' '.join('%02X' % v['code'] + ('(%s)' % ' '.join(
        '" SV_CAPS_INPUT2 "' if n in v.get('other', ()) else '%02X' % c
        for n, c in enumerate(v['codes'] + v['live'][:colour + calib])) if v['codes'] else '')
                     for v in of_image(vcp, audio, hdmi, colour, calib))
    return '(prot(monitor)type(lcd)model(silma)cmds(01 02 03 07 0C %s F3)vcp(" SV_CAPS_VGA "%s)mccs_ver(2.2))' % (
        'E2 E3 E4 E7' if calib else 'E3', codes)


def vcp_name(v):
    return cname(v['name'].split(' (')[0])


def codes_name(v):
    return 'sv_%s_code' % vcp_name(v).lower()


def codes_len(v, n):
    """a count or maximum of a code, one more in the images of a kind for a value only they have"""
    return '%du' % n + ''.join(' + ' + k for k, _ in zip(('SILMA_COLOUR_USER', 'SILMA_CALIB'), v['live'] if v else []))


def code_macros(vcp):
    """which codes of an image have a list of values, and the MCCS code of a stored value of such a code"""
    lst = [v for v in vcp if v['codes']]
    # one list: the code is not looked at, the void keeps it a used argument
    get = '%s%s[v]' % ('(void)(code), ' if len(lst) == 1 else '', codes_name(lst[-1]))
    for v in reversed(lst[:-1]):
        get = '(code) == VCP_%s ? %s[v] : %s' % (vcp_name(v), codes_name(v), get)
    return ['#define SV_VCP_LISTED(code) (%s)' % ' || '.join('(code) == VCP_%s' % vcp_name(v) for v in lst),
            '#define SV_VCP_CODE(code, v) (%s)' % get]


def guard(v, lines):
    """the lines of a VCP row, compiled only in the images that answer it"""
    test = next((t for k, t in (('audio', 'SILMA_AUDIO_OUT'), ('hdmi', 'SILMA_HDMI_ONLY'), ('dp', '!SILMA_HDMI_ONLY'),
                                ('colour', 'SILMA_COLOUR_USER')) if v[k]), None)
    return ['#if ' + test] + lines + ['#endif'] if test else lines


def by_image(names, lines):
    """the lines of lines(yes / no for each name) for every combination of the image kinds `names`"""
    out = []
    # SILMA_CALIB is never without SILMA_COLOUR_USER (lib/calib_image.h)
    combos = [on for on in itertools.product((True, False), repeat=len(names))
              if dict(zip(names, on)).get('SILMA_COLOUR_USER', True) or not dict(zip(names, on)).get('SILMA_CALIB')]
    for i, on in enumerate(combos):
        test = ' && '.join('%s%s' % ('' if x else '!', n) for n, x in zip(names, on))
        out += [('#elif ' if i else '#if ') + test] + lines(*on)
    out[max(i for i, ln in enumerate(out) if ln.startswith('#elif '))] = '#else'
    return out + ['#endif']


def cname(s):
    return re.sub(r'[^A-Za-z0-9]+', '_', s).strip('_').upper()


def values_h(vals, retired, vcp):
    n = max(list(vals) + list(retired)) + 1
    out = LICENCE + ['/*', ' * Saved settings of spec/settings/values.tsv and the VCP codes of spec/ddcci/vcp.tsv.',
                     ' * Generated by tools/gen_settings.py: do not edit (make settings). The tables are in',
                     ' * lib/settings_values.c (code bank 6: only bank 6 code reads them).', ' */',
                     '#ifndef SILMA_LIB_SETTINGS_VALUES_H', '#define SILMA_LIB_SETTINGS_VALUES_H', '',
                     '#include <stdint.h>', '#include "port/compiler.h"',
                     '#include "lib/audio_image.h"', '#include "lib/calib_image.h"', '#include "lib/colour_image.h"', '#include "lib/input_image.h"', '']
    for i in range(n):
        if i in retired:
            out += comment(retired[i]['src'])
            out.append('#define SV_RETIRED_%s %du' % (cname(retired[i]['name']), i))
            out.append('#define SV_RETIRED_%s_MAX %du' % (cname(retired[i]['name']), retired[i]['hi']))
        if i in vals:
            out += comment(vals[i]['src'])
            out.append('#define SV_%s %du' % (cname(vals[i]['name']), i))
    out += ['', '/* values in the store and the record (index 0 .. SV_COUNT - 1) */', '#define SV_COUNT %du' % n, '']
    out += ['extern const uint8_t CODE sv_min[SV_COUNT];', 'extern const uint8_t CODE sv_max[SV_COUNT];',
            'extern const uint8_t CODE sv_default[SV_COUNT];', '/* 1 = an OSD / key change is saved (SL.SOURCE) */',
            'extern const uint8_t CODE sv_saved[SV_COUNT];']
    out += ['', '/* MCCS VCP codes (spec/ddcci/vcp.tsv) */']
    # a code with a row for each kind of image once
    out += dict.fromkeys('#define VCP_%s 0x%02Xu /* %s */' % (vcp_name(v), v['code'], v['name']) for v in vcp)
    out += ['', '/* the codes of sv_vcp[] this image answers */']
    user = sum(1 for v in vcp if v['colour'] and v['row'])

    def table(audio, hdmi):
        t = of_image(vcp, audio, hdmi, False)
        return ['#define VCP_COUNT (%du + %du * SILMA_COLOUR_USER)' % (len(t), user)] + code_macros(t)
    out += by_image(('SILMA_AUDIO_OUT', 'SILMA_HDMI_ONLY'), table)
    vga = [v for v in vcp if v.get('vga')]
    out += ['', '/* the maximum of the codes of the analog input (spec/ddcci/README.md "Analog input") */']
    out += ['#define VCP_%s_MAX %du' % (vcp_name(v), v['mx']) for v in vga]
    out += ['', '/* its codes in the capabilities string */', '#if SILMA_VGA_IN',
            '#define SV_CAPS_VGA "%s "' % ' '.join('%02X' % v['code'] for v in vga), '#else', '#define SV_CAPS_VGA ""', '#endif']
    second = [(v['codes'][n], b) for v in vcp for n, b in v.get('other', {}).items()]
    if len(second) != 1:
        die('%s: one code A/B for the input beside HDMI' % VCP)
    out += ['', '/* the code of the input beside HDMI: the analog one, or the DP receiver */']
    for test, c in (('#if SILMA_VGA_IN', second[0][1]), ('#else', second[0][0])):
        out += [test, '#define SV_INPUT2_CODE 0x%02Xu' % c, '#define SV_CAPS_INPUT2 "%02X"' % c]
    out += ['#endif']
    out += ['', '/* the MCCS 2.2 capabilities string: the opcodes of lib/mccs, every code this image answers */']
    out += by_image(('SILMA_AUDIO_OUT', 'SILMA_HDMI_ONLY', 'SILMA_COLOUR_USER', 'SILMA_CALIB'),
                    lambda *on: ['#define SV_CAPS "%s"' % caps(vcp, *on)])
    out += ['', '/**', ' * struct sv_vcp - one VCP code', ' * @code: VCP code', ' * @rw: Set VCP changes the value',
            ' * @index: SV_* of the value, SV_NONE for a computed one', ' * @max: maximum reported (a list: the last value)', ' */',
            '#define SV_NONE 0xFFu', 'struct sv_vcp {', '\tuint8_t code;', '\tuint8_t rw;', '\tuint8_t index;',
            '\tuint8_t max;', '};', '',
            'extern const struct sv_vcp CODE sv_vcp[VCP_COUNT];', '',
            '/* the MCCS code of each stored value 0 .. max of the codes with a list */']
    for v in vcp:
        if v['codes']:
            out += guard(v, ['extern const uint8_t CODE %s[%s];' % (codes_name(v), codes_len(v, len(v['codes'])))])
    out += ['', '#endif /* SILMA_LIB_SETTINGS_VALUES_H */', '']
    return '\n'.join(out)


def values_c(vals, retired, vcp):
    n = max(list(vals) + list(retired)) + 1
    out = ['// SPDX-License-Identifier: GPL-2.0-or-later', LICENCE[1]] + ['/*', ' * Tables of lib/settings_values.h. Generated by tools/gen_settings.py: do not edit',
                     ' * (make settings).', ' */', '#include "lib/settings_values.h"', '']
    extra = {v['index']: v for v in vcp if v['live']}
    cols = (('sv_min', 'lo'), ('sv_max', 'hi'), ('sv_default', 'd'))
    for arr, k in cols:
        cells = ', '.join(codes_len(extra.get(i) if k == 'hi' else None, vals[i][k] if i in vals else RESERVED)
                          for i in range(n))
        out.append('const uint8_t CODE %s[SV_COUNT] = { %s };' % (arr, cells))
    cells = ', '.join('%du' % (1 if i in vals and vals[i]['save'] else 0) for i in range(n))
    out.append('const uint8_t CODE sv_saved[SV_COUNT] = { %s };' % cells)
    out.append('')
    for v in vcp:
        if v['codes']:
            cells = ', '.join('SV_INPUT2_CODE' if n in v.get('other', ()) else '0x%02Xu' % c for n, c in enumerate(v['codes']))
            row = ['const uint8_t CODE %s[%s] = { %s };' % (codes_name(v), codes_len(v, len(v['codes'])), cells)]
            if v['live']:
                row = ['const uint8_t CODE %s[%s] = {' % (codes_name(v), codes_len(v, len(v['codes']))), '\t%s,' % cells,
                       ] + [ln for k, c in zip(('SILMA_COLOUR_USER', 'SILMA_CALIB'), v['live'])
                            for ln in ('#if ' + k, '\t0x%02Xu,' % c, '#endif')] + ['};', '']
            out += guard(v, row)
    out += ['', 'const struct sv_vcp CODE sv_vcp[VCP_COUNT] = {']
    for v in (x for x in vcp if x['row']):
        out += guard(v, ['\t{ VCP_%s, %du, %s, %s },' % (
            vcp_name(v), 1 if v['rw'] else 0,
            'SV_NONE' if v['index'] is None else 'SV_' + cname(vals[v['index']]['name']), codes_len(v, v['mx']))])
    out += ['};', '']
    return '\n'.join(one_guard('\n'.join(out).split('\n')))


def one_guard(lines):
    """an #endif followed by the same #if again: both left out"""
    out, test = [], None
    for ln in lines:
        if ln.startswith('#if '):
            if out and out[-1] == '#endif' and ln == test:
                out.pop()
                continue
            test = ln
        out.append(ln)
    return out


def protected_end(path, name, sr1, sr2):
    """the end of the protected range of a write window (ZB25VQ80B block protection map, the rows CMP = 0, SEC = 0,
    TB = 1: the lowest 64 KB << (BP - 1) bytes for BP 1-4); every other form is refused here"""
    bp = sr1 >> 2 & 7
    if sr2 & 0x40 or sr1 & 0x60 != 0x20 or not 1 <= bp <= 4:
        die('%s: %s / unlock_sr2 0x%02X / 0x%02X protect no lower part of the flash' % (path, name, sr1, sr2))
    return 0x10000 << (bp - 1)


def flash_h(board):
    path = FLASH % board
    reg, par = [], {}
    for r in rows(path):
        if r['kind'] == 'region':
            reg.append(dict(name=r['name'], start=num(r['start']), size=num(r['size']), write=r['write']))
        elif r['kind'] == 'param':
            par[r['name']] = num(r['value'])
        else:
            die('%s: unknown kind %s' % (path, r['kind']))
    loader = any(k in par for k in LOADER)
    for k in ('sector_bytes', 'page_bytes', 'piece_bytes', 'unlock_sr1', 'unlock_sr2', 'lock_sr1', 'lock_sr2',
              'erase_max_ms') + (LOADER if loader else ()):
        if k not in par:
            die('%s: param %s missing' % (path, k))
    if (KEYMOVE in par) != (loader and any(r['write'] == 'never' for r in reg)):
        die('%s: param %s belongs to a board with a loader and a key region' % (path, KEYMOVE))
    sec = par['sector_bytes']
    sets = [r for r in reg if r['write'] == 'settings']
    if len(sets) != SECTORS:
        die('%s: %d settings regions, need %d' % (path, len(sets), SECTORS))
    for s in sets:
        if s['size'] != sec or s['start'] % sec:
            die('%s: %s is not one aligned sector' % (path, s['name']))
        for o in reg:
            if o['write'] != 'settings' and o['start'] < s['start'] + s['size'] and s['start'] < o['start'] + o['size']:
                die('%s: %s overlaps %s' % (path, s['name'], o['name']))
    # the two sectors of the calibration table (svc/svc_calib.c), or none: a board without it
    cals = [r for r in reg if r['write'] == 'calib']
    if len(cals) not in (0, SECTORS) or [r['name'] for r in cals] != ['calib_a', 'calib_b'][:len(cals)]:
        die('%s: the regions with write = calib: calib_a and calib_b, or none' % path)
    for s in cals:
        if s['size'] != sec or s['start'] % sec:
            die('%s: %s is not one aligned sector' % (path, s['name']))
        for o in reg:
            if o is not s and o['start'] < s['start'] + s['size'] and s['start'] < o['start'] + o['size']:
                die('%s: %s overlaps %s' % (path, s['name'], o['name']))
    # the board's flash map (spec/board/<board>_flash.tsv, read by the packer and the B10 gate) names the same
    # settings sectors and the HDCP key range: one fact in both files, checked here
    fm = board_spec.flash_map(ROOT, board)
    want = sorted((s['start'], s['size']) for s in sets)
    have = sorted((p[0], p[1]) for p in fm['protect'] if p[2] == 'settings')
    if want != have:
        die('%s: settings regions %s differ from the protect rows of the flash map %s' % (path, want, have))
    if sorted((s['start'], s['size']) for s in cals) != sorted((p[0], p[1]) for p in fm['protect'] if p[2] == 'calib'):
        die('%s: the calib regions differ from the calib rows of the flash map' % path)
    keys = sorted((p[0], p[1]) for p in fm['protect'] if p[2] == 'hdcp_key')
    never = [(r['start'], r['size']) for r in reg if r['write'] == 'never']
    if any(k not in never for k in keys):
        die('%s: the hdcp_key range of the flash map %s is not a never region here' % (path, keys))
    other = sorted((r['start'], r['size']) for r in reg if r['write'] == 'other')
    if other != sorted((p[0], p[1]) for p in fm['protect'] if p[2] == 'factory_other'):
        die('%s: the regions with write = other %s differ from the factory_other rows of the flash map' % (path, other))
    # FL.HALF: what the image's write window leaves protected holds every code bank and key region, no settings sector
    win = {r['name']: num(r['value']) for r in rows(path) if r['kind'] == 'param'}
    guard_end = protected_end(path, 'unlock_sr1', win['unlock_sr1'], win['unlock_sr2'])
    # UP.L.BP: the loader's window leaves its own bank protected (loader/ldr_flash.c checks the size against the update table)
    if loader and protected_end(path, 'loader_unlock_sr1', win['loader_unlock_sr1'], win['unlock_sr2']) != win['loader_guard_bytes']:
        die('%s: loader_unlock_sr1 0x%02X does not protect loader_guard_bytes' % (path, win['loader_unlock_sr1']))
    for r in reg:
        if (r['write'] in ('settings', 'calib', 'other')) != (r['start'] >= guard_end) or r['start'] < guard_end < r['start'] + r['size']:
            die('%s: unlock_sr1 0x%02X protects 0x00000-0x%05X: wrong for region %s' % (
                path, win['unlock_sr1'], guard_end - 1, r['name']))
    last = next((r for r in reg if r['start'] + r['size'] == guard_end), None)
    if last is None:
        die('%s: no region ends at the end of the range unlock_sr1 protects, 0x%05X' % (path, guard_end))
    g = 'SILMA_BOARD_%s_FLASH_LAYOUT_H' % board.upper()
    out = LICENCE + ['/*', ' * Flash layout of the board (%s). Generated by tools/gen_settings.py:' % path,
                     ' * do not edit (make settings). The flash engine takes FLASH_ALLOW_* as its whole allow list.',
                     ' */', '#ifndef ' + g, '#define ' + g, '']
    for r in reg:
        n = cname(r['name'])
        out += comment('%s; write: %s' % (r['name'], r['write']))
        out.append('#define FLASH_%s_START 0x%05XUL' % (n, r['start']))
        out.append('#define FLASH_%s_SIZE  0x%05XUL' % (n, r['size']))
    out += [''] + comment('FL.ALLOW: the settings sectors in table order (sector A, sector B): the write = '
                          'settings rows of %s' % path)
    for i, s in enumerate(sets + cals):
        out.append('#define FLASH_ALLOW_%d FLASH_%s_START' % (i, cname(s['name'])))
    out.append('#define FLASH_ALLOW_COUNT %du' % len(sets + cals))
    out += comment('FL.HALF: the end of the range that unlock_sr1 protects: the flash itself refuses every erase and program '
                   'below this address while the write window of the image is open')
    out.append('#define FLASH_GUARD_END (FLASH_%s_START + FLASH_%s_SIZE)' % (cname(last['name']), cname(last['name'])))
    out.append('')
    for k in sorted(par):
        v = par[k]
        out.append('#define FLASH_%s 0x%02Xu' % (cname(k), v) if k.endswith(('sr1', 'sr2'))
                   else '#define FLASH_%s %du' % (cname(k), v))
    out += ['', '#endif /* %s */' % g, '']
    return '\n'.join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if a committed file is stale')
    a = ap.parse_args()
    if header_const('SLOG_VALUES') != VALUES_MAX or header_const('SLOG_SECTORS') != SECTORS or \
            header_const('SLOG_ERASED') != RESERVED:
        die('lib/settings_log.h: SLOG_VALUES / SLOG_SECTORS / SLOG_ERASED differ from this generator')
    vals, retired = values()
    vcp = vcps(vals)
    files = {OUT_VALUES: values_h(vals, retired, vcp), OUT_VALUES_C: values_c(vals, retired, vcp)}
    for b in BOARDS:
        files[OUT_FLASH % b] = flash_h(b)
    files = cfmt.format_generated(files, 'gen_settings')
    if a.check:
        for out, text in files.items():
            p = os.path.join(ROOT, out)
            if not os.path.exists(p) or cfmt.squash(open(p).read()) != cfmt.squash(text):
                die('stale: %s (run: make settings)' % out)
        print('gen_settings: %d files fresh' % len(files))
        return
    for out, text in files.items():
        with open(os.path.join(ROOT, out), 'w') as f:
            f.write(text)
        print('gen_settings: wrote %s' % out)


if __name__ == '__main__':
    main()
