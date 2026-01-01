/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * One row of tests/host/policy_vectors.h (tools/gen_policy_vectors.py): a mode of the grid, the
 * aspect asked for, the picture aspect the source sends and the decision of the reference policy
 * model. Shared by the policy host test and the scripted mode changes of the display service test.
 */
#ifndef TESTS_HOST_POLICY_VECTOR_H
#define TESTS_HOST_POLICY_VECTOR_H

#include <stdint.h>

struct policy_vector {
	const char *id;
	uint32_t pixel_khz;
	uint16_t h_total;
	uint16_t v_total;
	uint16_t h_active;
	uint16_t v_active;
	uint8_t pixel_rep;
	uint8_t aspect;
	uint8_t ret;
	uint8_t reason;
	uint16_t win_x;
	uint16_t win_y;
	uint16_t win_w;
	uint16_t win_h;
	uint16_t dh;
	uint16_t dv;
	uint32_t dclk_khz;
	uint16_t dt_x256;
	uint16_t cap_w;
	uint16_t cap_h;
	uint8_t tier;
	uint8_t pic_aspect;
};

#endif /* TESTS_HOST_POLICY_VECTOR_H */
