#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/target_id.py: the target of both boards' images, and every way a target can be the wrong one."""
import copy
import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_spec  # noqa: E402
import gen_board  # noqa: E402
import target_id as T  # noqa: E402

fails = 0


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print('FAIL: ' + what)


def states(target, found):
    return {x['item']: x['state'] for x in T.judge(target, found)}


def refused(call):
    try:
        call()
    except ValueError as e:
        return str(e)
    return None


tgt = {lay: T.expected(ROOT, 'rl6492', 'pcb800869', board_spec.flash_map(ROOT, 'pcb800869', lay)) for lay in ('l0', 'l1b')}
other = T.expected(ROOT, 'rl6432', 'rtd2556t_97', board_spec.flash_map(ROOT, 'rtd2556t_97'))
A = tgt['l0']
good = {'jedec': '5E6014', 'key_place': 0x5F000, 'content': 'some_image',
        'regs': {int(r['reg'], 16): int(r['value'], 16) for r in A['chip_regs'] + A['board_regs']}}

# the right target, and the key place of the two layouts
check(T.registers(A) == sorted(good['regs']) and len(A['chip_regs']) >= 2 and len(A['board_regs']) >= 2, 'registers')
check(set(states(A, good).values()) == {T.MATCH} and T.refusal(T.judge(A, good)) is None, 'the right target matches')
check((A['key_place'], tgt['l1b']['key_place'], other['key_place']) == ('0x5F000', '0xBF000', None), 'key places')
check(states(tgt['l1b'], good)['key place'] == T.MISMATCH, 'an image for the other key place')

# one thing wrong at a time: that item and no other, and the refusal names it with both values
for item, change, state, words in (
        ('flash', {'jedec': 'C22014'}, T.MISMATCH, ('flash differs', '5E6014', 'C22014')),
        ('flash', {'jedec': None}, T.UNKNOWN, ('flash unknown', 'nothing')),
        ('flash', {'jedec': 'FFFFFF'}, T.UNKNOWN, ('flash unknown', 'no ID')),
        ('key place', {'key_place': 0xBF000}, T.MISMATCH, ('key place differs', '0x5F000', '0xBF000')),
        ('key place', {'key_place': None}, T.UNKNOWN, ('key place unknown', 'no record')),
        ('content', {'content': None}, T.UNKNOWN, ('content unknown',))):
    f = dict(good, **change)
    st = states(A, f)
    why = T.refusal(T.judge(A, f)) or ''
    check(st.pop(item) == state and set(st.values()) == {T.MATCH}, '%s %r: %r' % (item, change, st))
    check(all(w in why for w in words), '%s %r says %r' % (item, change, why))
for item, rows in (('chip', A['chip_regs']), ('board', A['board_regs'])):
    regs = [int(r['reg'], 16) for r in rows]
    cases = [('one register off', {regs[-1]: 0x77}, T.MISMATCH), ('one reads as unset', {regs[0]: 0}, T.MISMATCH),
             ('all unset', {r: 0 for r in regs}, T.UNKNOWN), ('one not read', {regs[0]: None}, T.UNKNOWN)]
    for what, change, state in cases:
        f = dict(good, regs=dict(good['regs'], **{}))
        f['regs'].update(change)
        st = states(A, f)
        check(st.pop(item) == state and set(st.values()) == {T.MATCH}, '%s, %s: %r' % (item, what, st))
        check((T.refusal(T.judge(A, f)) or '').startswith(item), '%s, %s is refused by name' % (item, what))
check(all(s != T.MATCH for s in states(A, {}).values()), 'nothing read: nothing matches')

# reported items: an unknown content may pass, a difference never does
f = dict(good, content=None)
check(T.refusal(T.judge(A, f), reported=('content',)) is None, 'an unknown content only reported')
f = dict(good, jedec='C22014')
check(T.refusal(T.judge(A, f), reported=('flash',)) is not None, 'a difference is refused even when reported')

# the other board: every recorded read of it is known by its image's target, and by no other
o = {int(r['reg'], 16): int(r['value'], 16) for r in other['chip_regs']}
check(states(A, dict(good, regs=good['regs'] | o))['chip'] == T.MISMATCH, 'the other chip')
bare = dict(other, board_regs=[])
check(states(bare, dict(good, regs=o)) == {'flash': 'match', 'chip': 'match', 'board': 'unknown', 'content': 'match'},
      'a board without pin rows is unknown')
