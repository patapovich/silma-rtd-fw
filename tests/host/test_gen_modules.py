#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gen_modules.py (the module table spec/build/modules.tsv -> mk/modules.mk): the committed
mk/modules.mk is fresh; on made-up tables: variant conditions (all, debug, !dp, blpwm = no LAB and the RUN clock, debug !lab, coretest /
!coretest = the core test builds and the others), link order =
row order, area overrides with the last matching condition winning, hicode / hicode-code / hiconst, assembler rows
in ASRCS; refused: a second row of one file, an unknown area, an unknown condition, an override without COND: AREA,
an assembler file outside the main area, a missing why, a wrong header, !l1b, l1b in an area override; layout l1b rows
are only in the l1b lists, at their ends; --check finds a stale mk file; aout / dac / dout follow the sound of the board; what make reads from the
file is what lists() says, for every set of words of the real table; every one of them (both layouts) links its vectors first and puts no file in
two areas; a part of the board brings its own files and no others, and no kind of image is listed anywhere."""
import itertools, os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_modules as G  # noqa: E402

GEN = os.path.join(ROOT, 'tools', 'gen_modules.py')
HEAD = 'path\tarea\tvariants\twhy\n'
# the images there are, by the words of their board and their build. The tool knows no such list
ONE, TWO = 'rl6492 dac', 'rl6432 hwdim framemem hdmi2'
KINDS = {'release': ONE, 'xtal': ONE + ' xtal', 'debug': ONE + ' debug', 'debug-xtal': ONE + ' debug xtal', 'lab': ONE + ' debug lab',
         'lab-xtal': ONE + ' debug lab xtal', 'dp': ONE + ' debug dp', 'dp-xtal': ONE + ' debug dp xtal', 'release-dp': ONE + ' dp',
         'release-dp-xtal': ONE + ' dp xtal', 'debug-dout': 'rl6492 dout debug', 'debug-linein': ONE + ' linein debug', 'debug-none': 'rl6492 debug',
         'release-none': 'rl6492', 'release-vga': ONE + ' vga', 'release-none-vga': 'rl6492 vga', 'debug-none-vga': 'rl6492 debug vga',
         'release-dp-vga': ONE + ' dp vga', 'release-hwpwm': ONE + ' hwdim', 'debug-hwpwm': ONE + ' hwdim debug', 'dp-hwpwm': ONE + ' hwdim debug dp',
         'release-dp-hwpwm': ONE + ' hwdim dp', 'second-release': TWO, 'second-debug': TWO + ' debug', 'second-plain': 'rl6432 hwdim',
         'second-plain-debug': 'rl6432 hwdim debug'}
fails = 0


def lists(rows, kind, l1b=False):
    return G.lists(rows, KINDS[kind].split() + ['l1b'] * l1b)


def made(path, rows, tail, words):
    """what make prints at the end of the file made from @rows, for an image with @words"""
    with open(path, 'w') as f:
        f.write(G.render(rows, 'spec/build/t.tsv') + '\n' + tail + '\nall: ;\n')
    p = subprocess.run(['make', '-s', '--no-print-directory', '-f', path, 'MODULES_BASE=' + words, 'CHIP={CHIP}', 'BDIR={MADE}', 'PAIR_DIR={PAIR}'],
                       capture_output=True, text=True, env={k: v for k, v in os.environ.items() if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL')})
    return p.stdout.strip() or p.stderr


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail)))
    fails += 0 if ok else 1


def table(d, text, name='t.tsv'):
    p = os.path.join(d, name)
    open(p, 'w').write(HEAD + text)
    return p


def refused(d, text, want):
    try:
        G.read_table(table(d, text))
    except G.TableError as e:
        return want in str(e)
    return False


p = subprocess.run([sys.executable, GEN, '--check'], capture_output=True, text=True)
check('committed mk/modules.mk is fresh', p.returncode == 0, p.stdout + p.stderr)

with tempfile.TemporaryDirectory() as d:
    rows = G.read_table(table(d, ''.join([
        'kernel/vectors.s\tmain\tall\tfirst\n',
        'a.c\tmain\tall\tx\n',
        'b.c\tbank1 | debug: hicode | dp: bank5\tall\tx\n',
        'c.c\thicode-code\t!dp\tx\n',
        'd.c\thiconst\tblpwm\tx\n',
        'e.c\tbank5\tdebug !lab\tx\n',
        'chip/{CHIP}/f.c\thicode\tlab\tx\n',
        'k.s\tmain\tblpwm\tx\n'])))
    rel, dbg, lab, dp, dpx = (lists(rows, k) for k in ('release', 'debug', 'lab', 'dp', 'dp-xtal'))
    check('release lists (blpwm: release has the backlight PWM)', rel['CSRCS'] == ['a.c', 'b.c', 'c.c', 'd.c']
          and rel['BANK1_SRCS'] == ['b.c'] and rel['HICODE_SRCS'] == ['c.c'] and rel['HICONST_SRCS'] == ['d.c']
          and rel['ASRCS'] == ['kernel/vectors.s', 'k.s'], rel)
    xt = lists(rows, 'xtal')
    check('xtal: no blpwm', xt['CSRCS'] == ['a.c', 'b.c', 'c.c'] and xt['ASRCS'] == ['kernel/vectors.s'], xt)
    check('debug: override, blpwm, debug !lab', dbg['CSRCS'] == ['a.c', 'b.c', 'c.c', 'd.c', 'e.c']
          and dbg['HICODE_SRCS'] == ['b.c', 'c.c'] and dbg['HICONST_SRCS'] == ['b.c', 'd.c']
          and dbg['BANK5_SRCS'] == ['e.c'] and dbg['ASRCS'] == ['kernel/vectors.s', 'k.s'], dbg)
    check('lab: no blpwm, no debug !lab row', lab['CSRCS'] == ['a.c', 'b.c', 'c.c', 'chip/{CHIP}/f.c']
          and lab['ASRCS'] == ['kernel/vectors.s'], lab)
    check('dp: the last matching override wins', dp['BANK5_SRCS'] == ['b.c', 'e.c'] and 'c.c' not in dp['CSRCS']
          and dp['HICODE_SRCS'] == [], dp)
    check('dp-xtal: no blpwm', 'd.c' not in dpx['CSRCS'] and dpx['ASRCS'] == ['kernel/vectors.s'], dpx)
    rdp = lists(rows, 'release-dp')
    check('release-dp: dp rows, no debug rows, blpwm', rdp['CSRCS'] == ['a.c', 'b.c', 'd.c']
          and rdp['BANK5_SRCS'] == ['b.c'] and rdp['HICONST_SRCS'] == ['d.c']
          and rdp['ASRCS'] == ['kernel/vectors.s', 'k.s'], rdp)
    ct = G.read_table(table(d, ''.join([
        'kernel/vectors.s\tmain\tall\tfirst\n',
        'on.s\tmain\tcoretest\tx\n',
        'off.s\tmain\t!coretest\tx\n'])))
    check('coretest: debug and debug-xtal only, !coretest every other build',
          all(lists(ct, k)['ASRCS'] == ['kernel/vectors.s', 'on.s' if k in ('debug', 'debug-xtal', 'debug-dout', 'debug-linein', 'debug-none', 'debug-hwpwm') else 'off.s']
              for k in KINDS), [(k, lists(ct, k)['ASRCS']) for k in KINDS])
    ch = G.read_table(table(d, ''.join([
        'kernel/vectors.s\tmain\tall\tfirst\n',
        'one.c\tmain\t!rl6432\tx\n',
        'two.c\tmain\trl6432\tx\n',
        'bench.c\tmain\tdebug extras !lab !dp\tx\n'])))
    bl = G.read_table(table(d, ''.join([
        'kernel/vectors.s\tmain\tall\tfirst\n',
        'soft.c\tmain\tblpwm softpwm\tx\n',
        'hw.c\tmain\thwpwm\tx\n',
        'red.c\tmain\t!rl6432 !hwpwm\tx\n'])))
    real = G.read_table(os.path.join(ROOT, 'spec', 'build', 'modules.tsv'))
    vga = [r for k in KINDS for r in lists(real, k)['CSRCS'] if r.startswith('ip/vga/') and 'vga' not in k]
    dbg = lists(real, 'debug-none-vga')['CSRCS']
    mute, loud = (lists(real, k)['CSRCS'] for k in ('release-none-vga', 'release-vga'))
    # the parts that need the audio output: its own, the EDID features, the deep colour path (lib/deep_image.h), the word
    # of the source on variable refresh (lib/vary_image.h)
    need = ('audio', 'edid_feat', 'ddc_feat', 'mac_deep', 'mac_vary', 'deep_clk', 'sclk_pll')
    check('a board without audio: the release image has no audio module and every other one of the image with audio but the deep colour path',
          not any('audio' in r for r in mute) and [r for r in loud if r not in mute] and all(any(n in r for n in need) for r in loud if r not in mute),
          [r for r in loud if r not in mute] + [r for r in mute if 'audio' in r])
    check('the analog input: its driver in the two VGA=1 images only, without the parts of the bench, '
          'whose room it takes', not vga and 'ip/vga/in_vga.c' in lists(real, 'release-vga')['CSRCS'] and 'ip/vga/vga_auto.c' in dbg
          and not any('_ir.c' in r or '_cec.c' in r for r in dbg), (vga, dbg[-14:]))
    check('the backlight by the board or the build: one method in an image, the red LED PWM not beside the backlight on it',
          [lists(bl, k)['CSRCS'] for k in ('release', 'release-hwpwm', 'dp-hwpwm', 'lab', 'second-release')]
          == [['soft.c', 'red.c'], ['hw.c'], ['hw.c'], ['red.c'], ['hw.c']], [(k, lists(bl, k)['CSRCS']) for k in KINDS])
    check('a second chip: its own modules, no bench extras; the first chip as before',
          [lists(ch, k)['CSRCS'] for k in ('release', 'debug', 'lab', 'second-release', 'second-debug')]
          == [['one.c'], ['one.c', 'bench.c'], ['one.c'], ['two.c'], ['two.c']], [(k, lists(ch, k)['CSRCS']) for k in KINDS])
    cmk = os.path.join(d, 'chip.mk')
    for words, want in (('rl6492 dac debug', 'bench.c one.c 1'), ('rl6432 hwdim debug', 'two.c 0')):
        got = made(cmk, ch, '$(info $(sort $(CSRCS)) $(MODULES_EXTRAS))', words)
        check('make picks the lists by %s' % words, got == want, got)
    mk = G.render(rows, 'spec/build/t.tsv')
    check('render: placeholders, one line per row', '\t$(if $(call mod_is,lab,),chip/$(CHIP)/f.c:hicode) ' in mk and '\ta.c:main ' in mk
          and mk.count(':') < 60, mk)

    lr = G.read_table(table(d, ''.join([
        'kernel/vectors.s\tmain\tall\tfirst\n',
        'a.c\tmain\tall\tx\n',
        'u.c\tbank6\tl1b !dp\tx\n',
        'v.c\tbank6 | debug: bank5\tl1b debug\tx\n'])))
    l0r, l1r, l1d, l1p = (lists(lr, 'release'), lists(lr, 'release', True), lists(lr, 'debug', True),
                          lists(lr, 'release-dp', True))
    check('l1b rows only in the l1b lists', l0r['CSRCS'] == ['a.c'] and l1r['CSRCS'] == ['a.c', 'u.c']
          and l1r['BANK6_SRCS'] == ['u.c'] and l1d['BANK6_SRCS'] == ['u.c'] and l1d['BANK5_SRCS'] == ['v.c']
          and l1p['CSRCS'] == ['a.c'], (l0r, l1r, l1d, l1p))
    got = made(cmk, lr, '$(info $(CSRCS)|$(BANK5_SRCS)|$(BANK6_SRCS))', ONE + ' debug l1b')
    check('make: the l1b rows at the end of the lists', got == 'a.c u.c v.c|v.c|u.c', got)
    st = G.read_table(table(d, ''.join([
        'kernel/vectors.s\tmain\tall\tfirst\n',
        'on.s\tmain\tcoretest\tx\n',
        'off.s\tmain\t!coretest\tx\n',
        's.c\tbank5\tstudy\tx\n',
        'm.c\tbank6 | study: bank7\tdebug !lab !dp\tx\n',
        'k.c\tbank5\tall\tx\n',
        'u.c\tbank7\tl1b !dp !lab\tx\n'])))
    s0, s1 = lists(st, 'debug'), lists(st, 'debug', True)
    check('study: DEBUG without LAB and DP, in layout l0 only', [k for k in KINDS if 's.c' in lists(st, k)['CSRCS']]
          == ['debug', 'debug-xtal', 'debug-dout', 'debug-linein', 'debug-none', 'debug-hwpwm'] and not any('s.c' in lists(st, k, True)['CSRCS'] for k in KINDS))
    check('study: a layout removes and moves modules', s0['CSRCS'] == ['s.c', 'm.c', 'k.c'] and s0['BANK7_SRCS'] == ['m.c']
          and s1['CSRCS'] == ['m.c', 'k.c', 'u.c'] and s1['BANK6_SRCS'] == ['m.c'] and s1['BANK7_SRCS'] == ['u.c']
          and s1['ASRCS'] == ['kernel/vectors.s', 'off.s'], (s0, s1))
    check('!l1b refused', refused(d, 'a.c\tmain\t!l1b\tx\n', '!l1b'))
    check('!l1b in an override refused', refused(d, 'a.c\tmain | !l1b: bank6\tall\tx\n', 'area override'))
    ov = G.read_table(table(d, 'a.c\tbank7 | l1b dp: bank5\tall\tx\n'))
    check('l1b in an override: the module moves in that layout only', [lists(ov, k, y)[v] for k, y, v in (
        ('dp', False, 'BANK7_SRCS'), ('dp', True, 'BANK5_SRCS'), ('dp', True, 'BANK7_SRCS'), ('debug', True, 'BANK7_SRCS'))]
        == [['a.c'], ['a.c'], [], ['a.c']])
    a7 = G.read_table(table(d, 'kernel/vectors.s\tmain\tall\tfirst\na.c\tbank6 | debug: bank7\tall\tx\nw.c\tbank7\tl1b !dp\tx\n'))
    check('bank7 row of every layout: in the layout l0 lists, the l1b row after it', lists(a7, 'debug')['BANK7_SRCS'] == ['a.c']
          and lists(a7, 'debug', True)['BANK7_SRCS'] == ['a.c', 'w.c'] and lists(a7, 'release')['BANK7_SRCS'] == [],
          lists(a7, 'debug', True))
    b7 = G.read_table(table(d, 'kernel/vectors.s\tmain\tall\tfirst\nw.c\tbank7\tl1b !dp\tx\n'))
    check('bank7 l1b row: BANK7_SRCS of the l1b lists only', lists(b7, 'debug', True)['BANK7_SRCS'] == ['w.c']
          and lists(b7, 'debug')['BANK7_SRCS'] == [],
          lists(b7, 'debug', True))
    au = G.read_table(table(d, 'kernel/vectors.s\tmain\tall\tfirst\ns.c\tbank7\taout\tx\na.c\tbank7\taout dac\tx\nd.c\tbank7\taout dout\tx\nl.c\tbank7\tlinein\tx\n'
                                'm.c\tbank1\taudio\tx\nn.c\tbank1\t!dp !audio\tx\n'))
    want = {'debug': ['s.c', 'a.c', 'm.c'], 'debug-dout': ['s.c', 'd.c', 'm.c'], 'debug-linein': ['s.c', 'a.c', 'l.c', 'm.c'], 'debug-none': ['n.c'], 'dp': ['s.c', 'a.c'],
            'lab': ['n.c'], 'release': ['s.c', 'a.c', 'm.c'], 'release-dp': ['s.c', 'a.c']}
    check('audio rows by the kind of output', all(lists(au, k)['CSRCS'] == v for k, v in want.items()),
          {k: lists(au, k)['CSRCS'] for k in want})
    check('second row refused', refused(d, 'a.c\tmain\tall\tx\na.c\tmain\tdebug\tx\n', 'second row'))
    check('unknown area refused', refused(d, 'a.c\tbank9\tall\tx\n', 'unknown area'))
    check('unknown condition refused', refused(d, 'a.c\tmain\tdebgu\tx\n', 'unknown condition'))
    check('override without COND: AREA refused', refused(d, 'a.c\tmain | bank1\tall\tx\n', 'COND: AREA'))
    check('assembler outside main refused', refused(d, 'k.s\tbank1\tall\tx\n', 'main area only'))
    check('missing why refused', refused(d, 'a.c\tmain\tall\t \n', 'no why'))
    open(os.path.join(d, 'h.tsv'), 'w').write('path\tarea\na.c\tmain\n')
    try:
        G.read_table(os.path.join(d, 'h.tsv'))
        check('wrong header refused', False)
    except G.TableError as e:
        check('wrong header refused', 'header' in str(e), e)

    spec = table(d, 'a.c\tmain\tall\tx\n', 's.tsv')
    out = os.path.join(d, 'm.mk')
    subprocess.run([sys.executable, GEN, '--spec', spec, '--out', out], check=True, capture_output=True)
    open(spec, 'a').write('b.c\tmain\tall\tx\n')
    p = subprocess.run([sys.executable, GEN, '--spec', spec, '--out', out, '--check'], capture_output=True, text=True)
    check('--check finds a stale mk file', p.returncode == 1 and 'stale' in p.stdout, p.stdout)

real = G.read_table(os.path.join(ROOT, 'spec', 'build', 'modules.tsv'))
for k, lay in ((k, lay) for k in KINDS for lay in (False, True)):
    ls = lists(real, k, lay)
    areas = [p for v in ('BANK1_SRCS', 'BANK2_SRCS', 'BANK3_SRCS', 'BANK4_SRCS', 'BANK5_SRCS', 'BANK6_SRCS') for p in ls[v]]
    hic = set(ls['HICODE_SRCS']) | set(ls['HICONST_SRCS'])
    ok = ls['ASRCS'][:1] == ['kernel/vectors.s'] and len(areas) == len(set(areas)) and not (hic & set(areas))
    check('real table, %s%s: vectors first, one area per file' % (k, ' l1b' if lay else ''), ok, ls['ASRCS'][:2])


# make reads what lists() says. All sets of words that a board and a build can have, in one file each: make works them out one after another
SETS = [' '.join(w for w in (chip,) + board + build if w) for chip in G.chips()
        for board in itertools.product(('', 'framemem', 'framemem hdmi2'), ('', 'dac', 'dout', 'dac linein'), ('', 'hwdim'))
        for build in itertools.product(('', 'debug', 'debug lab', 'dp', 'debug dp', 'vga', 'dp vga'), ('', 'l1b'))]
with tempfile.TemporaryDirectory() as d:
    text = G.render(real, 'spec/build/modules.tsv')
    show = '$(info %s)' % ' '.join('%s=$(%s)' % (v, v) for v, _, _ in G.LISTS)
    with open(os.path.join(d, 'all.mk'), 'w') as f:
        f.write(text)
    with open(os.path.join(d, 'sets.mk'), 'w') as f:
        f.write(''.join('MODULES_BASE := %s\ninclude %s/all.mk\n%s\n' % (w, d, show) for w in SETS) + 'all: ;\n')
    p = subprocess.run(['make', '-s', '--no-print-directory', '-f', os.path.join(d, 'sets.mk'), 'CHIP={CHIP}', 'BDIR={MADE}', 'PAIR_DIR={PAIR}'], capture_output=True,
                       text=True, env={k: v for k, v in os.environ.items() if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL')})
    got = p.stdout.splitlines()
    want = [' '.join('%s=%s' % (v, ' '.join(ps)) for v, ps in G.lists(real, w.split()).items()) for w in SETS]
    wrong = [w for w, x, y in zip(SETS, got, want) if x != y]
    check('make reads the lists of lists(), %d sets of words' % len(SETS), len(got) == len(SETS) and not wrong, (len(got), wrong[:4], p.stderr))
plain, mem, both = (set(G.lists(real, ('rl6432 hwdim ' + w).split())['CSRCS']) for w in ('', 'framemem', 'framemem hdmi2'))
check('a part of the board brings its own files: the frame memory, the second HDMI connector', plain < mem < both
      and {'svc/svc_mem.c', 'ip/mem/frame_mem.c'} <= mem - plain and all('port3' in p or 'hdmi2' in p or 'ddc_second' in p for p in both - mem), (mem - plain, both - mem))
try:
    G.lists(real, ['rl6492', 'mem'])
    check('a word that is none: refused', False)
except G.TableError as e:
    check('a word that is none: refused', 'mem' in str(e), e)

print('test_gen_modules: %s' % ('PASS' if not fails else '%d FAIL' % fails))
sys.exit(1 if fails else 0)
