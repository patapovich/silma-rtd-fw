# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
# A 9.7 inch board with an RTD2556T (RL6432), spec/board/rtd2556t_97.md. Only the first image is built for it (make first
# BOARD=rtd2556t_97, spec/first.md): it needs no pin and no panel fact.
CHIP := rl6432
# placeholder: the board's own EDID says 2048x1536, the panel behind it is not identified. A first image reads no file of
# the panel; every other image stops at the panel's files of this board, which do not exist
PANEL := lp097qx1
FIRST_ONLY := 1
# no audio in any image: the audio parts of this board are not identified
AUDIO := none
