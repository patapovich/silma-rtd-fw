/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Two-pass picture scaling as numbers (design:scaler): the input is first scaled down into the line
 * buffer, then the line buffer is scaled up to the panel window. Each pass and axis either scales
 * or bypasses; lib/disp_plan computes the factors, ip/scaler writes them. Data only, no code.
 */
#ifndef SILMA_LIB_SCALE_H
#define SILMA_LIB_SCALE_H

#include <stdint.h>

#include "lib/records.h" /* bool */

/* axis index of the arrays below */
enum scale_axis {
	SCALE_H = 0,
	SCALE_V,
	SCALE_AXES
};

/**
 * struct scale_sizes - the sizes of one scaled picture, per axis (enum scale_axis)
 * @in: captured input size, pixels / lines
 * @out: panel window size, pixels / lines
 */
struct scale_sizes {
	uint16_t in[SCALE_AXES];
	uint16_t out[SCALE_AXES];
};

/**
 * struct scale_pass - one pass (scale-down or scale-up), per axis (enum scale_axis)
 * @factor: step of the pass in the chip's fixed point (input size / output size); valid when @on
 * @size: output size of the pass (the line-buffer size for both passes)
 * @init: initial phase byte; valid when @on
 * @on: the axis scales in this pass; false = the axis bypasses it (the writer uses the bypass
 *      values of the chip)
 */
struct scale_pass {
	uint32_t factor[SCALE_AXES];
	uint16_t size[SCALE_AXES];
	uint8_t init[SCALE_AXES];
	bool on[SCALE_AXES];
};

#endif /* SILMA_LIB_SCALE_H */
