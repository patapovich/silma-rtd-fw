/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * SILMA_EXTRAS: 1 in an image with the parts that only the bench uses so far: the infrared remote,
 * HDMI CEC, the backlight frame lock study, the eFuse dump and the spread spectrum sampler. DEBUG
 * images without LAB and DP, which have no room for them, nor the analog input (VGA=1), whose
 * automatic adjustment takes their place, and not on a chip whose XDATA is too small
 * (SILMA_NO_EXTRAS of the Makefile). The condition `extras` of spec/build/modules.tsv links the
 * same modules.
 */
#ifndef SILMA_LIB_EXTRAS_IMAGE_H
#define SILMA_LIB_EXTRAS_IMAGE_H

#if defined(SILMA_DEBUG) && SILMA_DEBUG && !(defined(SILMA_LAB) && SILMA_LAB) && \
	!(defined(SILMA_DP) && SILMA_DP) && !defined(SILMA_NO_EXTRAS)
#define SILMA_EXTRAS 1
#else
#define SILMA_EXTRAS 0
#endif

#endif /* SILMA_LIB_EXTRAS_IMAGE_H */
