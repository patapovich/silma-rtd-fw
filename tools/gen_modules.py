#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_modules.py [--check] [--spec spec/build/modules.tsv] [--out mk/modules.mk] [--print KEY [--layout l1b]]

The module table (spec/build/modules.tsv, docs/banking.md "Module table") -> mk/modules.mk, which the Makefile
includes: per build configuration the ordered C and assembler source lists (CSRCS, ASRCS: link order = row order)
and the area lists (HICODE_SRCS, HICONST_SRCS, BANK1_SRCS ... BANK7_SRCS). One row per source file, so two branches
that add modules add different rows.

Columns of the table:
  path      source file; {CHIP} stands for the chip, {MADE} for the folder of the files made for the board (build/board/<board>), {PAIR}
            for that of the files made for the board and its panel (tools/target.py pair_dir)
  area      where its code and constants go: main, hicode (code and constants in HICODE), hicode-code (code in
            HICODE, constants in the main area), hiconst (code in the main area, constants in HICODE), bank1 ... bank7
            (code and constants in that code bank; docs/banking.md). A different area in some builds:
            'DEFAULT | COND: AREA | COND: AREA', the last matching COND wins
  variants  the builds that compile it: 'all' or COND
  why       the reason or key (spec, decision, the old Makefile list), free text
COND is a conjunction of space-separated literals, each optionally negated with '!': debug (DEBUG=1: debug, LAB and
DEBUG DP images), lab (LAB=1), dp (DP=1: DEBUG DP and release DP images), vga (VGA=1), twoin (dp or vga: an input beside HDMI), xtal (SILMA_CLK_RUN=0), blpwm (the backlight PWM, spec/backlight.md: no LAB,
RUN clock; mk/modules.mk stops the build if the Makefile's SILMA_BL_PWM says otherwise), hwpwm (blpwm by a PWM of the
chip, BLD.METHOD: hal/bl_hw.c; the board's BACKLIGHT is hw-pwm), softpwm (blpwm by the Timer1 handler: hal/bl_pwm.c), coretest (the 8051 core test,
spec/core_test.md: debug without LAB and DP, = ip/core/core_test.h CORE_TEST_IMAGE; '!coretest' names the other
builds, which a conjunction of the other literals cannot), idle (the main loop sleeps between its passes,
design:idle: every build but DEBUG DP, = kernel/k.h K_IDLE_IMAGE), audio (aout
without dp: the images whose page stream is variant/audio/; the DP stream has the page Audio too), aout (the images with the audio output, =
lib/audio_image.h SILMA_AUDIO_OUT: all but LAB, on a board that has one), efeat (the images whose menu can change the served EDID: those
of aout, and those with the frame memory), dac / dout (the kind of the board's
audio outputs, AUDIO = the line audio of the board's file: the chip's DAC or digital lines), linein (a board with the DAC and a line-in), l1b (LAYOUT=l1b, the flash layout with the update loader
in bank 0, spec/update/layout.md), study (the images with the bench studies, = lib/study_image.h SILMA_STUDY: those of
coretest, but in layout L1b none, where the image updater has their room; coretest follows it there), rl6432 (the board's
chip is the RL6432), extras (the images with the bench studies, the infrared and CEC decoders and the DEBUG verbs of
single blocks: every image of the first chip but those with the analog input, which needs their room; an image of another
chip leaves them out, = SILMA_EXTRAS). The layout is not
part of the KEY: a list that differs in layout L1b follows the layout l0 lists under 'ifeq ($(LAYOUT),l1b)', what the
layout takes out as a filter-out, what it adds as +=. l1b may only appear as a plain literal (no !l1b): study is the one
condition by which a layout takes a module out; an area override may name either.

