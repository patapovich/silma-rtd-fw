#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of ./silma (tools/silmalib/) and of tools/gates/gate_hwfiles.py.

1. Every screen of silma_screens.txt: the commands run in a small copy of the tree, with a stand-in for make, and what they
   print is compared with the recorded text. The device on the cable is the made-up one of fake_isp.py. After a wanted change of a text: test_silma.py --write, then read the diff.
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
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.join(ROOT, 'tools', 'gates'), HERE]
import board_spec  # noqa: E402
import gate_hwfiles as G  # noqa: E402
import gen_audio_cfg  # noqa: E402
import gen_board  # noqa: E402
import gen_flash  # noqa: E402
import gen_ir  # noqa: E402
import gen_keys  # noqa: E402
import target  # noqa: E402
import test_silma_compiler as TC  # noqa: E402
from silmalib import conf as C  # noqa: E402
from silmalib import device as D  # noqa: E402
from silmalib import fit as F  # noqa: E402
from silmalib import front  # noqa: E402
from silmalib import values as V  # noqa: E402

SCREENS = os.path.join(HERE, 'silma_screens.txt')
EXAMPLES = os.path.join(HERE, 'hw_examples')
BOARD, PANEL = 'hw/boards/example_board.conf', 'hw/panels/example_fhd_133.conf'
PANEL_LABEL = C.read(os.path.join(ROOT, 'hw', 'panels', 'lp097qx1.conf'), 'panel').get('panel', 'label')     # what its sticker says
OWN_ID = V.known_ids(C.read(os.path.join(ROOT, 'hw', 'panels', 'lp097qx1.conf'), 'panel'))[0]                  # and what it answers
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
JUMPER = put(OWN, supply='by jumper: 3.3 V, 5 V')
LVDS = put(FHD, name='EXAMPLE-LVDS-101 (made up)', kind='lvds', connector='lvds 40 contacts', lane_speeds='not known',
           use_lane_speed='not known')
UHD = put(FHD, name='EXAMPLE-UHD-156 (made up)', connector='edp 40 contacts', lanes='4', lane_speeds='2.7 Gb/s, 5.4 Gb/s',
          use_lane_speed='5.4 Gb/s', size='15.6 in', active_area='344.16 x 193.59 mm', resolution='3840 x 2160', h_total='4000',
          v_total='2222', pixel_clock='533.28 MHz').replace('130 .. 150 MHz', '520 .. 540 MHz')


# ---- 1. the screens --------------------------------------------------------------------------------------------

def make_tree(d):
    for rel in ("silma", "tools/target.py", "spec/panel/panels.tsv", "spec/keys/keysets.tsv"):
        os.makedirs(os.path.dirname(os.path.join(d, rel)), exist_ok=True)
        shutil.copy(os.path.join(ROOT, rel), os.path.join(d, rel))
    for rel in ('tools/silmalib', 'hw'):
        shutil.copytree(os.path.join(ROOT, rel), os.path.join(d, rel), ignore=shutil.ignore_patterns('__pycache__'))
    # the stand-in for make: says what it was asked for, makes the image file; fails when a file "broken" is there, makes nothing
    # when a file "empty" is there, and names another panel in its manifest when a file "other" is there
    write(os.path.join(d, 'bin', 'make'), '#!/bin/sh\necho "make $*${MAKEFLAGS:+ MAKEFLAGS}${SILMA_BOARD:+ SILMA_BOARD}"\n'
          'echo "SDCC_BIN=~${SDCC_BIN#"$HOME"} SILMA_STYLE_GATE=$SILMA_STYLE_GATE"\n'
          '[ ! -e broken ] || { echo "a gate failed"; exit 2; }\n'
          'b=${1#BOARD=}; p=${2#PANEL=}; v=$b\n! grep -q "^usb-c *=" "hw/boards/$b.conf" || v=$v-dp\ncase "$*" in *BACKLIGHT=hw-pwm*) v=$v-hw-pwm;; esac\n'
          'grep -q "^$b + $p " hw/tested.conf || v=$v-$p\ncase "$*" in *ACCEPT_ID=*) v=$v-id-${*##*ACCEPT_ID=};; esac\n'
          '[ -e empty ] || { mkdir -p build/$v/out; : > build/$v/out/silma-$v-1mb.bin; }\n[ ! -e other ] || p=other_panel\n'
          'mkdir -p build/$v/out; echo "{\\"flash\\": {\\"board\\": \\"$b\\"}, \\"panel\\": \\"$p\\"}" > build/$v/out/manifest.json\n')
    os.chmod(os.path.join(d, 'bin', 'make'), 0o755)
    # the stand-in for the generators: refuses a pair when a file "refuse" is there (tests/host/test_panel_sizes.py runs the real ones)
    write(os.path.join(d, 'tools', 'gen_pair.py'), 'import os, sys\n'
          'sys.exit("gen_pair: gen_edid: the limits of the panel leave no picture" if os.path.exists("refuse") else 0)\n')
    # a made-up compiler, its archive put into Silma's folder by hand: the first build unpacks it, no build asks the network
    blob, lock = TC.fake_archive()
    write(os.path.join(d, 'toolchain.lock'), lock)
    write(os.path.join(d, 'home', '.cache', 'silma-compiler', TC.NAME), '')
    with open(os.path.join(d, 'home', '.cache', 'silma-compiler', TC.NAME), 'wb') as f:
        f.write(blob)


