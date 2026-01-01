#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""audio_configs.py DOUT_MAP NONE_MAP LINEIN_MAP - what the three compile-only audio builds link (make audio-configs, design:audio).

A board with digital outputs links the audio service and the digital output verbs, and no code of the chip's DAC. A
board without an audio output links no audio code. A board with a line-in links the DAC and the line-in converter, which
neither of the others has. Read from the linkers' maps by module and by symbol, so both a
module of the wrong kind and a leftover function show. Exit 1 with the names on any difference.
"""
import re
import sys

AUDIO_MOD = re.compile(r'\b((?:svc_svc|ip_audio|ip_hdmi_rx_mac|lib|board_\w+?|tests_host_boards_\w+?)_audio\w*|ip_ddc_ddc_feat|'
                       r'lib_edid_feat|board_\w+_edid_feat)\b')
AUDIO_SYM = re.compile(r'\b_(svc_audio_\w+|audio_\w+|board_audio_\w+|board_amp_\w+|board_linein_\w+|rxaud_\w+|board_edid_audio)\b')
DATA_SYM = {'svc_audio_win'}      # the window's address of every DEBUG image (kernel/xram_abs.c), no code


def read(path):
    with open(path) as f:
        text = f.read()
    return ({m.group(1) for m in AUDIO_MOD.finditer(text)}, {m.group(1) for m in AUDIO_SYM.finditer(text)} - DATA_SYM)


def judge(dout, none, linein):
    """[problems] of the (modules, symbols) of the three maps"""
    bad = []
    for want in ('svc_audio_step', 'svc_audio_tick', 'audio_out_stage', 'audio_dvc_target', 'board_amp_mute'):
        if want not in dout[1]:
            bad.append('digital outputs: no %s' % want)
    if 'ip_audio_audio_dout' not in dout[0]:
        bad.append('digital outputs: the module ip/audio/audio_dout.c is missing')
    if 'ip_audio_audio_dac' in dout[0]:
        bad.append('digital outputs: the DAC module ip/audio/audio_dac.c is linked')
    if 'ip_audio_audio_linein' in dout[0]:
        bad.append('digital outputs: the line-in module ip/audio/audio_linein.c is linked')
    for want in ('ip_audio_audio_dac', 'ip_audio_audio_linein'):
        if want not in linein[0]:
            bad.append('line-in: the module %s is missing' % want)
    for want in ('svc_audio_tick', 'audio_linein', 'board_linein_pins', 'board_amp_mute'):
        if want not in linein[1]:
            bad.append('line-in: no %s' % want)
    left = sorted(none[0] | none[1])
    if left:
        bad.append('no audio output: still linked: %s' % ', '.join(left))
    return bad


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__.split('\n')[0])
    dout, none, linein = (read(p) for p in sys.argv[1:])
    bad = judge(dout, none, linein)
    for b in bad:
        print('AUDIOCFG', b)
    print('# audio_configs: digital outputs: %d audio modules; line-in: %d; no output: %d; %d problems'
          % (len(dout[0]), len(linein[0]), len(none[0]), len(bad)))
    return 1 if bad else 0


if __name__ == '__main__':
    raise SystemExit(main())