The build configurations (KEY): release, xtal, debug, debug-xtal, lab, lab-xtal, dp (DEBUG DP), dp-xtal,
release-dp (DP=1 without DEBUG, spec/dp/README.md "Builds"), release-dp-xtal, and debug-dout / debug-linein / debug-none (DEBUG
of a board whose AUDIO is dout, linein or none, compile checks: make audio-configs); release-hwpwm, debug-hwpwm, dp-hwpwm
and release-dp-hwpwm (BACKLIGHT = hw-pwm, the backlight by a PWM of the chip; LAB and crystal images have no backlight
PWM, so the choice changes nothing there), rl6432-release-hwpwm / rl6432-debug-none-hwpwm (a board with the RL6432, no
audio), release-none (a board without audio), and release-vga / release-none-vga / debug-none-vga (VGA=1, the analog input: spec/vga/README.md "Builds"), release-dp-vga (it beside the DP receiver); mk/modules.mk selects its block by MODULES_KEY, which it derives from DEBUG, SILMA_LAB, SILMA_DP, SILMA_VGA, SILMA_CLK_RUN,
AUDIO, CHIP and BACKLIGHT. --check: the committed
mk/modules.mk equals a fresh generation (exit 1 otherwise). --print KEY: the lists of one configuration (--layout l1b:
with the l1b rows).
"""
import argparse, os, re, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))   # the tree: tools/..
KEYS = {   # key -> flags
    'release': dict(debug=0, lab=0, dp=0, xtal=0), 'xtal': dict(debug=0, lab=0, dp=0, xtal=1),
    'debug': dict(debug=1, lab=0, dp=0, xtal=0), 'debug-xtal': dict(debug=1, lab=0, dp=0, xtal=1),
    'lab': dict(debug=1, lab=1, dp=0, xtal=0), 'lab-xtal': dict(debug=1, lab=1, dp=0, xtal=1),
    'dp': dict(debug=1, lab=0, dp=1, xtal=0), 'dp-xtal': dict(debug=1, lab=0, dp=1, xtal=1),
    'release-dp': dict(debug=0, lab=0, dp=1, xtal=0), 'release-dp-xtal': dict(debug=0, lab=0, dp=1, xtal=1),
    'debug-dout': dict(debug=1, lab=0, dp=0, xtal=0, kind='dout'),
    'debug-linein': dict(debug=1, lab=0, dp=0, xtal=0, kind='linein'),
    'debug-none': dict(debug=1, lab=0, dp=0, xtal=0, kind='none'),
    'release-none': dict(debug=0, lab=0, dp=0, xtal=0, kind='none'),
    'release-vga': dict(debug=0, lab=0, dp=0, xtal=0, vga=1),
    'release-none-vga': dict(debug=0, lab=0, dp=0, xtal=0, kind='none', vga=1),
    'debug-none-vga': dict(debug=1, lab=0, dp=0, xtal=0, kind='none', vga=1),
    'release-dp-vga': dict(debug=0, lab=0, dp=1, xtal=0, vga=1)}
CHIPS = ('rl6432',)   # chips with other modules than the first one: a literal and two configurations each, without audio
HW = '-hwpwm'   # end of the KEY with BACKLIGHT = hw-pwm (the board's file or the command line; spec/backlight.md BLD.METHOD)
for _k in ('release', 'debug', 'dp', 'release-dp'):   # the images with the backlight PWM of a board that has the choice
    KEYS[_k + HW] = dict(KEYS[_k])
for _c in CHIPS:
    KEYS[_c + '-release' + HW] = dict(debug=0, lab=0, dp=0, xtal=0, kind='none', chip=_c)
    KEYS[_c + '-debug-none' + HW] = dict(debug=1, lab=0, dp=0, xtal=0, kind='none', chip=_c)
    for _h in ('', HW):   # FRAMEMEM=1: the frame memory in the package of the RTD2556T
        KEYS[_c + '-release-mem' + _h] = dict(debug=0, lab=0, dp=0, xtal=0, kind='none', chip=_c, mem=1)
        KEYS[_c + '-debug-none-mem' + _h] = dict(debug=1, lab=0, dp=0, xtal=0, kind='none', chip=_c, mem=1)
for _key, _f in KEYS.items():
    _chip = _f.pop('chip', None)
    _f.setdefault('vga', 0)   # = SILMA_VGA
    _f.setdefault('mem', 0)   # = SILMA_FRAMEMEM
    _f['extras'] = int(_chip is None and not _f['vga'])   # = SILMA_EXTRAS, which the Makefile passes from MODULES_EXTRAS
    _f.update((_c, int(_c == _chip)) for _c in CHIPS)
    _f['blpwm'] = int(_f['lab'] == 0 and _f['xtal'] == 0)   # = the Makefile's SILMA_BL_PWM, checked by mk/modules.mk
    _f['hwpwm'] = int(_f['blpwm'] == 1 and _key.endswith(HW))   # = SILMA_BL_HW, which the Makefile passes from hal/bl_hw.c
    _f['softpwm'] = int(_f['blpwm'] == 1 and _f['hwpwm'] == 0)
    _f['coretest'] = int((_f['debug'], _f['lab'], _f['dp'], _f['extras']) == (1, 0, 0, 1))   # = CORE_TEST_IMAGE of layout L0
    _f['idle'] = int(not (_f['debug'] == 1 and _f['dp'] == 1))   # = K_IDLE_IMAGE
    _k = _f.pop('kind', 'dac')   # the Makefile's AUDIO
    _f['dac'], _f['dout'], _f['linein'] = int(_k in ('dac', 'linein')), int(_k == 'dout'), int(_k == 'linein')
    _f['aout'] = int(_f['lab'] == 0 and _k != 'none')   # = SILMA_AUDIO_OUT
    _f['audio'] = int(_f['aout'] == 1 and _f['dp'] == 0)   # the page stream variant/audio/
    _f['twoin'] = int(_f['dp'] == 1 or _f['vga'] == 1)   # an input beside HDMI (lib/input_image.h SILMA_CI_TWO)
    _f['efeat'] = int(_f['aout'] == 1 or _f['mem'] == 1)   # SILMA_AUDIO_OUT, or svc/svc.h SVC_RX_REPLUG
LITERALS = ('debug', 'lab', 'dp', 'vga', 'twoin', 'mem', 'xtal', 'blpwm', 'softpwm', 'hwpwm', 'coretest', 'idle', 'audio', 'aout', 'efeat', 'dac', 'dout', 'linein',
            'l1b', 'extras') + CHIPS
LAYOUT_LITERAL = 'l1b'   # not a KEY flag: lists() takes it as an argument
STUDY_LITERAL = 'study'   # not a KEY flag: lists() sets it, coretest without layout l1b (= SILMA_STUDY)
CODE_BANKS = range(1, 8)   # code banks 1 ... 7 (docs/banking.md; bank 6 = the M3 bank, 7 = the growth bank)
AREAS = ('main', 'hicode', 'hicode-code', 'hiconst') + tuple('bank%d' % n for n in CODE_BANKS)
COLUMNS = ['path', 'area', 'variants', 'why']
AREA_VARS = ('HICODE_SRCS', 'HICONST_SRCS') + tuple('BANK%d_SRCS' % n for n in CODE_BANKS)


class TableError(Exception):
    pass


def cond_parse(text, where):
    lits = []
    for w in text.split():
        neg = w.startswith('!')
        name = w[1:] if neg else w
        if name not in LITERALS + (STUDY_LITERAL,):
            raise TableError('%s: unknown condition %r (known: %s)' % (where, w, ', '.join(LITERALS + (STUDY_LITERAL,))))
        lits.append((name, neg))
    if not lits:
        raise TableError('%s: empty condition' % where)
    return lits


def cond_true(lits, flags):
    return all(bool(flags[n]) != neg for n, neg in lits)


def area_parse(text, where):
    parts = [p.strip() for p in text.split('|')]
    if parts[0] not in AREAS:
        raise TableError('%s: unknown area %r (known: %s)' % (where, parts[0], ', '.join(AREAS)))
    over = []
    for p in parts[1:]:
        if ':' not in p:
            raise TableError('%s: area override %r is not COND: AREA' % (where, p))
        c, a = (x.strip() for x in p.split(':', 1))
        if a not in AREAS:
            raise TableError('%s: unknown area %r' % (where, a))
        lits = cond_parse(c, where)
        if (LAYOUT_LITERAL, True) in lits:
            raise TableError('%s: !%s in an area override (the area without it is the default)' % (where, LAYOUT_LITERAL))
        over.append((lits, a))
    return parts[0], over


def read_table(path):
    rows = []
    lines = open(path).read().split('\n')
    if lines[0].split('\t') != COLUMNS:
        raise TableError('%s: header must be %s' % (path, '\\t'.join(COLUMNS)))
    seen = set()
    for n, ln in enumerate(lines[1:], 2):
        if not ln.strip():
            continue
        f = ln.split('\t')
        where = '%s:%d' % (os.path.relpath(path, ROOT), n)
        if len(f) != len(COLUMNS):
            raise TableError('%s: %d columns, not %d' % (where, len(f), len(COLUMNS)))
        p, area, var, why = f
        if p in seen:
            raise TableError('%s: %s has a second row (one row per source file)' % (where, p))
        seen.add(p)
        if not re.match(r'^[A-Za-z0-9_./{}-]+\.(c|s)$', p):
            raise TableError('%s: path %r is not a .c or .s file' % (where, p))
        if not why.strip():
            raise TableError('%s: %s has no why' % (where, p))
        default, over = area_parse(area, where)
        if p.endswith('.s') and (default != 'main' or over):
            raise TableError('%s: an assembler file links in the main area only' % where)
        cond = None if var.strip() == 'all' else cond_parse(var, where)
        if cond and (LAYOUT_LITERAL, True) in cond:
            raise TableError('%s: !%s (name the condition study: what a layout removes)' % (where, LAYOUT_LITERAL))
        rows.append({'path': p, 'default': default, 'over': over, 'cond': cond, 'why': why})
    return rows


def lists(rows, key, l1b=False):
    """KEY -> {var: [paths]} (CSRCS / ASRCS in row order, the area lists); @l1b: those of layout l1b"""
    fl = dict(KEYS[key], **{LAYOUT_LITERAL: int(bool(l1b))})
    fl[STUDY_LITERAL] = fl['coretest'] = int(fl['coretest'] and not l1b)
    out = {v: [] for v in ('CSRCS', 'ASRCS') + AREA_VARS}
    for r in rows:
        if r['cond'] is not None and not cond_true(r['cond'], fl):
            continue
        p = r['path']
        if p.endswith('.s'):
            out['ASRCS'].append(p)
            continue
        out['CSRCS'].append(p)
        a = r['default']
        for c, oa in r['over']:
            if cond_true(c, fl):
                a = oa
        if a in ('hicode', 'hicode-code'):
            out['HICODE_SRCS'].append(p)
        if a in ('hicode', 'hiconst'):
            out['HICONST_SRCS'].append(p)
        if a.startswith('bank'):
            out['BANK%s_SRCS' % a[4:]].append(p)
    return out


def layout_changes(rows, key):
    """{var: ([taken out], [added])}: what layout l1b changes in KEY's lists (empty when nothing)"""
    base, lay = lists(rows, key), lists(rows, key, True)
    return {v: ([p for p in base[v] if p not in lay[v]], [p for p in lay[v] if p not in base[v]])
            for v in base if set(base[v]) != set(lay[v])}


