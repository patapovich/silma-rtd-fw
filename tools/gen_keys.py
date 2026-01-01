#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_keys.py - key sets, key timing and the menu pages as generated C (spec/keys/README.md).

Reads spec/keys/keysets.tsv (physical key -> logical event of a short / long press, repeat), spec/keys/timing.tsv
(long press and repeat times), spec/keys/hints.tsv (hint line per key set and menu state), spec/keys/boards.tsv (the
key set of each board), spec/osd/menu.tsv (pages) and spec/menu/values.tsv (number ranges) and writes:
  lib/key_timing.h              the times as named constants with their meaning
  board/<board>/keys_cfg.[ch]   the board's key set table, hint strings and AD key windows (spec/keys/adc_ladder.tsv:
                                line, value window, equal samples and key bit per position; column mirror of
                                boards.tsv swaps the keys of the two side rows); svc/svc_keys.c reads them
  tests/host/key_sets.h         every key set with its key names and hints (host tests)
  tests/host/menu_pages.h       the pages of menu.tsv as lib/osd_menu rows (host tests)
  board/<board>/menu_cfg.[ch]   the firmware menu of the board (svc/svc_menu.c): the same pages, rows without a consumer
                                of spec/menu/consumers.tsv disabled, the OSD page program and row number of each page,
                                the start value and consumer of each value slot, the quick card row
Event names and the key limit are read from lib/key_event.h (KEV_*, KEY_SET_MAX; no hand copy). A key set must have
an event of each kind (spec/keys/README.md "Fallback rules"): UP and DOWN, a way to open (OK or MENU), to enter (OK or
RIGHT) and to leave (BACK, LEFT or MENU); a repeat key has no long event. That is a coarse check only: the host test
tests/host/test_osd_menu.c walks every page with every set and is the real proof. A hint text '-' marks a state the
set never enters (no OK key: no edit state). A duplicate page + label in menu.tsv or values.tsv stops the build. --check compares the committed files with a fresh generation
through the same formatter, whitespace ignored.
"""
import argparse
import csv
import os
import re
import sys
import textwrap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from style import cfmt  # noqa: E402

KEYSETS = 'spec/keys/keysets.tsv'
TIMING = 'spec/keys/timing.tsv'
HINTS = 'spec/keys/hints.tsv'
BOARDS = 'spec/keys/boards.tsv'
LADDER = 'spec/keys/adc_ladder.tsv'
MENU = 'spec/osd/menu.tsv'
VALUES = 'spec/menu/values.tsv'
CONSUMERS = 'spec/menu/consumers.tsv'
EVENT_HDR = 'lib/key_event.h'
MENU_HDR = 'lib/osd_menu.h'
OUT_TIMING = 'lib/key_timing.h'
OUT_SETS = 'tests/host/key_sets.h'
OUT_PAGES = 'tests/host/menu_pages.h'
# the setting "Picture edit" (USER Amendment 15): its value slot is MENU_COMPACT_SLOT, choice 0 = Compact
COMPACT_ITEM = ('osd', 'Picture edit')
CARD_PAGES = ('quick', 'signal', 'nosig', 'refused')  # menu.tsv pages shown as a card, not in the menu (spec/osd/STYLE.md "Quick card")
STATES = ('list', 'edit')
# a page shown only when the board data define of board.h is not 0 (spec/board/<board>.md; the LED page on a board
# without LEDs: USER Amendment 10)
PAGE_NEEDS = {'led': 'BOARD_LEDS', 'ledstyle': 'BOARD_LEDS'}
# the LED colour choices of a two-LED board and the one-LED rule (spec/led_menu.md "Boards with fewer LEDs"): with
# BOARD_LEDS 1 a colour row offers On | Off (On = the board's LED) and the Swap row is left out
LED_COLOURS = 'Green|Red|Both|Off'
LED_ONE = ('On', 'Off')
LED_SWAP_ROW = ('led', 'Swap colours')
LICENCE = ['/* SPDX-License-Identifier: GPL-2.0-or-later */', '/* Copyright (C) 2026 The Silma authors */']


def die(msg):
    sys.exit('gen_keys: ' + msg)


def rows(path):
    with open(os.path.join(ROOT, path), newline='') as f:
        lines = [ln for ln in f if not ln.startswith('#') and ln.strip()]
    return list(csv.DictReader(lines, delimiter='\t'))


# the input variant whose menu is being made (tools/osd_design.py INPUTS; None = the one-input menu.tsv): main() sets
# it for the variant's firmware menu, VARIANT_DIR/<name>/board/<board>/menu_cfg.[ch] (spec/osd/README.md "Input rows
# in DP builds"; the Makefile of that variant's builds puts -I VARIANT_DIR/<name> first, like the OSD stream's)
MENU_INPUTS = None
VARIANT_DIR = 'variant'


def menu_overlay():
    """spec/osd/ overlay file of MENU_INPUTS (osd_design.INPUTS), None for the one-input menu"""
    import osd_design  # noqa: E402 (tools/ is on the path)
    over = osd_design.INPUTS[MENU_INPUTS][0]
    return None if over is None else os.path.join(os.path.dirname(MENU), over)


def menu_rows():
    """menu.tsv rows, each overlay row of MENU_INPUTS in place of its menu.tsv row (osd_design.read_menu, the one
    overlay rule of the OSD stream and the firmware menu)"""
    over = menu_overlay()
    if over is None:
        return rows(MENU)
    import osd_design  # noqa: E402
    return osd_design.read_menu((os.path.join(ROOT, MENU), os.path.join(ROOT, over)))


def other_pages(here):
    """the menu pages that only another input variant has (osd_design.INPUTS, spec/osd/menu_audio.tsv): their rows of
    values.tsv and consumers.tsv belong to that variant's menu, not to the one with the pages @here"""
    global MENU_INPUTS
    import osd_design  # noqa: E402 (tools/ is on the path)
    keep, out = MENU_INPUTS, set()
    try:
        for name in osd_design.INPUTS:
            MENU_INPUTS = name
            out |= {r['page'] for r in menu_rows()}
    finally:
        MENU_INPUTS = keep
    return out - set(here)


