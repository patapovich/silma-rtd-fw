// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * CDR / EQ learning of the receiver service (design:cdr-learning): every cell of the learning grid
 * is set with the re-trigger RETRIG (hdmirx_phy_retrig_cell()), settles, and is scored over one
 * window of the link-quality counts (svc_hdmi_lq_learn_*()); the pick is the centre of the
 * good region (lib/cdr_learn), set again and kept in the RAM cache. The display stays parked
 * (EV_IN_QUIET of the caller) for the whole search; LEARN_SEARCH_BOUND_MS bounds it. Code bank 1:
 * every call out of the bank goes to a BANKED verb or to the common area (no HR2 writes here:
 * svc_hdmi_hr.c is HICODE).
 */
#include "ip/hdmi_rx/phy.h"
#include "kernel/k.h"
#include "lib/cdr_learn.h"
#include "svc/hr2.h"
#include "svc/rx_timing.h"
#include "svc/svc_hdmi_learn.h"
#include "svc/svc_hdmi_lq.h"

#if CHIP_RX_LINK_QUALITY

/* DEBUG images without LAB: the state is in the fixed XDATA (kernel/kshared.h); target only */
#define LN_FIXED (SILMA_TARGET && SILMA_DEBUG && !SILMA_LAB)
#if LN_FIXED
#include "kernel/kshared.h" /* X_HDMI_LEARN */
#endif

/* phases of a search (order of design:cdr-learning) */
#define LP_RETRIG 0u /* re-trigger of the current cell running */
#define LP_SETTLE 1u /* settle wait after the re-trigger */
#define LP_WINDOW 2u /* score window of the current cell */
#define LP_FINAL  3u /* re-trigger of the picked cell running */

/* the settle time and the poll period are returned as step waits (INTERFACES L6) */
STATIC_ASSERT(LEARN_SETTLE_MS <= STEP_WAIT_MAX, "the settle wait fits one step wait");
STATIC_ASSERT(LQ_POLL_MS <= STEP_WAIT_MAX, "the poll period fits one step wait");
/* the score map of the HR2 export ends before the next HR2 field */
STATIC_ASSERT(HR2_SCORE_MAP + LEARN_CELLS <= HR2_SUSP_PHY_ERRS, "the score map fits HR2");

/* byte of an offset that is no learning field (the cleared HR2 value, hr_init) */
#define LEARN_HR2_NONE 0u

#if LN_FIXED
#define LN_AT __at(X_HDMI_LEARN)
#else
#define LN_AT
#endif

static struct {
	uint8_t phase;       /* LP_* */
	uint8_t cell;        /* cell being set or scored */
	uint8_t row;         /* cache key: band row (it also fixes the CDR path) */
	uint16_t src;        /* cache key: source id */
	uint16_t t;          /* tick of the phase start */
	uint16_t t_begin;    /* tick of the search start (bound) */
	uint8_t anomaly;     /* lock anomalies of the current cell (failed re-trigger) */
	uint8_t state;       /* HR2_LEARN_* of the HR2 export */
	uint8_t hits;        /* cache hits at a link-up, saturating */
	uint8_t misses;      /* cache misses at a link-up, saturating */
	uint16_t pick_score; /* score of the picked cell */
	uint16_t t_retune;   /* monitor seconds of the level-2 re-tune of this search */
	bool drop;           /* the re-tune dropped the cached cell: the pick is not cached */
	struct learn_window w;
	uint16_t score[LEARN_CELLS];
	struct learn_cache cache;
} XDATA LN_AT ln;

#if LN_FIXED
STATIC_ASSERT(sizeof(ln) <= HDMI_LEARN_LEN, "kernel/kshared.h keeps the room");

/* nothing at boot clears the fixed XDATA */
static void learn_clear(void)
{
	uint8_t XDATA *p = (uint8_t XDATA *)&ln;
	uint8_t i;

	for (i = 0u; i < (uint8_t)sizeof(ln); i++)
		p[i] = 0u;
}
#else
#define learn_clear() ((void)0)
#endif

/**
 * svc_hdmi_learn_init() - empty the cache of learned cells
 *
 * Context: main, once at the receiver start.
 */
void svc_hdmi_learn_init(void) BANKED
{
	learn_clear();
	learn_cache_clear(&ln.cache);
}

