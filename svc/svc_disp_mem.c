// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display path service, what it reckons for a picture out of the frame memory: the stored columns,
 * the two ways to show fields, and where the display frame starts behind the input's with bars or
 * with a picture turned by 180 degrees (spec/board/rtd2556t_97.md "The driver"). A part of
 * svc/svc_disp.c in another bank: the states and the ways into the memory and out of it are there.
 * Images with the frame memory only; main context only.
 */
#include "ip/scaler/scaler.h"
#include "lib/disp_plan.h"
#include "lib/long_div.h"
#include "lib/mode_policy.h"
#include "lib/records.h"
#include "svc/svc.h"
#include "svc/svc_disp_state.h"

#if SILMA_FRAMEMEM
#define DISP_TURN_AHEAD 5120u /* pixels the display side reads ahead */
#define DISP_TURN_ROOM  4u    /* input lines from the end of a frame to its reading */
/*
 * the display frame of a field starts no nearer to the input's V sync than so many lines:
 * less than half a line behind it the two delays of a bob cannot be made, and it stays clear which
 * frame is read first. Of the room of 6 lines 4 are left
 */
#define DISP_TURN_FIELD 2u

/*
 * A turned picture begins with the input's last line, so the display reads the frame before while
 * the new one is written right behind it, over the same lines. The reading has to be ahead from the
 * first line to the last, and may begin only behind the end of the frame it reads: the middle of
 * both bounds, less what the display side reads ahead. In input lines, from where the line buffer
 * has the display: that is dt lines behind the writing. 1 = its frame starts before the input's.
 * With variable refresh On the input may be caught in a long frame, and shorter ones follow: the
 * reading starts as soon as the frame is whole, a time from its own V sync that no length changes
 * and that ends before the next V sync of the shortest frame
 */
uint8_t disp_turn_delay(void) BANKED
{
	uint16_t n = disp.in.t.v_total - disp.plan.height;

	/* the stored columns (disp_store_columns()) */
	if (n > DISP_TURN_AHEAD / disp.up.size[SCALE_H])
		n -= DISP_TURN_AHEAD / disp.up.size[SCALE_H];
	LDIV.n = (uint32_t)disp.in.t.v_total * disp.plan.win_h;
	LDIV.d = disp.plan.dv_total;
	long_div_far();
	/* lines written while the picture is read: more than it has when the reading is slower */
	if ((uint16_t)LDIV.q > disp.plan.height)
		LDIV.q -= disp.plan.height;
	else
		LDIV.q = 0u;
	/* from q to n lines before: the last one but the room, or the middle */
	if (DISP_FOLLOWS() && n > (uint16_t)LDIV.q + DISP_TURN_ROOM + DISP_TURN_ROOM)
		n -= DISP_TURN_ROOM;
	else
		n = (uint16_t)(n + (uint16_t)LDIV.q) >> 1;
	n += disp.dec.dt_x256 / POLICY_DT_UNIT;
	LDIV.n = (uint32_t)n * disp.in.t.h_total;
	n = 0u;
	/* before the input's V sync is late in the frame before */
	if (LDIV.n > disp.sync_clocks) {
		LDIV.n -= (uint32_t)disp.in.t.v_total * disp.in.t.h_total;
		n = 1u;
	}
	LDIV.n = disp.sync_clocks - LDIV.n;
	if (disp.in.field != SVC_FIELD_NONE) {
		LDIV.d = (uint32_t)disp.in.t.h_total * DISP_TURN_FIELD;
		if (n == 0u && LDIV.n < LDIV.d)
			LDIV.n = LDIV.d;
		LDIV.d = (uint32_t)(disp.in.t.v_total - DISP_TURN_FIELD) * disp.in.t.h_total;
		if (n != 0u && LDIV.n > LDIV.d)
			LDIV.n = LDIV.d;
	}
	(void)scaler_sync_delay(LDIV.n);
	return (uint8_t)n;
}