reads = {}
for name in ('pcb800869_picture', 'pcb800869_off', 'rtd2556t_97_picture', 'rtd2556t_97_own_dark_picture', 'rtd2556t_97_own_panel_off'):
    with open(os.path.join(ROOT, 'tests', 'host', 'device_reads', name + '.json'), encoding='utf-8') as fh:
        reads[name] = {int(k, 16): int(v, 16) for k, v in json.load(fh)['regs'].items()}
for name, regs in reads.items():
    for t in (A, other):
        st, mine = states(t, dict(good, regs=regs)), name.startswith(t['board'])
        check(st['chip'] == (T.MATCH if mine else T.MISMATCH) and (st['board'] == T.MATCH) == mine,
              'the read %s for an image of %s: %r' % (name, t['board'], st))
check(refused(lambda: T.judge(dict(A, format=2), good)), 'an unknown format is refused')

# the board rows hold in the pin tables of that board and its chip, and differ from what a reset leaves
for t, chip in ((A, 'rl6492'), (other, 'rl6432')):
    with open(os.path.join(ROOT, 'spec', 'board', t['board'] + '_pins.tsv'), encoding='utf-8') as fh:
        rows = [ln.rstrip('\n').split('\t') for ln in fh if ln.strip() and ln[0] != '#']
    pins = {int(r[0], 16): dict(zip(rows[0], r)) for r in rows[1:]}
    resets = {p.fn_reg: p.reset for p in gen_board.chip_pins(ROOT, chip)}
    sets = {p.fn_reg: p.fn for p in gen_board.load(ROOT, t['board'])}
    check(len(t['board_regs']) >= 4, t['board'] + ' has its rows')
    for r in t['board_regs']:
        a, v = int(r['reg'], 16), '0x' + r['value']
        check((resets[a], pins[a].get('factory') or pins[a]['factory_fn'], sets[a]) == ('0x' + r['unset'], v, int(v, 16)),
              'pin row %s: %r' % (r['reg'], pins[a]))

with tempfile.TemporaryDirectory() as d:
    # broken tables
    with open(os.path.join(ROOT, T.TABLE), encoding='utf-8') as fh:
        text = fh.read()
    os.makedirs(os.path.join(d, 'spec', 'flash'))
    row = next(ln for ln in text.splitlines() if ln.startswith('chip\t'))
    for what, new in (('a lost tab', text.replace(row, row.replace('\t', ' ', 1))), ('a row twice', text + row + '\n'),
                      ('value = unset', text.replace('\t0xD0\t0x00', '\t0x00\t0x00')),
                      ('a kind it does not know', text.replace(row, 'die' + row[4:])),
                      ('a lost column', text.replace('\tunset\t', '\tnone\t'))):
        with open(os.path.join(d, T.TABLE), 'w', encoding='utf-8') as fh:
            fh.write(new)
        check(new != text and refused(lambda: T.table(d)), 'refused: ' + what)

    # the command
    def run(manifest, found):
        for name, x in (('m.json', manifest), ('f.json', found)):
            with open(os.path.join(d, name), 'w', encoding='utf-8') as fh:
                json.dump(x, fh)
        p = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'target_id.py'), 'judge', os.path.join(d, 'm.json'),
                            os.path.join(d, 'f.json')], capture_output=True, text=True)
        return p.returncode, p.stdout
    j = copy.deepcopy(good)
    j['regs'] = {'0x%04X' % k: '%02X' % v for k, v in j['regs'].items()}
    j['key_place'] = '0x5F000'
    check(run({'target': A}, j)[0] == 0, 'judge: exit 0')
    rc, so = run({'target': A}, dict(j, jedec='C22014'))
    check(rc == 3 and 'REFUSED: flash differs' in so, 'judge: exit 3: ' + so)
    rc, so = run({}, j)
    check(rc == 3 and 'does not say' in so, 'judge: an image without a target: ' + so)

print('%s: test_target_id (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
