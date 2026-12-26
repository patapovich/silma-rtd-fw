# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
# A 9.7 inch board with an RTD2556T (RL6432), spec/board/rtd2556t_97.md. Only the first image is built for it (make first
# BOARD=rtd2556t_97, spec/first.md): it needs no pin and no panel fact. make link and make trial BOARD=rtd2556t_97 build
# the full firmware for it, for the emulator only (docs/porting-guide.md, "The trial image").
CHIP := rl6432
# the panel tells itself over AUX as an APP C116 "097L1JY12A": its DPCD and its timing are those of this profile
# (spec/board/rtd2556t_97.md). What differs on this chip and board is in spec/panel/lp097qx1_rl6432.tsv. A first image reads
# no file of the panel
PANEL := lp097qx1
FIRST_ONLY := 1
# make link and make trial take the files this board does not have yet from here (spec/board/rtd2556t_97_trial.tsv
# names them): never for an image that a board takes, the flash places of that board hold other data on this one
STANDIN := pcb800869
# no audio in any image: the audio parts of this board are not identified
AUDIO := none
# the backlight dims by a PWM of the chip (spec/backlight.md BLD.METHOD): PWM5 on P6.5, beside the enable P6.4
BACKLIGHT := hw-pwm
