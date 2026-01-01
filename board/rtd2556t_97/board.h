/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* RTD2556T 9.7 inch board: what a first image uses (spec/first.md, spec/board/rtd2556t_97.md). */
#ifndef SILMA_BOARD_RTD2556T_97_H
#define SILMA_BOARD_RTD2556T_97_H

#include "port/compiler.h"
#include "lib/edid_gen.h"

/* the EDID table the image serves (tools/first_edid.py, in the build folder) */
extern const uint8_t CODE board_edid[EDID_SIZE];

/* HDMI input: the lanes as the board wires them */
#define BOARD_HDMI_SWAP_BR 1u /* 1 = blue and red lanes swapped */
#define BOARD_HDMI_SWAP_PN 1u /* 1 = P and N of every lane swapped */

#endif /* SILMA_BOARD_RTD2556T_97_H */
