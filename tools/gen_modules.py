#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_modules.py [--check] [--spec spec/build/modules.tsv] [--out mk/modules.mk] [--print "WORD WORD ..."]

The module table (spec/build/modules.tsv, docs/banking.md "Module table") -> mk/modules.mk, which the Makefile
includes: the ordered C and assembler source lists of the image that make builds (CSRCS, ASRCS: link order = row order)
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
COND is a conjunction of space-separated words, each optionally negated with '!'. An image is a set of words, and nothing lists
the sets there are: a board with other parts needs a file of its own and no line here (DEC-083). The words:

  of the board (MODULES_BASE of the Makefile, from hw/boards/<board>.conf by tools/target.py): the family of its chip (rl6492, rl6432, a name in
    hw/chips/), framemem (the image uses the frame memory in the chip's package), hdmi2 (it receives a second HDMI connector: a board with one,
    in an image with the frame memory, lib/hdmi2_image.h), dac / dout (how the sound leaves the chip: its DAC or digital lines; none of both =
    no sound), linein (a board with the DAC and a line-in), infrared (a receiver for a remote), cec (the HDMI CEC wire reaches a pin), hwdim (the backlight
    is dimmed by an output of the chip), dp (the USB-C input; LAB and crystal-clock images go without), vga (the analog input)
  of the build: debug (DEBUG=1: debug, LAB and DEBUG DP images), lab (LAB=1), xtal (SILMA_CLK_RUN=0), l1b
    (LAYOUT=l1b, the flash layout with the update loader in bank 0, spec/update/layout.md)
  and those that follow from them, the table FOLLOWS below. Python and make work them out from that one table.