def menu_src():
    """the menu source file(s) named in a generated file"""
    over = menu_overlay()
    return MENU if over is None else '%s with the overlay %s' % (MENU, over)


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
        if sh not in evs or (lg != '-' and lg not in evs) or rep not in ('yes', 'no'):
            die('%s: bad row %s/%s' % (KEYSETS, r['keyset'], r['key']))
        if rep == 'yes' and lg != '-':
            die('%s: %s/%s: a repeat key has no long event' % (KEYSETS, r['keyset'], r['key']))
        ks.append((r['key'], sh, 'NONE' if lg == '-' else lg, rep == 'yes'))
    limit = key_set_max()
    for name, ks in sets.items():
        if len(ks) > limit:
            die('%s: %s has more than KEY_SET_MAX keys' % (KEYSETS, name))
        have = {k[1] for k in ks} | {k[2] for k in ks}
        for need in (('UP',), ('DOWN',), ('OK', 'MENU'), ('OK', 'RIGHT'), ('BACK', 'LEFT', 'MENU')):
            if not have & set(need):
                die('%s: %s cannot navigate: needs one of %s' % (KEYSETS, name, '/'.join(need)))
    return sets


def hints(sets):
    h = {}
    for r in rows(HINTS):
        if r['keyset'] not in sets or r['state'] not in STATES:
            die('%s: bad row %s/%s' % (HINTS, r['keyset'], r['state']))
        if (r['keyset'], r['state']) in h:
            die('%s: duplicate row %s/%s' % (HINTS, r['keyset'], r['state']))
        if r['state'] == 'edit' and (r['text'] == '-') != (r['text_short'] == '-'):
            die('%s: %s: both forms or neither are -' % (HINTS, r['keyset']))
        if r['text'] == '-' and (r['state'] != 'edit' or any('OK' in k[1:3] for k in sets[r['keyset']])):
            die('%s: %s/%s: - only for the edit state of a set without OK' % (HINTS, r['keyset'], r['state']))
        h[(r['keyset'], r['state'])] = ('', '') if r['text'] == '-' else (r['text'], r['text_short'])
    for name in sets:
        for st in STATES:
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


