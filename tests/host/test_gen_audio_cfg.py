#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gen_audio_cfg.py (the board's audio description -> audio_cfg.h) and of the judge of
tools/gates/audio_configs.py (what the compile-only audio builds may link): the committed headers are fresh; the first board has a
DAC and an amplifier no image releases; refused descriptions: an unknown output, two kinds, a missing amplifier row,
a DAC without its times, times without a DAC, an EDID with audio and no output, a release without an output, a row
twice, a file of the board that names another kind, an unknown input, an output without an input, a line-in without the DAC."""
import os
import shutil
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.join(ROOT, 'tools', 'gates')]
import audio_configs as J  # noqa: E402
import gen_audio_cfg as G  # noqa: E402

DAC = {'inputs': 'hdmi0', 'outputs': 'dac_speaker,dac_headphone', 'speaker_amp': 'x', 'amp_release': 'forbidden', 'dac_charge_ms': '100',
       'dac_depop_ms': '500', 'dac_normal_ms': '100', 'mute_ramp_max_ms': '400', 'edid_audio': 'lpcm'}
DOUT = {'inputs': 'hdmi0', 'outputs': 'i2s,spdif', 'speaker_amp': 'none', 'amp_release': 'allowed', 'mute_ramp_max_ms': '400',
        'edid_audio': 'lpcm'}
NONE = {'outputs': 'none', 'amp_release': 'forbidden', 'edid_audio': 'none'}
fails = 0


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail)))
    fails += 0 if ok else 1


def refused(want, f, *args):
    try:
        got = f(*args)
    except G.SpecError as e:
        return want in str(e), str(e)
    return False, got


def without(rows, key):
    return {k: v for k, v in rows.items() if k != key}


files = G.generate(ROOT)
for rel, text in files.items():
    with open(os.path.join(ROOT, rel)) as f:
        check('%s is fresh' % rel, ''.join(f.read().split()) == ''.join(text.split()))
check('five descriptions: two boards, digital outputs, line-in, none', len(files) == 5, list(files))
check('the board with a first image only: no audio code', '#define BOARD_AUDIO_OUT 0' in files['board/rtd2556t_97/audio_cfg.h'], list(files))
board = files['board/pcb800869/audio_cfg.h']
check('the first board: an output, no amplifier release', '#define BOARD_AUDIO_OUT 1' in board
      and '#define BOARD_AUDIO_AMP_RELEASE 0' in board, board)

check('the first board: no line-in', '#define BOARD_AUDIO_LINE_IN 0' in board, board)
check('the line-in description', '#define BOARD_AUDIO_LINE_IN 1' in files['tests/host/boards/audio_linein/audio_cfg.h'])
LINEIN = dict(DAC, inputs='hdmi0,linein')
check('line-in', G.config(LINEIN, 't') == {'kind': 'linein', 'release': 0, 'times': [100, 500, 100], 'ramp': 400}, G.config(LINEIN, 't'))
check('DAC', G.config(DAC, 't') == {'kind': 'dac', 'release': 0, 'times': [100, 500, 100], 'ramp': 400}, G.config(DAC, 't'))
check('digital outputs have no DAC times', G.config(DOUT, 't') == {'kind': 'dout', 'release': 1, 'times': [0, 0, 0], 'ramp': 400})
check('no output', G.config(NONE, 't') == {'kind': 'none', 'release': 0, 'times': [0, 0, 0], 'ramp': 0})
for name, want, rows in (
        ('unknown output', 'known:', dict(DAC, outputs='hdmi_arc')),
        ('empty outputs', 'known:', dict(DAC, outputs='')),
        ('unknown input', 'known:', dict(DAC, inputs='vga')),
        ('output without an input', 'inputs', without(DAC, 'inputs')),
        ('line-in without the DAC', 'without the DAC', dict(DOUT, inputs='hdmi0,linein')),
        ('two kinds', 'two kinds', dict(DAC, outputs='dac_speaker,i2s')),
        ('none beside an output', 'two kinds', dict(DAC, outputs='dac_speaker,none')),
        ('output without an amplifier row', 'speaker_amp', without(DAC, 'speaker_amp')),
        ('no release word', 'amp_release', without(DAC, 'amp_release')),
        ('unknown release word', 'amp_release', dict(DAC, amp_release='yes')),
        ('DAC without a time', 'dac_depop_ms', without(DAC, 'dac_depop_ms')),
        ('time 0', 'no time', dict(DAC, dac_depop_ms='0')),
        ('time past the limit', 'no time', dict(DAC, dac_depop_ms='10001')),
        ('DAC time without a DAC', 'without a DAC', dict(DOUT, dac_depop_ms='500')),
        ('output without a ramp time', 'mute_ramp_max_ms', without(DOUT, 'mute_ramp_max_ms')),
        ('EDID with audio, no output', 'edid_audio', dict(NONE, edid_audio='lpcm')),
        ('output, EDID without audio', 'edid_audio', dict(DAC, edid_audio='none')),
        ('release without an output', 'without an output', dict(NONE, amp_release='allowed'))):
    check('refused: ' + name, *refused(want, G.config, rows, 't'))

with tempfile.TemporaryDirectory() as d:
    p = os.path.join(d, 'a.tsv')
    with open(p, 'w') as f:
        f.write('# comment\nitem\tvalue\tunit\n' + 'outputs\tnone\t-\n' * 2)
    check('refused: row twice', *refused('twice', G.load, p, 'a.tsv'))
    os.symlink(os.path.join(ROOT, 'spec'), os.path.join(d, 'spec'))
    os.symlink(os.path.join(ROOT, 'board'), os.path.join(d, 'board'))
    shutil.copytree(os.path.join(ROOT, 'hw'), os.path.join(d, 'hw'))
    of = os.path.join(d, 'hw', 'boards', 'pcb800869.conf')
    with open(of) as f:
        file = f.read()


    def rows(*pairs):
        text = file
        for old, new in pairs:
            assert text.count(old) == 1, old
            text = text.replace(old, new)
        with open(of, 'w') as f:
            f.write(text)
        return G.config(G.board_rows(d, 'pcb800869'), 't')
    KIND, AMP, MUTE = 'audio   = dac', 'amplifier = always muted', 'amplifier mute      = pin 81, open drain, mute high\n'
    PART = file[file.index('[sound]\n'):file.index('[protected flash]')]
    check('the file of the board: DAC, muted', rows() == {'kind': 'dac', 'release': 0, 'times': [100, 500, 100], 'ramp': 400}, rows())
    check('digital outputs, no times of the DAC', rows((KIND, 'audio = dout')) == {'kind': 'dout', 'release': 0, 'times': [0, 0, 0], 'ramp': 400})
    check('an amplifier that may play', rows((AMP, 'amplifier = released to play'))['release'] == 1 and rows((AMP, 'amplifier = none'))['release'] == 0)
    check('no sound', rows((KIND, 'audio = none'), (PART, ''))['kind'] == 'none')
    check('refused: a part [sound] without sound', *refused('[sound] with audio = none', rows, (KIND, 'audio = none')))
    check('refused: sound without the part', *refused('"amplifier"', rows, (PART, '')))
    check('refused: an amplifier to play without its pin', *refused('"amplifier mute"', rows, (AMP, 'amplifier = released to play'), (MUTE, '')))

good = ({'ip_audio_audio_dout', 'svc_svc_audio'},
        {'svc_audio_step', 'svc_audio_tick', 'audio_out_stage', 'audio_dvc_target', 'audio_amp_mute'})
empty = (set(), set())
linein = ({'ip_audio_audio_dac', 'ip_audio_audio_linein'},
          {'svc_audio_tick', 'audio_linein', 'board_linein_pins', 'audio_amp_mute'})
check('judge: the three right builds', J.judge(good, empty, linein) == [], J.judge(good, empty, linein))
check('judge: the DAC module beside digital outputs', len(J.judge((good[0] | {'ip_audio_audio_dac'}, good[1]), empty, linein)) == 1)
check('judge: no digital module, no service', len(J.judge(empty, empty, linein)) == 6, J.judge(empty, empty, linein))
check('judge: an audio function left without an output', len(J.judge(good, (set(), {'svc_audio_values'}), linein)) == 1)
check('judge: the line-in module beside digital outputs', len(J.judge((good[0] | {'ip_audio_audio_linein'}, good[1]), empty, linein)) == 1)
check('judge: the line-in build without its module and symbols', len(J.judge(good, empty, good)) == 4, J.judge(good, empty, good))
with tempfile.TemporaryDirectory() as d:
    p = os.path.join(d, 'silma.map')
    with open(p, 'w') as f:
        f.write('     C:   00078010  _svc_audio_step      svc_svc_audio\n     C:   00078020  _audio_amp_mute   ip_audio_amp_mute\n'
                '     D:   0000DB80  _svc_audio_win      kernel_xram_abs\n     C:   00058020  _ddc_edid_features   ip_ddc_ddc_feat\n')
    check('map reader: modules and symbols, not the debug window', J.read(p) == (
        {'svc_svc_audio', 'ip_audio_amp_mute', 'ip_ddc_ddc_feat'}, {'svc_audio_step', 'audio_amp_mute'}), J.read(p))

print('RESULT %s (%d failed)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
