#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_keys.py - key sets, key timing and the menu pages as generated C (spec/keys/README.md).

Reads spec/keys/keysets.tsv (physical key -> logical event of a short / long press, repeat, samples, reset), spec/keys/timing.tsv
(long press and repeat times), spec/keys/hints.tsv (hint line per key set and menu state), the files of the boards (hw/boards/: key
set, [button readings], [option button-direction]), spec/osd/menu.tsv (pages) and spec/menu/values.tsv (number ranges) and writes:
  lib/key_timing.h              the times as named constants with their meaning
  build/board/<board>/keys_cfg.[ch]   the board's key set table, hint strings and AD key windows (line, value window, equal
                                samples and key bit per button; button-direction = mirrored swaps up and down);
                                svc/svc_keys.c reads them
  tests/host/key_sets.h         every key set with its key names and hints (host tests)
  tests/host/menu_pages.h       the pages of menu.tsv as lib/osd_menu rows (host tests)
  build/board/<board>/menu_cfg.[ch]   the firmware menu of the board (svc/svc_menu.c): the same pages, rows without a consumer
                                of spec/menu/consumers.tsv disabled, no LED page on a board without LEDs, the OSD page program and row number of each page,
                                the start value and consumer of each value slot, the quick card row
Event names and the key limit are read from lib/key_event.h (KEV_*, KEY_SET_MAX; no hand copy). A key set must have
an event of each kind (spec/keys/README.md "Fallback rules"): UP and DOWN, a way to open (OK or MENU), to enter (OK or
RIGHT) and to leave (BACK, LEFT or MENU); a repeat key has no long event. That is a coarse check only: the host test
tests/host/test_osd_menu.c walks every page with every set and is the real proof. A hint text '-' marks a state the
set never enters (no OK key: no edit state). A duplicate page + label in menu.tsv or values.tsv stops the build. --check compares all of them with a fresh
generation; those of the boards are made by tools/board_files.py when make starts.
"""
import argparse
import collections
import csv
import os
import re
import sys
import textwrap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_files  # noqa: E402
import board_spec  # noqa: E402
import osd_design  # noqa: E402
import target  # noqa: E402
from silmalib import conf as silma_conf, values  # noqa: E402

KEYSETS = 'spec/keys/keysets.tsv'
TIMING = 'spec/keys/timing.tsv'
HINTS = 'spec/keys/hints.tsv'
MENU = 'spec/osd/menu.tsv'
VALUES = 'spec/menu/values.tsv'
CONSUMERS = 'spec/menu/consumers.tsv'
SETTINGS = 'spec/settings/values.tsv'
NUMBERS = osd_design.NUMBER_KINDS
EVENT_HDR = 'lib/key_event.h'
MENU_HDR = 'lib/osd_menu.h'
OUT_TIMING = 'lib/key_timing.h'
OUT_SETS = 'tests/host/key_sets.h'
OUT_PAGES = 'tests/host/menu_pages.h'
FIRST_PAGE = 'menu'  # the page the menu opens on (spec/osd/STYLE.md "Page tree")
CARD_PAGES = ('quick', 'signal', 'nosig', 'refused', 'start1', 'start2', 'start3')  # menu.tsv pages shown as a card, not in the menu (spec/osd/STYLE.md "Quick card")
STATES = ('list', 'edit')
# the other texts of a key set (hints.tsv column state): a line of a card or the name of a row, drawn by the OSD tools (tools/osd_design.py fixed_hint);
# no menu state and nothing of the firmware's tables
TEXTS = ('back', 'input', 'upright', 'side', 'closed')
LICENCE = ['/* SPDX-License-Identifier: GPL-2.0-or-later */', '/* Copyright (C) 2026 The Silma authors */']


def die(msg):
    sys.exit('gen_keys: ' + msg)


def rows(path):
    with open(os.path.join(ROOT, path), newline='') as f:
        lines = [ln for ln in f if not ln.startswith('#') and ln.strip()]
    return list(csv.DictReader(lines, delimiter='\t'))


# the input variant whose menu is being made (tools/osd_design.py INPUTS; None = the one-input menu.tsv): main() sets
# it for the variant's firmware menu, build/board/<board>/<name>/menu_cfg.[ch] (spec/osd/README.md "Input rows
# in DP builds"; the Makefile of that variant's builds puts this folder first on the include path)
MENU_INPUTS = None


def menu_overlay(own=()):
    """spec/osd/ overlay files: @own = those of the board (osd_design.board_overs()), then those of MENU_INPUTS (osd_design.INPUTS);
    () for the one-input menu"""
    return tuple(os.path.join(os.path.dirname(MENU), f) for f in own + osd_design.INPUTS[MENU_INPUTS][0])


def menu_rows(leds=None, own=()):
    """menu.tsv rows of a board with @leds LEDs (default: the board the tool works for) and the overlay files @own, each
    overlay row in place of its menu.tsv row (osd_design.read_menu, the one rule of the OSD stream and the firmware
    menu for both)"""
    over, base = menu_overlay(own), os.path.join(ROOT, MENU)
    return osd_design.read_menu((base,) + tuple(os.path.join(ROOT, f) for f in over) if over else base, leds)


def other_items(here):
    """(page, label) of the menu rows that only another input variant has (osd_design.INPUTS: the page Audio, the DP
    builds' row Input) or only another board (osd_design.BOARD_OVERS): their rows of values.tsv and consumers.tsv belong to that menu,
    not to the one with the rows @here"""
    global MENU_INPUTS
    keep, out = MENU_INPUTS, set()
    try:
        for name in osd_design.INPUTS:
            MENU_INPUTS = name
            for over in osd_design.BOARD_OVERS if name is None else (osd_design.MEM_OVER,):  # two name the inputs, never both
                out |= {(r['page'], r['label']) for r in menu_rows(own=(over,))}
    finally:
        MENU_INPUTS = keep
    return out - set(here)


def item_names(own=()):
    """(page, label) of every row of the menu being made"""
    return {(r['page'], r['label']) for r in menu_rows(own=own)}


def menu_src(own=()):
    """the menu source file(s) named in a generated file"""
    over = menu_overlay(own)
    return MENU if not over else '%s with the overlay %s' % (MENU, ' and '.join(over))


def cname(s):
    return re.sub(r'[^A-Za-z0-9]+', '_', s).strip('_').upper()


def cstr(s):
    if any(ord(c) > 126 for c in s):
        die('hint text must be ASCII (glyphs by name): %r' % s)
    return '"%s"' % s.replace('\\', '\\\\').replace('"', '\\"')


def events():
    """the KEV_* event names of lib/key_event.h (KEV_COUNT is the count, not an event)"""
    text = open(os.path.join(ROOT, EVENT_HDR)).read()
    names = [n for n in re.findall(r'#define KEV_([A-Z]+)\s+\d+u', text) if n != 'COUNT']
    if 'NONE' not in names:
        die('%s: KEV_NONE missing' % EVENT_HDR)
    return set(names)


def key_set_max():
    """KEY_SET_MAX of lib/key_event.h"""
    m = re.search(r'#define KEY_SET_MAX\s+(\d+)u', open(os.path.join(ROOT, EVENT_HDR)).read())
    if not m:
        die('%s: KEY_SET_MAX missing' % EVENT_HDR)
    return int(m.group(1))


def keysets():
    evs = events()
    sets = {}
    for r in rows(KEYSETS):
        ks = sets.setdefault(r['keyset'], [])
        sh, lg, rep = r['short'], r['long'], r['repeat']
        if sh not in evs or (lg != '-' and lg not in evs) or rep not in ('yes', 'no') or r['reset'] not in ('yes', 'no') \
                or not r['samples'].isdigit() or not 0 < int(r['samples']) < 0xFF:
            die('%s: bad row %s/%s' % (KEYSETS, r['keyset'], r['key']))
        if rep == 'yes' and lg != '-':
            die('%s: %s/%s: a repeat key has no long event' % (KEYSETS, r['keyset'], r['key']))
        ks.append((r['key'], sh, 'NONE' if lg == '-' else lg, rep == 'yes', int(r['samples']), r['reset'] == 'yes'))
    limit = key_set_max()
    for name, ks in sets.items():
        if len(ks) > limit:
            die('%s: %s has more than KEY_SET_MAX keys' % (KEYSETS, name))
        have = {k[1] for k in ks} | {k[2] for k in ks}
        for need in (('UP',), ('DOWN',), ('OK', 'MENU'), ('OK', 'RIGHT'), ('BACK', 'LEFT', 'MENU')):
            if not have & set(need):
                die('%s: %s cannot navigate: needs one of %s' % (KEYSETS, name, '/'.join(need)))
    return sets


def has_rocker(keyset):
    """a key set with a rocker, whose sides can be mounted the other way round (the first start asks)"""
    return keyset.startswith('rocker')


def hints(sets):
    h = {}
    for r in rows(HINTS):
        if r['keyset'] not in sets or r['state'] not in STATES + TEXTS:
            die('%s: bad row %s/%s' % (HINTS, r['keyset'], r['state']))
        if (r['keyset'], r['state']) in h:
            die('%s: duplicate row %s/%s' % (HINTS, r['keyset'], r['state']))
        if r['state'] == 'edit' and (r['text'] == '-') != (r['text_short'] == '-'):
            die('%s: %s: both forms or neither are -' % (HINTS, r['keyset']))
        if r['text'] == '-' and r['state'] == 'side' and not has_rocker(r['keyset']):
            pass  # the card asks for a rocker
        elif r['text'] == '-' and (r['state'] != 'edit' or any('OK' in k[1:3] for k in sets[r['keyset']])):
            die('%s: %s/%s: - only for the edit state of a set without OK' % (HINTS, r['keyset'], r['state']))
        h[(r['keyset'], r['state'])] = ('', '') if r['text'] == '-' else (r['text'], r['text_short'])
    for name in sets:
        for st in STATES + TEXTS:
            if (name, st) not in h:
                die('%s: no %s hint for %s' % (HINTS, st, name))
    return h


def block(text):
    """a comment in the kernel block form"""
    return ['/*'] + [' * ' + ln for ln in textwrap.wrap(text, 100)] + [' */']


def timing_h():
    out = LICENCE + ['/*', ' * Generated by tools/gen_keys.py from %s: do not edit (make keys).' % TIMING,
                     ' * Long press and repeat times of lib/key_event (spec/keys/README.md "Press kinds").', ' */',
                     '#ifndef SILMA_LIB_KEY_TIMING_H', '#define SILMA_LIB_KEY_TIMING_H', '']
    for r in rows(TIMING):
        if r['unit'] != 'ms' or not r['value'].isdigit():
            die('%s: %s: value in ms expected' % (TIMING, r['name']))
        if r['user'] == '-':
            continue  # no C user yet (column user): no define until its code lands
        out += block(r['meaning']) + ['#define KEY_%s_MS %su' % (cname(r['name']), r['value'])]
    return '\n'.join(out + ['', '#endif /* SILMA_LIB_KEY_TIMING_H */', ''])


def key_init(k):
    return '{ .short_ev = KEV_%s, .long_ev = KEV_%s, .repeat = %s },' % (k[1], k[2], 'true' if k[3] else 'false')


# the ADC line of a board's keys; with keys on two lines the second one and the lowest idle sample, else None
Line = collections.namedtuple('Line', 'no second floor')
# what a board file says about its keys, and the rows of its key set
Board = collections.namedtuple('Board', 'name conf chip keyset keys mirror')


def line_code(line, sample):
    """KEY_SCAN_CODE() of lib/key_scan.h: the line over the 5-bit value of a sample"""
    return line << 5 | sample >> 3


def board_of(name, sets):
    """the board's file hw/boards/<name>.conf as a Board. The option button-direction (mirrored / normal) says which way UP and
    DOWN run against the readings of the file; a board without it has them as they were read"""
    try:
        conf = values.read(ROOT, 'board', name)
    except silma_conf.ConfError as e:
        die(str(e))
    keyset = conf.get('board', 'buttons')
    if keyset not in sets:
        die('%s: buttons = %s: no key set of %s' % (conf.where('board', 'buttons'), keyset, KEYSETS))
    turn = conf.get('option button-direction', 'default', 'normal')
    if turn not in ('mirrored', 'normal'):
        die('%s: [option button-direction] has the choices mirrored and normal' % conf.path)
    return Board(name, conf, target.chip_of(ROOT, name), keyset, sets[keyset], turn == 'mirrored')


def adc_line(b, use):
    """the line of the key converter behind the pin line @use of the board (spec/chip/<chip>/boot.tsv pins_buttons)"""
    pin = silma_conf.pin(b.conf.get('pins', use))['pin']
    lines = board_spec.boot(ROOT, b.chip).get('pins_buttons', '').split(';')
    if pin not in lines:
        die('%s: %s is no pin of the key converter: %s' % (b.conf.where('pins', use), pin, ', '.join(lines)))
    return lines.index(pin)


def idle_samples(keyset):
    """the equal samples of a release (timing.tsv: release_<key set>, else release; and debounce_period)"""
    ms = {r['name']: r['value'] for r in rows(TIMING)}
    release, period = int(ms.get('release_' + keyset, ms['release'])), int(ms['debounce_period'])
    if release % period or not 0 < release // period < 0xFF:
        die('%s: the release of %s is no whole number of debounce_period' % (TIMING, keyset))
    return release // period


def ladder(b):
    """the AD key windows of a Board: (Line, idle samples, [(lo, hi, key bit, samples, name in the file)]); the mirror swaps up and
    down. With one line the windows are samples, with two they are line_code()s (spec/keys/README.md "Keys on two lines")"""
    names = [k[0] for k in b.keys]
    try:
        idle, got = values.readings(b.conf, names)
    except silma_conf.ConfError as e:
        die(str(e))
    if b.mirror and not {'up', 'down'} <= set(names):
        die('%s: [option button-direction] = mirrored: the key set %s has no up and down' % (b.conf.path, b.keyset))
    swap = {'up': 'down', 'down': 'up'} if b.mirror else {}
    nos = {use: adc_line(b, use) for use in sorted({use for use, _lo, _hi in got.values()})}
    two = len(nos) == 2
    wins = []
    for name, (use, lo, hi) in got.items():
        bit = names.index(swap.get(name, name))
        if two:
            lo, hi = (line_code(nos[use], v) for v in (lo, hi))
        wins.append((lo, hi, bit, b.keys[names.index(name)][4], name))
    wins.sort()
    return Line(nos['buttons'], nos['buttons 2'] if two else None, idle[1] if two else None), idle_samples(b.keyset), wins


def second_line(line):
    """the header lines of a board with its keys on two lines, none for one line"""
    if line.second is None:
        return []
    return ['/* the second line, read while the first is idle: from this sample on */',
            '#define BOARD_KEY_ADC_LINE2 %du' % line.second, '#define BOARD_KEY_ADC_IDLE 0x%02Xu' % line.floor]


def power_key(ks, wins):
    """the header line of a board with a POWER key that its ladder can give (svc/power_key.h), none without one"""
    if not any('POWER' in ks[bit][1:3] for _lo, _hi, bit, _n, _pos in wins):
        return []
    return ['/* one of the keys gives KEV_POWER: it switches the display off and on */', '#define BOARD_KEY_POWER 1u']


def reset_mask(keyset, ks, wins):
    """the pressed mask of the settings reset hold (spec/keys/README.md "Settings reset at power-on"): the key with reset = yes in
    keysets.tsv; none (0) when the set has none or the board gives it no window"""
    mask = sum(1 << i for i, k in enumerate(ks) if k[5])
    if mask & (mask - 1):
        die('%s: %s: one key with reset = yes: the ladder gives one key at a time' % (KEYSETS, keyset))
    return mask if mask in [1 << bit for _lo, _hi, bit, _n, _name in wins] else 0


def key_files(b, h):
    board, ks, name = b.name, b.keys, b.keyset
    guard = 'SILMA_BOARD_%s_KEYS_CFG_H' % cname(board)
    head = ['/*', ' * Generated by tools/gen_keys.py from %s and %s: do not edit.' % (b.conf.path, KEYSETS),
            ' * Key set of the board %s: %s.' % (board, name), ' */']
    line, idle, wins = ladder(b)
    hdr = LICENCE + head + ['#ifndef ' + guard, '#define ' + guard, '', '#include "lib/key_event.h"',
                            '#include "lib/key_scan.h"', '',
                            '/* name of the key set (spec/keys/keysets.tsv) */',
                            '#define BOARD_KEY_SET_NAME %s' % cstr(name), '',
                            '/* the board key set: index = bit of the pressed mask */',
                            'extern const struct key_def CODE board_keys[];', 'extern const uint8_t CODE board_key_count;',
                            '/* AD key ladder ([button readings]): SAR ADC line, release samples, up and down swapped */',
                            '#define BOARD_KEY_ADC_LINE %du' % line.no, '#define BOARD_KEY_IDLE_SAMPLES %du' % idle,
                            '#define BOARD_KEY_MIRROR %du' % b.mirror] + second_line(line) + power_key(ks, wins) + [
                            '/* the settings reset hold at power-on (%s column reset); 0 = none */' % KEYSETS,
                            '#define BOARD_KEY_RESET_MASK 0x%02Xu' % reset_mask(name, ks, wins),
                            '/* the value windows: %s, key bit, equal samples */' % (
                                'inclusive 8-bit sample range' if line.second is None else 'inclusive range of KEY_SCAN_CODE()'),
                            'extern const struct key_win CODE board_key_wins[];',
                            'extern const uint8_t CODE board_key_win_count;',
                            '#define BOARD_KEY_ROCKER %du /* 1: up and down are the sides of a rocker */' % has_rocker(name),
                            '/* hint lines (spec/keys/hints.tsv): glyph names in braces */']
    c = ['// ' + LICENCE[0][3:-3]] + LICENCE[1:] + head + ['#include "keys_cfg.h"', '', 'const struct key_def CODE board_keys[] = {']
    c += ['\t%s /* %s */' % (key_init(k), k[0]) for k in ks] + ['};', '',
                                                                  'const uint8_t CODE board_key_count = ARRAY_LEN(board_keys);', '']
    c += ['const struct key_win CODE board_key_wins[] = {']
    c += ['\t{ .lo = 0x%02Xu, .hi = 0x%02Xu, .mask = 0x%02Xu, .samples = %du }, /* %s */' % (
        lo, hi, 1 << bit, n, ks[bit][0]) for lo, hi, bit, n, _name in wins]
    c += ['};', '', 'const uint8_t CODE board_key_win_count = ARRAY_LEN(board_key_wins);', '']
    for st in STATES:
        for form, text in (('', h[(name, st)][0]), ('_short', h[(name, st)][1])):
            hdr.append('extern const char CODE board_key_hint_%s%s[];' % (st, form))
            c.append('const char CODE board_key_hint_%s%s[] = %s;' % (st, form, cstr(text)))
    hdr += ['', '#endif /* %s */' % guard, '']
    return '\n'.join(hdr), '\n'.join(c + [''])


def sets_h(sets, h):
    out = LICENCE + ['/*', ' * Generated by tools/gen_keys.py from %s and %s: do not edit (make keys).' % (KEYSETS, HINTS),
                     ' * Every key set for the host tests: keys (index = bit of the pressed mask), key names, hints.',
                     ' */', '#ifndef SILMA_TESTS_HOST_KEY_SETS_H', '#define SILMA_TESTS_HOST_KEY_SETS_H', '',
                     '#include "lib/key_event.h"', '', 'struct key_set {', '\tconst char *name;',
                     '\tconst struct key_def *keys;', '\tconst char *const *key_names;', '\tuint8_t count;',
                     '\tconst char *hint_list;', '\tconst char *hint_edit;', '};', '']
    for name, ks in sets.items():
        out.append('static const struct key_def ks_%s[] = {' % name)
        out += ['\t%s /* %s */' % (key_init(k), k[0]) for k in ks] + ['};', '']
        out += ['static const char *const ks_%s_names[] = { %s };' % (name, ', '.join(cstr(k[0]) for k in ks)), '']
    out += ['', 'static const struct key_set key_sets[] = {']
    for name in sets:
        out.append('\t{ %s, ks_%s, ks_%s_names, (uint8_t)ARRAY_LEN(ks_%s), %s, %s },' % (
            cstr(name), name, name, name, cstr(h[(name, 'list')][0]), cstr(h[(name, 'edit')][0])))
    out += ['};', '', '#endif /* SILMA_TESTS_HOST_KEY_SETS_H */', '']
    return '\n'.join(out)


def menu_board():
    """the board of tests/host/menu_pages.h: the first board of the firmware"""
    return target.first_board(ROOT)


def menu_pages(leds=None, own=()):
    """pages of menu.tsv in file order; page 0 = its page `menu`, the list of pages (spec/keys/README.md "Page row").
    leds, own: the board's LEDs and its overlay files (menu_rows())"""
    ranges, items = {}, set()
    for r in rows(VALUES):
        if (r['page'], r['label']) in ranges:
            die('%s: duplicate row %s/%s' % (VALUES, r['page'], r['label']))
        ranges[(r['page'], r['label'])] = r
    pages, used = {}, set()
    for r in menu_rows(leds, own):
        if r['kind'] in ('item', 'line') and r['label']:
            if (r['page'], r['label']) in items:
                die('%s: duplicate item %s/%s' % (MENU, r['page'], r['label']))
            items.add((r['page'], r['label']))
        p = pages.setdefault(r['page'], {'title': '', 'rows': []})
        if r['kind'] == 'title':
            p['title'] = r['label']
        elif r['kind'] in ('item', 'line'):
            p['rows'].append(r)
    # a card page (spec/osd/STYLE.md "Quick card") is not in the page list: it shows a value of a menu page, so its
    # number rows must carry the range of the menu row of the same label
    for n in CARD_PAGES:
        for r in pages.pop(n, {'rows': []})['rows']:
            if r['kind'] == 'line':
                continue  # a read-only card row (the signal card) has no range
            menu_rg = [ranges.get((m, r['label'])) for m in pages if (m, r['label']) in ranges]
            rg = ranges.get((n, r['label']))
            if not rg or not menu_rg or any((g['min'], g['max'], g['step'], g['accel']) !=
                                            (rg['min'], rg['max'], rg['step'], rg['accel']) for g in menu_rg):
                die('%s: %s/%s: range missing or not that of the menu row' % (VALUES, n, r['label']))
            used.add((n, r['label']))
    if next(iter(pages)) != FIRST_PAGE:
        die('%s: the first page is not %r' % (MENU, FIRST_PAGE))
    titles = [p['title'] for n, p in pages.items() if n not in osd_design.OPENS_FOR]
    by_title = {p['title']: n for n, p in pages.items() if p['title'] and n not in osd_design.OPENS_FOR}
    out_pages, slot, taken = [], 0, {}
    for n, p in pages.items():
        prow = []
        for r in p['rows']:
            d = dict(label=r['label'], disabled=r['state'] == 'disabled', picture=r.get('picture', '') == 'yes',
                     state=r['state'])
            if d['picture'] and (r['kind'] != 'item' or r['vkind'] not in NUMBERS + ('enum',)):
                die('%s: %s/%s: picture flag on a row without a value' % (MENU, n, r['label']))
            if r['kind'] == 'line':
                d['kind'] = 'LINE'
            elif r['vkind'] in NUMBERS:
                rg = ranges.get((n, r['label'])) or die('%s: no range for %s/%s' % (VALUES, n, r['label']))
                used.add((n, r['label']))
                lo, hi, st, v = int(rg['min']), int(rg['max']), int(rg['step']), int(r['value'])
                acc = int(rg['accel']) if rg['accel'].isdigit() else 0
                if not (0 <= lo <= v <= hi <= 255 and st > 0):
                    die('%s: bad range or value for %s/%s' % (VALUES, n, r['label']))
                # a fast step is one byte (lib/osd_menu) and smaller than the range (else a hold jumps end to end)
                if not (acc == 1 or 1 < acc and st * acc <= hi - lo):
                    die('%s: %s/%s: accel 1, or up to (max - min) / step expected' % (VALUES, n, r['label']))
                d.update(kind='NUMBER', min=lo, max=hi, step=st, accel=acc, init=v, slot=slot)
                slot += 1
            elif r['vkind'] == 'enum':
                ch = osd_design.key_choices(r)
                if r['value'] not in ch:
                    die('%s: %s/%s: value not among the choices' % (MENU, n, r['label']))
                # the rows that a page has from the one it stands in for share its value slots
                at = taken.get((osd_design.OPENS_FOR.get(n), r['label']), slot)
                taken[(n, r['label'])] = at
                d.update(kind='ENUM', max=len(ch) - 1, init=ch.index(r['value']), slot=at, choices=ch)
                slot += at == slot
            elif r['vkind'] == 'confirm':
                # an action asked twice (spec/keys/README.md "Confirm row"): choice 0 idle (it may be empty), 1 asked
                ch = r['choices'].split('|')
                if len(ch) != 2 or r['value'] != ch[0] or d['picture']:
                    die('%s: %s/%s: confirm row: two choices, value = the first' % (MENU, n, r['label']))
                d.update(kind='CONFIRM', max=1, init=0, slot=slot, choices=ch)
                slot += 1
            elif r['vkind'] == 'action':
                # an action that says what became of it (spec/keys/README.md "Action row"): choice 0 nothing, 1 it runs
                ch = r['choices'].split('|')
                if len(ch) < 3 or ch[0] or r['value'] or d['picture']:
                    die('%s: %s/%s: action row: nothing, a name while it runs, then its ends' % (MENU, n, r['label']))
                d.update(kind='ACTION', max=len(ch) - 1, init=0, slot=slot, choices=ch)
                slot += 1
            elif r['label'] in ('Exit', 'Back') and r['vkind'] == 'none' and not r['value'] and not r['choices']:
                # an item without a value: closes the menu, or goes one page back (spec/keys/README.md "Exit row",
                # "Back row")
                d['kind'] = r['label'].upper()
            elif r['vkind'] == 'page':
                # opens the page with its label as the title (spec/keys/README.md "Page row")
                d.update(kind='PAGE', page=by_title.get(r['label']))
                if titles.count(r['label']) != 1 or d['page'] == n:
                    die('%s: %s/%s: not one other page with that title' % (MENU, n, r['label']))
            else:
                die('%s: %s/%s: item kind %s' % (MENU, n, r['label'], r['vkind']))
            prow.append(d)
        out_pages.append((n, p['title'] or n, prow))
    left = sorted(set(ranges) - used - other_items(item_names(own)))
    if left:
        die('%s: rows without a number item: %s' % (VALUES, left))
    return out_pages


def consumers():
    """spec/menu/consumers.tsv: {(page, label): consumer name or '-'}"""
    out = {}
    for r in rows(CONSUMERS):
        if (r['page'], r['label']) in out:
            die('%s: duplicate row %s/%s' % (CONSUMERS, r['page'], r['label']))
        if r['consumer'] != '-' and not re.match(r'^[a-z][a-z0-9_]*$', r['consumer']):
            die('%s: %s/%s: consumer %r is no C name' % (CONSUMERS, r['page'], r['label'], r['consumer']))
        out[(r['page'], r['label'])] = r['consumer']
    return out


def acts():
    """spec/menu/consumers.tsv: {(page, label): '-' | 'press' | 'amount'}, when a value is in force and which way UP goes"""
    out = {(r['page'], r['label']): r['acts'] for r in rows(CONSUMERS)}
    bad = sorted(k for k, v in out.items() if v not in ('-', 'press', 'amount'))
    if bad:
        die('%s: acts of %s: -, press or amount expected' % (CONSUMERS, bad))
    return out


def row_flags(page, d, how):
    """the member flags of struct menu_row (lib/osd_menu.h) of row @d as C initialiser text; @how = acts()"""
    f = ['MENU_PIC_ITEM'] if d.get('picture') else []
    a = how.get((page, d['label']), '-')
    if a != '-' and d['kind'] != 'ENUM':
        die('%s: %s/%s: acts %s is for a row with choices' % (CONSUMERS, page, d['label'], a))
    f += {'press': ['MENU_AT_PRESS'], 'amount': ['MENU_AMOUNT']}.get(a, [])
    return ['.flags = ' + ' | '.join(f)] if f else []


def stores():
    """spec/menu/consumers.tsv: {(page, label): row name of spec/settings/values.tsv or '-'}"""
    have, out = {r['name'] for r in rows(SETTINGS)}, {}
    for r in rows(CONSUMERS):
        if r['store'] != '-' and (r['store'] not in have or r['consumer'] == '-'):
            die('%s: %s/%s: store %r is no row of %s, or the row has no consumer' % (
                CONSUMERS, r['page'], r['label'], r['store'], SETTINGS))
        out[(r['page'], r['label'])] = r['store']
    return out


def stream_pages(leds=None, own=()):
    """the pages of the OSD page stream of MENU_INPUTS in id order (tools/osd_design.py INPUTS pages + LIVE_PAGES =
    OSD_PG_PAGE_*) for a board with @leds LEDs (default: the board the tool works for) and the overlay files @own"""
    pages = osd_design.INPUTS[MENU_INPUTS][2]
    base = osd_design.menu_set(osd_design.LEDS if leds is None else leds, own)
    return list(base) + [p for p in pages if p not in osd_design.PAGES] + list(osd_design.LIVE_PAGES)


def menu_card_rows():
    """(card page, label) of the number rows of the card pages (the quick card: Brightness)"""
    return [(r['page'], r['label']) for r in menu_rows() if r['page'] in CARD_PAGES and r['kind'] == 'item'
            and r['vkind'] == 'number']


def fw_pages(pages, cons, on_osd):
    """the firmware menu: the first page and the pages its page rows open (spec/keys/README.md "Menu in the firmware").
    A row is selectable only where the OSD can show it selected: a page with a `selected` row in menu.tsv has a select
    record for every item that is not disabled (tools/gen_osd_page.py select_rows, the same rule; BL-185 item 3). A page
    no row opens is left out; its values keep their slots. Returns (pages, info)."""
    out = []
    for name, t, prow in pages:
        rows_ = []
        sel = name in on_osd and any(d.get('state') == 'selected' for d in prow)
        for d in prow:
            d = dict(d)
            if d['kind'] != 'LINE' and (not sel or d.get('state') == 'disabled'):
                d['fw_off'] = True  # the OSD cannot show it selected (no select record)
            if 'slot' in d and cons.get((name, d['label'])) == '-':
                d['fw_off'] = True
            rows_.append(d)
        out.append((name, t, rows_))
    reach = [out[0]]
    for name, _t, prow in reach:  # grows while it runs: the pages of the pages it opens too
        if name not in on_osd:
            die('%s: the menu opens the page %r, which the OSD does not draw' % (MENU, name))
        for d in prow:
            if d['kind'] == 'PAGE' and not d.get('fw_off') and d['page'] not in names_of(reach):
                reach += [p for p in out if p[0] == d['page']]
    for name, _t, prow in out:
        if osd_design.OPENS_FOR.get(name) in names_of(reach):  # opened in the place of that page (svc/svc_menu.c)
            if name in osd_design.STAND_INS:
                stand_in(name, prow, next(p[2] for p in reach if p[0] == osd_design.STAND_INS[name]))
            reach.append((name, _t, prow))
    left = [n for n in names_of(out) if n not in names_of(reach)]
    info = {'all': out, 'note': 'the first page and the pages it opens' +
            ('; no row opens the page%s %s.' % ('s' if len(left) > 1 else '', ', '.join(left)) if left else '.')}
    return reach, info


def stand_in(name, prow, other):
    """the rows @prow of the page @name begin with the first one of the page it stands in for, @other, and end with Back as that one
    does: a page that opens has its first row selected, so it is the same row in both. A row that both have is the same one"""
    same = [(d['kind'], d['label'], d.get('slot')) for d in other]
    mine = [(d['kind'], d['label'], d.get('slot')) for d in prow]
    if mine[0] != same[0] or mine[-1] != same[-1] or same[-1][0] != 'BACK':
        die('%s: the page %s stands in for another one and does not have its first row first' % (osd_design.MEM_OVER, name))
    alike = {d['label'] for d in prow} & {d['label'] for d in other}
    if [r for r in mine if r[1] in alike] != [r for r in same if r[1] in alike]:
        die('%s: the page %s does not have the rows of the page it stands in for as they are there' % (osd_design.MEM_OVER, name))


def names_of(pages):
    """the names of (name, title, rows) pages"""
    return [p[0] for p in pages]


def menu_cfg_files(board, pages, cons):
    """build/board/<board>/menu_cfg.[ch]: the firmware menu (svc/svc_menu.c); pages = menu_pages() of the board"""
    # a consumer belongs to this menu only through a row its menu.tsv state leaves enabled; a consumer without such a
    # row is MENU_USE_ABSENT (svc/svc_menu.c tests it as a constant), so is the consumer of a row only another input
    # variant or another board has (other_items: the DP builds' Input, the page Audio)
    own = osd_design.board_overs(board)
    away = other_items(item_names(own))
    off = {(name, d['label']) for name, _t, prow in pages for d in prow if 'slot' in d and d['disabled']}
    have = {(name, d['label']) for name, _t, prow in pages for d in prow}
    # so is a consumer of the LED page on a board without LEDs (osd_design.board_rows)
    off |= {k for k in cons if k in away or (k[0] == osd_design.LED_PAGE and k not in have)}
    absent = sorted({c for c in cons.values() if c != '-'})
    cons = {k: '-' if k in off else u for k, u in cons.items()}
    uses = ['none'] + sorted({c for c in cons.values() if c != '-'})
    absent = [c for c in absent if c not in uses]
    leds = osd_design.board_leds(board)
    title = {r['page'] for r in menu_rows(leds, own) if r['kind'] == 'title'}
    on_osd = stream_pages(leds, own)
    pages, why = fw_pages(pages, cons, on_osd)
    seen = set()
    for name, _t, prow in why['all']:
        for d in prow:
            if 'slot' in d:
                if (name, d['label']) not in cons:
                    die('%s: no row for the item %s/%s' % (CONSUMERS, name, d['label']))
                seen.add((name, d['label']))
    gone = {k for k in set(cons) - seen if k not in away and k[0] != osd_design.LED_PAGE}
    if gone:
        die('%s: rows without a value item: %s' % (CONSUMERS, sorted(gone)))
    quick = menu_card_rows()
    if len(quick) != 1:
        die('%s: one number row on the card pages needed (the quick card)' % MENU)
    qpos = [(pi, ri) for pi, (n, _t, prow) in enumerate(pages) for ri, d in enumerate(prow)
            if d['label'] == quick[0][1] and d['kind'] == 'NUMBER']
    if len(qpos) != 1:
        die('%s: the quick card row %s needs one number row of that label' % (MENU, quick[0][1]))
    qrow = pages[qpos[0][0]][2][qpos[0][1]]
    if qrow['disabled'] or qrow.get('fw_off'):
        # lib/osd_menu refuses a disabled quick row (E_ARG): the whole firmware menu would stay off
        die('%s: the quick card row %s is disabled in the firmware table (state or consumer)' % (MENU, quick[0][1]))
    guard = 'SILMA_%sBOARD_%s_MENU_CFG_H' % (cname(MENU_INPUTS) + '_' if MENU_INPUTS else '', cname(board))
    head = ['/*', ' * Generated by tools/gen_keys.py from %s, %s and %s: do not edit.' % (
        menu_src(own), VALUES, CONSUMERS), ' * The firmware menu of the board %s (svc/svc_menu.c).' % board,
        ' */']
    head[-1:] = [' *', ' * Only what the OSD page stream can draw (spec/keys/README.md "Menu in the firmware"): ' +
                 why['note'], ' */']
    # the value slots of every page, also of a page the firmware menu leaves out: its values keep their start value
    # and consumer; a slot that pages share counts once, by its first row
    slots = []
    for name, _t, prow in why['all']:
        for d in prow:
            if d.get('slot') == len(slots):
                slots.append((name, d))
            elif 'slot' in d and (slots[d['slot']][1]['label'], cons[(slots[d['slot']][0], d['label'])]) != (
                    d['label'], cons[(name, d['label'])]):
                die('%s: %s/%s: another consumer in a shared value slot' % (CONSUMERS, name, d['label']))
    nslot = len(slots)
    hdr = LICENCE + head + ['#ifndef ' + guard, '#define ' + guard, '', '#include "lib/osd_menu.h"', '']
    hdr += ['#define BOARD_MENU_PAGE_%s %du' % (cname(n), i) for i, (n, _t, _p) in enumerate(pages)]
    if osd_design.LED_PAGE not in names_of(pages):
        hdr += ['/* a board without LEDs has no such page */', '#define BOARD_MENU_PAGE_%s 0xFFu' % cname(osd_design.LED_PAGE)]
    hdr += ['#define BOARD_MENU_PAGES %du' % len(pages), '/* value slots of the number and enum rows */',
            '#define BOARD_MENU_SLOTS %du' % nslot,
            '/* the menu row the quick card shows (spec/keys/README.md "Quick adjust") */',
            '#define BOARD_MENU_QUICK_PAGE %du' % qpos[0][0], '#define BOARD_MENU_QUICK_ROW %du' % qpos[0][1],
            '/* a page with no OSD page program in the stream (board_menu_osd_page) */',
            '#define BOARD_MENU_NO_OSD 0xFFu', '/* consumers of %s (board_menu_use) */' % CONSUMERS]
    hdr += ['#define MENU_USE_%s %du' % (cname(u), i) for i, u in enumerate(uses)]
    hdr += ['#define MENU_USES %du' % len(uses),
            '/* a consumer with no enabled row in this menu: never in board_menu_use */',
            '#define MENU_USE_ABSENT 0xFFu']
    hdr += ['#define MENU_USE_%s MENU_USE_ABSENT' % cname(u) for u in absent]
    # constants, no search at run time: the search took a good part of the menu's start (E0.3, 8 ms at 27 MHz)
    first = {}
    for name, d in slots:
        first.setdefault(cons[(name, d['label'])], d['slot'])
    hdr += ['/* the value slot of a consumer, BOARD_MENU_SLOTS = no row in this menu */']
    hdr += ['#define BOARD_MENU_SLOT_%s %s' % (cname(u), '%du' % first[u] if u in first else 'BOARD_MENU_SLOTS')
            for u in list(uses) + list(absent) if u != 'none']
    hdr += ['/* the choice indexes of the enum rows with a consumer (menu.tsv order) */']
    for name, d in slots:
        u = cons[(name, d['label'])]
        if u != '-' and d['kind'] in ('ENUM', 'ACTION'):
            hdr += ['#define MENU_VAL_%s_%s %du' % (cname(u), cname(ch) or 'NONE', i) for i, ch in enumerate(d['choices'])]
    hdr += ['',
            'extern const struct menu_page CODE board_menu_pages[];',
            '/* per page: OSD page program (OSD_PG_PAGE_* or BOARD_MENU_NO_OSD), OSD row number of its row 0 */',
            'extern const uint8_t CODE board_menu_osd_page[];', 'extern const uint8_t CODE board_menu_osd_row0[];',
            '/* per value slot: start value (number value, enum choice index) and consumer (MENU_USE_*) */',
            'extern const uint8_t CODE board_menu_init[];', 'extern const uint8_t CODE board_menu_use[];',
            '/* per value slot: its settings row SV_*, SV_NONE = none (column store of the same file) */',
            'extern const uint8_t CODE board_menu_store[];', '',
            '#endif /* %s */' % guard, '']
    c = ['// ' + LICENCE[0][3:-3]] + LICENCE[1:] + head + ['#include "menu_cfg.h"',
                                                          '#include "ip/osd/osd_tiles.h"',
                                                          '#include "lib/settings_values.h"', '']
    init, use, keep, kept, how = [], [], [], stores(), acts()
    for name, _t, prow in pages:
        c.append('static const struct menu_row CODE mr_%s[] = {' % name)
        for d in prow:
            dis = d['disabled'] or d.get('fw_off', False)
            u = 'none'
            if 'slot' in d and cons[(name, d['label'])] == '-':
                dis = True
            f = ['.kind = MENU_ROW_%s' % d['kind']]
            if 'slot' in d:
                f.append('.slot = %du' % d['slot'])
            if d['kind'] == 'NUMBER':
                f += ['.min = %du' % d['min'], '.max = %du' % d['max'], '.step = %du' % d['step']]
                if d['accel'] > 1:  # 0 (left out) = one step per repeat, so rows without it stay as they were
                    f.append('.accel = %du' % d['accel'])
            if d['kind'] in ('ENUM', 'CONFIRM', 'ACTION'):
                f += ['.max = %du' % d['max'], '.step = 1u']
            if d['kind'] == 'PAGE':
                f.append('.page = BOARD_MENU_PAGE_%s' % cname(d['page']))
            f.append('.disabled = %s' % ('true' if dis else 'false'))
            f += row_flags(name, d, how)
            c += ['\t/* %s */' % d['label'], '\t{ %s },' % ', '.join(f)]
        c += ['};', '']
    c += ['const struct menu_page CODE board_menu_pages[] = {']
    c += ['\t{ mr_%s, (uint8_t)ARRAY_LEN(mr_%s) },' % (n, n) for n, _t, _p in pages] + ['};', '']
    c += ['const uint8_t CODE board_menu_osd_page[] = {']
    c += ['\t%s, /* %s */' % ('OSD_PG_PAGE_%s' % cname(n) if n in on_osd else 'BOARD_MENU_NO_OSD', n)
          for n, _t, _p in pages] + ['};', '']
    c += ['const uint8_t CODE board_menu_osd_row0[] = {']
    c += ['\t%du, /* %s */' % (1 if n in title else 0, n) for n, _t, _p in pages] + ['};', '']
    for name, d in slots:
        u = cons[(name, d['label'])]
        init.append((d['init'], '%s/%s' % (name, d['label'])))
        use.append(('none' if u == '-' else u, '%s/%s' % (name, d['label'])))
        st = kept[(name, d['label'])]
        keep.append(('NONE' if u == '-' or st == '-' else cname(st), '%s/%s' % (name, d['label'])))
    c += ['const uint8_t CODE board_menu_init[] = {'] + ['\t%du, /* %s */' % v for v in init] + ['};', '']
    c += ['const uint8_t CODE board_menu_use[] = {'] + ['\tMENU_USE_%s, /* %s */' % (cname(u), lb)
                                                        for u, lb in use] + ['};', '']
    c += ['const uint8_t CODE board_menu_store[] = {'] + ['\tSV_%s, /* %s */' % v for v in keep] + ['};', '']
    return '\n'.join(hdr), '\n'.join(c)


def pages_h(pages):
    out = LICENCE + ['/*', ' * Generated by tools/gen_keys.py from %s and %s: do not edit (make keys).' % (MENU, VALUES),
                     ' * The menu pages as lib/osd_menu rows for the host tests; page 0 = the first page. Rows = the',
                     ' * item and line rows of a page in file order (title and hint are not rows).', ' */',
                     '#ifndef SILMA_TESTS_HOST_MENU_PAGES_H', '#define SILMA_TESTS_HOST_MENU_PAGES_H', '',
                     '#include "lib/osd_menu.h"', '', 'struct menu_row_info {', '\tconst char *label;',
                     '\t/* value at start (number value, enum choice index) */', '\tuint8_t init;', '};', '']
    for pi, (name, title, prow) in enumerate(pages):
        out.append('#define MENU_PAGE_%s %du' % (cname(name), pi))
    out.append('')
    how = acts()
    for name, title, prow in pages:
        out.append('static const struct menu_row mp_%s[] = {' % name)
        info = []
        for d in prow:
            f = ['.kind = MENU_ROW_%s' % d['kind']]
            if 'slot' in d:
                f.append('.slot = %du' % d['slot'])
            if d['kind'] == 'NUMBER':
                f += ['.min = %du' % d['min'], '.max = %du' % d['max'], '.step = %du' % d['step']]
                if d['accel'] > 1:  # 0 (left out) = one step per repeat, so rows without it stay as they were
                    f.append('.accel = %du' % d['accel'])
            if d['kind'] in ('ENUM', 'CONFIRM', 'ACTION'):
                f += ['.max = %du' % d['max'], '.step = 1u']
            if d['kind'] == 'PAGE':
                f.append('.page = MENU_PAGE_%s' % cname(d['page']))
            f.append('.disabled = %s' % ('true' if d['disabled'] else 'false'))
            f += row_flags(name, d, how)
            out += ['\t/* %s */' % d['label'], '\t{ %s },' % ', '.join(f)]
            info.append('{ %s, %du }' % (cstr(d['label']), d.get('init', 0)))
        out += ['};', '', 'static const struct menu_row_info mp_%s_info[] = { %s };' % (name, ', '.join(info)), '']
    out += ['', 'static const struct menu_page menu_pages[] = {']
    out += ['\t{ mp_%s, (uint8_t)ARRAY_LEN(mp_%s) },' % (n, n) for n, _, _ in pages]
    out += ['};', '', 'static const struct menu_row_info *const menu_pages_info[] = { %s };' % ', '.join(
        'mp_%s_info' % n for n, _, _ in pages), '']
    out += ['static const char *const menu_page_names[] = { %s };' % ', '.join(cstr(t) for _, t, _ in pages)]
    out += ['', '#endif /* SILMA_TESTS_HOST_MENU_PAGES_H */', '']
    return '\n'.join(out)


def variant_menu_files(board, leds):
    """the firmware menu of each input variant of the OSD stream (osd_design.INPUTS but None):
    build/board/<board>/<name>/menu_cfg.[ch], the board's menu with the variant's overlay rows"""
    global MENU_INPUTS
    out = {}
    for name in sorted(n for n in osd_design.INPUTS if n):
        MENU_INPUTS = name
        try:
            mh, mc = menu_cfg_files(board, menu_pages(leds), consumers())
        finally:
            MENU_INPUTS = None
        out['%s/%s/menu_cfg.h' % (target.made_dir(board), name)] = mh
        out['%s/%s/menu_cfg.c' % (target.made_dir(board), name)] = mc
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if a committed file is stale')
    a = ap.parse_args()
    sets = keysets()
    h = hints(sets)
    first = menu_board()
    files = {OUT_TIMING: timing_h(), OUT_SETS: sets_h(sets, h),
             OUT_PAGES: pages_h(menu_pages(osd_design.board_leds(first)))}
    for name in target.boards(ROOT):
        at = target.made_dir(name)
        files[at + '/keys_cfg.h'], files[at + '/keys_cfg.c'] = key_files(board_of(name, sets), h)
        leds = osd_design.board_leds(name)
        files[at + '/menu_cfg.h'], files[at + '/menu_cfg.c'] = menu_cfg_files(
            name, menu_pages(leds, osd_design.board_overs(name)), consumers())
        if name == first:                       # only the first board has the streams of the input variants
            files.update(variant_menu_files(name, leds))
    done = board_files.put('gen_keys', ROOT, files, a.check, 'keys')
    print('gen_keys: %d files %s' % (len(done), 'fresh' if a.check else 'written'))


if __name__ == '__main__':
    main()
