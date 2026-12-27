/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* What the shared modules ask of a board, for the learner: no fact of any board. */
#ifndef SILMA_LEARN_BOARD_H
#define SILMA_LEARN_BOARD_H

#include "port/compiler.h"
#include "lib/edid_gen.h"

/* the table the image serves (tools/first_edid.py) */
extern const uint8_t CODE board_edid[EDID_SIZE];

/* the external lines INT0 and INT1 of the chip: on; loader/first_int1.c looks for itself */
#define BOARD_EXT_INT_LINES 1u

#endif /* SILMA_LEARN_BOARD_H */
