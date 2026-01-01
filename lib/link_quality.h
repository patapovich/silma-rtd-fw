/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Link-quality class of the HDMI input from per-window counts (design:link-watch, seq
 * reference build link-quality and re-adaptation steps). Pure: no registers. The caller owns the
 * window length and feeds one window per second, so the second-counted limits of lib/lq_limits.h
 * count windows here.
 */
#ifndef SILMA_LIB_LINK_QUALITY_H
#define SILMA_LIB_LINK_QUALITY_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* lq_window classes (interface codes; HR2 17 carries them below its CLASS_* bits) */
#define LQ_INIT     0u /* fewer than LQ_INIT_S windows since lq_begin() */
#define LQ_CLEAN    1u /* proxy 0 and no MAC count seen for LQ_CLEAN_SPAN_S windows */
#define LQ_MARGINAL 2u
#define LQ_BAD      3u /* proxy >= LQ_BAD_PROXY_POLLS in LQ_BAD_WINDOWS consecutive windows */

/*
 * reason bits of the last window (the HR2 18 reason layout, spec/video/hr2.tsv reason;
 * its PHY bit 0x01 is never set: the lane counts are not a link-quality metric)
 */
#define LQ_REASON_BED   0x02u /* the MAC bit-error count was not 0: the class is not CLEAN */
#define LQ_REASON_PROXY 0x04u /* the proxy reached LQ_BAD_PROXY_POLLS */

/* lq_action answers (interface codes) */
#define LQ_ACT_NONE   0u
#define LQ_ACT_LEVEL2 1u /* full PHY set of the same band behind the park (DS_QUIET) */
#define LQ_ACT_LEVEL1                                                        \
	2u /* equaliser re-adaptation, picture shown (design:readapt-timing) \
	    */

/* unit, seconds in one minute */
#define LQ_S_PER_MIN 60u

/* lq_limits.try_per_min LQ_TRY_PER_MIN counts tries in one minute */
#define LQ_TRY_SPAN_S (1u * LQ_S_PER_MIN)

/* counts of one window */
struct lq_sample {
	uint8_t proxy;      /* polls with the CH0 CED-update flag set (0 .. polls per window) */
	uint8_t bed_errors; /* MAC bit errors, sum of the window's samples (saturated) */
};

/* class state (window part reset by lq_begin(); the limiter part survives it) */
struct lq_state {
	uint8_t windows;    /* windows since lq_begin(), saturates at LQ_INIT_S */
	uint8_t bad_run;    /* consecutive windows with the proxy at its bad count (HR2 13) */
	uint8_t clean_run;  /* consecutive clean windows, saturates at LQ_CLEAN_SPAN_S */
	uint8_t reason;     /* LQ_REASON_* of the last window (HR2 18) */
	bool tried;         /* a level-2 try since the limiter was re-armed */
	uint8_t span_tries; /* tries inside the current LQ_TRY_SPAN_S span */
	uint16_t try_s;     /* time of the last try, s */
	uint16_t span_s;    /* start of the current span, s */
	bool level1;        /* a MARGINAL class may start level 1 (lq_limits level1_enable) */
	bool l1_tried;      /* a level-1 try since the last CLEAN class */
	uint16_t l1_s;      /* time of the last level-1 try, s */
};

/* code bank 5 (Makefile BANK5_SRCS): every function is BANKED, main context only */
void lq_begin(struct lq_state XDATA *s) BANKED;
uint8_t lq_window(struct lq_state XDATA *s, const struct lq_sample XDATA *w) BANKED;
uint8_t lq_action(struct lq_state XDATA *s, uint8_t cls, uint16_t now_s) BANKED;

#endif /* SILMA_LIB_LINK_QUALITY_H */