def screens():
    """what every command prints, one after the other in one small tree"""
    out = []
    with tempfile.TemporaryDirectory() as d:
        make_tree(d)
        env = dict(os.environ, PATH=os.path.join(d, 'bin') + ':' + os.environ['PATH'], PYTHONDONTWRITEBYTECODE='1',
                   PYTHONIOENCODING='utf-8', HOME=os.path.join(d, 'home'), MAKEFLAGS='-j9', SILMA_BOARD='rtd2556t_97', SILMA_PANEL='097l1jy12a')

        env.pop('SDCC_BIN', None)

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
        run('setup, every question asked for help', 'setup', answers='?\n1\n?\n1\n\n', show='silma.conf')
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
        run('setup with the rare choices', 'setup', '--all', answers='\n\n90\ny\ny\nn\n', show='silma.conf')
        run('check them', 'check')
        run('build with other choices', 'build', show='build/silma-build.log')
        write(os.path.join(d, 'broken'), '')
        run('build that stops', 'build')
        os.rename(os.path.join(d, 'broken'), os.path.join(d, 'empty'))
        shutil.rmtree(os.path.join(d, 'build'))
        run('build that leaves no image', 'build')
        run('a misspelt option', 'setup', '--al')
        run('update without a package', 'update')
        run('update, a package that is not there', 'update', 'new.slmp')
        write(os.path.join(d, 'new.slmp'), '')
        run('update, an old package that is not there', 'update', 'new.slmp', '--previous', 'old.slmp')
        run('update, no old package named', 'update', 'new.slmp', '--previous')
        os.remove(os.path.join(d, 'new.slmp'))
        conf('board = pcb800896\npanel = lp097qx1\n')
        run('a wrong name', 'check')
        conf('board = PCB800869\npanel = lp097qx1\nrotaton = 90\nusb-c = maybe\n')
        run('wrong lines', 'build')
        conf('Board = PCB800869\nPanel = "%s"\nRotation = 90\nUSB-C = NO\n' % PANEL_LABEL)
        run('capitals and quotes', 'show')
        run('an old line that asks for no USB-C input', 'check')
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
        with open(os.path.join(d, 'hw/tested.conf'), 'a', encoding='utf-8') as f:       # the firmware has the board from here on
            f.write('example_board + a_panel_of_the_maker = works\n')
        write(os.path.join(d, 'refuse'), '')
        run('a panel no image can be made for', 'check', 'example_board', 'example_fhd_133')
        os.remove(os.path.join(d, 'refuse'))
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
        # the panel says it is a version that its file does not have
        own = 'board = pcb800869\npanel = lp097qx1\naccept panel id = %s\n'
        conf(own % 'xmp 0133')
        run('accept another panel id', 'check')
        run('show it', 'show')
        run('build it with the id', 'build', show='build/silma-build.log')
        run('setup keeps the id of the same panel', 'setup', answers='\n\n\n', show='silma.conf')
        conf(own % 'XMP0133')
        run('an id that is none', 'check')
        conf(own % OWN_ID)
        run('an id the file has', 'check')
        run('and it builds the usual image', 'build')
        conf('board = example_board\npanel = example_fhd_133\nuntested = yes\naccept panel id = XMP 0134\n')
        write(os.path.join(d, PANEL), put(FHD, ids='not read yet'))
        run('a panel file without an id', 'check')
        write(os.path.join(d, PANEL), FHD)
        run('setup with another panel drops the id', 'setup', answers='pcb800869\nlp097qx1\n\n', show='silma.conf')
        conf('board = example_board\npanel = example_fhd_133\n')
        write(os.path.join(d, 'hw/panels/example_5v_116.conf'), V5)
        run('another voltage', 'check', 'example_board', 'example_5v_116')
        write(os.path.join(d, BOARD), JUMPER)
        run('a board with a jumper', 'check')
        run('setup, the jumper was not measured', 'setup', answers='\n0\n')
        run('setup, the jumper was measured', 'setup', answers='\n3.4 A\n3,34\nexample_fhd_133\ntry\n\n', show='silma.conf')
        run('check after it', 'check')
        run('setup again keeps the answer', 'setup', answers='\n\n\ntry\n\n', show='silma.conf')
        run('show the measured voltage', 'show')
        conf('board = example_board\npanel = example_fhd_133\npanel supply = 5V\n')
        run('the jumper sits at another voltage', 'check')
        write(os.path.join(d, PANEL), put(FHD, status='new', wait_for_panel_ready='not known'))
        run('a panel file with an open line', 'check', PANEL)
        write(os.path.join(d, PANEL), put(FHD, status='new', stream_timing_ignored='not known', v_total_in_a_window='not known'))
        run('a panel file with lines no data sheet names', 'check', PANEL)
        write(os.path.join(d, BOARD), OWN)
        conf('board = example_board\npanel = example_fhd_133\n')
        run('and a board that goes with it', 'check')
        write(os.path.join(d, PANEL), FHD)
        run('share what Silma has', 'share', 'pcb800869', 'lp097qx1')
        run('share one name', 'share', 'pcb800869')
        new = put(OWN, status='new').replace('hdmi = works', 'hdmi = new')
        write(os.path.join(d, BOARD), new)
        run('share a new board and a new panel', 'share')
        r = read(os.path.join(d, 'silma-share-example_board-example_fhd_133.txt'))
        day, body = re.fullmatch(r'Silma hardware, shared by a user\. Made by \./silma share on (\d{4}-\d\d-\d\d)\.\n(.*)', r, re.S).groups()
        want = 'pair: example_board + example_fhd_133\n\n===== %s =====\n%s===== %s =====\n%s===== end =====\n' % (BOARD, new, PANEL, FHD)
        check('a shared file holds the two files as they are', body == want, day + body)
        run('share a new panel for a known board', 'share', 'pcb800869', 'example_fhd_133')
        r = read(os.path.join(d, 'silma-share-pcb800869-example_fhd_133.txt'))
        check('a file Silma has is only named', r.count('.conf =====') == 1 and '\npair: pcb800869 + example_fhd_133\n' in r, r)
        write(os.path.join(d, PANEL), put(FHD, label='N\u00e4ytt\u00f6 133'))
        run('share a letter that does not fit', 'share')
        write(os.path.join(d, PANEL), FHD + '# %s\n' % ('long ' * 40))
        run('share a line that is too long', 'share')
    return out