def ladder(board, ks, mirror):
    """the AD key windows of @board: (line, idle samples, [(lo, hi, key bit, samples, position)]); mirror swaps the
    keys of the two side_* rows (the board option to mirror the rocker)"""
    names = [k[0] for k in ks]
    rs = [r for r in rows(LADDER) if r['board'] == board and r['position'] != '-']
    idle = [r for r in rs if r['position'] == 'idle']
    if len(idle) != 1 or not idle[0]['samples'].isdigit():
        die('%s: %s: one idle row with samples expected' % (LADDER, board))
    line = idle[0]['line']
    if not re.fullmatch(r'ADC[0-3]', line) or any(r['line'] != line for r in rs):
        die('%s: %s: all positions on one line ADC0..ADC3' % (LADDER, board))
    keys = [r for r in rs if r['position'] != 'idle']
    sides = [r for r in keys if r['position'].startswith('side_')]
    if mirror not in ('yes', 'no'):
        die('%s: %s: mirror yes or no' % (BOARDS, board))
    if mirror == 'yes' and len(sides) != 2:
        die('%s: %s: mirror needs exactly two side_* rows in %s' % (BOARDS, board, LADDER))
    if mirror == 'yes' and sides[0]['key'] == sides[1]['key']:
        die('%s: %s: the two side rows give the same key' % (LADDER, board))
    swap = {sides[0]['key']: sides[1]['key'], sides[1]['key']: sides[0]['key']} if mirror == 'yes' else {}
    wins = []
    for r in keys:
        key = swap.get(r['key'], r['key'])
        if key not in names:
            die('%s: %s/%s: key %s is not in the key set' % (LADDER, board, r['position'], key))
        lo, hi, n = int(r['lo'], 16), int(r['hi'], 16), int(r['samples'])
        if not 0 <= lo <= hi <= 0xFF or not 0 < n < 0xFF:
            die('%s: %s/%s: bad window or samples' % (LADDER, board, r['position']))
        wins.append((lo, hi, names.index(key), n, r['position']))
    wins.sort()
    for a, b in zip(wins, wins[1:]):
        if a[1] >= b[0]:
            die('%s: %s: windows %s and %s overlap' % (LADDER, board, a[4], b[4]))
    return int(line[3]), int(idle[0]['samples']), wins


def reset_mask(board, ks, reset, wins):
    """the pressed mask of @board's settings reset hold (spec/keys/README.md "Settings reset at power-on"): the keys
    of column reset joined by +, - = none (0); the mask must be one the ladder can give (one line: one window)"""
    if reset == '-':
        return 0
    names = [k[0] for k in ks]
    keys = reset.split('+')
    if len(set(keys)) != len(keys) or any(k not in names for k in keys):
        die('%s: %s: reset %s: keys of the key set, each once, joined by +' % (BOARDS, board, reset))
    mask = sum(1 << names.index(k) for k in keys)
    if mask not in [1 << bit for _lo, _hi, bit, _n, _pos in wins]:
        die('%s: %s: reset %s: no window of %s gives this mask' % (BOARDS, board, reset, LADDER))
    return mask


def board_reset(board):
    """column reset of @board's row in spec/keys/boards.tsv"""
    return [r for r in rows(BOARDS) if r['board'] == board][0]['reset']


