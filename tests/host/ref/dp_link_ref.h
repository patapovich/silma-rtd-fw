/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The link training decisions in their pre-move form (svc/svc_panel_lt.c at 3ca8506, before the
 * beta-2 eDP re-cut) as the host reference of lib/dp_link: same state, same order, host names.
 */
#ifndef SILMA_TESTS_HOST_REF_DP_LINK_REF_H
#define SILMA_TESTS_HOST_REF_DP_LINK_REF_H

#include <stdint.h>

extern uint8_t ref_lset[4];

void ref_lt_tps1(void);
void ref_lt_tps2(void);
uint8_t ref_lt_cr_check(const uint8_t *lst); /* DP_LT_SEND_TPS2 / _SET_DRIVE / _FAIL_CR */
uint8_t ref_lt_eq_check(const uint8_t *lst); /* DP_LT_DONE / _SET_DRIVE / _FAIL_CR / _FAIL_EQ */

#endif /* SILMA_TESTS_HOST_REF_DP_LINK_REF_H */