What layout l1b adds to a list stands at its end, behind what the layout l0 has too. l1b may only appear as a plain word (no !l1b) in
a row: study is the one condition by which a layout takes a module out; an area override may name either.
--check: the committed mk/modules.mk equals a fresh generation (exit 1 otherwise). --print: the lists of the image with these words of
the board and the build, as in --print "rl6492 dac debug dp l1b".
"""
import argparse, glob, os, re, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))   # the tree: tools/..
BOARD_WORDS = ('framemem', 'hdmi2', 'dac', 'dout', 'linein', 'infrared', 'cec', 'hwdim')     # and the family of the chip
BUILD_WORDS = ('debug', 'lab', 'dp', 'vga', 'xtal', 'l1b')
LAYOUT_WORD = 'l1b'
FOLLOWS = (   # word, the conditions of which one has to hold (words above it may stand in them), what it is
    ('blpwm', ('!lab !xtal',), 'the backlight PWM, spec/backlight.md: the RUN clock, no LAB; = SILMA_BL_PWM'),
    ('hwpwm', ('blpwm hwdim',), 'it is a PWM of the chip (BLD.METHOD): hal/bl_hw.c'),
    ('softpwm', ('blpwm !hwdim',), 'it is the Timer1 handler: hal/bl_pwm.c'),
    ('extras', ('!rl6432 !vga',), 'the parts only the bench uses, the DEBUG verbs of single blocks: not on '
     'the RL6432, nor beside the analog input, which needs their room; = MODULES_EXTRAS, lib/extras_image.h'),
    ('study', ('debug !lab !dp extras !l1b',), 'the bench studies, = lib/study_image.h SILMA_STUDY: in layout L1b the image updater has their room'),
    ('coretest', ('study',), 'the 8051 core test, = ip/core/core_test.h CORE_TEST_IMAGE, spec/core_test.md'),
    ('idle', ('!debug', '!dp'), 'the main loop sleeps between its passes (design:idle), = kernel/k.h K_IDLE_IMAGE'),
    ('aout', ('dac !lab', 'dout !lab'), 'the audio output, = lib/audio_image.h SILMA_AUDIO_OUT'),
    ('audio', ('aout !dp',), 'the page stream variant/audio/ (the DP stream has the page Audio too)'),
    ('twoin', ('dp', 'vga'), 'an input beside HDMI, = lib/input_image.h SILMA_CI_TWO'),
    ('efeat', ('aout', 'framemem'), 'the menu can change the served EDID, = SILMA_AUDIO_OUT or svc/svc.h SVC_RX_REPLUG'))


def chips():
    """the families of the chips of hw/chips/"""
    found = (re.search(r'^family\s*=\s*([a-z0-9_]+)', open(p, encoding='utf-8').read(), re.M)
             for p in sorted(glob.glob(os.path.join(ROOT, 'hw', 'chips', '*.conf'))))
    return tuple(sorted({m.group(1) for m in found if m}))


WORDS = BOARD_WORDS + BUILD_WORDS + tuple(w for w, _, _ in FOLLOWS) + chips()
CODE_BANKS = range(1, 8)   # code banks 1 ... 7 (docs/banking.md; bank 6 = the M3 bank, 7 = the growth bank)
AREAS = ('main', 'hicode', 'hicode-code', 'hiconst') + tuple('bank%d' % n for n in CODE_BANKS)
COLUMNS = ['path', 'area', 'variants', 'why']


class TableError(Exception):
    pass


def cond_parse(text, where):
    lits = []
    for w in text.split():
        neg = w.startswith('!')
        name = w[1:] if neg else w
        if name not in WORDS:
            raise TableError('%s: unknown condition %r (known: %s)' % (where, w, ', '.join(WORDS)))
        lits.append((name, neg))
    if not lits:
        raise TableError('%s: empty condition' % where)
    return lits


def cond_true(lits, words):
    return all((n in words) != neg for n, neg in lits)


def words_of(base):
    """the words of an image, from those of its board and its build"""
    words = set(base)
    wrong = words - set(BOARD_WORDS + BUILD_WORDS + chips())
    if wrong:
        raise TableError('no word of a board or a build: %s' % ', '.join(sorted(wrong)))
    for name, conds, _ in FOLLOWS:
        if any(cond_true(cond_parse(c, 'FOLLOWS'), words) for c in conds):
            words.add(name)
    return words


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
        if (LAYOUT_WORD, True) in lits:
            raise TableError('%s: !%s in an area override (the area without it is the default)' % (where, LAYOUT_WORD))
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
        if cond and (LAYOUT_WORD, True) in cond:
            raise TableError('%s: !%s (name the condition study: what a layout removes)' % (where, LAYOUT_WORD))
        rows.append({'path': p, 'default': default, 'over': over, 'cond': cond, 'why': why})
    return rows


def placed(rows, words):
    """[(path, area)] of the rows that an image with these words has, in row order"""
    out = []
    for r in rows:
        if r['cond'] is None or cond_true(r['cond'], words):
            out.append((r['path'], ([r['default']] + [a for c, a in r['over'] if cond_true(c, words)])[-1]))
    return out


LISTS = (   # variable, its files, their areas ('' = every one)
    ('CSRCS', '.c', ''), ('ASRCS', '.s', ''), ('HICODE_SRCS', '.c', ('hicode', 'hicode-code')), ('HICONST_SRCS', '.c', ('hicode', 'hiconst')),
) + tuple(('BANK%d_SRCS' % n, '.c', ('bank%d' % n,)) for n in CODE_BANKS)


def lists(rows, base):
    """{variable: [paths]} of the image with the words @base of its board and its build"""
    low, now = (placed(rows, words_of(b)) for b in (set(base) - {LAYOUT_WORD}, set(base)))
    out = {}
    for var, end, areas in LISTS:
        a, b = ([p for p, area in at if p.endswith(end) and (not areas or area in areas)] for at in (low, now))
        out[var] = [p for p in a if p in b] + [p for p in b if p not in a]
    return out


def mkpath(p):
    return p.replace('{CHIP}', '$(CHIP)').replace('{MADE}', '$(BDIR)').replace('{PAIR}', '$(PAIR_DIR)')


def mk_is(lits):
    """make's words for: does the condition hold for $(MODULES_OF)"""
    return '$(call mod_is,%s)' % ','.join(' '.join(n for n, neg in lits if neg == want) for want in (False, True))