def board_files(board, ks, name, h, lad, mirror):
    guard = 'SILMA_BOARD_%s_KEYS_CFG_H' % cname(board)
    head = ['/*', ' * Generated by tools/gen_keys.py from %s and %s: do not edit (make keys).' % (BOARDS, KEYSETS),
            ' * Key set of the board %s: %s.' % (board, name), ' */']
    line, idle, wins = lad
    hdr = LICENCE + head + ['#ifndef ' + guard, '#define ' + guard, '', '#include "lib/key_event.h"',
                            '#include "lib/key_scan.h"', '',
                            '/* name of the key set (spec/keys/keysets.tsv) */',
                            '#define BOARD_KEY_SET_NAME %s' % cstr(name), '',
                            '/* the board key set: index = bit of the pressed mask */',
                            'extern const struct key_def CODE board_keys[];', 'extern const uint8_t CODE board_key_count;',
                            '/* AD key ladder (%s): SAR ADC line, release samples, rocker mirrored */' % LADDER,
                            '#define BOARD_KEY_ADC_LINE %du' % line, '#define BOARD_KEY_IDLE_SAMPLES %du' % idle,
                            '#define BOARD_KEY_MIRROR %du' % (mirror == 'yes'),
                            '/* the settings reset hold at power-on (%s column reset: %s); 0 = none */' % (
                                BOARDS, board_reset(board)),
                            '#define BOARD_KEY_RESET_MASK 0x%02Xu' % reset_mask(board, ks, board_reset(board), wins),
                            '/* the value windows: inclusive 8-bit sample range, key bit, equal samples */',
                            'extern const struct key_win CODE board_key_wins[];',
                            'extern const uint8_t CODE board_key_win_count;',
                            '/* hint lines (spec/keys/hints.tsv): glyph names in braces */']
    c = ['// ' + LICENCE[0][3:-3]] + LICENCE[1:] + head + ['#include "board/%s/keys_cfg.h"' % board, '', 'const struct key_def CODE board_keys[] = {']
    c += ['\t%s /* %s */' % (key_init(k), k[0]) for k in ks] + ['};', '',
                                                                  'const uint8_t CODE board_key_count = ARRAY_LEN(board_keys);', '']
    c += ['const struct key_win CODE board_key_wins[] = {']
    c += ['\t{ .lo = 0x%02Xu, .hi = 0x%02Xu, .mask = 0x%02Xu, .samples = %du }, /* %s: %s */' % (
        lo, hi, 1 << bit, n, pos, ks[bit][0]) for lo, hi, bit, n, pos in wins]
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


def board_define(board, name):
    """the number of `#define name N` in board/<board>/board.h (board data)"""
    m = re.search(r'^#define\s+%s\s+(\d+)u?\b' % name, open(os.path.join(ROOT, 'board', board, 'board.h')).read(), re.M)
    return int(m.group(1)) if m else die('board/%s/board.h: no %s' % (board, name))


def menu_board():
    """the board of tests/host/menu_pages.h: the first board of spec/keys/boards.tsv with a board directory"""
    return next(r['board'] for r in rows(BOARDS) if os.path.isdir(os.path.join(ROOT, 'board', r['board'])))


def led_one(page, prows):
    """the rows of LED page @page on a one-LED board: colour rows On | Off (a lit default = On), no Swap row"""
    out = []
    for r in prows:
        if (page, r['label']) == LED_SWAP_ROW:
            continue
        if r['kind'] == 'item' and r['choices'] == LED_COLOURS:
            r = dict(r, choices='|'.join(LED_ONE), value=LED_ONE[1] if r['value'] == 'Off' else LED_ONE[0])
        out.append(r)
    return out


