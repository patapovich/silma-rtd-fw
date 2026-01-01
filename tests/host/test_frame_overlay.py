#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/frame_overlay.py on small made-up modules in the form of the compiler's assembly: functions that are
never active together get the same bytes, a function lies behind the longest chain of its callers, what a handler reaches has
places of its own, state and static locals stay; and every rule refuses the image it is for (pointer call, circle, unknown
target, a call while parameters wait, a parameter nobody takes, a function of the main loop and of a handler, a local read
before it is written, the address of a local handed on)."""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOL = os.path.join(ROOT, 'tools', 'frame_overlay.py')
fails = 0


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail).strip()[-900:].replace('\n', '\n      ')))
    fails += 0 if ok else 1


def fn(name, code, xdata=(), data=(), bits=()):
    """one function: its frame objects (name, bytes) per area, and its code"""
    return {'name': name, 'code': code, 'XSEG': xdata, 'DSEG': data, 'BSEG': bits}


def module(name, fns, state=(), more=''):
    """the assembly of a compiled module; more = lines behind the code"""
    out = ['\t.module %s' % name] + ['\t.globl _%s' % f['name'] for f in fns]
    out += ['\t.globl %s' % n for f in fns for a in ('XSEG', 'DSEG', 'BSEG') for n, _ in f[a] if '_PARM_' in n]
    for a, attr in (('DSEG', 'DATA'), ('BSEG', 'BIT'), ('XSEG', 'XDATA')):
        out.append('\t.area %s    (%s)' % (a, attr))
        for n, s in list(state if a == 'XSEG' else ()) + [x for f in fns for x in f[a]]:
            out += ['%s:' % n, '\t.ds %d' % s]
    out.append('\t.area CSEG    (CODE)')
    for f in fns:
        out.append(";Allocation info for local variables in function '%s'" % f['name'])
        out += [";x             Allocated with name '%s'" % n for a in ('XSEG', 'DSEG', 'BSEG') for n, _ in f[a]]
        out += [';\tsrc/%s.c:1: x' % name, '_%s:' % f['name']] + ['\t' + ln if not re.match(r'^\d+\$:|\.', ln) else ln for ln in f['code'].split('\n')]
    return '\n'.join(out + [more, '\t.area CABS    (ABS,CODE)', ''])


def put(sym):
    return 'mov\tdptr,#%s\nmovx\t@dptr,a\n' % sym


def get(sym):
    return 'mov\tdptr,#%s\nmovx\ta,@dptr\n' % sym


def banked(sym):
    return 'mov\tr0,#%s\nmov\tr1,#(%s >> 8)\nmov\tr2,#(%s >> 16)\nlcall\tsdcc_banked_call\n' % (sym, sym, sym)


# main > f > h, main > g > h, the handler tick > t; f waits for no one
H = fn('h', put('_h_v_1_2') + get('_h_PARM_2') + get('_h_v_1_2') + 'ret', [('_h_PARM_2', 1), ('_h_v_1_2', 2)])
F = fn('f', put('_f_a_1_1') + put('_h_PARM_2') + 'lcall\t_h\n' + get('_f_a_1_1') + 'setb\t_f_sloc0_1_0\nmov\t_f_sloc1_1_0,a\nret',
       [('_f_a_1_1', 5)], [('_f_sloc1_1_0', 2)], [('_f_sloc0_1_0', 1)])
G = fn('g', put('_g_b_1_1') + put('_h_PARM_2') + banked('_h') + get('_g_b_1_1') + 'clr\t_g_sloc0_1_0\nmov\t(_g_sloc1_1_0 + 1),a\nret',
       [('_g_b_1_1', 3)], [('_g_sloc1_1_0', 2)], [('_g_sloc0_1_0', 1)])
MAIN = fn('main', 'lcall\t_f\nlcall\t_g\nlcall\t___mulint\nret')
T = fn('t', put('_t_c_1_1') + get('_t_c_1_1') + 'ret', [('_t_c_1_1', 4)])
TICK = fn('tick', 'push\tacc\nlcall\t_t\npop\tacc\nreti')
SRC = 'void h(void)\n{\n\tuint8_t v;\n}\n'


def run(mods, src=None, allow='', out=True):
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(os.path.join(d, 'cc'))
        os.makedirs(os.path.join(d, 'src'))
        for n, t in mods.items():
            with open(os.path.join(d, 'cc', n + '.asm'), 'w') as fh:
                fh.write(t)
            with open(os.path.join(d, 'src', n + '.c'), 'w') as fh:
                fh.write((src or {}).get(n, SRC))
        for n, t in (('allow', allow), ('lib', '!<arch>\nA OSEG size 4 flags 4 addr 0\nA OSEG size 2 flags 4 addr 0\n')):
            with open(os.path.join(d, n), 'w') as fh:
                fh.write(t)
        p = subprocess.run([sys.executable, '-B', TOOL, '--in', 'cc', '--allow', 'allow', '--lib', 'lib', '--out', 'obj', '--as', 'true', '--inc', '.'] +
                           list(mods), cwd=d, capture_output=True, text=True)
        files = {}
        if os.path.isdir(os.path.join(d, 'obj')):
            for n in os.listdir(os.path.join(d, 'obj')):
                with open(os.path.join(d, 'obj', n)) as fh:
                    files[n] = fh.read()
        return p.returncode, p.stdout + p.stderr, files


def places(files):
    return {r[2]: (r[3], int(r[4])) for r in (ln.split('\t') for ln in files.get('frames.txt', '').split('\n')) if len(r) == 6}


GOOD = {'a': module('a', [MAIN, F, G], [('_state', 7)]), 'b': module('b', [H, T, TICK])}
rc, say, files = run(GOOD)
at = places(files)
want = {'_f_a_1_1': 0, '_g_b_1_1': 0, '_h_PARM_2': 5, '_h_v_1_2': 6, '_t_c_1_1': 8}
check('places by the call graph', rc == 0 and {n: at.get(n, ('', -1))[1] for n in want} == want, say + str(at))
check('internal RAM behind the library, bits', at.get('_f_sloc1_1_0') == ('internal RAM', 4) and at.get('_g_sloc1_1_0') == ('internal RAM', 4) and
      at.get('_f_sloc0_1_0') == at.get('_g_sloc0_1_0') == ('bits', 0), at)
a, b = files.get('a.asm', ''), files.get('b.asm', '')
check('state stays, the frame leaves its area', re.search(r'\.area XSEG .*\n_state:\n\t\.ds 7\n\t\.area CSEG', a) is not None, a)
check('the frame in the overlaid area', '\t.area XFRAME  (OVR,XDATA)\n\t.ds 5\n_h_PARM_2:\n\t.ds 1\n_h_v_1_2:\n\t.ds 2\n' in b, b)
check('bits by the shared block', '\tsetb\t(__frame_bits + 0)' in a and '\t.globl __frame_bits' in a and '_f_sloc0_1_0:' not in a and
      '\t.ds 1\n' in files.get('frame_bits.asm', ''), a)


def code(text):
    return [ln for ln in text.split('.area CSEG')[-1].split('\n') if ln.startswith('\t') and not ln.startswith('\t.') and '_sloc0_' not in ln and '__frame_bits' not in ln]


check('no other instruction changes', all(code(files.get(n + '.asm', '')) == code(GOOD[n]) for n in GOOD), a)
rc, say, files = run(GOOD, {'b': 'void h(void)\n{\n\tstatic uint8_t XDATA v;\n}\n'})
check('a static local stays where it was', rc == 0 and '_h_v_1_2' not in places(files) and '\t.area XSEG    (XDATA)\n_h_v_1_2:\n' in files['b.asm'], say)
rc, say, files = run(GOOD, {'b': 'void h(void)\n{\n\tstatic uint16_t w = 0, v;\n}\n'})
check('the second name of a static declaration too', rc == 0 and '_h_v_1_2' not in places(files), say)
for what, decl in (('behind a brace on its line', '\t{ static volatile uint8_t XDATA * XDATA v; *v = 1u; }'),
                   ('behind another word', '\tconst static uint8_t v;'),
                   ('with brackets before the name', '\tstatic uint8_t (*v)(void);'),
                   ('behind a list of values', '\tstatic uint8_t w[2] = {1u, 2u}, v;')):
    rc, say, files = run(GOOD, {'b': 'void h(void)\n{\n%s\n}\n' % decl})
    check('a static local %s' % what, rc == 0 and '_h_v_1_2' not in places(files), say)
rc, say, files = run(GOOD, {'b': 'static uint8_t v;\nvoid h(void)\n{\n\tuint8_t v;\n}\n'})
check('a static of the file with the name of a local: the local is shared', rc == 0 and '_h_v_1_2' in places(files), say)
SWITCH = 'clr\ta\njmp\t@a+dptr\n00110$:\n.db\t00101$\n.db\t00102$\n00111$:\n.db\t00101$>>8\n.db\t00102$>>8\n00101$:\n' + put('_s_v_1_1') + get('_s_v_1_1') + '00102$:\nret'
rc, say, files = run({'a': module('a', [fn('main', 'lcall\t_s\nret'), fn('s', SWITCH, [('_s_v_1_1', 1)])])})
check('the jump of a switch is no pointer', rc == 0, say)

HANDS = 'mov\tr7,dph\nmov\tr6,dpl\nret'
for name, kind, mods in (
        ('a call through a pointer', 'POINTER', [fn('main', 'mov\tdptr,#0x1234\nlcall\tsdcc_banked_call\nret')]),
        ('a function whose address is a value', 'POINTER', [fn('main', 'mov\ta,#_f\nmov\tr7,a\nret'), fn('f', 'ret')]),
        ('a function whose address is in DPTR', 'POINTER', [fn('main', 'mov\tdptr,#_f\nclr\ta\njmp\t@a+dptr'), fn('f', 'ret')]),
        ('a jump to an address it reckons', 'POINTER', [fn('main', 'mov\tdpl,r6\nmov\tdph,r7\nclr\ta\njmp\t@a+dptr')]),
        ('a circle', 'CYCLE', [fn('main', 'lcall\t_f\nret'), fn('f', 'lcall\t_g\nret'), fn('g', 'ljmp\t_f')]),
        ('a function that calls itself', 'CYCLE', [fn('main', 'lcall\t_f\nret'), fn('f', 'lcall\t_f\nret')]),
        ('an unknown routine', 'TARGET', [fn('main', 'lcall\t_printf\nret')]),
        ('a call while parameters wait', 'WAITING', [fn('main', put('_h_PARM_2') + 'lcall\t_f\nlcall\t_h\nret'), fn('f', 'ret'), H]),
        ('the same through a branch', 'WAITING', [fn('main', put('_h_PARM_2') + 'jz\t00101$\nlcall\t_f\n00101$:\nlcall\t_h\nret'), fn('f', 'ret'), H]),
        ('a parameter that nobody takes', 'STRAY', [fn('main', put('_h_PARM_2') + 'jz\t00101$\nlcall\t_h\n00101$:\nret'), H]),
        ('a function of the main loop and of a handler', 'SHARED', [fn('main', 'lcall\t_t\nret'), T, TICK]),
        ('a local that no path wrote', 'UNSET', [fn('main', get('_main_v_1_1') + 'ret', [('_main_v_1_1', 1)])]),
        ('a local that one path did not write', 'UNSET', [fn('main', 'jz\t00101$\n' + put('_main_v_1_1') + '00101$:\n' + get('_main_v_1_1') + 'ret', [('_main_v_1_1', 1)])]),
        ('a bit that no path wrote', 'UNSET', [fn('main', 'mov\tc,_main_sloc0_1_0\nret', bits=[('_main_sloc0_1_0', 1)])]),
        ('the address of a local for a function', 'ADDRESS', [fn('main', 'mov\tdptr,#_main_v_1_1\nlcall\t_f\nret', [('_main_v_1_1', 4)]), fn('f', HANDS)]),
        ('the address of a local in a variable', 'ADDRESS', [fn('main', 'mov\tr6,#_main_v_1_1\nmov\tr7,#(_main_v_1_1 >> 8)\nret', [('_main_v_1_1', 4)])])):
    rc, say, files = run({'a': module('a', mods)})
    kinds = set(re.findall(r'^frame_overlay: ([A-Z]+) ', say, re.M))
    check('refused: ' + name, rc != 0 and kinds == {kind} and not files, 'rc %d %s\n%s' % (rc, sorted(files), say))
rc, say, files = run({'a': module('a', [MAIN, F, G]), 'b': module('b', [H], more='\t.area CONST   (CODE)\n_table:\n\t.dw\t_h')})
check('refused: a table of functions', rc != 0 and 'POINTER' in say, say)
HANDED = {'a': module('a', [fn('main', 'mov\tdptr,#_main_v_1_1\nlcall\t_f\nret', [('_main_v_1_1', 4)]), fn('f', HANDS)])}
rc, say, files = run(HANDED, allow='# a list\na main f() does not keep it\n')
check('a function of the list may hand on an address', rc == 0, say)
rc, say, files = run(HANDED, allow='a main\n')
check('a line of the list needs its reason', rc != 0 and 'REASON' in say, say)
print('test_frame_overlay: %s' % ('FAIL %d' % fails if fails else 'ok'))
sys.exit(1 if fails else 0)