def mk_if(lits, then, other=''):
    return '$(if %s,%s%s)' % (mk_is(lits), then, ',' + other if other else '')


def render(rows, spec_rel):
    o = ['# SPDX-License-Identifier: GPL-2.0-or-later', '# Copyright (C) 2026 The Silma authors', '#',
         '# Generated by tools/gen_modules.py from %s: do not edit (make modules).' % spec_rel,
         '# The source lists of the image that is built (docs/banking.md "Module table"): CSRCS and ASRCS in link',
         '# order, the area lists HICODE_SRCS (code in HICODE), HICONST_SRCS (constants in HICODE), BANK1_SRCS ...',
         '# BANK7_SRCS (code and constants in that code bank). MODULES_BASE = the words of the board and the build (Makefile),',
         '# MODULES_HAS = with those that follow from them, MODULES_LOW = the same in layout l0, MODULES_OF = the one a row is asked for.', '',
         '# $(call mod_is,WORDS,WORDS): 1 when the image has all of the first and none of the second',
         'mod_is = $(if $(filter-out $(MODULES_OF),$(1))$(filter $(MODULES_OF),$(2)),,1)', '',
         'MODULES_LOW := $(filter-out %s,$(MODULES_BASE))' % LAYOUT_WORD, 'MODULES_HAS := $(MODULES_BASE)']
    for var in ('MODULES_LOW', 'MODULES_HAS'):
        o.append('MODULES_OF = $(%s)' % var)
        for name, conds, _ in FOLLOWS:
            o.append('%s += $(if %s,%s)' % (var, ''.join(mk_is(cond_parse(c, 'FOLLOWS')) for c in conds), name))
    o += ['', '# FILE:AREA of every row that the image has', 'MODULES_ROWS = \\']
    for i, r in enumerate(rows):
        area = r['default']
        for c, a in r['over']:
            area = mk_if(c, a, area)
        text = '%s:%s' % (mkpath(r['path']), area)
        o.append('\t%s%s' % (text if r['cond'] is None else mk_if(r['cond'], text), ' \\' if i + 1 < len(rows) else ''))
    o += ['', 'MODULES_OF = $(MODULES_LOW)', 'MODULES_AT_LOW := $(MODULES_ROWS)', 'MODULES_OF = $(MODULES_HAS)', 'MODULES_AT := $(MODULES_ROWS)',
          '# $(call mod_list,END,AREA ...), no area = every one: what the layout l0 has too comes first, in the order of the rows',
          'mod_in = $(filter $(1),$(foreach w,$(if $(2),$(filter $(addprefix %:,$(2)),$(3)),$(3)),$(firstword $(subst :, ,$(w)))))',
          'mod_join = $(strip $(filter $(2),$(1)) $(filter-out $(1),$(2)))',
          'mod_list = $(call mod_join,$(call mod_in,$(1),$(2),$(MODULES_AT_LOW)),$(call mod_in,$(1),$(2),$(MODULES_AT)))']
    o += ['%s := $(call mod_list,%%%s,%s)' % (var, end, ' '.join(areas)) for var, end, areas in LISTS]
    return '\n'.join(o + ['MODULES_EXTRAS := $(if $(filter extras,$(MODULES_HAS)),1,0)', ''])


def main():
    ap = argparse.ArgumentParser(prog='gen_modules.py', usage=__doc__.split('\n')[0])
    ap.add_argument('--spec', default=os.path.join(ROOT, 'spec', 'build', 'modules.tsv'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'mk', 'modules.mk'))
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--print', metavar='WORDS')
    a = ap.parse_args()
    try:
        rows = read_table(a.spec)
        if a.print is not None:
            for v, items in lists(rows, a.print.split()).items():
                print('%s=%s' % (v, ' '.join(items)))
            return 0
    except TableError as e:
        sys.exit('gen_modules: %s' % e)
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