def device_screens():
    """the commands with a device, in this process: the made-up device keeps its flash from one to the next, and its time is its own"""
    import test_device_cmds as T
    out = []
    with tempfile.TemporaryDirectory() as top:
        d = os.path.join(top, 'silma')          # a name of one length, so that no line breaks at another place
        os.makedirs(d)
        for rel in ('spec', 'tools'):
            os.symlink(os.path.join(ROOT, rel), os.path.join(d, rel))
        shutil.copytree(os.path.join(ROOT, 'hw'), os.path.join(d, 'hw'))
        write(os.path.join(d, 'bin', 'make'), '#!/bin/sh\necho "make $*"\n[ ! -e broken ]\n')
        os.chmod(os.path.join(d, 'bin', 'make'), 0o755)
        dev, was = [None], (front.ROOT, front.compiler.ready, D.Cable, os.environ['PATH'], os.getcwd(), sys.stdin, sys.stdout)
        save = T.K.save

        def cable(bus):
            if dev[0] is None:
                return was[2](bus, os.path.join(d, 'no-outputs'))
            return dev[0]

        def run(name, *args, answers=''):
            r, w = os.pipe()
            os.write(w, answers.encode())
            os.close(w)
            sys.stdin, sys.stdout = os.fdopen(r, encoding='utf-8'), io.TextIOWrapper(io.BytesIO(), encoding='utf-8')
            try:
                code = front.main(['silma'] + list(args)) if isinstance(args[0], str) else args[0]()
            except SystemExit as e:
                code = e.code
            finally:
                sys.stdout.flush()
                text = sys.stdout.buffer.getvalue().decode()
                sys.stdin.close()
                sys.stdin, sys.stdout = was[5:]
            text = '$ ./silma %s\n' % ' '.join(args) + text if isinstance(args[0], str) else text
            text = re.sub(r'\d{4}-\d\d-\d\d-\d{4}', 'YYYY-MM-DD-HHMM', text)
            text = re.sub(r'\d{4}-\d\d-\d\d \d\d:\d\d', 'YYYY-MM-DD HH:MM', text)
            out.append('=== %s\n%s[exit %d]\n' % (name, text, code))
            return code

        try:
            front.ROOT, front.compiler.ready, D.Cable = d, lambda root, say: '/bin', cable
            # every copy is of one minute: the second in a folder is always named -2, also when the clock moves on between the two
            T.K.save = functools.partial(save, now=time.localtime())
            os.environ['PATH'] = os.path.join(d, 'bin') + ':' + was[3]
            os.chdir(d)
            run('no device', 'detect')
            dev[0] = T.factory()
            run('detect', 'detect')
            run('status without a Silma', 'status')
            run('restore without a copy', 'restore')
            write(os.path.join(d, 'silma.conf'), 'board = pcb800869\npanel = lp097qx1\n')
            run('install without an image', 'install')
            image = T.image(os.path.join(d, 'build/pcb800869-dp/out'), panel='lp097qx1')
            run('install an image that ./silma build did not make', 'install')
            hw = front.load_hw()
            m = front.making(hw.boards['pcb800869'], hw.panels['lp097qx1'], front.load_user())
            made = front.made_from(m, hw.boards['pcb800869'], hw.panels['lp097qx1'])
            write(os.path.join(d, 'build/pcb800869-dp', front.MADE), front.json.dumps(made))
            with open(os.path.join(d, 'hw/panels/lp097qx1.conf'), 'a', encoding='utf-8') as f:
                f.write('# a note\n')
            run('install after a change of a file', 'install')
            shutil.copy(os.path.join(ROOT, 'hw/panels/lp097qx1.conf'), os.path.join(d, 'hw/panels/lp097qx1.conf'))
            run('install, another word', 'install', answers='yes\n')
            check('nothing was written, and no copy was made', dev[0].flash == T.FACTORY and not os.path.exists(os.path.join(d, 'copies')))
            run('install', 'install', answers='write\n')
            check('the image is in the device', bytes(dev[0].flash[:0x10000]) == T.BANK0)
            run('status', 'status')
            run('restore: which copies', 'restore')
            copy = [n for n in os.listdir(os.path.join(d, 'copies')) if n.endswith('.bin')]
            run('restore', 'restore', os.path.join('copies', copy[0]), answers='write\n')
            check('the device has its own firmware again', dev[0].flash == T.FACTORY)
            # an image with the updater, by its folder: the keys move inside the device, and back with the restore
            import test_device_keys as Keys
            dev[0] = Keys.Keeper(T.FACTORY, T.recorded('picture'))
            T.image(os.path.join(d, 'updater'), code=T.CODE[bytes(5)])
            write(os.path.join(d, 'broken'), '')
            run('install an image with the updater, and the tool cannot be made', 'install', 'updater', '--copies', 'moved')
            os.remove(os.path.join(d, 'broken'))
            check('nothing was written without the tool', dev[0].flash == T.FACTORY)
            os.symlink(Keys.mover('pcb800869'), os.path.join(d, 'build', 'keymove-pcb800869'))
            dev[0].tool_cut = 5
            run('install an image with the updater, the power fails', 'install', 'updater', '--copies', 'moved', answers='write\n')
            dev[0].tool_cut = None
            dev[0].power_up()
            dev[0].sleep(3)
            run('detect after that', 'detect')
            run('the same command again', 'install', 'updater', '--copies', 'moved', answers='PCB800869\nwrite\n')
            check('the image with the updater is in, the keys at its place', dev[0].flash == Keys.updater_flash(T.CODE[bytes(5)]))
            copy = [os.path.basename(path) for path, _ in T.K.listed(os.path.join(d, 'moved'))]
            run('restore moves the keys back', 'restore', copy[0], '--copies', 'moved', answers='write\n')
            check('the device has its own firmware and its keys at the old place again', dev[0].flash == T.FACTORY)
            # the firmware the board came with has them among its own code
            came = Keys.board_firmware(0x15A59)
            dev[0] = Keys.Keeper(came, T.recorded('picture'))
            tool = '-%05X-%05X' % (0x15A59, T.KEYS)
            os.symlink(Keys.mover('pcb800869', 0x15A59, T.KEYS), os.path.join(d, 'build', 'keymove-pcb800869' + tool))
            run('install over the firmware the board came with', 'install', 'build/pcb800869-dp/out', '--copies', 'came', answers='write\n')
            check('its keys are at the place of Silma', dev[0].flash[T.KEYS:T.KEYS + T.SECTOR] == Keys.ALONE)
            copy = [os.path.basename(path) for path, _ in T.K.listed(os.path.join(d, 'came'))]
            run('restore of that firmware', 'restore', copy[0], '--copies', 'came', answers='write\n')
            check('every byte is as before', dev[0].flash == came)
            dev[0] = T.Cable(T.FACTORY, T.recorded('picture'))
            run('backup into another folder', 'backup', '--copies', 'mine')
            check('its copy is there', len([n for n in os.listdir(os.path.join(d, 'mine')) if n.endswith('.bin')]) == 1)
            run('learn a board Silma knows', 'learn')
            other = T.recorded('picture')
            other['regs']['0x1031'] = '00'
            dev[0] = T.Cable(T.FACTORY, other)
            run('learn, and no learner can be made', 'learn')
            T.image(os.path.join(d, 'build/first-learn-pcb800869'), learner=True)
            run('learn, another word', 'learn', answers='no\n')
            check('learn wrote nothing', dev[0].flash == T.FACTORY and not dev[0].erased and image)
            # what the walk leaves (tests/host/test_learn_walk.py) goes into hw/, never over a file, and once
            for n in range(2):
                for kind, text in (('boards', OWN), ('panels', FHD)):
                    write(os.path.join(d, 'learnt', kind, 'new_one.conf'), text + '# learnt\n' * n)
                learnt = [os.path.join(d, 'learnt', kind, 'new_one.conf') for kind in ('boards', 'panels')]
                code = max([run('the end of a learn, files %d, time %d' % (n + 1, i + 1), lambda: front.adopt(learnt)) for i in range(2)])
            check('learnt files are taken over beside the others', code == 0 and all(
                sorted(x for x in os.listdir(os.path.join(d, 'hw', kind)) if x.startswith('new')) == ['new_one.conf', 'new_one_2.conf']
                for kind in ('boards', 'panels')))
        finally:
            front.ROOT, front.compiler.ready, D.Cable, os.environ['PATH'] = was[:4]
            T.K.save = save
            os.chdir(was[4])
            sys.stdin, sys.stdout = was[5:]
        shutil.rmtree(T.TMP)
    return out


