# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
# PCB800869 (RTD2556VD / RL6492): board sources
CHIP := rl6492
# the kind of the board's audio outputs: dac (the chip's DAC), dout (I2S / SPDIF) or none; picks the audio modules
# (tools/gen_modules.py) and must fit spec/board/pcb800869_audio.tsv (tools/gen_audio_cfg.py)
AUDIO := dac
# how the backlight dims (spec/backlight.md BLD.METHOD): soft-pwm = the enable pin 79 by Timer1, the board as it is made;
# hw-pwm = PWM0 of the chip on pin 80, only for a board with the wire of spec/backlight.md "Board mod" (without the wire such an
# image is at full light always): make BACKLIGHT=hw-pwm, images in a build folder of their own
BACKLIGHT := soft-pwm
# the image serves the generated EDID table (edid_bytes.c); edid_cfg.c, the description it is made from, is built
# only by the host test of lib/edid_gen.c (beta-2 space work). The board's sources (edid_bytes.c, hdmi.c,
# keys_cfg.c, menu_cfg.c, ...) are rows of the module table spec/build/modules.tsv ({BOARD}).

# panel orientation 0..3 = 0, 90, 180, 270 degrees; only the OSD turns (tools/gen_osd.py -> OSD_ORIENT_DEFAULT)
OSD_ORIENT := 0
