#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Refusals of tools/gen_seq.py: a scratch copy of spec/ gets one sequence file of planted steps and one table per
step; every planted step must be refused with its rule id and step named, the accepted ones must encode as written."""
import concurrent.futures
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HDR = ('step', 'op', 'target', 'mask', 'value', 'wait', 'value_kind', 'name', 'note',
       'atomic_group', 'max_gap_us', 'ctx', 'key', 'param', 'err')

# step, op, target, mask, value, wait, value_kind, atomic_group, max_gap_us, ctx, key, param, err, expected rule
CASES = [
    ('1', 'W', 'MCU:0xFF2E', '-', '0x18', '-', 'const', '-', '-', 'main', 'MCU.FF2E', '-', '-', 'SEQ-NW'),
    ('2', 'RMW', 'P9D:0x9DA3', '0xE0', '0x20', '-', 'const', '-', '-', 'main', 'P9D.A3', '-', '-', 'SEQ-NW'),
    ('3', 'W', 'MCU:0xFE21', '-', '0x00', '-', 'const', '-', '-', 'main', 'MCU.FE21', '-', '-', 'SEQ-NW'),
    ('4', 'W', 'MCU:0xFF65', '-', '0x00', '-', 'const', '-', '-', 'main', 'MCU.FF65', '-', '-', 'SEQ-FLASH'),
    ('5', 'W', 'MCU:0xFFED', '-', '0x00', '-', 'const', '-', '-', 'main', 'MCU.FFED', '-', '-', 'SEQ-CLK'),
    ('6', 'SFR', 'SFR (0xA8)', '-', '0x00', '-', 'const', '-', '-', 'main', '-', '-', '-', 'SEQ-CORE'),
    ('7', 'W', 'P9D:0x9D61', '-', '0xE3', '-', 'const', '-', '-', 'any', 'P9D.61', '-', '-', 'SEQ-CTX'),
    ('8', 'W', 'P9D:0x9D61', '-', '0xE3', '-', 'const', 'ea0', '-', 'main', 'P9D.61', '-', '-', 'SEQ-TIMING'),
    ('9', 'W', 'P9D:0x9D61', '-', '0xE3', '-', 'const', '-', '5', 'main', 'P9D.61', '-', '-', 'SEQ-TIMING'),
    ('10', 'W', 'P9D:0x9D61', '-', '0xE3', '-', 'read-derived', '-', '-', 'main', 'P9D.61', '-', '-', 'SEQ-KIND'),
    ('11', 'W', 'P9C:0x9CB7', '-', '0x08', '-', 'profile', '-', '-', 'main', 'P9C.B7', '-', '-', 'SEQ-PARAM'),
    ('12', 'W', 'P9D:0x9D61', '-', '0xE3', '-', 'const', '-', '-', 'main', 'P9D.60', '-', '-', 'SEQ-KEY'),
    ('13', 'W', 'P9D:0x9D61', '-', '0xE3', '-', 'const', '-', '-', 'main', '-', '-', '-', 'SEQ-KEY'),
    ('14', 'W', 'P9C:0x9C71', '-', '0xFE', '-', 'const', '-', '-', 'main', 'P9C.71', '-', '-', 'SEQ-ACCESS'),
    ('15', 'POLL', 'P9C:0x9C70', '0x04', '0x04', '50 ms', 'const', '-', '-', 'main', 'P9C.70', '-', '-', 'SEQ-WAIT'),
    ('16', 'CALL', 'dptx_init', '-', '-', '-', 'const', '-', '-', 'main', '-', '-', '-', 'SEQ-OP'),
    ('17', 'W', 'P9D:0x9D61, P9D:0x9D62', '-', '0xE3', '-', 'const', '-', '-', 'main', 'P9D.61', '-', '-',
     'SEQ-TARGET'),
    ('18', 'W', 'MCU:0xFFEA', '-', '0x00', '-', 'const', '-', '-', 'main', 'MCU.FFEA', '-', '-', 'SEQ-NW'),
    # an rmw rule: a whole-byte write, a wider mask and another value stay refused; a register of the range alone too
    ('22', 'W', 'P10:0x1045', '-', '0x00', '-', 'const', '-', '-', 'main', 'P10.45', '-', '-', 'SEQ-NW'),
    ('23', 'RMW', 'P10:0x1045', '0x07', '0x00', '-', 'const', '-', '-', 'main', 'P10.45', '-', '-', 'SEQ-NW'),
    ('24', 'RMW', 'P10:0x1045', '0x01', '0x01', '-', 'const', '-', '-', 'main', 'P10.45', '-', '-', 'SEQ-NW'),
    ('25', 'RMW', 'P10:0x100C', '0x01', '0x00', '-', 'const', '-', '-', 'main', 'P10.0C', '-', '-', 'SEQ-NW'),
    ('21', 'W', 'MCU:0xFF26', '-', '0x00', '-', 'const', '-', '-', 'main', 'MCU.FF26', '-', '-', 'SEQ-ISR'),
    ('19', 'W', 'P9D:0x9D61', '-', '0x1E3', '-', 'const', '-', '-', 'main', 'P9D.61', '-', '-', 'SEQ-VALUE'),
    ('20', 'WAIT', '-', '-', '-', 'about a while', 'const', '-', '-', 'main', '-', '-', '-', 'SEQ-WAIT'),
]
GOOD = [
    ('30', 'W', 'P9C:0x9CB7', '-', '0x08', '-', 'profile', '-', '-', 'main', 'P9C.B7', 'htotal_hi', '-', 'WP'),
    ('31', 'POLL', 'P9C:0x9C70', '0x04', '0x04', '50 ms', 'const', '-', '-', 'main', 'P9C.70', '-', '0x21', 'POLL'),
    ('32', 'WAIT', '-', '-', '-', '>= 10 us', 'const', '-', '-', 'main', '-', '-', '-', 'WAIT_US'),
    ('33', 'WAIT', '-', '-', '-', '>= 45 ms', 'const', '-', '-', 'main', '-', '-', '-', 'WAIT_MS'),
    ('34', 'RMW', 'P9D:0x9DA0', '0x01', '0x01', '-', 'const', '-', '-', 'main', 'P9D.A0.en', '-', '-', 'RMW'),
    ('35', 'RMW', 'P10:0x1045', '0x01', '0x00', '-', 'const', '-', '-', 'main', 'P10.45', '-', '-', 'RMW'),
]


# the same rows for a board with the other chip (the manifest in its own folder): (step, op, target, mask, value, key),
# then the rule that refuses it (a str) or the address and value it has to carry over to
OTHER = ('rtd2556t_97', 'rl6432')
CARRY = [
    ('40', 'W', 'P02:0x02BA', '-', '0x05', 'P02.BA', (0x71BA, 5)),           # the receiver has another page there
    ('41', 'RMW', 'P9D:0x9DA0', '0x01', '0x01', 'P9D.A0.en', (0x9DA0, 1)),   # same place
    ('42', 'W', 'P9C:0x9CB6', '-', '0x80', 'P9C.B6', (0x9CB6, 0x80)),        # one field here, three there
    ('43', 'W', 'P9C:0x9CB6', '-', '0x08', 'P9C.B6', 'SEQ-CARRY'),           # ... and a reserved bit
    ('44', 'RMW', 'P02:0x0238', '0x01', '0x00', 'P02.38', 'SEQ-CARRY'),      # no such register
    ('45', 'RMW', 'P00:0x0093', '0x20', '0x20', 'P00.93', 'SEQ-CARRY'),      # reserved there
    ('46', 'W', 'P9C:0x9C71', '-', '0xFE', 'P9C.71', 'SEQ-ACCESS'),          # refused on the first chip already
]
TAGGED = len(HDR) == 17     # the columns that say where a value comes from; the published tables have none
# a file in the other chip's folder has that chip's keys: nothing is carried, the evidence stays; the first chip's key is refused
OWN = [
    ('50', 'W', 'P71:0x71BA', '-', '0x05', 'P71.BA', (0x71BA, 5)),
    ('51', 'W', 'P02:0x02BA', '-', '0x05', 'P02.BA', 'SEQ-KEY'),
]


def row(c):
    return '\t'.join(c[:7] + ('t', '-') + c[7:13])


def carried(tmp):
    """the rows of CARRY on the other chip -> list of what is wrong"""
    board, chip = OTHER
    bad = []
    shutil.copytree(os.path.join(ROOT, 'chip', chip), os.path.join(tmp, 'chip', chip))
    for name, whose, cases in (('zz_carry', 'rl6492', CARRY), ('zz_own', chip, OWN)):
        with open(os.path.join(tmp, 'spec', 'chip', whose, 'seq', name + '.tsv'), 'w') as f:
            f.write('\t'.join(HDR) + '\n')
            for s, op, target, mask, value, key, _ in cases:
                f.write(row((s, op, target, mask, value, '-', 'const', '-', '-', 'main', key, '-', '-')) + '\n')
    man = os.path.join(tmp, 'spec', 'chip', chip, 'seq', 'tables.tsv')
    # its own tables are out of this copy, so of the value rows only the one these steps need stays
    for n in os.listdir(os.path.dirname(man)):
        if n.startswith('tables_'):
            os.remove(os.path.join(os.path.dirname(man), n))
    vals = os.path.join(tmp, 'spec', 'chip', chip, 'field_values.tsv')
    with open(vals) as f:
        cols = f.readline().rstrip('\n').split('\t')
    need = {'key': 'P71.BA.tmds_rout_h', 'value': '0x05', 'tables': '*', 'class': 'open', 'expr': '-', 'right': 'factory'}
    with open(vals, 'w') as f:
        f.write('\t'.join(cols) + '\n' + '\t'.join(need.get(c, 'case') for c in cols) + '\n')
    env = dict(os.environ, SILMA_BOARD=board)
    js = os.path.join(tmp, 'carry.json')
    cmd = [sys.executable, os.path.join(ROOT, 'tools', 'gen_seq.py'), '--spec', os.path.join(tmp, 'spec'), '--out',
           os.path.join(tmp, 'chip', chip), '--json', js]
    for good in (False, True):
        rows = [c for c in CARRY + OWN if isinstance(c[-1], tuple) == good]
        with open(man, 'w') as f:
            f.write('table\tfile\tsteps\tnote\n' + ''.join('c%s\t%s\t%s\tcase\n' % (c[0], 'zz_own' if c in OWN else 'zz_carry', c[0]) for c in rows))
        p = subprocess.run(cmd, capture_output=True, text=True, env=env)
        if (p.returncode == 0) != good:
            bad.append('%s: %s run ended with %d: %s' % (chip, 'accepted' if good else 'refusal', p.returncode, p.stderr))
            continue
        for c in rows:
            if good:
                s = next(t for t in json.load(open(js))['tables'] if t['table'] == 'c' + c[0])['steps'][0]
                if (s['addr'], s['value']) != c[-1] or bool(s.get('evidence')) != (c in OWN and TAGGED):
                    bad.append('%s step %s: want 0x%04X = %d, evidence only with keys of its own; got %s' % ((chip, c[0]) + c[-1] + (s,)))
            elif 'step %s (table c%s): REFUSED %s' % (c[0], c[0], c[-1]) not in p.stderr:
                bad.append('%s step %s: want %s, got %s' % (chip, c[0], c[-1], p.stderr))
    twice = os.path.join(tmp, 'spec', 'chip', chip, 'seq', 'zz_carry.tsv')
    shutil.copy(os.path.join(tmp, 'spec', 'chip', 'rl6492', 'seq', 'zz_carry.tsv'), twice)
    p = subprocess.run(cmd, capture_output=True, text=True, env=env)
    if p.returncode == 0 or 'one name for two sequences' not in p.stderr:
        bad.append('%s: a name in the folders of both chips: want a refusal, got %s' % (chip, p.stderr))
    os.remove(twice)
    p = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_seq.py'), '--check'], capture_output=True, text=True, env=env)
    if p.returncode:
        bad.append('the committed tables of %s (make seq): %s' % (chip, p.stdout + p.stderr))
    return bad


def values(tmp, cmd):
    """field_values.tsv: each planted fault stops the run with its own words -> list of what is wrong"""
    d = os.path.join(tmp, 'spec', 'chip', 'rl6492')
    vals, inputs, regs = (os.path.join(d, n) for n in ('field_values.tsv', 'field_inputs.tsv', 'regs.tsv'))
    keep = {p: open(p, newline='').read() for p in (vals, inputs, regs)}
    lines = keep[vals].splitlines(True)
    comp = next(ln for ln in lines if '\tcomputed\t' in ln)
    named = next(ln for ln in lines if '\tnamed\t' in ln)
    opened = next(ln for ln in lines if '\topen\t' in ln)
    c = comp.split('\t')
    div = next(ln for ln in keep[inputs].splitlines(True) if ' / ' in ln)
    cases = [
        ('a value without a row', vals, opened, '', 'SEQ-VALUES'),
        ('a formula that gives another value', vals, comp, '\t'.join(c[:4] + [c[4] + ' + 1'] + c[5:]), ' is '),
        ('a formula with a hidden number', vals, comp, '\t'.join(c[:4] + [str(int(c[1], 0) + 100) + ' - 100'] + c[5:]), 'formula'),
        ('a division with a rest', inputs, div, div.replace(' / ', ' / 7 / '), 'formula'),
        ('a quantity named like a register', inputs, div, '\t'.join(['WDT_THR_L'] + div.split('\t')[1:]) + div, 'name of a register'),
        ('a name regs.tsv does not have', vals, named, named.replace('\tnamed\t', '\tnamed\tNO_'), 'SEQ-VALUES'),
        ('an open value called named', vals, opened, opened.replace('\topen\t-', '\tnamed\tSOME'), 'SEQ-VALUES'),
        ('a row no table uses', vals, opened, opened + opened.replace(opened.split('\t')[1], '0x01', 1), 'no table writes'),
        ('an unknown reason', vals, opened, opened.replace('\tfactory\t', '\tsurely\t'), 'right one of'),
    ]
    def one(k):
        """case k on its own view of spec/: links to the shared copy, one file of its own"""
        what, path, old, new, want = cases[k]
        spec, top = os.path.join(tmp, 'case%d' % k), os.path.join(tmp, 'spec')
        for sub, own in (('', 'chip'), ('chip', 'rl6492'), (os.path.join('chip', 'rl6492'), os.path.basename(path))):
            os.mkdir(os.path.join(spec, sub))
            for n in os.listdir(os.path.join(top, sub)):
                if n != own:
                    os.symlink(os.path.join(top, sub, n), os.path.join(spec, sub, n))
        with open(os.path.join(spec, 'chip', 'rl6492', os.path.basename(path)), 'w', newline='') as f:
            f.write(keep[path].replace(old, new, 1))
        p = subprocess.run([spec if x == top else x for x in cmd], capture_output=True, text=True)
        if old == new or p.returncode == 0 or want not in p.stderr:
            return '%s: want %r, got rc %d %s' % (what, want, p.returncode, p.stderr[-300:])
        print('ok refused %s' % what)
        return None

    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        return [x for x in pool.map(one, range(len(cases))) if x]


def main():
    tmp = tempfile.mkdtemp(prefix='test_gen_seq_')
    try:
        shutil.copytree(os.path.join(ROOT, 'spec'), os.path.join(tmp, 'spec'))
        for d in ('kernel', os.path.join('chip', 'rl6492')):
            shutil.copytree(os.path.join(ROOT, d), os.path.join(tmp, d))
        with open(os.path.join(tmp, 'spec', 'chip', 'rl6492', 'seq', 'zz_test.tsv'), 'w') as f:
            f.write('\t'.join(HDR) + '\n' + ''.join(row(c) + '\n' for c in CASES + GOOD))
        man = os.path.join(tmp, 'spec', 'chip', 'rl6492', 'seq', 'tables.tsv')
        real = open(man).read().split('\n', 1)     # its tables stay: field_values.tsv has a row for each of their values
        with open(man, 'w') as f:
            f.write('table\tfile\tsteps\tnote\n')
            f.write(''.join('t%s\tzz_test\t%s\tcase\n' % (c[0], c[0]) for c in CASES))
        cmd = [sys.executable, os.path.join(ROOT, 'tools', 'gen_seq.py'), '--spec', os.path.join(tmp, 'spec'),
               '--out', os.path.join(tmp, 'chip', 'rl6492')]
        p = subprocess.run(cmd, capture_output=True, text=True)
        bad = []
        if p.returncode == 0:
            bad.append('refusal run passed')
        for c in CASES:
            want = 'zz_test.tsv step %s (table t%s): REFUSED %s' % (c[0], c[0], c[-1])
            got = [ln.strip() for ln in p.stderr.splitlines() if 'step %s (table' % c[0] in ln]
            if not got or want not in got[0]:
                bad.append('case %s: want %s, got %s' % (c[0], c[-1], got))
            else:
                print('ok refused step %-3s %s' % (c[0], got[0].split('REFUSED ')[1][:70]))
        with open(man, 'w') as f:
            f.write(real[0] + '\ngood\tzz_test\t30-35\taccepted steps\n' + real[1])
        js = os.path.join(tmp, 'seq_tables.json')
        p = subprocess.run(cmd + ['--json', js], capture_output=True, text=True)
        if p.returncode:
            bad.append('accepted run failed: %s' % p.stderr.strip())
        else:
            t = json.load(open(js))['tables'][0]
            ops = [s['op'] for s in t['steps']]
            if ops != [c[-1] for c in GOOD] or t['params'] != ['htotal_hi']:
                bad.append('accepted run: ops %s params %s' % (ops, t['params']))
            subprocess.run(cmd + ['--check'], check=True, capture_output=True)
            print('ok accepted steps %s' % ' '.join(ops))
        bad += values(tmp, cmd)
        wrong = carried(tmp)
        if not wrong:
            print('ok %d steps on the other chip, its own tables fresh' % len(CARRY + OWN))
        bad += wrong
        if bad:
            print('FAIL test_gen_seq:\n  ' + '\n  '.join(bad))
            return 1
        print('PASS test_gen_seq (%d refusals, %d accepted steps)' % (len(CASES), len(GOOD)))
        return 0
    finally:
        shutil.rmtree(tmp)


if __name__ == '__main__':
    sys.exit(main())
