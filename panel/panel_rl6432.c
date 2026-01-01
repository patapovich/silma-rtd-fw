// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel profile of the boards with an RL6432. STAND-IN: every timing and every register byte is 0.
 * tools/gen_panel.py writes the profile with the display clock bytes of the RL6492; it has to learn
 * the M / N clock first, together with ip/dpll/dpll_mn.c (BL-446).
 */
#include "panel/panel.h"

const struct panel_profile CODE panel = { 0u };