def test_person():
    """after sudo the rest runs as the person: groups first, the user last, and nothing for a root without sudo"""
    did, keep = [], {n: getattr(os, n) for n in ('geteuid', 'initgroups', 'setgid', 'setuid')}
    env = {k: os.environ.get(k) for k in ('SUDO_UID', 'SUDO_GID', 'HOME')}
    try:
        for n in ('initgroups', 'setgid', 'setuid'):
            setattr(os, n, lambda *a, n=n: did.append(n))
        for uid, sudo, want in ((0, True, ['initgroups', 'setgid', 'setuid']), (0, False, []), (1000, True, [])):
            os.geteuid = lambda uid=uid: uid
            for k, v in (('SUDO_UID', str(keep_uid())), ('SUDO_GID', '1')):
                os.environ.pop(k, None)
                if sudo:
                    os.environ[k] = v
            did.clear()
            front.as_person()
            check('sudo: user %d, %s' % (uid, 'by sudo' if sudo else 'not by sudo'), did == want, did)
    finally:
        for n, f in keep.items():
            setattr(os, n, f)
        for k, v in env.items():
            os.environ.pop(k, None)
            if v is not None:
                os.environ[k] = v


def keep_uid():
    """a user of this computer that is not root"""
    import pwd
    return min(p.pw_uid for p in pwd.getpwall() if p.pw_uid)