void disp_fields_plan(void) BANKED
{
	scaler_fields.ready = 0u;
	if (disp.in.field == SVC_FIELD_NONE || svc_mem_state != MEM_READY)
		return;
	/* turned, it is one field at a time as planned, and disp.up stays that one's */
	if (scaler_store == SCALER_STORE_TURN)
		return;
	scaler_fields_plan(SCALER_SHOW_FIELD, &disp.up);
	disp.sz.in[SCALE_V] <<= 1;
	if (disp_scale_plan(&disp.sz, &disp.down, &disp.up) != E_OK)
		disp.up.on[SCALE_V] = 0u;
	scaler_fields_plan(SCALER_SHOW_BOTH, &disp.up);
	/* last, so that no BANKED call ends a BANKED function (docs/banking.md) */
	disp.sz.in[SCALE_V] = disp.plan.height;
}

/*
 * pixels a millisecond that a turned picture may write; it reads as many. right
 * at six inputs with it; 136000 went, 139000 did not
 */
#define DISP_TURN_PIXELS_MS 131000ul
/*
 * a line starts at a multiple of 256 bytes. so many of these are in
 * 8 MiB, and so many whole pixels of 3 bytes are in one
 */
#define DISP_TURN_PITCHES      32768u
#define DISP_TURN_PITCH_PIXELS 85u

#define DISP_RATE_PART 8u /* both line rates in units of so many a second, for 16 bits */

/*
 * so many are fast enough for a picture with bars: it is written and read at the same time. The
 * sum of both rates stands where the columns go: XDATA is full. Of a picture with more lines than
 * the window some are taken away before the memory: the display reads one for each line it shows,
 * and one that stays is written as fast as if all did
 */
static void disp_bars_columns(void)
{
	LDIV.q = disp.dec.lr_hz / DISP_RATE_PART;
	if (disp.plan.height < disp.plan.win_h) {
		LDIV.n = LDIV.q * disp.plan.height;
		if (disp.in.field != SVC_FIELD_NONE)
			LDIV.n <<= 1; /* both fields, at the most */
		LDIV.d = disp.plan.win_h;
		long_div_far();
	}
	disp.up.size[SCALE_H] = (uint16_t)LDIV.q + 1u;
	LDIV.n = disp.in.t.pixel_khz * (HZ_PER_KHZ / DISP_RATE_PART);
	LDIV.d = disp.in.t.h_total;
	long_div_far();
	disp.up.size[SCALE_H] += (uint16_t)LDIV.q + 1u;
	LDIV.n = POLICY_OWN_PIXELS_S / DISP_RATE_PART;
	LDIV.d = disp.up.size[SCALE_H];
	long_div_far();
	/* every width is more than all of them where it does not fit 16 bits */
	disp.up.size[SCALE_H] = LDIV.q > UINT16_MAX ? 0u : (uint16_t)LDIV.q;
	disp.up.size[SCALE_H] &= (uint16_t)~(POLICY_OWN_COLUMNS - 1u);
}

/*
 * turned, no more than the memory has room for in whole pitches; 0 = all of them so far. With bars
 * it holds no more lines than the window has
 */
static void disp_turn_columns(void)
{
	uint16_t n = disp.plan.height;

	if (disp.dec.own_rate == POLICY_OWN_BARS && disp.plan.win_h < n)
		n = disp.plan.win_h;
	n = DISP_TURN_PITCHES / n * DISP_TURN_PITCH_PIXELS;
	if ((uint16_t)(disp.up.size[SCALE_H] - 1u) >= n)
		disp.up.size[SCALE_H] = n & (uint16_t)~(POLICY_OWN_COLUMNS - 1u);
}

/*
 * A rate of the panel's own has them in its decision. A picture that is to be turned and is too
 * large for the memory, or too fast, is stored narrower and made wide again behind it. Not one as
 * high as the panel with variable refresh On: the blank of the panel's own mode is 9 lines, too
 * short for a start of the reading that is right for every frame length. It stays upright
 */