def menu_pages(data=None):
    """pages of menu.tsv; page 0 = the list of pages (spec/keys/README.md, until menu.tsv has a page-row kind).
    data: board data define -> value (PAGE_NEEDS), default from board.h of menu_board()"""
    if data is None:
        data = {d: board_define(menu_board(), d) for d in set(PAGE_NEEDS.values())}
    ranges, items = {}, set()
    for r in rows(VALUES):
        if (r['page'], r['label']) in ranges:
            die('%s: duplicate row %s/%s' % (VALUES, r['page'], r['label']))
        ranges[(r['page'], r['label'])] = r
    pages, used = {}, set()
    for r in menu_rows():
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
    for n, need in PAGE_NEEDS.items():
        if n in pages and data[need] == 0:
            del pages[n]
        elif n in pages and data[need] == 1:
            pages[n]['rows'] = led_one(n, pages[n]['rows'])
    out_pages = [('menu', 'Menu', [dict(kind='PAGE', label=pages[n]['title'] or n, page=n, disabled=False)
                                   for n in pages])]
    slot = 0
    for n, p in pages.items():
        prow = []
        for r in p['rows']:
            d = dict(label=r['label'], disabled=r['state'] == 'disabled', picture=r.get('picture', '') == 'yes',
                     state=r['state'])
            if d['picture'] and (r['kind'] != 'item' or r['vkind'] not in ('number', 'enum')):
                die('%s: %s/%s: picture flag on a row without a value' % (MENU, n, r['label']))
            if (n, r['label']) == COMPACT_ITEM:
                d['compact'] = True
            if r['kind'] == 'line':
                d['kind'] = 'LINE'
            elif r['vkind'] == 'number':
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
                ch = r['choices'].split('|')
                if r['value'] not in ch:
                    die('%s: %s/%s: value not among the choices' % (MENU, n, r['label']))
                d.update(kind='ENUM', max=len(ch) - 1, init=ch.index(r['value']), slot=slot, choices=ch)
                slot += 1
            elif r['vkind'] == 'confirm':
                # an action asked twice (spec/keys/README.md "Confirm row"): choice 0 idle, 1 asked
                ch = r['choices'].split('|')
                if len(ch) != 2 or r['value'] != ch[0] or d['picture']:
                    die('%s: %s/%s: confirm row: two choices, value = the first' % (MENU, n, r['label']))
                d.update(kind='CONFIRM', max=1, init=0, slot=slot, choices=ch)
                slot += 1
            elif r['label'] in ('Exit', 'Back') and r['vkind'] == 'none' and not r['value'] and not r['choices']:
                # an item without a value: closes the menu, or goes one page back (spec/keys/README.md "Exit row",
                # "Back row")
                d['kind'] = r['label'].upper()
            elif r['vkind'] == 'page':
                # opens the page of its label (spec/keys/README.md "Page row")
                d.update(kind='PAGE', page=r['label'].lower())
                if d['page'] not in pages or d['page'] == n:
                    die('%s: %s/%s: no other page %r' % (MENU, n, r['label'], d['page']))
            else:
                die('%s: %s/%s: item kind %s' % (MENU, n, r['label'], r['vkind']))
            prow.append(d)
        out_pages.append((n, p['title'] or n, prow))
    away = other_pages(set(pages) | set(CARD_PAGES) | set(PAGE_NEEDS))
    left = sorted(k for k in set(ranges) - used if k[0] not in away)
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


def stream_pages():
    """the pages of the OSD page stream of MENU_INPUTS in id order (tools/osd_design.py INPUTS pages + LIVE_PAGES =
    OSD_PG_PAGE_*)"""
    import osd_design  # noqa: E402 (tools/ is on the path)
    return list(osd_design.INPUTS[MENU_INPUTS][2]) + list(osd_design.LIVE_PAGES)


def menu_card_rows():
    """(card page, label) of the number rows of the card pages (the quick card: Brightness)"""
    return [(r['page'], r['label']) for r in menu_rows() if r['page'] in CARD_PAGES and r['kind'] == 'item'
            and r['vkind'] == 'number']


def fw_pages(pages, cons, on_osd):
    """the firmware menu: the pages of menu_pages() that the OSD page stream draws (spec/keys/README.md "Menu in the
    firmware"). A row is selectable only where the OSD can show it selected: a page with a `selected` row in
    menu.tsv has a select record for every item that is not disabled (tools/gen_osd_page.py select_rows, the same
    rule; BL-185 item 3), another page none. Without a page program for the list of pages (page 0) the menu is the
    first drawable page with a selectable row and the pages its page rows open. Returns (pages, info)."""
    out = []
    for pi, (name, t, prow) in enumerate(pages):
        rows_ = []
        sel = name in on_osd and any(d.get('state') == 'selected' for d in prow)
        for d in prow:
            d = dict(d)
            if pi and d['kind'] != 'LINE' and (not sel or d.get('state') == 'disabled'):
                d['fw_off'] = True  # the OSD cannot show it selected (no select record)
            if 'slot' in d and cons.get((name, d['label'])) == '-':
                d['fw_off'] = True
            rows_.append(d)
        out.append((name, t, rows_))
    info = {'all': out, 'flat': False}
    if 'menu' in on_osd:
        info['note'] = 'the full page tree.'
        return out, info
    live = [p for p in out[1:] if p[0] in on_osd and any(d['kind'] != 'LINE' and not d['disabled'] and
                                                         not d.get('fw_off') for d in p[2])]
    if not live:
        die('%s: no page the OSD draws has a selectable row' % MENU)
    info['flat'] = True
    reach = [live[0]]
    for name, _t, prow in reach:  # grows while it runs: the pages of the pages it opens too
        for d in prow:
            if d['kind'] != 'PAGE' or d.get('fw_off') or d['page'] in names_of(reach):
                continue
            to = [p for p in live if p[0] == d['page']]
            if not to:
                die('%s: %s/%s opens the page %r, which the OSD does not draw' % (MENU, name, d['label'], d['page']))
            reach += to
    what = 'the page %s alone' % reach[0][0] if len(reach) == 1 else 'the page %s and the page%s it opens (%s)' % (
        reach[0][0], 's' if len(reach) > 2 else '', ', '.join(names_of(reach[1:])))
    info['note'] = ('no page program for the list of pages: the menu is %s, rows the OSD cannot show '
                    'selected (no select record) are disabled.' % what)
    return reach, info