# ---- 2. the refusals -------------------------------------------------------------------------------------------

def refusals():
    """{id of a refusal: (board text, panel text, lines of silma.conf, made of check_pair)}: each a sound pair with one fault"""
    new = put(OWN, status='new').replace('hdmi = works', 'hdmi = new')
    q = {'KIND': (OWN, LVDS), 'SUPPLY-DIFF': (OWN, V5), 'SUPPLY-UNKNOWN': (OWN, put(FHD, supply='not known')),
         'LANES': (put(OWN, lanes='1', lane_order='0'), FHD),
         'SPEED': (OWN, put(FHD, lanes='1')), 'SPEED-COMMON': (OWN, put(FHD, lane_speeds='5.4 Gb/s', use_lane_speed='5.4 Gb/s')),
         'CLOCK': (OWN, UHD), 'BACKLIGHT-DRIVER': (put(OWN, backlight='none'), FHD.replace('own driver', 'led strings')),
         'BACKLIGHT-SUPPLY': (OWN.replace('supply 12 V', 'supply 24 V'), FHD), 'BACKLIGHT-NONE': (put(OWN, backlight='none'), FHD),
         'BACKLIGHT-UNKNOWN': (OWN, FHD.replace('own driver', 'not known')),
         'CONNECTOR-DIFF': (put(OWN, connector='edp 40 contacts'), FHD), 'CONNECTOR-UNKNOWN': (OWN, put(FHD, connector='not known')),
         'SPEED-USE': (OWN, put(FHD, use_lane_speed='1.62 Gb/s')), 'SUPPLY-JUMPER': (JUMPER, FHD),
         'SUPPLY-NOT-OFFERED': (OWN, FHD, 'panel supply = 5 V\n'),
         'PANEL-OPEN': (OWN, put(FHD, status='new', supply_off_to_supply_on='not known')),
         'BOARD-STATUS': (put(OWN, status='test images only').replace('hdmi = works', 'hdmi = new'), FHD),
         'BOARD-NEW': (new, FHD), 'BOARD-OPEN': (put(new, lane_speed='not known'), FHD),
         'INPUT': (OWN, FHD, 'usb-c = yes\n'), 'NOT-MADE': (OWN, FHD, '', lambda b, p: 'a reason for %s + %s.' % (b, p)),
         'NO-FIRMWARE': (OWN, FHD, '', lambda b, p: None),
         'UNTESTED': (OWN, FHD),
         'ACCEPT-FULL': (OWN, put(FHD, ids='XMP 0133, XMP 0134, XMP 0135, XMP 0136'), 'accept panel id = XMP 0137\n')}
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
            check('refusal %s' % cid, res == want and (cid in ids if cid in ('CLOCK', 'LANES') else ids == [cid] + ['BOARD-NEW'] * (cid == 'BOARD-OPEN')), (ids, res))
        # a board that claims to work has to say where its keys are, so this one takes a board object by hand
        hw = F.Hw(os.path.join(d, 'hw'))
        b = hw.boards['example_board']
        b.sections['protected flash']['keys of the board'] = C.Value('not known', '', 1)
        ids = [i.id for i in F.check_pair(hw, b, hw.panels['example_fhd_133']) if i.level == 'stop']
        check('refusal BOARD-KEYS', ids == ['BOARD-KEYS'], ids)
        check('every refusal has its pair here', set(pairs) | {'BOARD-KEYS'} == set(F.CHECKS), set(F.CHECKS) ^ set(pairs))
        ids, res = judge(d, OWN, FHD, 'untested = yes\n', None)
        check('a pair nobody has run is built when the user says so', (ids, res) == ([], 'ok'), (ids, res))
        for name, board, panel, user, want in (
                ('a jumper that sits right', JUMPER, FHD, 'panel supply = 3.3 V\n', ['UNTESTED']),
                ('a jumper measured a little beside it', JUMPER, FHD, 'panel supply = 3.34 V\n', ['UNTESTED']),
                ('a jumper that sits at another voltage', JUMPER, FHD, 'panel supply = 5 V\n', ['SUPPLY-DIFF']),
                ('a voltage the jumper does not have', JUMPER, FHD, 'panel supply = 9 V\n', ['SUPPLY-NOT-OFFERED']),
                ('a panel for none of its voltages', JUMPER, put(FHD, supply='9 V'), '', ['SUPPLY-JUMPER']),
                ('a jumper and a panel nobody knows', JUMPER, put(FHD, supply='not known'), '', ['SUPPLY-UNKNOWN']),
                ('a board not on record, measured by its owner', put(OWN, supply='not measured'), FHD, 'panel supply = 3.3 V\n', ['UNTESTED']),
                ('the same with another voltage', put(OWN, supply='not measured'), FHD, 'panel supply = 5 V\n', ['SUPPLY-DIFF']),
                ('a supply within 5 %', put(OWN, supply='3.45 V'), FHD, '', ['UNTESTED']),
                ('a supply outside 5 %', put(OWN, supply='3.5 V'), FHD, '', ['SUPPLY-DIFF']),
                ('a new board nobody counted the lanes of', put(refusals()['BOARD-NEW'][0], lanes='not known'), FHD, '',
                 ['BOARD-OPEN', 'BOARD-NEW'])):
            ids, _ = judge(d, board, panel, user, None if want != ['UNTESTED'] else lambda b, p: '')
            check('pair: ' + name, ids == want, ids)


