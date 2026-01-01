#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""tools/target.py and the generators that take their board, chip and panel from it: in a copy of the tree the first
board, its chip and its panel get other names (files, folders and every text outside tools/; the names keep their
length, so the formatter breaks the same lines). There is no file of the old names left, so a generator that still
names one of them itself fails: it finds no file, or its output differs from the renamed committed one. Every
generator must find the renamed files fresh with SILMA_BOARD set. Without SILMA_BOARD, with an unknown board or a bad
name target.py refuses: the first board is a line of hw/tested.conf and no name in a tool. --pages adds the OSD page streams (a minute or more).

Then a second panel with other numbers comes into that tree: one file in hw/panels/ and nothing else. make builds its files in
the folder of that build and takes them from there, the committed files of the board's own panel stay as they are, and a
generator called for the pair without such a folder refuses.

Last the parts of a board: with lines of hw/boards/<board>.conf changed and nothing else, make takes other modules for the image, and refuses a
choice that the board has no part for."""
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import target  # noqa: E402

T = target.load(ROOT)
NEW = {T.board: 'tstbrd009', T.chip: 'tc0009', T.panel: 'tpanel09'}
SECOND = 'spanel10'
DIRS = ('chip', 'hal', 'hw', 'ip', 'kernel', 'lib', 'mk', 'port', 'spec', 'svc', 'tools', 'variant')
FILES = ('Makefile', '.clang-format', 'budget.toml', 'toolchain.lock', 'tests/host/key_sets.h', 'tests/host/menu_pages.h')
SKIP = shutil.ignore_patterns('__pycache__', 'third_party', '*.pyc')
GENS = ('board', 'consts', 'coef', 'dpcd', 'edid', 'flash', 'keys', 'osd', 'panel', 'pd_cfg', 'rxphy', 'seq', 'settings')
fails = 0
WHOLE = '-dp-l1b'        # what make adds to the folder of a board with a USB-C input when it is told nothing: the input and the updater


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail).strip()[-600:]))
    fails += 0 if ok else 1


def renamed(text):
    for old, new in NEW.items():
        text = text.replace(old, new).replace(old.upper(), new.upper())
    return text


def make_tree(d):
    for x in DIRS:
        shutil.copytree(os.path.join(ROOT, x), os.path.join(d, x), ignore=SKIP)
    for x in FILES:
        os.makedirs(os.path.dirname(os.path.join(d, x)), exist_ok=True)
        shutil.copy(os.path.join(ROOT, x), os.path.join(d, x))
    for top, dirs, files in os.walk(d, topdown=False):
        in_tools = os.path.relpath(top, d).split(os.sep)[0] == 'tools'
        for f in files:
            p = os.path.join(top, f)
            if not in_tools:
                with open(p, encoding='utf-8', errors='surrogateescape', newline='') as fh:
                    text = fh.read()
                with open(p, 'w', encoding='utf-8', errors='surrogateescape', newline='') as fh:
                    fh.write(renamed(text))
        for n in ([] if in_tools else files + dirs):
            if renamed(n) != n:
                os.rename(os.path.join(top, n), os.path.join(top, renamed(n)))


def change(d, rel, old, new, to=None):
    """a file of the tree with one text replaced, written back or as the file `to`; -> the text before"""
    with open(os.path.join(d, rel), encoding='utf-8') as f:
        text = f.read()
    assert text.count(old) == 1, (rel, old, text.count(old))
    with open(os.path.join(d, to or rel), 'w', encoding='utf-8') as f:
        f.write(text.replace(old, new))
    return text


def put(d, rel, text):
    with open(os.path.join(d, rel), 'w', encoding='utf-8') as f:
        f.write(text)


def listing(d):
    """{file of the tree: its bytes} without what a build made"""
    out = {}
    for top, dirs, files in os.walk(d):
        dirs[:] = [x for x in dirs if x not in ('build', '__pycache__')]
        for f in files:
            with open(os.path.join(top, f), 'rb') as fh:
                out[os.path.relpath(os.path.join(top, f), d)] = fh.read()
    return out


def second_panel(d):
    """another panel comes into the tree as one new file in hw/panels/: nothing else is written for it"""
    one, conf = NEW[T.panel], 'hw/panels/%s.conf'
    change(d, conf % one, 'active area  = 196.608 x', 'active area  = 180 x', conf % SECOND)
    change(d, conf % SECOND, 'up to 101.2 kHz', 'up to 95 kHz')
    before = listing(d)
    of_panel = {'edid': [], 'consts': ['--pair'], 'panel': []}          # the generators that take numbers of a panel, how each is told
    for g in of_panel:
        for check_only in ([], ['--check']):
            rc, out = run(d, ['tools/gen_%s.py' % g] + of_panel[g] + check_only, panel=SECOND)
            check('gen_%s %s for a pair that is not the board\'s own: refused without a folder' % (g, ''.join(check_only)),
                  rc != 0 and 'SILMA_PAIR_DIR' in out, out)
    # what the Makefile takes. The first call for the new panel makes the files of the pair
    ask = '--eval=ask: ; @echo "$(VARIANT) $(PANEL) $(CFLAGS) $(HOSTCFLAGS) $(CSRCS) $(HDRS) $(EDID_SPEC) [$(SILMA_PANEL)]"'
    own_dir = target.made_dir(NEW[T.board])
    pair_dir = 'build/pair/%s-%s' % (NEW[T.board], SECOND)
    of_pair = ('panel_profile.c', 'panel_policy.h', 'edid_cfg.c', 'edid_bytes.c', 'edid_feat.c')
    for given, want, folder, other in ((None, one, own_dir, pair_dir), (one, one, own_dir, pair_dir), (SECOND, SECOND, pair_dir, own_dir)):
        rc, out = run(d, ['-s', 'BOARD=' + NEW[T.board], ask, 'ask'] + (['PANEL=' + given] if given else []), make=True)
        # another panel gets a menu of its own, which the first call says in one line; it is no word of the answer
        words = [w for line in out.splitlines() if not line.startswith('The menu is drawn for the panel ') for w in line.split()]
        own = want == one
        mixed = [f for f in of_pair if other + '/' + f in words and f != 'panel_policy.h']
        inc = [w for w in words if w in ('-I' + own_dir, '-I' + pair_dir)]
        check('make PANEL=%s: every file of the pair is that of %s' % (given or '(none)', want), rc == 0 and not mixed and
              all(folder + '/' + f in words for f in of_pair) and words[:2] == [NEW[T.board] + WHOLE + ('' if own else '-' + want), want] and
              inc == (['-I' + own_dir] if own else ['-I' + pair_dir, '-I' + own_dir]) * 2 and
              words[-1] == ('[]' if own else '[%s]' % want), (mixed, inc, out))
    made = {f: os.path.join(d, pair_dir, f) for f in of_pair}
    with open(made['panel_policy.h'], encoding='utf-8') as f:
        policy = f.read()
    with open(made['edid_cfg.c'], encoding='utf-8') as f:
        edid = f.read()
    check('the files of the pair have the numbers of the new file', 'VERIFIED_LR_CAP_HZ 95000UL' in policy and '180000' in edid, policy + edid)
    now = listing(d)
    check('and nothing of the tree changed', now == before, [f for f in set(now) | set(before) if now.get(f) != before.get(f)])
    times = {f: os.stat(p).st_mtime_ns for f, p in made.items()}
    rc, out = run(d, ['-s', 'BOARD=' + NEW[T.board], ask, 'ask', 'PANEL=' + SECOND], make=True)
    check('the same files are not written again', rc == 0 and times == {f: os.stat(p).st_mtime_ns for f, p in made.items()}, out)
    for g in of_panel:
        rc, out = run(d, ['tools/gen_%s.py' % g, '--check'] + of_panel[g])
        check('gen_%s: the files of the board\'s own panel stay fresh' % g, rc == 0, out)
        old = change(d, conf % one, *{'edid': ('active area  = 196.608 x', 'active area  = 180 x'), 'consts': ('up to 101.2 kHz', 'up to 95 kHz'),
                                      'panel': ('h back porch = 44', 'h back porch = 40')}[g])
        rc, out = run(d, ['tools/gen_%s.py' % g, '--check'] + of_panel[g])
        check('gen_%s: a changed line of the panel file makes the files stale' % g, rc != 0, out)
        put(d, conf % one, old)
    # what cannot be made is refused with its reason
    show = ['tools/target.py', 'make', NEW[T.board]]
    for name, rel, old, new, want in (
            ('with a clock the firmware cannot count', conf % SECOND, 'pixel clock     = 50 .. 220 MHz', 'pixel clock     = 50 .. 300 MHz',
             'more than the firmware can count'),
            ('with a mistake', conf % SECOND, 'h sync       = 4', 'h synk       = 4', conf % SECOND + ' line ')):
        text = change(d, rel, old, new)
        rc, out = run(d, show + [SECOND])
        check('a panel file %s: refused' % name, rc != 0 and want in out, out)
        put(d, rel, text)
    text = change(d, 'hw/boards/%s.conf' % NEW[T.board], '= 800 mV', '= 600 mV')
    rc, out = run(d, ['tools/gen_panel.py', '--check'])
    check('a drive level the chip has no bytes for: refused', rc != 0 and 'drive bytes are known for' in out, out)
    put(d, 'hw/boards/%s.conf' % NEW[T.board], text)
    rc, out = run(d, ['-s', 'BOARD=' + NEW[T.board], 'PANEL=nosuch', ask, 'ask'], make=True)
    check('make PANEL=nosuch: refused', rc != 0 and 'no image for a panel nosuch' in out, out)
    # one more id for the panel: a build of its own, and the number goes to the one module that compares it
    word = ['-s', 'BOARD=' + NEW[T.board]]
    says = '--eval=ask: ; @echo "$(VARIANT) $(filter -DSILMA_ACCEPT_ID=%,$(CFLAGS)) $(foreach s,$(CSRCS),$(if $(filter -DSILMA_ACCEPT_ID=%,$(call mflags,$(s))),$(s)))"'
    rc, out = run(d, word + ['ACCEPT_ID=XMP0133', says, 'ask'], make=True)
    check('make ACCEPT_ID=: a build of its own', (rc, out.split()) == (
        0, [NEW[T.board] + WHOLE + '-id-XMP0133', '-DSILMA_ACCEPT_ID=0x61B03301UL', 'build/board/%s/panel_profile.c' % NEW[T.board]]), out)
    os.environ['ACCEPT_ID'] = 'XMP0133'
    rc, out = run(d, word + [says, 'ask'], make=True)
    del os.environ['ACCEPT_ID']
    check('an ACCEPT_ID of the environment is not taken', (rc, out.split()) == (0, [NEW[T.board] + WHOLE]), out)
    text = change(d, conf % one, 'ids = ', 'ids = XMP 0134, ')
    for word, ids, want in (('XMP133', None, 'four hex digits'), ('XMP0134', None, 'has this id already'),
                            ('XMP0133', 'XMP 0134, XMP 0135, XMP 0136, XMP 0137', 'takes no more'), ('XMP0133', 'not read yet', 'has no id')):
        if ids:
            put(d, conf % one, re.sub(r'(?m)^ids = .*$', 'ids = ' + ids, text))
        rc, out = run(d, ['-s', 'BOARD=' + NEW[T.board], 'ACCEPT_ID=' + word, says, 'ask'], make=True)
        check('ACCEPT_ID=%s with the ids %s: refused' % (word, ids or 'of the file'), rc != 0 and want in out and 'no image for the panel' in out, out)
    put(d, conf % one, text)
    # the tables
    rows = change(d, target.PANELS, '\n%s\t0\t' % one, '\n%s\t9\tthe second panel of this test\n%s\t0\t' % (SECOND, one))
    number = ['-c', 'import sys; sys.path.insert(0, "tools"); import target; print(target.number(target.ROOT, "%s"))' % SECOND]
    rc, out = run(d, number)
    check('the number of a panel with a row', (rc, out.strip()) == (0, '9'), out)
    for name, old, new, want in (('a number twice', '\t9\t', '\t0\t', 'number twice'), ('a number above 14', '\t9\t', '\t15\t', 'above 14'),
                                 ('a broken row', '\t9\t', '\tnine\t', 'a broken row')):
        text = change(d, target.PANELS, old, new)
        rc, out = run(d, show)
        check('panels.tsv with %s: refused' % name, rc != 0 and want in out, out)
        put(d, target.PANELS, text)
    put(d, target.PANELS, rows)
    rc, out = run(d, number)
    check('the number of a panel without a row', (rc, out.strip()) == (0, str(target.OWN_FILE)), out)
    text = change(d, target.PAIRS, '\n%s + ' % NEW[T.board], '\n# %s + ' % NEW[T.board])
    rc, out = run(d, show)
    check('a board without a pair, no panel named: refused', rc != 0 and 'has no pair of the board' in out, out)
    rc, out = run(d, show + [one])
    check('a board without a pair, the panel named', (rc, out.split()[5:7]) == (0, [one, 'other']), out)
    put(d, target.PAIRS, text)


def parts(d):
    """the second board of hw/tested.conf gets other parts, by its own file alone: what make links follows from it"""
    b = next(x for x, _ in target.pairs(ROOT) if x != T.board)
    rel, ask = 'hw/boards/%s.conf' % b, '--eval=ask: ; @echo "$(MODULES_HAS) $(CSRCS) $(filter -DSILMA_FRAMEMEM=%,$(CFLAGS)) $(VARIANT)"'
    memory, second = ('svc/svc_mem.c', 'ip/mem/frame_mem.c'), ('ip/hdmi_rx/port3.c', 'ip/ddc/ddc_second.c')
    lines = {'memory': 'frame memory    = used ', 'second': 'hdmi 2 = test images only '}
    with open(os.path.join(d, rel), encoding='utf-8') as f:
        text = f.read()
    hpd = re.search(r'(?m)^hdmi hot plug 2 .*\n', text).group(0)
    part = re.search(r'(?ms)^\[hdmi 2\]\n.*?(?=^\[)', text).group(0)
    one = text.replace(lines['second'], '# ').replace(hpd, '').replace(part, '')
    for name, new, has, not_ in (('as it is', text, memory + second + ('-DSILMA_FRAMEMEM=1',), ()),
                                 ('without the second connector', one, memory + ('-DSILMA_FRAMEMEM=1',), second),
                                 ('without the frame memory', text.replace(lines['memory'], '# '), (), memory + second + ('-DSILMA_FRAMEMEM=1',))):
        put(d, rel, new)
        rc, out = run(d, ['-s', 'BOARD=' + b, 'MAKECMDGOALS=link', ask, 'ask'], board=b, make=True)
        words = out.split()
        check('a board %s: its file alone says what is linked' % name, rc == 0 and set(has) <= set(words) and not set(not_) & set(words) and words[-1:] == [b], out)
    put(d, rel, text)
    for given, want in (('DP=1', 'none has it where that file names no USB-C input'), ('PARTS=+usb-c', 'names no USB-C input'), ('FRAMEMEM=0', 'the line frame memory of hw/boards/%s.conf says it' % b), ('SILMA_FRAMEMEM=1', 'is no choice of the build')):
        rc, out = run(d, ['-s', 'BOARD=' + b, 'MAKECMDGOALS=link', given, ask, 'ask'], board=b, make=True)
        check('make %s for it: refused' % given, rc != 0 and want in out, out)
    rules = os.path.join(d, 'spec', 'board', b + '_mem_never_write.tsv')
    os.rename(rules, rules + '.away')
    rc, out = run(d, ['-s', 'BOARD=' + b, 'MAKECMDGOALS=link', ask, 'ask'], board=b, make=True)
    check('the line frame memory without the board\'s table of never-write rules for it: refused', rc != 0 and 'there is no table spec/board/' in out, out)
    os.rename(rules + '.away', rules)


def chosen(d):
    """the first board: its file alone says which inputs, sound, infrared and CEC its images have, and PARTS= asks for other ones"""
    b, ask = NEW[T.board], '--eval=ask: ; @echo "$(SILMA_DP)$(SILMA_VGA) $(CSRCS) $(filter -DSILMA_IR=% -DSILMA_CEC=%,$(CFLAGS)) $(LAYOUT) $(VARIANT)"'
    rel = 'hw/boards/%s.conf' % b
    with open(os.path.join(d, rel), encoding='utf-8') as f:
        text = f.read()
    usbc, vga, ir, cec = 'svc/svc_dp.c', 'svc/svc_vga.c', 'svc/svc_ir.c', 'svc/svc_cec.c'
    one = re.sub(r'(?m)^usb-c = .*\n', '', text, count=1)
    remote = re.sub(r'(?m)^infrared = .*$', 'infrared = fitted', text)

    def ask_for(args):
        return run(d, ['-s', 'BOARD=' + b, 'MAKECMDGOALS=link', ask, 'ask'] + args, board=b, make=True)

    for name, new, args, flags, has, not_, tail in (
            ('as it is', text, [], '10', (usbc,), (vga, ir, cec), ['l1b', b + '-dp-l1b']),
            ('as it is, DEBUG', text, ['DEBUG=1'], '10', (usbc,), (vga, ir, cec), ['l1b', b + '-debug-dp-l1b']),
            ('without the line usb-c', one, [], '00', (), (usbc, vga), ['l1b', b + '-l1b']),
            ('with a receiver, release', remote, [], '10', (usbc,), (ir, cec), ['l1b', b + '-dp-l1b']),
            ('with a receiver, DEBUG', remote, ['DEBUG=1'], '10', (usbc, ir, '-DSILMA_IR=1'), (cec,), ['l1b', b + '-debug-dp-l1b']),
            ('a receiver left out', remote, ['DEBUG=1', 'PARTS=-infrared'], '10', (usbc,), (ir, '-DSILMA_IR=1'), ['l1b', b + '-debug-dp-l1b-no-infrared']),
            ('PARTS=-usb-c', text, ['PARTS=-usb-c'], '00', (), (usbc, vga), ['l1b', b + '-l1b']),
            ('PARTS with spaces', text, ['PARTS=-usb-c +vga'], '01', (vga,), (usbc,), ['l0', b + '-vga']),
            ('PARTS with commas', text, ['PARTS=-usb-c,+vga'], '01', (vga,), (usbc,), ['l0', b + '-vga']),
            ('infrared and CEC', text, ['DEBUG=1', 'PARTS=-usb-c,+infrared,+cec'], '00', (ir, cec, '-DSILMA_IR=1', '-DSILMA_CEC=1'), (usbc,),
             ['l1b', b + '-debug-l1b-infrared-cec']),
            ('LAB', text, ['DEBUG=1', 'LAB=1'], '00', (), (usbc, ir, cec), ['l0', b + '-debug-lab']),
            ('old words that say the same', text, ['DP=1', 'VGA=0', 'AUDIO=dac'], '10', (usbc,), (vga,), ['l1b', b + '-dp-l1b'])):
        put(d, rel, new)
        rc, out = ask_for(args)
        words = next((ln for ln in out.split('\n') if re.match('[01]{2} ', ln)), '').split()     # the files of a first build say more
        check('the parts of an image: ' + name, rc == 0 and words[:1] == [flags] and set(has) <= set(words) and not set(not_) & set(words) and words[-2:] == tail, out)
    put(d, rel, text)
    for given, kind in (('', 'dac'), ('-dac,+dout', 'dout'), ('+linein', 'linein'), ('-dac', 'none')):
        rc, out = run(d, ['-c', 'import sys; sys.path.insert(0, "tools"); import target; print(target.changed(target.ROOT, %r, %r)[0])' % (b, given)])
        check('the sound of an image: PARTS=' + given, (rc, out.strip()) == (0, kind), out)
    for given, want in (('DP=0', 'PARTS=-usb-c'), ('VGA=1', 'PARTS=-usb-c,+vga'), ('SILMA_VGA=1', 'PARTS=-usb-c,+vga'), ('AUDIO=none', 'PARTS=-dac'),
                        ('PARTS=vga', 'is not + or -'), ('PARTS=+framemem', 'alone says it'), ('PARTS=+dac,-dac', 'with and without'), ('PARTS=+dout', 'the sound goes by')):
        rc, out = ask_for([given])
        check('make %s: refused' % given, rc != 0 and want in out, out)


def run(d, args, board=NEW[T.board], panel=None, make=False):
    env = {k: v for k, v in os.environ.items() if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL', 'SILMA_BOARD', 'SILMA_PANEL', 'PANEL', 'SILMA_PAIR_DIR', 'PARTS', 'LAYOUT',
                                                             'DEBUG', 'LAB')}
    env['PYTHONDONTWRITEBYTECODE'] = '1'
    if panel:
        env['SILMA_PANEL'] = panel
    if board is not None:
        env['SILMA_BOARD'] = board
    p = subprocess.run((['make'] if make else [sys.executable]) + args, cwd=d, env=env, capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


check('names keep their length', all(len(a) == len(b) for a, b in NEW.items()), NEW)
jobs = [['tools/gen_%s.py' % g, '--check'] for g in GENS] + [['tools/gen_regs.py', '--check', '--chip', NEW[T.chip]]]
if '--pages' in sys.argv:
    jobs.append(['tools/gen_osd_page.py', '--tiles', '--check'])
with tempfile.TemporaryDirectory() as d:
    make_tree(d)
    rc, out = run(d, ['tools/board_files.py'])
    check('the files of the renamed board are made', rc == 0 and sorted(os.listdir(os.path.join(d, target.made_dir(NEW[T.board])))) == sorted(
        os.listdir(os.path.join(ROOT, target.made_dir(T.board)))), out)
    with concurrent.futures.ThreadPoolExecutor(4) as ex:
        for j, (rc, out) in zip(jobs, ex.map(lambda j: run(d, j), jobs)):
            check('%s on the renamed board' % ' '.join(j), rc == 0, out)
    show = ['-c', 'import sys; sys.path.insert(0, "tools"); import target; print(*target.load())']
    rc, out = run(d, show)
    check('the file of the board names the chip, hw/tested.conf the panel', (rc, out.split()) == (0, list(NEW.values())), out)
    rc, out = run(d, show, None)
    check('no SILMA_BOARD: the first board of hw/tested.conf', (rc, out.split()) == (0, list(NEW.values())), out)
    rc, out = run(d, show, 'nosuch')
    check('an unknown board: refused', rc != 0 and 'target: no board nosuch (hw/boards/nosuch.conf)' in out, out)
    rc, out = run(d, show, '../x')
    check('a name with a path: refused', rc != 0 and 'no board name' in out, out)
    second_panel(d)
    parts(d)
    chosen(d)
    pairs = 'hw/tested.conf'
    with open(os.path.join(d, pairs), encoding='utf-8') as f:
        text = f.read()
    put(d, pairs, text.replace(' = ', ' : '))
    rc, out = run(d, show, None)
    check('no pair and no SILMA_BOARD: refused', rc != 0 and 'has no pair' in out, out)
    put(d, pairs, text)
print('test_target: %d failures' % fails)
sys.exit(1 if fails else 0)