void disp_store_columns(void) BANKED
{
	disp.up.size[SCALE_H] = 0u;
	if (disp.dec.own_rate == POLICY_OWN_BARS) {
		disp_bars_columns();
		if (scaler_store == SCALER_STORE_TURN)
			disp_turn_columns();
		return;
	}
	if (DISP_OWN()) {
		if (disp.dec.own_rate != POLICY_OWN_ALL)
			disp.up.size[SCALE_H] = (uint16_t)disp.dec.own_rate * POLICY_OWN_COLUMNS;
		return;
	}
	if (scaler_store != SCALER_STORE_TURN)
		return;
	if (DISP_FOLLOWS() && disp.plan.height >= disp.geom.height)
		return;
	disp_turn_columns();
	LDIV.n = DISP_TURN_PIXELS_MS * disp.in.t.h_total;
	LDIV.d = disp.in.t.pixel_khz;
	long_div_far();
	if (LDIV.q < disp.up.size[SCALE_H])
		disp.up.size[SCALE_H] = (uint16_t)LDIV.q;
	/* as the columns of a rate of the panel's own: every width that was measured */
	disp.up.size[SCALE_H] &= (uint16_t)~(POLICY_OWN_COLUMNS - 1u);
}

/*
 * In whole input lines behind the input's. The panel's lines go on during a bar, so the picture is
 * read in less time than it is written: the reading may not reach the last lines before they are
 * there, and what the display side holds ahead counts to it. Nor may the V sync come before the
 * first lines are written, the display side reads those there. Both are times from the input's V
 * sync that no length of the V blank changes (design:vrr)
 */
#define DISP_BARS_FIFO  10240u /* pixels the display side holds, and a quarter */
#define DISP_BARS_LINES 8u     /* input lines on top of that */
#define DISP_BARS_FIRST 5u     /* 4 on top of DISP_TURN_AHEAD, and one */

/*
 * @pixels the display side has ahead, in input lines. Of a picture with more lines than the window
 * the memory has as many as the window, each of them stands for more than one of the input
 */
static uint8_t disp_bars_ahead(uint16_t pixels)
{
	if (disp.plan.height <= disp.plan.win_h)
		return (uint8_t)(pixels / disp.plan.width);
	pixels = pixels / disp.plan.win_w * disp.plan.height;
	return (uint8_t)(pixels / disp.plan.win_h) + 1u;
}

/*
 * A turned picture begins with the input's last line: its reading starts as soon as that one is
 * written, and is ahead of the next frame's writing from then on, for it is the faster one. The
 * display's V sync is so much sooner as the bar above takes, before the input's last lines: so the
 * display side may not read ahead there (scaler_store_read_from())
 */
void disp_bars_sync(void) BANKED
{
	uint16_t n = disp.plan.disp_v_start;
	uint16_t first;

	disp.plan.dv_shift = 0u;
	/* the picture's end at the display, or the start of the reading, behind its V sync */
	if (scaler_store == SCALER_STORE_TURN)
		n -= SCALER_STORE_BEFORE;
	else
		n += disp.plan.win_h;
	LDIV.n = (uint32_t)disp.in.t.v_total * n;
	LDIV.d = disp.plan.dv_total;
	long_div_far();
	first = disp.plan.cap_v_start + 1u; /* the measured start is a line early */
	n = first + disp.plan.height - (uint16_t)LDIV.q;
	if (scaler_store == SCALER_STORE_TURN) {
		/* or in the middle of a V blank that is shorter than two of these */
		first = (uint16_t)(disp.in.t.v_total - disp.plan.height) >> 1;
		n += first < DISP_BARS_LINES ? first : DISP_BARS_LINES;
	} else {
		/* not before the last line, nor before the first one */
		n += DISP_BARS_LINES + disp_bars_ahead(DISP_BARS_FIFO);
		first += DISP_BARS_FIRST + disp_bars_ahead(DISP_TURN_AHEAD);
		if ((int16_t)(n - first) < 0)
			n = first;
	}
	disp.sync_clocks = (uint32_t)n * disp.in.t.h_total;
}
#endif
