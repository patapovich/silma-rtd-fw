#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_audio_cfg.py [--check] - the board's audio description as a header (design:audio).

Reads the file of every board of the firmware (hw/boards/<board>.conf: audio, [sound] amplifier), the times of the chip's
output (spec/chip/<chip>/audio.tsv) and what Silma offers a source (spec/audio/offer.tsv) and writes
board/<board>/audio_cfg.h: which kind of output the board has, whether an image may release the speaker amplifier, the
times of the output stages, whether it has a line-in. The compile-only descriptions tests/host/boards/audio_*/audio.tsv
(make AUDIO=dout, AUDIO=linein, AUDIO=none; columns item and value, everything in one table) get their header beside them.

Kinds: outputs dac_speaker / dac_headphone = `dac` (the chip's DAC), the same with linein among the inputs = `linein`
(the DAC and the chip's line-in converter), i2s / spdif = `dout` (digital lines), none = `none`.
A board has one kind; the module table picks the files by it (tools/gen_modules.py aout, dac, linein, dout).

Checks: no item twice, known inputs, a line-in only with the DAC, known outputs of one kind; a board with an output has a row speaker_amp and a
row amp_release (allowed / forbidden: nothing is assumed about an amplifier); the DAC times are there for a DAC and
for nothing else; an EDID with audio exactly when there is an output. The output goes through the pinned formatter;
--check compares the committed files with a fresh generation, whitespace ignored.
"""
import argparse
import csv
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import target  # noqa: E402
from silmalib import conf as silma_conf, values  # noqa: E402
from style import cfmt  # noqa: E402

KIND = {'dac_speaker': 'dac', 'dac_headphone': 'dac', 'i2s': 'dout', 'spdif': 'dout', 'none': 'none'}
INPUTS = ('hdmi0', 'typec0', 'linein')
OFFER = 'spec/audio/offer.tsv'
OUTPUTS = {'dac': 'dac_headphone', 'dout': 'i2s', 'none': 'none'}      # one output of each kind of `audio`: the header knows the kind alone
AMPLIFIER = {'none': 'forbidden', 'always muted': 'forbidden', 'released to play': 'allowed'}
DAC_TIMES = ('dac_charge_ms', 'dac_depop_ms', 'dac_normal_ms')
RELEASE = {'forbidden': 0, 'allowed': 1}
TIME_MAX = 10000      # ms: far below the wrap of the service's 16-bit time


class SpecError(Exception):
    pass


def load(path, name):
    rows = {}
    with open(path, newline='') as f:
        lines = [l for l in f if not l.startswith('#')]
    for r in csv.DictReader(lines, delimiter='\t'):
        k = r['item']
        if k in rows:
            raise SpecError('%s: item %s twice' % (name, k))
        rows[k] = r['value']
    return rows


def ms(rows, key, name):
    if key not in rows:
        raise SpecError('%s: no row %s' % (name, key))
    if not re.fullmatch(r'\d+', rows[key]) or not 0 < int(rows[key]) <= TIME_MAX:
        raise SpecError('%s: %s = %r is no time of 1..%d ms' % (name, key, rows[key], TIME_MAX))
    return int(rows[key])


def config(rows, name):
    """the checked description -> {kind, release, dac times, ramp}"""
    outs = [o for o in rows.get('outputs', '').split(',') if o]
    bad = [o for o in outs if o not in KIND]
    if not outs or bad:
        raise SpecError('%s: outputs %r (known: %s)' % (name, rows.get('outputs'), ', '.join(KIND)))
    kinds = sorted({KIND[o] for o in outs})
    if len(kinds) != 1:
        raise SpecError('%s: outputs of two kinds (%s): one image drives one kind' % (name, ', '.join(kinds)))
    kind = kinds[0]
    ins = [i for i in rows.get('inputs', '').split(',') if i]
    bad = [i for i in ins if i not in INPUTS]
    if bad or (not ins and kind != 'none'):
        raise SpecError('%s: inputs %r (known: %s)' % (name, rows.get('inputs'), ', '.join(INPUTS)))
    if 'linein' in ins:
        if kind != 'dac':
            raise SpecError('%s: linein without the DAC: no module plays it' % name)
        kind = 'linein'
    if kind != 'none' and 'speaker_amp' not in rows:
        raise SpecError('%s: an output without a row speaker_amp (say none when there is no amplifier)' % name)
    if rows.get('amp_release') not in RELEASE:
        raise SpecError('%s: amp_release must be allowed or forbidden' % name)
    release = RELEASE[rows['amp_release']]
    if kind == 'none' and release:
        raise SpecError('%s: amp_release allowed without an output' % name)
    if (rows.get('edid_audio', 'none') != 'none') != (kind != 'none'):
        raise SpecError('%s: edid_audio must be none exactly when outputs is none' % name)
    if kind in ('dac', 'linein'):
        times = [ms(rows, k, name) for k in DAC_TIMES]
    else:
        extra = [k for k in DAC_TIMES if k in rows]
        if extra:
            raise SpecError('%s: %s without a DAC output' % (name, ', '.join(extra)))
        times = [0, 0, 0]
    ramp = ms(rows, 'mute_ramp_max_ms', name) if kind != 'none' else 0
    return {'kind': kind, 'release': release, 'times': times, 'ramp': ramp}


def board_rows(root, board):
    """the description of a board of the firmware in the words of config()"""
    kind, rel = target.facts(root, board).sound, 'hw/boards/%s.conf' % board
    try:
        c = values.read(root, 'board', board)
    except silma_conf.ConfError as e:
        raise SpecError(str(e))
    amp = c.get('sound', 'amplifier')
    if kind == 'none':
        if amp is not None:
            raise SpecError('%s: a part [sound] with audio = none' % rel)
        return {'outputs': 'none', 'amp_release': 'forbidden', 'edid_audio': 'none'}
    if amp not in AMPLIFIER:
        raise SpecError('%s: audio = %s needs the line "amplifier" in [sound]: %s' % (rel, kind, ', '.join(AMPLIFIER)))
    if AMPLIFIER[amp] == 'allowed' and c.get('pins', 'amplifier mute') is None:
        raise SpecError('%s: amplifier = %s needs the line "amplifier mute" in [pins]' % (rel, amp))
    chip, offer = 'spec/chip/%s/audio.tsv' % target.chip_of(root, board), load(os.path.join(root, OFFER), OFFER)
    times = load(os.path.join(root, chip), chip) if os.path.exists(os.path.join(root, chip)) else {}
    if kind != 'dac':
        times = {k: v for k, v in times.items() if k not in DAC_TIMES}
    return {'outputs': OUTPUTS[kind], 'speaker_amp': amp, 'amp_release': AMPLIFIER[amp], 'inputs': offer.get('inputs', ''),
            'edid_audio': offer.get('edid_audio', 'none'), **times}


def render(c, spec):
    out = ['/* SPDX-License-Identifier: GPL-2.0-or-later */',
           '/* Copyright (C) 2026 The Silma authors */',
           '/*',
           ' * Generated by tools/gen_audio_cfg.py from %s:' % spec,
           ' * do not edit (make audiocfg). The audio description of the board, design:audio.',
           ' */',
           '#ifndef BOARD_AUDIO_CFG_H',
           '#define BOARD_AUDIO_CFG_H',
           '',
           '/* 1 = an audio output of any kind; without one an image holds no audio code */',
           '#define BOARD_AUDIO_OUT %d' % (c['kind'] != 'none')]
    if c['kind'] != 'none':
        out += ['/* 1 = an image may release the speaker amplifier */',
                '#ifndef BOARD_AUDIO_AMP_RELEASE /* a host test may ask for the other one */',
                '#define BOARD_AUDIO_AMP_RELEASE %d' % c['release'],
                '#endif',
                '/* 1 = linein among the inputs: the chip\'s line-in converter (ip/audio/audio_linein.c) */',
                '#ifndef BOARD_AUDIO_LINE_IN /* a host test may ask for the other one */',
                '#define BOARD_AUDIO_LINE_IN %d' % (c['kind'] == 'linein'),
                '#endif',
                '/* dac_*_ms: lengths of the output start stages in ms; 0 = the output has no such stage */',
                '#define AUD_DAC_CHARGE_MS %du' % c['times'][0],
                '#define AUD_DAC_DEPOP_MS %du' % c['times'][1],
                '#define AUD_DAC_NORMAL_MS %du' % c['times'][2],
                '/* mute_ramp_max_ms: longest wait for the volume ramp down on a mute */',
                '#define AUD_RAMP_DOWN_MAX_MS %du' % c['ramp']]
    out += ['', '#endif /* BOARD_AUDIO_CFG_H */', '']
    return '\n'.join(out)


def generate(root):
    """{path of the header: text} for every board of the firmware and the compile-only descriptions"""
    out = {}
    for board in target.boards(root):
        spec = 'hw/boards/%s.conf' % board
        out['board/%s/audio_cfg.h' % board] = render(config(board_rows(root, board), spec), spec)
    for p in sorted(glob.glob(os.path.join(root, 'tests', 'host', 'boards', 'audio_*', 'audio.tsv'))):
        spec = os.path.relpath(p, root)
        c = config(load(p, spec), spec)
        if os.path.basename(os.path.dirname(p)) != 'audio_' + c['kind']:
            raise SpecError('%s: the outputs are of the kind %s' % (spec, c['kind']))
        out[os.path.join(os.path.dirname(spec), 'audio_cfg.h')] = render(c, spec)
    return cfmt.format_generated(out, 'gen_audio_cfg.py')


def main():
    cli = argparse.ArgumentParser(prog='gen_audio_cfg.py', epilog=__doc__.split('\n')[0])
    cli.add_argument('--check', action='store_true')
    cli.add_argument('--root', default=ROOT)
    a = cli.parse_args()
    try:
        files = generate(a.root)
    except SpecError as e:
        sys.exit('gen_audio_cfg: %s' % e)
    for rel, text in files.items():
        path = os.path.join(a.root, rel)
        if not a.check:
            with open(path, 'w') as f:
                f.write(text)
            continue
        old = ''
        if os.path.exists(path):
            with open(path) as f:
                old = f.read()
        if cfmt.squash(old) != cfmt.squash(text):
            sys.exit('gen_audio_cfg: %s differs from a fresh generation (make audiocfg)' % rel)


if __name__ == '__main__':
    main()