def names_of(pages):
    """the names of (name, title, rows) pages"""
    return [p[0] for p in pages]


def menu_cfg_files(board, pages, cons):
    """board/<board>/menu_cfg.[ch]: the firmware menu (svc/svc_menu.c); pages = menu_pages() of the board"""
    # a consumer belongs to this menu only through a row its menu.tsv state leaves enabled: the one-input menu's
    # disabled picture / Input keeps the DP build's input_sel out, so that menu's MENU_USE_* and board_menu_use stay
    # as they were; a consumer without such a row is MENU_USE_ABSENT (svc/svc_menu.c tests it as a constant)
    # (so is a consumer of a page only another input variant has: other_pages)
    away = other_pages({p[0] for p in pages} | set(CARD_PAGES) | set(PAGE_NEEDS))
    off = {(name, d['label']) for name, _t, prow in pages for d in prow if 'slot' in d and d['disabled']}
    off |= {k for k in cons if k[0] in away}
    absent = sorted({c for c in cons.values() if c != '-'})
    cons = {k: '-' if k in off else u for k, u in cons.items()}
    uses = ['none'] + sorted({c for c in cons.values() if c != '-'})
    absent = [c for c in absent if c not in uses]
    title = {r['page'] for r in menu_rows() if r['kind'] == 'title'}
    on_osd = stream_pages()
    pages, why = fw_pages(pages, cons, on_osd)
    seen = set()
    for name, _t, prow in why['all'][1:]:
        for d in prow:
            if 'slot' in d:
                if (name, d['label']) not in cons:
                    die('%s: no row for the item %s/%s' % (CONSUMERS, name, d['label']))
                seen.add((name, d['label']))
    gone = {k for k in set(cons) - seen if k[0] not in away and k[0] not in PAGE_NEEDS}
    if gone:
        die('%s: rows without a value item: %s' % (CONSUMERS, sorted(gone)))
    quick = menu_card_rows()
    if len(quick) != 1:
        die('%s: one number row on the card pages needed (the quick card)' % MENU)
    qpos = [(pi, ri) for pi, (n, _t, prow) in enumerate(pages) for ri, d in enumerate(prow)
            if (pi or why['flat']) and d['label'] == quick[0][1] and d['kind'] == 'NUMBER']
    if len(qpos) != 1:
        die('%s: the quick card row %s needs one number row of that label' % (MENU, quick[0][1]))
    qrow = pages[qpos[0][0]][2][qpos[0][1]]
    if qrow['disabled'] or qrow.get('fw_off'):
        # lib/osd_menu refuses a disabled quick row (E_ARG): the whole firmware menu would stay off
        die('%s: the quick card row %s is disabled in the firmware table (state or consumer)' % (MENU, quick[0][1]))
    guard = 'SILMA_%sBOARD_%s_MENU_CFG_H' % (cname(MENU_INPUTS) + '_' if MENU_INPUTS else '', cname(board))
    head = ['/*', ' * Generated by tools/gen_keys.py from %s, %s and %s: do not edit (make keys).' % (
        menu_src(), VALUES, CONSUMERS), ' * The firmware menu of the board %s (svc/svc_menu.c).' % board,
        ' */']
    head[-1:] = [' *', ' * Only what the OSD page stream can draw (spec/keys/README.md "Menu in the firmware"): ' +
                 why['note'], ' */']
    # the value slots of every page, also of a page the firmware menu leaves out: its values keep their start value
    # and consumer (the setting "Picture edit" keeps the compact card, USER Amendment 15)
    slots = [(name, d) for name, _t, prow in why['all'] for d in prow if 'slot' in d]
    nslot = len(slots)
    comp = [d for _, d in slots if d.get('compact')]
    hdr = LICENCE + head + ['#ifndef ' + guard, '#define ' + guard, '', '#include "lib/osd_menu.h"', '']
    hdr += ['#define BOARD_MENU_PAGE_%s %du' % (cname(n), i) for i, (n, _t, _p) in enumerate(pages)]
    hdr += ['#define BOARD_MENU_PAGES %du' % len(pages), '/* value slots of the number and enum rows */',
            '#define BOARD_MENU_SLOTS %du' % nslot,
            '/* value slot of the setting "Picture edit" (choice 0 = Compact; osd_menu_set_compact()) */',
            '#define BOARD_MENU_COMPACT_SLOT %du' % (comp[0]['slot'] if comp else 255),
            '/* the menu row the quick card shows (spec/keys/README.md "Quick adjust") */',
            '#define BOARD_MENU_QUICK_PAGE %du' % qpos[0][0], '#define BOARD_MENU_QUICK_ROW %du' % qpos[0][1],
            '/* a page with no OSD page program in the stream (board_menu_osd_page) */',
            '#define BOARD_MENU_NO_OSD 0xFFu', '/* consumers of %s (board_menu_use) */' % CONSUMERS]
    hdr += ['#define MENU_USE_%s %du' % (cname(u), i) for i, u in enumerate(uses)]
    hdr += ['#define MENU_USES %du' % len(uses),
            '/* a consumer with no enabled row in this menu: never in board_menu_use */',
            '#define MENU_USE_ABSENT 0xFFu']
    hdr += ['#define MENU_USE_%s MENU_USE_ABSENT' % cname(u) for u in absent]
    hdr += ['/* the choice indexes of the enum rows with a consumer (menu.tsv order) */']
    for name, d in slots:
        u = cons[(name, d['label'])]
        if u != '-' and d['kind'] == 'ENUM':
            hdr += ['#define MENU_VAL_%s_%s %du' % (cname(u), cname(ch), i) for i, ch in enumerate(d['choices'])]
    hdr += ['',
            'extern const struct menu_page CODE board_menu_pages[];',
            '/* per page: OSD page program (OSD_PG_PAGE_* or BOARD_MENU_NO_OSD), OSD row number of its row 0 */',
            'extern const uint8_t CODE board_menu_osd_page[];', 'extern const uint8_t CODE board_menu_osd_row0[];',
            '/* per value slot: start value (number value, enum choice index) and consumer (MENU_USE_*) */',
            'extern const uint8_t CODE board_menu_init[];', 'extern const uint8_t CODE board_menu_use[];', '',
            '#endif /* %s */' % guard, '']
    c = ['// ' + LICENCE[0][3:-3]] + LICENCE[1:] + head + ['#include "board/%s/menu_cfg.h"' % board,
                                                          '#include "ip/osd/osd_tiles.h"', '']
    init, use = [], []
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
            if d['kind'] in ('ENUM', 'CONFIRM'):
                f += ['.max = %du' % d['max'], '.step = 1u']
            if d['kind'] == 'PAGE':
                f.append('.page = BOARD_MENU_PAGE_%s' % cname(d['page']))
            f.append('.disabled = %s' % ('true' if dis else 'false'))
            if d.get('picture'):
                f.append('.pic_item = true')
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
    c += ['const uint8_t CODE board_menu_init[] = {'] + ['\t%du, /* %s */' % v for v in init] + ['};', '']
    c += ['const uint8_t CODE board_menu_use[] = {'] + ['\tMENU_USE_%s, /* %s */' % (cname(u), lb)
                                                        for u, lb in use] + ['};', '']
    return '\n'.join(hdr), '\n'.join(c)


