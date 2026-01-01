/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The panel of the PCB800869 board as the mode policy sees it (design:panel-limits): the LG
 * LP097QX1, the same panel as PANEL in board.mk. Its limits are the generated header of
 * spec/panel/lp097qx1_policy.tsv; lib/mode_policy.c includes this file by its plain name, so the
 * board's include path picks the panel at build time (one image per board).
 */
#ifndef SILMA_BOARD_PCB800869_BOARD_PANEL_H
#define SILMA_BOARD_PCB800869_BOARD_PANEL_H

#include "panel/lp097qx1_policy.h"

#endif /* SILMA_BOARD_PCB800869_BOARD_PANEL_H */