def test_walk():
    """the files that three people wrote from a data sheet and a meter, with nothing but hw/README.md: they stay files without a
    mistake, and what is open in them is said"""
    with tempfile.TemporaryDirectory() as d:
        for rel in ('hw', EXAMPLES):
            shutil.copytree(os.path.join(ROOT, rel), os.path.join(d, 'hw'), dirs_exist_ok=True)
        hw = F.Hw(os.path.join(d, 'hw'))
        check('the walkers\' files have no mistake', not hw.bad, [str(e) for e in hw.bad])
        for b, p, user, want, open_b, open_p in WALKS:
            write(os.path.join(d, 'silma.conf'), user)
            items = F.check_pair(hw, hw.boards[b], hw.panels[p], C.read(os.path.join(d, 'silma.conf'), 'user'))
            check('walk: %s + %s' % (b, p), [i.id for i in items if i.level == 'stop'] == want, [i.id for i in items if i.level == 'stop'])
            took = [i.text.split('"')[1] for i in items if i.id == 'PANEL-TAKEN']
            check('taken for %s' % p, took == {'tm116wx31': ['stream timing ignored', 'v total in a window']}.get(p, []), took)
            for c, words in ((hw.boards[b], open_b), (hw.panels[p], open_p)):
                text = '\n'.join(t for _, t in F.todo(c))
                check('still to do: ' + c.name, all(w in text for w in words) and bool(text) == bool(words), text)


# lines of the example panel (1080 lines of 15 us, typical v total 1111), what an image takes for the line that is not known, None = nothing
STAND_INS = (
    ('v_total_in_a_window', {}, 'from 1111'), ('v_total_in_a_window', {'v_total': 'from 1106'}, 'from 1114'),
    ('v_total_in_a_window', {'v_total': 'up to 1300'}, None), ('v_total_in_a_window', {'v_total': 'not known'}, None),
    ('vertical_blank', {'v_total': '1090 .. 1300'}, 'up to 3304 us'), ('vertical_blank', {'v_total': 'from 1090'}, 'up to 466 us'),
    ('vertical_blank', {'v_total': '1090 .. 1100'}, 'up to 466 us'), ('vertical_blank', {'v_total': 'not known'}, None),
    ('stream_timing_ignored', {}, 'yes'), ('spread', {}, None), ('v_front_porch', {}, None), ('supply_off_to_supply_on', {}, None))


def test_stand_ins():
    """what an image takes for a line that no data sheet names, and that it is what the numbers for the generators are made of"""
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, 'x.conf')
        name = {'v total in a window': 'dv_min_win', 'vertical blank': 'nominal_vblank_max', 'stream timing ignored': 'msa_timing_par_ignore'}

        def made(text):
            write(path, text)
            c = C.read(path, 'panel')
            assert not C.problems(c), C.problems(c)
            try:
                return c, {k: n.value for x in (V.panel(c), V.limits(c)) for k, n in x.items()}
            except C.ConfError as e:
                return c, str(e)

        for line, other, want in STAND_INS:
            key = line.replace('_', ' ')
            head, limits = put(FHD, status='new').split('[limits]')
            limits = put(limits, **other)
            text = head + '[limits]' + limits
            c, got = made(put(text, **{line: 'not known'}))
            part = next(s for s, keys in c.sections.items() if key in keys and (s != 'timing'))
            took = V.stand_in(c, part, key)
            says = '%s, %s' % (key, other or 'as it is')
            check('not known: %s: %s' % (says, want), (took and took[0]) == want, took)
            check('its numbers: %s' % says, isinstance(got, str) if want is None else got[name[key]] == made(put(text, **{line: want}))[1][name[key]], got)
            check('what a person reads: %s' % says, F.must_have(c, part, key) == (want is None) and len(F.taken(c)) == (want is not None))


