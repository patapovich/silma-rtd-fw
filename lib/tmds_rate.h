/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * TMDS clock rate from the receiver's clock detector count: rate, PHY band row, tracking window and
 * the lane check. Pure; the count unit and the band edges are constants of chip/chip.h. Code bank 1
 * (Makefile BANK1_SRCS; DEBUG builds bank 5, DEBUG_BANK1_MOVED): every function is BANKED, main
 * context only.
 */
#ifndef SILMA_LIB_TMDS_RATE_H
#define SILMA_LIB_TMDS_RATE_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

#define TMDS_BAND_NONE    0xFFu /* tmds_band(): rate below the lowest band row */
#define TMDS_VCO_NO_COUNT 0u    /* tmds_vco_next() / _pick(): the detector had no VCO count ready */

uint16_t tmds_rate_100khz(uint16_t count) BANKED;
uint32_t tmds_rate_khz(uint16_t count, uint8_t bpc) BANKED;
uint8_t tmds_band(uint16_t rate_100khz) BANKED;
uint16_t tmds_window_lo(uint16_t count) BANKED;
uint16_t tmds_window_hi(uint16_t count) BANKED;
bool tmds_lane_ok(uint16_t lane_count, uint16_t count) BANKED;
uint8_t tmds_vco_next(uint8_t band, uint16_t vco_count, uint16_t tmds_count,
		      uint8_t band_max) BANKED;
uint8_t tmds_vco_pick(uint8_t band, uint16_t band_count, uint8_t next, uint16_t next_count,
		      uint16_t tmds_count) BANKED;

#endif /* SILMA_LIB_TMDS_RATE_H */
