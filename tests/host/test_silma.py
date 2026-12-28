#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of ./silma (tools/silmalib/) and of tools/gates/gate_hwfiles.py.

1. Every screen of silma_screens.txt: the commands run in a small copy of the tree, with a stand-in for make, and what they
   print is compared with the recorded text. After a wanted change of a text: test_silma.py --write, then read the diff.
2. Every refusal of the pair check comes up for a pair that has just that fault, and a pair without one is asked about.
3. Every value of the two real pairs: with another number or word in its place the gate has to fail, or, for a line that the
   images are made from, the numbers for the generators have to be others (tools/silmalib/values.py). The lines that
   NOT_COMPARED names stand in no table and in no image.
"""
import contextlib
import functools
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.join(ROOT, 'tools', 'gates')]
import board_spec  # noqa: E402
import gate_hwfiles as G  # noqa: E402
import gen_board  # noqa: E402
import target  # noqa: E402
from silmalib import conf as C  # noqa: E402
from silmalib import fit as F  # noqa: E402
from silmalib import values as V  # noqa: E402

SCREENS = os.path.join(HERE, 'silma_screens.txt')
EXAMPLES = os.path.join(HERE, 'hw_examples')
BOARD, PANEL = 'hw/boards/example_board.conf', 'hw/panels/example_fhd_133.conf'
PANELS = target.PANELS
PANEL_LABEL = C.read(os.path.join(ROOT, 'hw', 'panels', 'lp097qx1.conf'), 'panel').get('panel', 'label')     # what its sticker says
fails = 0


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail).strip()[-1500:]))
    fails += 0 if ok else 1


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)


def read(path):
    with open(path, encoding='utf-8') as f:
        return f.read()


def put(text, **lines):
    """the text with other values: h_total='1610' sets the line 'h total' (its first place in the file)"""
    for key, value in lines.items():
        text, n = re.subn(r'(?m)^(%s\s*= ?).*$' % key.replace('_', '[ _-]'), lambda m, v=value: m.group(1) + v, text, count=1)
        assert n, key
    return text


FHD = read(os.path.join(EXAMPLES, 'panels', 'example_fhd_133.conf'))
OWN = read(os.path.join(EXAMPLES, 'boards', 'example_board.conf'))
V5 = put(FHD, name='EXAMPLE-5V-116 (made up)', supply='5 V')
LVDS = put(FHD, name='EXAMPLE-LVDS-101 (made up)', kind='lvds', connector='lvds 40 contacts', lane_speeds='not known',
           use_lane_speed='not known')
UHD = put(FHD, name='EXAMPLE-UHD-156 (made up)', connector='edp 40 contacts', lanes='4', lane_speeds='2.7 Gb/s, 5.4 Gb/s',
          use_lane_speed='5.4 Gb/s', size='15.6 in', active_area='344.16 x 193.59 mm', resolution='3840 x 2160', h_total='4000',
          v_total='2222', pixel_clock='533.28 MHz').replace('130 .. 150 MHz', '520 .. 540 MHz')


# ---- 1. the screens --------------------------------------------------------------------------------------------

def make_tree(d):
    for rel in ('silma', 'tools/target.py', 'spec/panel/panels.tsv'):
        os.makedirs(os.path.dirname(os.path.join(d, rel)), exist_ok=True)
        shutil.copy(os.path.join(ROOT, rel), os.path.join(d, rel))
    for rel in ('tools/silmalib', 'hw'):
        shutil.copytree(os.path.join(ROOT, rel), os.path.join(d, rel), ignore=shutil.ignore_patterns('__pycache__'))
    for b in ('pcb800869', 'rtd2556t_97'):
        write(os.path.join(d, 'board', b, 'board.mk'), read(os.path.join(ROOT, 'board', b, 'board.mk')))
    # the stand-in for make: says what it was asked for, makes the image file; fails when a file "broken" is there, makes nothing
    # when a file "empty" is there, and names another panel in its manifest when a file "other" is there
    write(os.path.join(d, 'bin', 'make'), '#!/bin/sh\necho "make $*${MAKEFLAGS:+ MAKEFLAGS}${SILMA_BOARD:+ SILMA_BOARD}"\n'
          '[ ! -e broken ] || { echo "a gate failed"; exit 2; }\n'
          'b=${1#BOARD=}; p=${2#PANEL=}; v=$b${3:+-dp}\ngrep -q "^$b + $p " hw/tested.conf || v=$v-$p\n'
          '[ -e empty ] || { mkdir -p build/$v/out; : > build/$v/out/silma-$v-1mb.bin; }\n[ ! -e other ] || p=other_panel\n'
          'mkdir -p build/$v/out; echo "{\\"flash\\": {\\"board\\": \\"$b\\"}, \\"panel\\": \\"$p\\"}" > build/$v/out/manifest.json\n')
    os.chmod(os.path.join(d, 'bin', 'make'), 0o755)


def screens():
    """what every command prints, one after the other in one small tree"""
    out = []
    with tempfile.TemporaryDirectory() as d:
        make_tree(d)
        env = dict(os.environ, PATH=os.path.join(d, 'bin') + ':' + os.environ['PATH'], PYTHONDONTWRITEBYTECODE='1',
                   PYTHONIOENCODING='utf-8', MAKEFLAGS='-j9', SILMA_BOARD='rtd2556t_97', SILMA_PANEL='097l1jy12a')

        def run(name, *args, answers='', show=None):
            r = subprocess.run([sys.executable, os.path.join(d, 'silma')] + list(args), cwd=d, env=env, input=answers, text=True,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            text = '=== %s\n$ ./silma %s\n%s[exit %d]\n' % (name, ' '.join(args), r.stdout, r.returncode)
            for rel in [show] if show else []:
                text += '--- %s\n%s' % (rel, read(os.path.join(d, rel)))
            out.append(text)

        def conf(text):
            write(os.path.join(d, 'silma.conf'), text)

        run('help', 'help')
        run('no command of that name', 'biuld')
        run('list', 'list')
        run('no silma.conf yet', 'check')
        run('setup, every question asked for help', 'setup', answers='?\n1\n?\n1\n\n\n', show='silma.conf')
        run('setup, a board that has no image and one that is not there', 'setup', answers='2\nrtd2556t_97\n0\n')
        run('setup, a panel that is not there', 'setup', answers='PCB800869\n097L1JY12A\n0\n')
        run('setup, the answers end', 'setup', answers='1\n')
        run('show', 'show')
        run('show a panel', 'show', 'panel', PANEL_LABEL + ' (SP)(A1)')
        run('check', 'check')
        run('check a pair, the names in the other order', 'check', '097l1jy12a', 'pcb800869')
        run('check a board that has no image', 'check', 'rtd2556t_97', '097l1jy12a')
        run('check one name', 'check', 'pcb800869')
        run('check a file', 'check', 'hw/boards/rtd2556t_97.conf')
        run('build', 'build', show='build/silma-build.log')
        run('setup with the rare choices', 'setup', '--all', answers='\n\n90\nyes\ny\nn\n', show='silma.conf')
        run('build with other choices', 'build', show='build/silma-build.log')
        write(os.path.join(d, 'broken'), '')
        run('build that stops', 'build')
        os.rename(os.path.join(d, 'broken'), os.path.join(d, 'empty'))
        shutil.rmtree(os.path.join(d, 'build'))
        run('build that leaves no image', 'build')
        run('a misspelt option', 'setup', '--al')
        conf('board = pcb800896\npanel = lp097qx1\n')
        run('a wrong name', 'check')
        conf('board = PCB800869\npanel = lp097qx1\nrotaton = 90\nusb-c = maybe\n')
        run('wrong lines', 'build')
        conf('Board = PCB800869\nPanel = "%s"\nRotation = 90\nUSB-C = NO\n' % PANEL_LABEL)
        run('capitals and quotes', 'show')
        conf('bord = pcb800869\npanel = lp097qx1\n')
        run('a misspelt board line', 'check')
        conf('board = pcb800869\npanel = 097l1jy12a\nuntested = yes\n')
        run('a pair that misses facts', 'build')
        # somebody writes files for a new panel and a new board
        write(os.path.join(d, PANEL), put(FHD, connector='I-PEX 30 pin', supply='33 V').replace('h sync ', 'h synk '))
        run('a file with mistakes', 'check', PANEL)
        run('the lists leave it out', 'list')
        conf('board = pcb800869\npanel = example_fhd_133\n')
        run('silma.conf names it', 'build')
        write(os.path.join(d, PANEL), FHD)
        run('a sound file', 'check', PANEL)
        write(os.path.join(d, BOARD), OWN)
        run('a board the firmware does not have', 'check', 'example_board', 'example_fhd_133')
        write(os.path.join(d, 'board/example_board/board.mk'), 'CHIP := rl6492\n')
        run('a panel the firmware does not have', 'check', 'example_board', 'example_fhd_133')
        write(os.path.join(d, PANELS), read(os.path.join(ROOT, PANELS)) + 'example_fhd_133\t14\ta test\n')
        run('setup, a pair nobody has run, not tried', 'setup', answers='example_board\n1\nno\n')
        run('setup, a pair nobody has run', 'setup', answers='example_board\n1\ntry\n\n', show='silma.conf')
        os.remove(os.path.join(d, 'empty'))
        run('build it', 'build')
        write(os.path.join(d, 'other'), '')
        run('the image says it is for another panel', 'build')
        os.remove(os.path.join(d, 'other'))
        write(os.path.join(d, BOARD), put(OWN, chip='RTD2556VD'.lower()))
        run('the chip in small letters', 'show')
        write(os.path.join(d, BOARD), OWN)
        conf('board = example_board\npanel = example_fhd_133\nusb-c = yes\n')
        run('an input the board does not have', 'check')
        conf('board = example_board\npanel = example_fhd_133\n')
        run('build it without the line', 'build')
        write(os.path.join(d, 'hw/panels/example_5v_116.conf'), V5)
        run('another voltage', 'check', 'example_board', 'example_5v_116')
    return out


# ---- 2. the refusals -------------------------------------------------------------------------------------------

def refusals():
    """{id of a refusal: (board text, panel text, lines of silma.conf, made)}: each a sound pair with one fault"""
    q = {'KIND': (OWN, LVDS), 'SUPPLY-DIFF': (OWN, V5), 'SUPPLY-UNKNOWN': (OWN, put(FHD, supply='not known')),
         'LANES': (put(OWN, lanes='1', lane_order='0'), FHD),
         'SPEED': (OWN, put(FHD, lanes='1')), 'SPEED-COMMON': (OWN, put(FHD, lane_speeds='5.4 Gb/s', use_lane_speed='5.4 Gb/s')),
         'CLOCK': (OWN, UHD), 'BACKLIGHT-DRIVER': (put(OWN, backlight='none'), FHD.replace('own driver', 'led strings')),
         'BACKLIGHT-SUPPLY': (OWN.replace('supply 12 V', 'supply 24 V'), FHD), 'BACKLIGHT-NONE': (put(OWN, backlight='none'), FHD),
         'BACKLIGHT-UNKNOWN': (OWN, FHD.replace('own driver', 'not known')),
         'CONNECTOR-DIFF': (put(OWN, connector='edp 40 contacts'), FHD), 'CONNECTOR-UNKNOWN': (OWN, put(FHD, connector='not known')),
         'BOARD-STATUS': (put(OWN, status='new').replace('hdmi = works', 'hdmi = new'), FHD),
         'INPUT': (OWN, FHD, 'usb-c = yes\n'), 'NOT-MADE': (OWN, FHD, '', ('lp097qx1',)), 'NO-FIRMWARE': (OWN, FHD, '', ()),
         'UNTESTED': (OWN, FHD)}
    return {k: v + ('', None)[len(v) - 2:] for k, v in q.items()}


def judge(d, board, panel, user, made):
    write(os.path.join(d, BOARD), board)
    write(os.path.join(d, PANEL), panel)
    write(os.path.join(d, 'silma.conf'), user)
    hw = F.Hw(os.path.join(d, 'hw'))
    if hw.bad:
        return ['BAD FILE: %s' % e for e in hw.bad], ''
    b, p = hw.boards['example_board'], hw.panels['example_fhd_133']
    items = F.check_pair(hw, b, p, C.read(os.path.join(d, 'silma.conf'), 'user'), made)
    return [i.id for i in items if i.level in ('stop', 'untested')], F.result(items)


def test_refusals():
    with tempfile.TemporaryDirectory() as d:
        shutil.copytree(os.path.join(ROOT, 'hw'), os.path.join(d, 'hw'))
        pairs = refusals()
        for cid, args in pairs.items():
            ids, res = judge(d, *args)
            want = 'untested' if cid == 'UNTESTED' else 'stop'
            # too many pixels for the chip are too many for the lanes, and too few lanes carry too little: a second reason there
            check('refusal %s' % cid, res == want and (cid in ids if cid in ('CLOCK', 'LANES') else ids == [cid]), (ids, res))
        # a board that claims to work has to say where its keys are, so this one takes a board object by hand
        hw = F.Hw(os.path.join(d, 'hw'))
        b = hw.boards['example_board']
        b.sections['protected flash']['keys of the board'] = C.Value('not known', '', 1)
        ids = [i.id for i in F.check_pair(hw, b, hw.panels['example_fhd_133']) if i.level == 'stop']
        check('refusal BOARD-KEYS', ids == ['BOARD-KEYS'], ids)
        check('every refusal has its pair here', set(pairs) | {'BOARD-KEYS'} == set(F.CHECKS), set(F.CHECKS) ^ set(pairs))
        ids, res = judge(d, OWN, FHD, 'untested = yes\n', None)
        check('a pair nobody has run is built when the user says so', (ids, res) == ([], 'ok'), (ids, res))


# ---- 3. the gate -----------------------------------------------------------------------------------------------

# lines of the real files that no table of the firmware holds
NOT_COMPARED = {
    'boards': ('board name', 'board printed', 'board status', 'inputs hdmi', 'inputs usb-c', 'panel port kind', 'panel port connector',
               'panel port lanes', 'panel port lane speed', 'panel port lane polarity', 'panel port supply', 'panel port backlight',
               r'adapter .*', r'option \S+ (question|choices|no|yes|mirrored|normal)', 'option backlight-switch default'),
    'panels': ('panel name', 'panel label', 'panel status', 'panel size', r'connection (kind|connector|lane speeds|supply)', 'backlight .*',
               'reports ids')}
UPPER_ONLY = ('seen working h total', 'limits preferred h total', 'limits experimental h total')     # one lower end for all: [limits]
# (the word "reversed" of the dimming line is held by no table either)
WORDS = {'yes': 'no', 'no': 'yes', 'off': 'on', 'dac': 'none', 'none': 'dac', 'mirrored': 'normal', 'rocker3': 'rocker5', 'buttons5': 'rocker3',
         'push-pull': 'open drain', 'open drain': 'push-pull', 'high': 'low', 'low': 'high', 'input': 'analog', 'analog': 'input',
         'RTD2556VD': 'RTD2556T', 'RTD2556T': 'RTD2556VD', 'released': 'low', 'red': 'green', 'green': 'red', '0 1 2 3': '1 0 2 3', '1 0 3 2': '0 1 3 2',
         '5E 60 14': '5E 60 15', '800 mV': '600 mV', '400 mV': '600 mV', '0 dB': '3.5 dB', '2.7 Gb/s': '1.62 Gb/s', '0x': '0x1'}


def variants(raw, upper_only):
    """other values for a line: each word and each number of it changed by itself"""
    free = [m.span() for m in re.finditer(r'^\d+', raw)] if upper_only else []
    for old, new in WORDS.items():
        for m in re.finditer(r'(?<![\w-])%s%s' % (re.escape(old), '' if old == '0x' else r'(?![\w-])'), raw):
            yield raw[:m.start()] + new + raw[m.end():]
    if not re.search(r'Gb/s|mV|dB|\bid\b|^\d( \d)+$', raw):
        for m in re.finditer(r'(?<![\w.])\d+(\.\d+)?|(?<=P\d\.)\d', raw):
            if any(a <= m.start() < b for a, b in free):
                continue
            yield raw[:m.start()] + ('%g' % (float(m.group()) + 1) if '.' in m.group() else str(int(m.group()) + 1)) + raw[m.end():]


def numbers(path, kind):
    """what the generators take from a file; None when they refuse it"""
    c = C.read(path, kind)
    if C.problems(c):
        return None
    try:
        got = [V.board(c)] if kind == 'board' else [V.panel(c), V.limits(c)]
        out = [(k, n.value) for x in got for k, n in x.items()]
        if kind == 'board':             # the pins, the LEDs and the HDMI wiring
            root, name = os.path.dirname(os.path.dirname(os.path.dirname(path))), os.path.basename(path)[:-len('.conf')]
            chip = target.chip_of(root, name)
            pins, setup = gen_board.load(root, name), gen_board.setup_of(root, chip)
            out += [gen_board.render(pins, setup, name, gen_board.chip_values(root, chip)), gen_board.render_wiring(pins, gen_board._wiring(root, name), name),
                    gen_board.render_asm(pins, setup, name), gen_board.render_bl(pins, name)]
        return out
    except (C.ConfError, gen_board.SpecError):
        return None


def gate(root):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = G.main(root)
    return rc, out.getvalue()


def test_gate():
    rc, out = gate(ROOT)
    check('the files of hw/ equal the tables', rc == 0, out)
    with tempfile.TemporaryDirectory() as d:
        for x in ('spec', 'board', 'chip', 'ip', 'tools'):
            os.symlink(os.path.join(ROOT, x), os.path.join(d, x))
        shutil.copytree(os.path.join(ROOT, 'hw'), os.path.join(d, 'hw'))
        # the tables stay the same here, only hw/ changes: read them once
        G.read = functools.lru_cache(None)(G.read)
        gen_board.chip_values = functools.lru_cache(None)(gen_board.chip_values)
        gen_board.chip_pins = functools.lru_cache(None)(gen_board.chip_pins)
        board_spec.flash_map = functools.lru_cache(None)(board_spec.flash_map)
        tried = 0
        missed, unused = [], []
        for kind, name in (('boards', 'pcb800869'), ('boards', 'rtd2556t_97'), ('panels', 'lp097qx1'), ('panels', '097l1jy12a')):
            path = os.path.join(d, 'hw', kind, name + '.conf')
            text = read(path)
            lines = text.split('\n')
            c, before = C.read(path, kind[:-1]), numbers(path, kind[:-1])
            for sec, keys in c.sections.items():
                for key, v in keys.items():
                    if any(re.fullmatch(x, sec + ' ' + key) for x in NOT_COMPARED[kind]):
                        continue
                    n = 0
                    for raw in variants(v.raw, sec + ' ' + key in UPPER_ONLY):
                        n += 1
                        other = list(lines)
                        other[v.line - 1] = '%s = %s' % (key, raw)
                        write(path, '\n'.join(other))
                        if numbers(path, kind[:-1]) == before and gate(d)[0] == 0:
                            missed.append('%s: [%s] %s = %s in place of %s' % (name, sec, key, raw, v.raw))
                    tried += n
                    if n == 0:
                        unused.append('%s: [%s] %s = %s' % (name, sec, key, v.raw))
            write(path, text)
        check('the gate or the generators see every one of %d changed values' % tried, tried > 150 and not missed, '\n      '.join(missed))
        check('every compared line was changed', not unused, '\n      '.join(unused))

        def broken(name, rel, change, code):
            old = read(os.path.join(d, rel))
            new = change(old)
            assert new != old, name
            write(os.path.join(d, rel), new)
            rc, out = gate(d)
            check('gate: ' + name, (rc == 1 and code in out) if code else rc == 0, out)
            write(os.path.join(d, rel), old)

        one, two = 'hw/boards/pcb800869.conf', 'hw/boards/rtd2556t_97.conf'
        broken('a board dimmed by a PWM loses the line of it', two, lambda t: re.sub(r'(?m)^backlight dimming .*\n', '', t), 'HW-BOARD')
        broken('a protected place is missing', one, lambda t: re.sub(r'(?m)^settings 2 .*\n', '', t), 'HW-FLASH')
        broken('no keys to keep, but the table names a place', one, lambda t: put(t, keys_of_the_board='none'), 'HW-FLASH')
        broken('the option of the buttons is gone', one, lambda t: re.sub(r'(?s)\[option button-direction.*?(?=\[pins)', '', t), 'HW-BOARD')
        broken('a mistake in a file', two, lambda t: put(t, crystal='14.318 kHz'), 'HW-FILE')
        broken('a pair names no file', 'hw/tested.conf', lambda t: t.replace('+ lp097qx1', '+ lp097qx2'), 'HW-PAIR')
        broken('a line of a panel file without a word about its source', 'hw/panels/097l1jy12a.conf',
               lambda t: t.replace('[reports]', '[limits experimental]\nrefresh = from 20 Hz\n\n[reports]'), 'HW-SOURCE')
        broken('a source for a line that is gone', 'hw/panels/lp097qx1.conf', lambda t: re.sub(r'(?m)^line rate .*\n', '', t), 'HW-SOURCE')
        write(os.path.join(d, PANEL), FHD)
        broken('a pair names a panel no image can be made for', 'hw/tested.conf',
               lambda t: t.rstrip('\n') + '\npcb800869 + example_fhd_133 = works\n', 'no menu and no list')
        os.remove(os.path.join(d, PANEL))
        os.rename(os.path.join(d, 'hw/panels/lp097qx1.conf'), os.path.join(d, 'kept'))
        rc, out = gate(d)
        check('gate: a panel of the firmware has no file', rc == 1 and 'has no file hw/panels/lp097qx1.conf' in out, out)
        os.rename(os.path.join(d, 'kept'), os.path.join(d, 'hw/panels/lp097qx1.conf'))
        broken('a board has no pair', 'hw/tested.conf', lambda t: re.sub(r'(?m)^rtd2556t_97 .*\n', '', t), 'HW-PAIR')
        write(os.path.join(d, PANEL), 'just started\n')
        rc, out = gate(d)
        check('gate: somebody\'s unfinished file is only told', rc == 0 and 'left out   ' + PANEL in out, out)
        os.remove(os.path.join(d, PANEL))
        os.remove(os.path.join(d, two))
        rc, out = gate(d)
        check('gate: a board of the firmware has no file', rc == 1 and 'has no file ' + two in out, out)


def main():
    now = screens()
    if sys.argv[1:] == ['--write']:
        write(SCREENS, ''.join(now))
        print('written: %s, %d screens' % (os.path.relpath(SCREENS, ROOT), len(now)))
        return 0
    old = re.split(r'(?m)^(?==== )', read(SCREENS))[1:]
    check('the screens recorded are the screens tried', [t.split('\n')[0] for t in old] == [t.split('\n')[0] for t in now])
    for a, b in zip(old, now):
        same = [x for x in b.split('\n') if x not in a.split('\n')]
        check('screen: ' + b.split('\n')[0][4:], a == b, 'new lines:\n' + '\n'.join(same))
    wide = [ln for t in now for ln in t.split('\n') if len(ln) > 100 and not ln.startswith('===')]
    check('no line is wider than 100 characters', not wide, wide)
    check('no command broke off with an error of the program', not any('Traceback' in t for t in now))
    test_refusals()
    test_gate()
    print('test_silma: %s' % ('FAIL (%d)' % fails if fails else 'PASS'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
