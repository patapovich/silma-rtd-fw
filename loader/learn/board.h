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

/*
 * the lanes to the panel as edptx_training_begin() writes them: only a start, loader/learn_link.c
 * puts the wiring of the device in its place (spec/learn/README.md "Link and colours")
 */
#define BOARD_EDP_PNSWAP    EDPTX_PNSWAP_SWAP_ALL
#define BOARD_EDP_LANESEL32 (EDPTX_LANESEL32_SEL_LANE3 | EDPTX_LANESEL32_SEL_L2_LANE2)
#define BOARD_EDP_LANESEL10 (EDPTX_LANESEL10_SEL_LANE1 | EDPTX_LANESEL10_SEL_L0_LANE0)

#endif /* SILMA_LEARN_BOARD_H */
