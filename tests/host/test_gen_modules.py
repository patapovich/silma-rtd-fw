#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gen_modules.py (the module table spec/build/modules.tsv -> mk/modules.mk): the committed
mk/modules.mk is fresh; on made-up tables: variant conditions (all, debug, !dp, blpwm = no LAB and the RUN clock, debug !lab, coretest /
!coretest = the core test builds and the others), link order =
row order, area overrides with the last matching condition winning, hicode / hicode-code / hiconst, assembler rows
in ASRCS; refused: a second row of one file, an unknown area, an unknown condition, an override without COND: AREA,
an assembler file outside the main area, a missing why, a wrong header, !l1b, l1b in an area override; layout l1b rows
are only in the l1b lists and render as += under ifeq ($(LAYOUT),l1b) in their configurations' blocks; --check finds a
stale mk file; aout / dac / dout follow AUDIO of the board; every build configuration of the real table (both layouts) links its vectors first and puts no file in
two areas."""
import os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import gen_modules as G  # noqa: E402

GEN = os.path.join(ROOT, 'tools', 'gen_modules.py')
HEAD = 'path\tarea\tvariants\twhy\n'
fails = 0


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
    rel, dbg, lab, dp, dpx = (G.lists(rows, k) for k in ('release', 'debug', 'lab', 'dp', 'dp-xtal'))
    check('release lists (blpwm: release has the backlight PWM)', rel['CSRCS'] == ['a.c', 'b.c', 'c.c', 'd.c']
          and rel['BANK1_SRCS'] == ['b.c'] and rel['HICODE_SRCS'] == ['c.c'] and rel['HICONST_SRCS'] == ['d.c']
          and rel['ASRCS'] == ['kernel/vectors.s', 'k.s'], rel)
    xt = G.lists(rows, 'xtal')
    check('xtal: no blpwm', xt['CSRCS'] == ['a.c', 'b.c', 'c.c'] and xt['ASRCS'] == ['kernel/vectors.s'], xt)
    check('debug: override, blpwm, debug !lab', dbg['CSRCS'] == ['a.c', 'b.c', 'c.c', 'd.c', 'e.c']
          and dbg['HICODE_SRCS'] == ['b.c', 'c.c'] and dbg['HICONST_SRCS'] == ['b.c', 'd.c']
          and dbg['BANK5_SRCS'] == ['e.c'] and dbg['ASRCS'] == ['kernel/vectors.s', 'k.s'], dbg)
    check('lab: no blpwm, no debug !lab row', lab['CSRCS'] == ['a.c', 'b.c', 'c.c', 'chip/{CHIP}/f.c']
          and lab['ASRCS'] == ['kernel/vectors.s'], lab)
    check('dp: the last matching override wins', dp['BANK5_SRCS'] == ['b.c', 'e.c'] and 'c.c' not in dp['CSRCS']
          and dp['HICODE_SRCS'] == [], dp)
    check('dp-xtal: no blpwm', 'd.c' not in dpx['CSRCS'] and dpx['ASRCS'] == ['kernel/vectors.s'], dpx)
    rdp = G.lists(rows, 'release-dp')
    check('release-dp: dp rows, no debug rows, blpwm', rdp['CSRCS'] == ['a.c', 'b.c', 'd.c']
          and rdp['BANK5_SRCS'] == ['b.c'] and rdp['HICONST_SRCS'] == ['d.c']
          and rdp['ASRCS'] == ['kernel/vectors.s', 'k.s'], rdp)
    ct = G.read_table(table(d, ''.join([
        'kernel/vectors.s\tmain\tall\tfirst\n',
        'on.s\tmain\tcoretest\tx\n',
        'off.s\tmain\t!coretest\tx\n'])))
    check('coretest: debug and debug-xtal only, !coretest every other build',
          all(G.lists(ct, k)['ASRCS'] == ['kernel/vectors.s', 'on.s' if k in ('debug', 'debug-xtal', 'debug-dout', 'debug-linein', 'debug-none', 'debug-hwpwm') else 'off.s']
              for k in G.KEYS), [(k, G.lists(ct, k)['ASRCS']) for k in G.KEYS])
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
    vga = [r for k in G.KEYS for r in G.lists(real, k)['CSRCS'] if r.startswith('ip/vga/') and 'vga' not in k]
    dbg = G.lists(real, 'debug-none-vga')['CSRCS']
    mute, loud = (G.lists(real, k)['CSRCS'] for k in ('release-none-vga', 'release-vga'))
    # the parts that need the audio output: its own, the EDID features, the deep colour path (lib/deep_image.h), the word
    # of the source on variable refresh (lib/vary_image.h)
    need = ('audio', 'edid_feat', 'ddc_feat', 'mac_deep', 'mac_vary', 'deep_clk', 'sclk_pll')
    check('a board without audio: the release image has no audio module and every other one of the image with audio but the deep colour path',
          not any('audio' in r for r in mute) and [r for r in loud if r not in mute] and all(any(n in r for n in need) for r in loud if r not in mute),
          [r for r in loud if r not in mute] + [r for r in mute if 'audio' in r])
    check('the analog input: its driver in the two VGA=1 images only, without the parts of the bench, '
          'whose room it takes', not vga and 'ip/vga/in_vga.c' in G.lists(real, 'release-vga')['CSRCS'] and 'ip/vga/vga_auto.c' in dbg
          and not any('_ir.c' in r or '_cec.c' in r for r in dbg), (vga, dbg[-14:]))
    check('the backlight by the board or the build: one method in an image, the red LED PWM not beside the backlight on it',
          [G.lists(bl, k)['CSRCS'] for k in ('release', 'release-hwpwm', 'dp-hwpwm', 'lab', 'rl6432-release-hwpwm')]
          == [['soft.c', 'red.c'], ['hw.c'], ['hw.c'], ['red.c'], ['hw.c']], [(k, G.lists(bl, k)['CSRCS']) for k in G.KEYS])
    check('a second chip: its own modules, no bench extras; the first chip as before',
          [G.lists(ch, k)['CSRCS'] for k in ('release', 'debug', 'lab', 'rl6432-release-hwpwm', 'rl6432-debug-none-hwpwm')]
          == [['one.c'], ['one.c', 'bench.c'], ['one.c'], ['two.c'], ['two.c']], [(k, G.lists(ch, k)['CSRCS']) for k in G.KEYS])
    cmk = os.path.join(d, 'chip.mk')
    open(cmk, 'w').write(G.render(ch, 'spec/build/t.tsv') + '\n$(info $(sort $(CSRCS)) $(MODULES_EXTRAS))\nall: ;\n')
    for args, want in ((('CHIP=rl6492', 'AUDIO=dac', 'BACKLIGHT=soft-pwm'), 'bench.c one.c 1'), (('CHIP=rl6432', 'AUDIO=none', 'BACKLIGHT=hw-pwm'), 'two.c 0')):
        p = subprocess.run(['make', '-s', '--no-print-directory', '-f', cmk, 'DEBUG=1', 'SILMA_LAB=0', 'SILMA_DP=0', 'SILMA_CLK_RUN=1',
                            'SILMA_BL_PWM=1', 'LAYOUT=l0', *args], capture_output=True, text=True,
                           env={k: v for k, v in os.environ.items() if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL')})
        check('make picks the lists by %s' % ' '.join(args), p.stdout.strip() == want, (p.stdout, p.stderr))
    mk = G.render(rows, 'spec/build/t.tsv')
    check('render: placeholders and one block per configuration', '\tchip/$(CHIP)/f.c' in mk
          and all('ifeq ($(MODULES_KEY),%s)' % k in mk for k in G.KEYS), mk[:300])

    lr = G.read_table(table(d, ''.join([
        'kernel/vectors.s\tmain\tall\tfirst\n',
        'a.c\tmain\tall\tx\n',
        'u.c\tbank6\tl1b !dp\tx\n',
        'v.c\tbank6 | debug: bank5\tl1b debug\tx\n'])))
    l0r, l1r, l1d, l1p = (G.lists(lr, 'release'), G.lists(lr, 'release', True), G.lists(lr, 'debug', True),
                          G.lists(lr, 'release-dp', True))
    check('l1b rows only in the l1b lists', l0r['CSRCS'] == ['a.c'] and l1r['CSRCS'] == ['a.c', 'u.c']
          and l1r['BANK6_SRCS'] == ['u.c'] and l1d['BANK6_SRCS'] == ['u.c'] and l1d['BANK5_SRCS'] == ['v.c']
          and l1p['CSRCS'] == ['a.c'], (l0r, l1r, l1d, l1p))
    lmk = G.render(lr, 'spec/build/t.tsv')
    blk = lmk.split('ifeq ($(MODULES_KEY),debug)')[1].split('MODULES_BL_PWM')[0]
    dpb = lmk.split('ifeq ($(MODULES_KEY),release-dp)')[1].split('MODULES_BL_PWM')[0]
    check('render: l1b rows as += under ifeq ($(LAYOUT),l1b), none where no row applies',
          'ifeq ($(LAYOUT),l1b)\nCSRCS += \\\n\tu.c \\\n\tv.c\n' in blk and 'BANK5_SRCS += \\\n\tv.c\n' in blk
          and 'LAYOUT' not in dpb, blk)
    st = G.read_table(table(d, ''.join([
        'kernel/vectors.s\tmain\tall\tfirst\n',
        'on.s\tmain\tcoretest\tx\n',
        'off.s\tmain\t!coretest\tx\n',
        's.c\tbank5\tstudy\tx\n',
        'm.c\tbank6 | study: bank7\tdebug !lab !dp\tx\n',
        'k.c\tbank5\tall\tx\n',
        'u.c\tbank7\tl1b !dp !lab\tx\n'])))
    s0, s1 = G.lists(st, 'debug'), G.lists(st, 'debug', True)
    check('study: DEBUG without LAB and DP, in layout l0 only', [k for k in G.KEYS if 's.c' in G.lists(st, k)['CSRCS']]
          == ['debug', 'debug-xtal', 'debug-dout', 'debug-linein', 'debug-none', 'debug-hwpwm'] and not any('s.c' in G.lists(st, k, True)['CSRCS'] for k in G.KEYS))
    check('study: a layout removes and moves modules', s0['CSRCS'] == ['s.c', 'm.c', 'k.c'] and s0['BANK7_SRCS'] == ['m.c']
          and s1['CSRCS'] == ['m.c', 'k.c', 'u.c'] and s1['BANK6_SRCS'] == ['m.c'] and s1['BANK7_SRCS'] == ['u.c']
          and s1['ASRCS'] == ['kernel/vectors.s', 'off.s'], (s0, s1))
    # make itself reads the rendered block: each list of layout l1b holds the files of lists()
    smk = os.path.join(d, 'study.mk')
    open(smk, 'w').write(G.render(st, 'spec/build/t.tsv') + '\n$(foreach v,CSRCS ASRCS BANK5_SRCS BANK6_SRCS BANK7_SRCS,'
                         '$(info $(v)=$(sort $($(v)))))\nall: ;\n')
    for lay, want in (('l0', s0), ('l1b', s1)):
        p = subprocess.run(['make', '-s', '--no-print-directory', '-f', smk, 'DEBUG=1', 'SILMA_LAB=0', 'SILMA_DP=0', 'SILMA_CLK_RUN=1',
                            'SILMA_BL_PWM=1', 'BACKLIGHT=soft-pwm', 'AUDIO=dac', 'LAYOUT=' + lay], capture_output=True, text=True,
                           env={k: v for k, v in os.environ.items() if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL')})
        got = dict(ln.split('=', 1) for ln in p.stdout.splitlines() if '=' in ln)
        check('study: make reads the lists of layout %s' % lay, got == {v: ' '.join(sorted(want[v])) for v in got}
              and len(got) == 5, (got, p.stderr))
    check('!l1b refused', refused(d, 'a.c\tmain\t!l1b\tx\n', '!l1b'))
    check('!l1b in an override refused', refused(d, 'a.c\tmain | !l1b: bank6\tall\tx\n', 'area override'))
    ov = G.read_table(table(d, 'a.c\tbank7 | l1b dp: bank5\tall\tx\n'))
    check('l1b in an override: the module moves in that layout only', [G.lists(ov, k, y)[v] for k, y, v in (
        ('dp', False, 'BANK7_SRCS'), ('dp', True, 'BANK5_SRCS'), ('dp', True, 'BANK7_SRCS'), ('debug', True, 'BANK7_SRCS'))]
        == [['a.c'], ['a.c'], [], ['a.c']])
    check('l1b in an override: what mk/modules.mk changes', G.layout_changes(ov, 'dp') ==
          {'BANK5_SRCS': ([], ['a.c']), 'BANK7_SRCS': (['a.c'], [])} and not G.layout_changes(ov, 'debug'))
    a7 = G.read_table(table(d, 'kernel/vectors.s\tmain\tall\tfirst\na.c\tbank6 | debug: bank7\tall\tx\nw.c\tbank7\tl1b !dp\tx\n'))
    check('bank7 row of every layout: in the layout l0 lists, the l1b row after it', G.lists(a7, 'debug')['BANK7_SRCS'] == ['a.c']
          and G.lists(a7, 'debug', True)['BANK7_SRCS'] == ['a.c', 'w.c'] and G.lists(a7, 'release')['BANK7_SRCS'] == [],
          G.lists(a7, 'debug', True))
    b7 = G.read_table(table(d, 'kernel/vectors.s\tmain\tall\tfirst\nw.c\tbank7\tl1b !dp\tx\n'))
    check('bank7 l1b row: BANK7_SRCS of the l1b lists only', G.lists(b7, 'debug', True)['BANK7_SRCS'] == ['w.c']
          and G.lists(b7, 'debug')['BANK7_SRCS'] == [] and 'BANK7_SRCS += \\\n\tw.c\n' in G.render(b7, 'spec/build/t.tsv'),
          G.lists(b7, 'debug', True))
    au = G.read_table(table(d, 'kernel/vectors.s\tmain\tall\tfirst\ns.c\tbank7\taout\tx\na.c\tbank7\taout dac\tx\nd.c\tbank7\taout dout\tx\nl.c\tbank7\tlinein\tx\n'
                                'm.c\tbank1\taudio\tx\nn.c\tbank1\t!dp !audio\tx\n'))
    want = {'debug': ['s.c', 'a.c', 'm.c'], 'debug-dout': ['s.c', 'd.c', 'm.c'], 'debug-linein': ['s.c', 'a.c', 'l.c', 'm.c'], 'debug-none': ['n.c'], 'dp': ['s.c', 'a.c'],
            'lab': ['n.c'], 'release': ['s.c', 'a.c', 'm.c'], 'release-dp': ['s.c', 'a.c']}
    check('audio rows by the kind of output', all(G.lists(au, k)['CSRCS'] == v for k, v in want.items()),
          {k: G.lists(au, k)['CSRCS'] for k in want})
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
for k, lay in ((k, lay) for k in G.KEYS for lay in (False, True)):
    ls = G.lists(real, k, lay)
    areas = [p for v in ('BANK1_SRCS', 'BANK2_SRCS', 'BANK3_SRCS', 'BANK4_SRCS', 'BANK5_SRCS', 'BANK6_SRCS') for p in ls[v]]
    hic = set(ls['HICODE_SRCS']) | set(ls['HICONST_SRCS'])
    ok = ls['ASRCS'][:1] == ['kernel/vectors.s'] and len(areas) == len(set(areas)) and not (hic & set(areas))
    check('real table, %s%s: vectors first, one area per file' % (k, ' l1b' if lay else ''), ok, ls['ASRCS'][:2])

print('test_gen_modules: %s' % ('PASS' if not fails else '%d FAIL' % fails))
sys.exit(1 if fails else 0)