WALKS = (
    ('hk_m2556_e2', 'kv133fh2_a1', '', ['BOARD-OPEN', 'BOARD-KEYS', 'BOARD-NEW'],
     ('timing list = own memory', 'with picture 1', 'interrupt lines', 'keys of the board'), ()),
    ('jx_2556t_dp', 'sr101qx4_n20', '', ['BOARD-OPEN', 'CLOCK', 'CONNECTOR-UNKNOWN', 'PANEL-OPEN', 'BOARD-NEW'],
     ('ddc channel', 'lane speed'), ('pixel clock = up to 275 MHz: an image needs a lowest value too: "A .. B"',)),
    ('mt2556l', 'tm116wx31', 'panel supply = 3.3 V\n',
     ['BOARD-OPEN', 'CONNECTOR-UNKNOWN', 'CONNECTOR-UNKNOWN', 'BOARD-KEYS', 'PANEL-OPEN', 'BOARD-NEW'],
     ('no line for: flash write protect', 'displayport', 'by jumper: 3.3 V, 5 V'), ('panel ready to link training', 'picture off to supply off')),
)


# ---- 3. the gate -----------------------------------------------------------------------------------------------

# lines of the real files that no table of the firmware holds
NOT_COMPARED = {
    'boards': ('board name', 'board printed', 'board status', 'inputs hdmi( 2)?', 'inputs usb-c', 'panel port kind', 'panel port connector',
               'sound outputs',                        # words for people
               'button readings idle',                 # with one buttons pin only held against the other lines (test_gen_keys.py)
               'panel port lanes', 'panel port lane speed', 'panel port supply', 'panel port backlight',
               r'adapter .*', r'option \S+ (question|choices|no|yes|mirrored|normal)', r'option (backlight-switch|dimming-wire) default'),
    'panels': ('panel name', 'panel label', 'panel status', 'panel size', r'connection (kind|connector|lane speeds|supply)', 'backlight .*',
               'reports ids')}
UPPER_ONLY = ('seen working h total', 'limits preferred h total', 'limits experimental h total')     # one lower end for all: [limits]
# (the word "reversed" of the dimming line is held by no table either)
WORDS = {'not fitted': 'none', 'used': 'none', 'always muted': 'released to play', 'quiet': 'held low', 'held low': 'quiet', 'yes': 'no', 'no': 'yes', 'off': 'on', 'dac': 'none', 'none': 'dac', 'mirrored': 'normal', 'normal': 'swapped', 'swapped': 'normal', 'rocker3': 'rocker5', 'buttons5': 'rocker3',
         'push-pull': 'open drain', 'open drain': 'push-pull', 'high': 'low', 'low': 'high', 'input': 'analog', 'analog': 'input',
         'RTD2556VD': 'RTD2556T', 'RTD2556T': 'RTD2556VD', 'released': 'low', 'red': 'green', 'green': 'red', '0 1 2 3': '1 0 2 3', '1 0 3 2': '0 1 3 2',
         '5E 60 14': '5E 60 15', '800 mV': '600 mV', '400 mV': '600 mV', '0 dB': '3.5 dB', '2.7 Gb/s': '1.62 Gb/s', '0x': '0x1'}


def variants(raw, upper_only, step=1):
    """other values for a line: each word and each number of it changed by itself, a whole number by STEP"""
    free = [m.span() for m in re.finditer(r'^\d+', raw)] if upper_only else []
    for old, new in WORDS.items():
        for m in re.finditer(r'(?<![\w-])%s%s' % (re.escape(old), '' if old == '0x' else r'(?![\w-])'), raw):
            yield raw[:m.start()] + new + raw[m.end():]
    if not re.search(r'Gb/s|mV|dB|\bid\b|^\d( \d)+$', raw):
        for m in re.finditer(r'(?<![\w.])\d+(\.\d+)?|(?<=P\d\.)\d', raw):
            if any(a <= m.start() < b for a, b in free):
                continue
            yield raw[:m.start()] + ('%g' % (float(m.group()) + 1) if '.' in m.group() else str(int(m.group()) + step)) + raw[m.end():]