def pages_h(pages):
    out = LICENCE + ['/*', ' * Generated by tools/gen_keys.py from %s and %s: do not edit (make keys).' % (MENU, VALUES),
                     ' * The menu pages as lib/osd_menu rows for the host tests; page 0 lists the pages. Rows = the',
                     ' * item and line rows of a page in file order (title and hint are not rows).', ' */',
                     '#ifndef SILMA_TESTS_HOST_MENU_PAGES_H', '#define SILMA_TESTS_HOST_MENU_PAGES_H', '',
                     '#include "lib/osd_menu.h"', '', 'struct menu_row_info {', '\tconst char *label;',
                     '\t/* value at start (number value, enum choice index) */', '\tuint8_t init;', '};', '']
    for pi, (name, title, prow) in enumerate(pages):
        out.append('#define MENU_PAGE_%s %du' % (cname(name), pi))
    comp = [d for _, _, prow in pages for d in prow if d.get('compact')]
    if len(comp) != 1 or comp[0]['kind'] != 'ENUM' or comp[0]['choices'][:2] != ['Compact', 'Full']:
        die('%s: %s/%s: one enum row Compact|Full needed' % (MENU, COMPACT_ITEM[0], COMPACT_ITEM[1]))
    out += ['/* value slot of the setting "Picture edit" (choice 0 = Compact; osd_menu_set_compact()) */',
            '#define MENU_COMPACT_SLOT %du' % comp[0]['slot'], '']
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
            if d['kind'] in ('ENUM', 'CONFIRM'):
                f += ['.max = %du' % d['max'], '.step = 1u']
            if d['kind'] == 'PAGE':
                f.append('.page = MENU_PAGE_%s' % cname(d['page']))
            f.append('.disabled = %s' % ('true' if d['disabled'] else 'false'))
            if d.get('picture'):
                f.append('.pic_item = true')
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


