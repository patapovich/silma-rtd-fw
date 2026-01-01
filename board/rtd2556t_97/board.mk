# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
# A 9.7 inch board with an RTD2556T (RL6432), spec/board/rtd2556t_97.md. Only the first image is built for it (make first
# BOARD=rtd2556t_97, spec/first.md): it needs no pin and no panel fact. make link and make trial BOARD=rtd2556t_97 build
# the full firmware for it, for the emulator only (docs/porting-guide.md, "The trial image").
CHIP := rl6432
# placeholder: the board's own EDID says 2048x1536, the panel behind it is not identified. A first image reads no file of
# the panel
PANEL := lp097qx1
FIRST_ONLY := 1
# make link and make trial take the files this board does not have yet from here (keys, menu, EDID, flash places): never for
# an image that a board takes, the flash places of that board hold other data on this one
STANDIN := pcb800869
# no audio in any image: the audio parts of this board are not identified
AUDIO := none