def mkpath(p):
    return p.replace('{CHIP}', '$(CHIP)').replace('{MADE}', '$(BDIR)').replace('{PAIR}', '$(PAIR_DIR)')


def render(rows, spec_rel):
    o = ['# SPDX-License-Identifier: GPL-2.0-or-later', '# Copyright (C) 2026 The Silma authors', '#',
         '# Generated by tools/gen_modules.py from %s: do not edit (make modules).' % spec_rel,
         '# The source lists of each build configuration (docs/banking.md "Module table"): CSRCS and ASRCS in link',
         '# order, the area lists HICODE_SRCS (code in HICODE), HICONST_SRCS (constants in HICODE), BANK1_SRCS ...',
         '# BANK7_SRCS (code and constants in that code bank).', '',
         'MODULES_KEY := $(if $(filter 1,$(DEBUG)),$(if $(filter 1,$(SILMA_LAB)),lab,$(if $(filter 1,$(SILMA_DP)),dp,'
         'debug)),$(if $(filter 1,$(SILMA_DP)),release-dp,release))',
         'MODULES_KEY := $(if $(filter 0,$(SILMA_CLK_RUN)),$(if $(filter release,$(MODULES_KEY)),xtal,'
         '$(MODULES_KEY)-xtal),$(MODULES_KEY))',
         'MODULES_KEY := $(MODULES_KEY)$(if $(filter 1-0,$(DEBUG)-$(SILMA_LAB)),$(addprefix -,$(filter-out dac,$(AUDIO))),'
         '$(if $(filter release-none,$(MODULES_KEY)-$(AUDIO)),$(if $(filter %s,$(CHIP)),,-none)))' % ' '.join(CHIPS) +
         '$(if $(filter 1,$(SILMA_VGA)),-vga)$(if $(filter 1,$(SILMA_FRAMEMEM)),-mem)',
         'MODULES_KEY := $(addsuffix -,$(filter %s,$(CHIP)))$(MODULES_KEY)$(if $(filter 1-hw-pwm,$(SILMA_BL_PWM)-$(BACKLIGHT)),%s)'
         % (' '.join(CHIPS), HW)]
    for key in KEYS:
        ls = lists(rows, key)
        o += ['', 'ifeq ($(MODULES_KEY),%s)' % key]
        for v in ('CSRCS', 'ASRCS') + AREA_VARS:
            items = [mkpath(p) for p in ls[v]]
            if not items:
                o.append('%s :=' % v)
                continue
            o.append('%s := \\' % v)
            o += ['\t%s%s' % (p, ' \\' if i + 1 < len(items) else '') for i, p in enumerate(items)]
        diff = layout_changes(rows, key)
        if diff:
            o.append('ifeq ($(LAYOUT),%s)' % LAYOUT_LITERAL)
            for v in ('CSRCS', 'ASRCS') + AREA_VARS:
                out, new = ([mkpath(p) for p in ps] for ps in diff.get(v, ([], [])))
                if out:
                    o.append('%s := $(filter-out \\' % v)
                    o += ['\t%s%s' % (p, ' \\' if i + 1 < len(out) else ',$(%s))' % v) for i, p in enumerate(out)]
                if new:
                    o.append('%s += \\' % v)
                    o += ['\t%s%s' % (p, ' \\' if i + 1 < len(new) else '') for i, p in enumerate(new)]
            o.append('endif')
        o.append('MODULES_BL_PWM := %d' % KEYS[key]['blpwm'])
        o.append('MODULES_EXTRAS := %d' % KEYS[key]['extras'])
        o.append('endif')
    o += ['', 'ifeq ($(filter $(MODULES_KEY),%s),)' % ' '.join(KEYS),
          '$(error mk/modules.mk: no module lists for the build configuration $(MODULES_KEY))', 'endif',
          'ifneq ($(SILMA_BL_PWM),$(MODULES_BL_PWM))',
          '$(error mk/modules.mk: SILMA_BL_PWM=$(SILMA_BL_PWM) but the module table\'s blpwm is $(MODULES_BL_PWM) in '
          '$(MODULES_KEY): change tools/gen_modules.py KEYS with the Makefile rule)', 'endif', '']
    return '\n'.join(o)