/* the grid search from cell 0 */
static void learn_search(void)
{
	uint8_t i;

	ln.state = HR2_LEARN_SEARCH;
	ln.cell = 0u;
	for (i = 0u; i < LEARN_CELLS; i++)
		ln.score[i] = LEARN_SCORE_MAX;
	(void)hdmirx_phy_retrig_cell(ln.cell, 0u);
	ln.phase = LP_RETRIG;
}

/*
 * design:cdr-learning drop rule: a level-2 re-tune counts against the cached cell of the key; after
 * LEARN_DROP_RETUNES within LEARN_DROP_SPAN_S the cell is dropped and this search's pick is
 * not cached (the next link-up of the key runs on the default band row).
 */
static void learn_retune(void)
{
	uint8_t i;

	ln.drop = false;
	if (!svc_hdmi_lq_retune(&ln.t_retune))
		return;
	i = learn_cache_find(&ln.cache, ln.src, ln.row);
	ln.drop = learn_cache_retune(&ln.cache, i, ln.t_retune);
}

/* saturating 8-bit counter step of the HR2 export */
static uint8_t learn_inc8(uint8_t v)
{
	return v == UINT8_MAX ? v : (uint8_t)(v + 1u);
}

/**
 * svc_hdmi_learn_begin() - start the search or the cached cell on the locked band
 * @src: source id of the cache key (TMDS rate)
 * @row: band row of the lock (cache key; the row also fixes the CDR path)
 * @search: true = the grid search (the picture is parked, EV_IN_QUIET of a level-2 re-set or of a
 *          BAD first window, design:cdr-learning); false = a link-up: the cached cell of @src /
 * @row
 *
 * A search after a level-2 re-tune of the limiter first counts the drop rule of the cached cell
 * (learn_retune()). At a link-up a cache miss starts nothing: the default band row stays (a clean
 * link-up costs no search). Then svc_hdmi_learn_step() until it returns STEP_DONE or STEP_FAIL.
 *
 * Context: main, the band locked by hdmirx_phy_lock_step().
 * Return: true when a re-trigger runs (step it), false at a link-up without a cached cell.
 */
bool svc_hdmi_learn_begin(uint16_t src, uint8_t row, bool search) BANKED
{
	uint8_t i;

	ln.src = src;
	ln.row = row;
	ln.anomaly = 0u;
	ln.t_begin = k_now16();
	if (search) {
		learn_retune();
		learn_search();
		return true;
	}
	i = learn_cache_find(&ln.cache, src, row);
	if (i == LEARN_CACHE_NONE) {
		ln.misses = learn_inc8(ln.misses);
		ln.state = HR2_LEARN_IDLE;
		return false;
	}
	ln.hits = learn_inc8(ln.hits);
	ln.state = HR2_LEARN_CACHED;
	ln.cell = ln.cache.e[i].cell;
	(void)hdmirx_phy_retrig_cell(ln.cell, 0u);
	ln.phase = LP_FINAL;
	return true;
}

/* window end: score of the cell, then the next cell or the pick */
static void learn_window_end(void)
{
	uint8_t pick;

	svc_hdmi_lq_learn_counts(&ln.w);
	ln.w.anomalies = ln.anomaly;
	ln.score[ln.cell] = learn_score(&ln.w);
	ln.anomaly = 0u;
	if (++ln.cell < LEARN_CELLS) {
		(void)hdmirx_phy_retrig_cell(ln.cell, 0u);
		ln.phase = LP_RETRIG;
		return;
	}
	pick = learn_pick(ln.score, LEARN_CELL_MID);
	ln.pick_score = ln.score[pick];
	if (!ln.drop)
		(void)learn_cache_put(&ln.cache, ln.src, ln.row, pick);
	(void)hdmirx_phy_retrig_cell(pick, 0u);
	ln.phase = LP_FINAL;
}

/* LP_RETRIG / LP_FINAL: one re-trigger step; a failed one counts as a lock anomaly */
static uint8_t learn_retrig(void)
{
	uint8_t r = hdmirx_phy_retrig_step();

	if (r == STEP_FAIL)
		ln.anomaly++;
	else if (r != STEP_DONE)
		return r;
	if (ln.phase == LP_FINAL) {
		if (ln.state == HR2_LEARN_SEARCH)
			ln.state = HR2_LEARN_DONE;
		return STEP_DONE;
	}
	ln.phase = LP_SETTLE;
	ln.t = k_now16();
	return LEARN_SETTLE_MS;
}

