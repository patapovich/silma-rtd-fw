// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Link-quality class and the level-2 limiter (design:link-watch, reference build link-quality and
 * re-adaptation steps). Pure; host test tests/host/test_link_quality.c.
 */
#include "lib/link_quality.h"
#include "lib/lq_limits.h"

/**
 * lq_begin() - start the windows again (RX_ACTIVE entry, end of a suspension)
 * @s: class state
 *
 * The class reads LQ_INIT for the next LQ_INIT_S windows. The limiter part (tries, their
 * times) is kept: a level-2 try is itself a suspension and must not re-arm its own limit.
 *
 * Context: main.
 */
void lq_begin(struct lq_state XDATA *s) BANKED
{
	s->windows = 0u;
	s->bad_run = 0u;
	s->clean_run = 0u;
	s->reason = 0u;
}

/**
 * lq_window() - class of the link after one window of counts
 * @s: class state
 * @w: counts of the window just closed
 *
 * BAD by the proxy only: a nonzero MAC count sets a reason bit and keeps the
 * class from CLEAN (0 on a clean link, up to the full byte on a disturbed one whose proxy reads 0,
 *); BAD by the count waits for a limit (design:link-watch). The PHY lane counts
 * take no part: on a clean picture they read a nonzero count in most windows that did not move
 * with the extreme equaliser start and tap values, so a nonzero count kept every link MARGINAL
 *; the caller exports them as they are.
 *
 * Context: main, once per window.
 * Return: LQ_INIT, LQ_CLEAN, LQ_MARGINAL or LQ_BAD.
 */
uint8_t lq_window(struct lq_state XDATA *s, const struct lq_sample XDATA *w) BANKED
{
	s->reason = 0u;
	if (w->bed_errors)
		s->reason |= LQ_REASON_BED;
	if (w->proxy >= LQ_BAD_PROXY_POLLS)
		s->reason |= LQ_REASON_PROXY;

	if (!(s->reason & LQ_REASON_PROXY))
		s->bad_run = 0u;
	else if (s->bad_run < LQ_BAD_WINDOWS)
		s->bad_run++;

	if (w->proxy || s->reason)
		s->clean_run = 0u;
	else if (s->clean_run < LQ_CLEAN_SPAN_S)
		s->clean_run++;

	if (s->windows < LQ_INIT_S)
		s->windows++;
	if (s->windows < LQ_INIT_S)
		return LQ_INIT;
	if (s->bad_run >= LQ_BAD_WINDOWS)
		return LQ_BAD;
	if (s->clean_run >= LQ_CLEAN_SPAN_S)
		return LQ_CLEAN;
	return LQ_MARGINAL;
}

/* level 1 (design:readapt-timing): one try per LQ_TRY_GAP_S (the level-2 gap), no span cap
 */
static uint8_t lq_level1(struct lq_state XDATA *s, uint16_t now_s)
{
	if (s->l1_tried && (uint16_t)(now_s - s->l1_s) < LQ_TRY_GAP_S)
		return LQ_ACT_NONE;
	s->l1_tried = true;
	s->l1_s = now_s;
	return LQ_ACT_LEVEL1;
}

/**
 * lq_action() - whether a BAD class may start a level-2 re-adaptation now
 * @s: class state
 * @cls: class of the last window (lq_window())
 * @now_s: time in seconds (wraps; differences only)
 *
 * Limiter (reference build link-quality steps): one try per LQ_TRY_GAP_S, at most LQ_TRY_PER_MIN
 * per LQ_TRY_SPAN_S; a CLEAN class (LQ_CLEAN_SPAN_S clean windows) re-arms it. With @s->level1 set,
 * a MARGINAL class asks for level 1 (one try per LQ_TRY_GAP_S, re-armed by CLEAN too).
 *
 * Context: main, once per window.
 * Return: LQ_ACT_LEVEL2 when the caller starts level 2 (counted here), LQ_ACT_LEVEL1 when it
 * starts level 1, else LQ_ACT_NONE.
 */
uint8_t lq_action(struct lq_state XDATA *s, uint8_t cls, uint16_t now_s) BANKED
{
	if (cls == LQ_CLEAN) {
		s->tried = false;
		s->span_tries = 0u;
		s->l1_tried = false;
	}
	if (cls == LQ_MARGINAL && s->level1)
		return lq_level1(s, now_s);
	if (cls != LQ_BAD)
		return LQ_ACT_NONE;
	if (s->tried && (uint16_t)(now_s - s->try_s) < LQ_TRY_GAP_S)
		return LQ_ACT_NONE;
	if (!s->span_tries || (uint16_t)(now_s - s->span_s) >= LQ_TRY_SPAN_S) {
		s->span_s = now_s;
		s->span_tries = 0u;
	}
	if (s->span_tries >= LQ_TRY_PER_MIN)
		return LQ_ACT_NONE;
	s->span_tries++;
	s->tried = true;
	s->try_s = now_s;
	return LQ_ACT_LEVEL2;
}