def numbers(path, kind):
    """what the generators take from a file; None when they refuse it"""
    c = C.read(path, kind)
    if C.problems(c):
        return None
    try:
        got = [V.board(c)] if kind == 'board' else [V.panel(c), V.limits(c)]
        out = [(k, n.value) for x in got for k, n in x.items()] + ([V.measured_light(c)] if kind == 'panel' else [])
        if kind == 'board':             # chip, sound, the pins, the LEDs, the wiring of HDMI and of the lanes, the dimming
            root, name = os.path.dirname(os.path.dirname(os.path.dirname(path))), os.path.basename(path)[:-len('.conf')]
            chip = target.chip_of(root, name)
            pins, setup = gen_board.load(root, name), gen_board.setup_of(root, chip)
            out += [c.get('board', 'infrared') in gen_ir.RECEIVER, repr(target.facts(root, name)), gen_board.render(pins, setup, name, gen_board.chip_values(root, chip)), gen_board.render_wiring(root, pins, name),
                    gen_board.render_asm(pins, setup, name), gen_board.render_bl(pins, name),
                    gen_board.render_bl_pwm(root, pins, name, gen_board.chip_values(root, chip)[0]), gen_board.render_cec(pins, setup, name)]
            sets, keep = gen_keys.keysets(), gen_keys.ROOT
            gen_keys.ROOT = root
            try:
                keys = gen_keys.board_of(name, sets)
                out += [keys.keyset, keys.mirror, gen_keys.ladder(keys)]
                out += [gen_audio_cfg.config(gen_audio_cfg.board_rows(root, name), name)]
                out += [board_spec.flash_map(root, name), gen_flash.layout_h(root, name), gen_flash.update_h(root, name)]
            finally:
                gen_keys.ROOT = keep
        return out
    except (C.ConfError, gen_board.SpecError, gen_audio_cfg.SpecError, gen_flash.FlashError, SystemExit):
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
        for x in ('spec', 'chip', 'ip', 'tools'):
            os.symlink(os.path.join(ROOT, x), os.path.join(d, x))
        shutil.copytree(os.path.join(ROOT, 'hw'), os.path.join(d, 'hw'))
        # the tables stay the same here, only hw/ changes: read them once
        G.read = functools.lru_cache(None)(G.read)
        gen_board.chip_values = functools.lru_cache(None)(gen_board.chip_values)
        gen_board.link_names = functools.lru_cache(None)(gen_board.link_names)
        gen_board.chip_pins = functools.lru_cache(None)(gen_board.chip_pins)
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
                    for raw in variants(v.raw, sec + ' ' + key in UPPER_ONLY, V.KEY_STEP if sec == V.READINGS and ' .. ' in v.raw else 1):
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
        for what, old, new in (('infrared', r'^infrared = .*$', r'infrared = fitted'),
                               ('with option', r'^(led 1 .*)red$', r'\1red, with option dimming-wire')):
            broken('a line no image takes: ' + what, one,
                   lambda t, old=old, new=new: re.sub('(?m)' + old, new, re.sub(r'(?m) +#.*$', '', t)), 'no image takes this')
        names = 'hw/connectors.conf'
        broken('a contact that no table line names', names, lambda t: t.replace('12 .. 13 = panel supply\n', ''), 'goes on with contact 12')
        broken('a contact named twice', names, lambda t: t.replace('18 .. 21 = panel supply', '17 .. 21 = panel supply'), 'goes on with contact 18')
        broken('a table that is too short', names, lambda t: t.replace('40       = free, or for the maker\n', ''), 'ends at contact 39')
        broken('a table without a name', names, lambda t: t.replace('[contacts edp 40', '[contacts edp 41'), 'belongs to no name')
        broken('a mistake in a file', two, lambda t: put(t, crystal='14.318 kHz'), 'HW-FILE')
        broken('a pair names no file', 'hw/tested.conf', lambda t: t.replace('+ lp097qx1', '+ lp097qx2'), 'HW-PAIR')
        broken('a line of a panel file without a word about its source', 'hw/panels/097l1jy12a.conf',
               lambda t: t.replace('[reports]', '[limits experimental]\nrefresh = from 20 Hz\n\n[reports]'), 'HW-SOURCE')
        broken('a source for a line that is gone', 'hw/panels/lp097qx1.conf', lambda t: re.sub(r'(?m)^line rate .*\n', '', t), 'HW-SOURCE')
        write(os.path.join(d, PANEL), FHD.replace('130 .. 150 MHz', '130 .. 300 MHz'))
        broken('a pair names a panel no image can be made for', 'hw/tested.conf',
               lambda t: t.rstrip('\n') + '\npcb800869 + example_fhd_133 = works\n', 'no image can be made')
        os.remove(os.path.join(d, PANEL))
        os.rename(os.path.join(d, 'hw/panels/lp097qx1.conf'), os.path.join(d, 'kept'))
        rc, out = gate(d)
        check('gate: a panel of the firmware has no file', rc == 1 and 'has no file hw/panels/lp097qx1.conf' in out, out)
        os.rename(os.path.join(d, 'kept'), os.path.join(d, 'hw/panels/lp097qx1.conf'))
        write(os.path.join(d, PANEL), 'just started\n')
        rc, out = gate(d)
        check('gate: somebody\'s unfinished file is only told', rc == 0 and 'left out   ' + PANEL in out, out)
        os.remove(os.path.join(d, PANEL))
        os.remove(os.path.join(d, two))
        rc, out = gate(d)
        check('gate: a board of the firmware has no file', rc == 1 and 'no sound file for rtd2556t_97' in out, out)


def main():
    now = screens() + device_screens()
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
    test_person()
    test_refusals()
    test_stand_ins()
    test_walk()
    test_gate()
    print('test_silma: %s' % ('FAIL (%d)' % fails if fails else 'PASS'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