def main():
    ap = argparse.ArgumentParser(prog='gen_modules.py', usage=__doc__.split('\n')[0])
    ap.add_argument('--spec', default=os.path.join(ROOT, 'spec', 'build', 'modules.tsv'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'mk', 'modules.mk'))
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--print', metavar='KEY', choices=list(KEYS))
    ap.add_argument('--layout', choices=('l0', 'l1b'), default='l0')
    a = ap.parse_args()
    try:
        rows = read_table(a.spec)
    except TableError as e:
        sys.exit('gen_modules: %s' % e)
    if a.print:
        for v, items in lists(rows, a.print, a.layout == 'l1b').items():
            print('%s=%s' % (v, ' '.join(items)))
        return 0
    spec_rel = os.path.relpath(a.spec, ROOT)
    text = render(rows, spec_rel)
    if a.check:
        old = open(a.out).read() if os.path.exists(a.out) else ''
        if old != text:
            print('gen_modules: %s is stale against %s: run make modules' % (os.path.relpath(a.out, ROOT), spec_rel))
            return 1
        print('gen_modules: %s up to date (%d rows)' % (os.path.relpath(a.out, ROOT), len(rows)))
        return 0
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    tmp = a.out + '.tmp'
    open(tmp, 'w').write(text)
    os.replace(tmp, a.out)
    print('gen_modules: wrote %s (%d rows)' % (os.path.relpath(a.out, ROOT), len(rows)))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
