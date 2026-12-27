/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Which images have HDMI as their one input: all but those with the DP receiver. The input source
 * over DDC/CI is one code there, a select in the others (spec/ddcci/README.md "Input"). And which
 * images have the analog input beside it (SILMA_VGA_IN, spec/vga/README.md "Builds"): for the
 * emulator, its input select is not there yet, so for DDC/CI and the menus HDMI is still the one.
 */
#ifndef SILMA_LIB_INPUT_IMAGE_H
#define SILMA_LIB_INPUT_IMAGE_H

#if defined(SILMA_DP) && SILMA_DP
#define SILMA_HDMI_ONLY 0
#else
#define SILMA_HDMI_ONLY 1
#endif

#if defined(SILMA_VGA) && SILMA_VGA
#define SILMA_VGA_IN 1
#else
#define SILMA_VGA_IN 0
#endif

#endif /* SILMA_LIB_INPUT_IMAGE_H */
