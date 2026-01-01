#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_settings.py - saved settings and the DDC/CI VCP list as generated C.

Reads spec/settings/values.tsv (index, range, default, save, VCP code of every saved value) and spec/ddcci/vcp.tsv (the
VCP codes answered) and writes:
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
Build errors: a duplicate index of two kept or two retired values, a duplicate name, an index above the values of a save (48), a default outside min..max, a VCP
code of values.tsv that vcp.tsv does not list (or the other way round for a 'rw' row). Where the settings lie in the flash:
tools/gen_flash.py. --check compares the committed files with a fresh generation through the same formatter, whitespace ignored.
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

VALUES = 'spec/settings/values.tsv'
VCP = 'spec/ddcci/vcp.tsv'
STATUS_MAX = 0xFFFF     # of every status code: the value uses all its bits
OUT_VALUES = 'lib/settings_values.h'
OUT_VALUES_C = 'lib/settings_values.c'
VALUES_MAX = 48       # SLOG_VALUES of lib/settings_log.h (checked against the header below)
RESERVED = 0xFF       # SLOG_ERASED of lib/settings_log.h: range, default and record byte of a reserved index
SECTORS = 2           # SLOG_SECTORS
LICENCE = ['/* SPDX-License-Identifier: GPL-2.0-or-later */', '/* Copyright (C) 2026 The Silma authors */']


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
        if r['image'] not in ('all', 'audio', 'hdmi', 'dp', 'colour', 'calib', 'vga', 'usbc'):
            die('%s: 0x%02X: image must be all, audio, hdmi, dp, colour, calib, vga or usbc' % (VCP, code))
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
        if r['image'] == 'usbc':
            # a status code (svc/svc_mon.c): code of its own, no row of the code table
            if (r['access'], r['codes']) != ('ro', '-') or r['setting'] in by_name or num(r['max']) != STATUS_MAX:
                die('%s: 0x%02X: a status code is ro, max 0x%04X, with no codes and no stored setting' % (VCP, code, STATUS_MAX))
            out.append(dict(code=code, name=r['name'], codes=[], audio=False, hdmi=False, dp=False, colour=False, calib=False,
                            usbc=True, row=False, live=[], index=None))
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
            # A/B/C: A in the images with the DP receiver, B in those with the analog input (after A where both are), C in those with
            # a second HDMI connector
            words = [c.split('/') for c in r['codes'].split()] if r['codes'] != '-' else []
            codes = [int(c[0], 16) for c in words]
            other = {n: [int(x, 16) for x in c[1:]] for n, c in enumerate(words) if len(c) == 3}
            also = [x for c in other.values() for x in c]
            if len(other) != 1 or {len(c) for c in words} != {1, 3} or set(also) & set(codes) or len(set(also)) != len(also):
                die('%s: 0x%02X: image dp needs one code A/B/C, B and C other codes' % (VCP, code))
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
    return [v for v in vcp if not v.get('vga') and not v.get('usbc') and (audio or not v['audio']) and not v['dp' if hdmi else 'hdmi'] and (colour or not v['colour'])
            and (calib or not v['calib'])]


def caps(vcp, audio, hdmi, colour, calib):
    """the capabilities string of such an image, SV_CAPS_OWN inside it (a C string between two others)"""
    codes = ' '.join('%02X' % v['code'] + ('(%s)' % ' '.join(
        '" SV_CAPS_INPUT2 "' if n in v.get('other', ()) else '%02X' % c
        for n, c in enumerate(v['codes'] + v['live'][:colour + calib])) if v['codes'] else '')
                     for v in of_image(vcp, audio, hdmi, colour, calib))
    return '(prot(monitor)type(lcd)model(silma)cmds(01 02 03 07 0C %s F3)vcp(" SV_CAPS_OWN "%s)mccs_ver(2.2))' % (
        'E2 E3 E4 E7' if calib else 'E3', codes)


def vcp_name(v):
    return cname(v['name'].split(' (')[0])


def codes_name(v):
    return 'sv_%s_code' % vcp_name(v).lower()


def codes_len(v, n):
    """a count or maximum of a code, one more in the images of a kind for a value only they have"""
    return '%du' % n + ''.join(' + ' + k for k, _ in more(v))


def more(v):
    """(kind of image, value) of the values at the end of a list that only the images of that kind have"""
    if v and v.get('other'):
        return [('SILMA_THREE_IN', 'SV_INPUT3_CODE')]
    return [(k, '0x%02Xu' % c) for k, c in zip(('SILMA_COLOUR_USER', 'SILMA_CALIB'), v['live'] if v else [])]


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
    usbc = [v['code'] for v in vcp if v.get('usbc')]
    if usbc != list(range(usbc[0], usbc[0] + len(usbc))):
        die('%s: the codes of image usbc follow each other' % VCP)
    out += ['', '/* the status codes (spec/ddcci/README.md): the first one, their number, the maximum */',
            '#define VCP_STATUS_FIRST 0x%02Xu' % usbc[0], '#define VCP_STATUS_COUNT %du' % len(usbc), '#define VCP_STATUS_MAX 0x%04Xu' % STATUS_MAX,
            '', '/* the codes of either in the capabilities string: no image has both */', '#if SILMA_VGA_IN',
            '#define SV_CAPS_OWN "%s "' % ' '.join('%02X' % v['code'] for v in vga), '#elif SILMA_STATUS_CODES',
            '#define SV_CAPS_OWN "%s "' % ' '.join('%02X' % c for c in usbc), '#else', '#define SV_CAPS_OWN ""', '#endif']
    second = [(v['codes'][n], b) for v in vcp for n, b in v.get('other', {}).items()]
    if len(second) != 1:
        die('%s: one code A/B/C for the input beside HDMI' % VCP)
    dp, (vga_code, hdmi2) = second[0]
    out += ['', '/* the codes of the inputs beside HDMI: the DP receiver, the analog one, a second connector */']
    for test, codes in (('#if SILMA_THREE_IN', (dp, vga_code)), ('#elif SILMA_VGA_IN', (vga_code,)), ('#elif HDMI2_IMAGE', (hdmi2,)), ('#else', (dp,))):
        out += [test, '#define SV_INPUT2_CODE 0x%02Xu' % codes[0]] + ['#define SV_INPUT3_CODE 0x%02Xu' % c for c in codes[1:]]
        out += ['#define SV_CAPS_INPUT2 "%s"' % ' '.join('%02X' % c for c in codes)]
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
            if more(v):
                row = ['const uint8_t CODE %s[%s] = {' % (codes_name(v), codes_len(v, len(v['codes']))), '\t%s,' % cells,
                       ] + [ln for k, c in more(v) for ln in ('#if ' + k, '\t%s,' % c, '#endif')] + ['};', '']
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