/**
 * svc_hdmi_learn_step() - one step of the search begun by svc_hdmi_learn_begin()
 *
 * design:cdr-learning: per cell RETRIG, LEARN_SETTLE_MS ms settle, a LEARN_WINDOW_MS ms score
 * window of LQ_POLL_MS proxy samples and the window's PHY / MAC error counts; after the last cell
 * the pick is set and cached. Past LEARN_SEARCH_BOUND_MS ms the search fails (the caller: RX_LOST).
 *
 * Context: main.
 * Return: 1..STEP_WAIT_MAX = call again after that many ms, STEP_DONE with the picked cell set,
 * STEP_FAIL past the bound.
 */
uint8_t svc_hdmi_learn_step(void) BANKED
{
	uint16_t now = k_now16();

	if ((uint16_t)(now - ln.t_begin) >= LEARN_SEARCH_BOUND_MS)
		return STEP_FAIL;
	if (ln.phase == LP_RETRIG || ln.phase == LP_FINAL)
		return learn_retrig();
	if (ln.phase == LP_SETTLE) {
		svc_hdmi_lq_learn_drop();
		ln.w.window_ms = LEARN_WINDOW_MS;
		ln.w.proxy = 0u;
		ln.w.polls = 0u;
		ln.phase = LP_WINDOW;
		ln.t = now;
		return LQ_POLL_MS;
	}
	svc_hdmi_lq_learn_poll(&ln.w);
	if ((uint16_t)(now - ln.t) < LEARN_WINDOW_MS)
		return LQ_POLL_MS;
	learn_window_end();
	return STEP_NEXT_TICK;
}

/**
 * svc_hdmi_learn_lost() - drop the learned cell of a link that failed at once
 *
 * design:cdr-learning: a cached cell stays only when its first window passes. A search over a link
 * that is disturbed for a moment can pick a cell that locks with the right lane rates and still
 * decodes no steady frame. Without this rule every later lock of the key
 * takes that cell again. The next lock runs on the default band row.
 *
 * Context: main, a link failed before its first window passed.
 * Return: 1 = a cell was dropped, 0 = the lock ran on the default band row.
 */
uint8_t svc_hdmi_learn_lost(void) BANKED
{
	uint8_t i = learn_cache_find(&ln.cache, ln.src, ln.row);

	if (i == LEARN_CACHE_NONE)
		return 0u;
	ln.cache.e[i].used = false;
	return 1u;
}

#if SILMA_DEBUG || !SILMA_TARGET /* the HR2 writer is in the DEBUG images only; host tests */
/**
 * svc_hdmi_learn_hr2() - one byte of the HR2 learning export (design:cdr-learning,
 * spec/video/hr2.tsv)
 * @off: HR2_LEARN_STATE, HR2_LEARN_SCORE, HR2_CACHE_HITS, HR2_CACHE_MISSES, HR2_CACHE_ENTRIES,
 *       HR2_LEARN_ROW or a byte of HR2_SCORE_MAP
 *
 * The HR2 writer is HICODE (svc_hdmi_hr.c), which bank-1 code may not call: hr2_learn() asks
 * this getter byte by byte. Scores are exported as their bit length (learn_score_bits()).
 *
 * Context: main.
 * Return: the byte, LEARN_HR2_NONE for an offset that is no learning field.
 */
uint8_t svc_hdmi_learn_hr2(uint8_t off) BANKED
{
	if (off >= HR2_SCORE_MAP && off < HR2_SCORE_MAP + LEARN_CELLS)
		return learn_score_bits(ln.score[off - HR2_SCORE_MAP]);
	switch (off) {
	case HR2_LEARN_STATE:
		return ln.state;
	case HR2_LEARN_SCORE:
		return learn_score_bits(ln.pick_score);
	case HR2_CACHE_HITS:
		return ln.hits;
	case HR2_CACHE_MISSES:
		return ln.misses;
	case HR2_CACHE_ENTRIES:
		return learn_cache_count(&ln.cache);
	case HR2_LEARN_ROW:
		return ln.row;
	default:
		return LEARN_HR2_NONE;
	}
}
#endif

#endif /* CHIP_RX_LINK_QUALITY */