def squash(t):
    return re.sub(r'\s+', '', t)


def variant_menu_files(board, mdata):
    """the firmware menu of each input variant of the OSD stream (osd_design.INPUTS but None):
    VARIANT_DIR/<name>/board/<board>/menu_cfg.[ch], the board's menu with the variant's overlay rows"""
    global MENU_INPUTS
    import osd_design  # noqa: E402 (tools/ is on the path)
    out = {}
    for name in sorted(n for n in osd_design.INPUTS if n):
        MENU_INPUTS = name
        try:
            mh, mc = menu_cfg_files(board, menu_pages(mdata), consumers())
        finally:
            MENU_INPUTS = None
        out['%s/%s/board/%s/menu_cfg.h' % (VARIANT_DIR, name, board)] = mh
        out['%s/%s/board/%s/menu_cfg.c' % (VARIANT_DIR, name, board)] = mc
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if a committed file is stale')
    a = ap.parse_args()
    sets = keysets()
    h = hints(sets)
    files = {OUT_TIMING: timing_h(), OUT_SETS: sets_h(sets, h), OUT_PAGES: pages_h(menu_pages())}
    for r in rows(BOARDS):
        if r['keyset'] not in sets:
            die('%s: %s: unknown key set %s' % (BOARDS, r['board'], r['keyset']))
        if os.path.isdir(os.path.join(ROOT, 'board', r['board'])):
            ks = sets[r['keyset']]
            hdr, c = board_files(r['board'], ks, r['keyset'], h, ladder(r['board'], ks, r['mirror']),
                                 r['mirror'])
            files['board/%s/keys_cfg.h' % r['board']] = hdr
            files['board/%s/keys_cfg.c' % r['board']] = c
            mdata = {d: board_define(r['board'], d) for d in set(PAGE_NEEDS.values())}
            mh, mc = menu_cfg_files(r['board'], menu_pages(mdata), consumers())
            files['board/%s/menu_cfg.h' % r['board']] = mh
            files['board/%s/menu_cfg.c' % r['board']] = mc
            files.update(variant_menu_files(r['board'], mdata))
    files = cfmt.format_generated(files, 'gen_keys')
    if a.check:
        for out, text in files.items():
            p = os.path.join(ROOT, out)
            if not os.path.exists(p) or squash(open(p).read()) != squash(text):
                die('stale: %s (run: make keys)' % out)
        print('gen_keys: %d files fresh' % len(files))
        return
    for out, text in files.items():
        with open(os.path.join(ROOT, out), 'w') as f:
            f.write(text)
        print('gen_keys: wrote %s' % out)


if __name__ == '__main__':
    main()
