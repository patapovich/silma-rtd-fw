// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * How an interlaced picture out of the frame memory is shown (spec/board/rtd2556t_97.md "Two fields
 * in the memory"): every line of it while nothing moves, one field at a time (bob) as soon as
 * something does. The judge is the CRC of the input: as long as nothing moves it goes back and
 * forth between two values, one for each field, so a third value is motion. A field the main loop
 * was too late for is no harm: a picture that has changed keeps giving new values. Images with
 * FRAMEMEM=1 only; main context only.
 */
#include "ip/scaler/scaler.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/settings_values.h" /* SV_FIELDS_WAY */
#include "svc/svc.h"
#include "svc/svc_disp_int.h"
#include "svc/svc_vrr.h"

#define STILL_MS 500u /* so long nothing may move before the fields are put together */
/*
 * from the stop of the capture to the whole picture: the field that was under way at the
 * stop has its CRC then, three fields of the slowest input
 */
#define KEEP_MS 60u
/* the field before has been on for so long when the one that comes in takes its place */
#define LATE_MS 40u
#define NEITHER 2u /* no index of svc_fields.crc */
/* the capture runs again for so long before those steps, four fields of the slowest input
 */
#define AGAIN_MS 80u
/* the capture stops so long after another block is written, behind the end of a field */
#define STOP_MS 1u

#if defined(__SDCC) && CHIP_WORK_ABS
STATIC_ASSERT(sizeof(struct svc_fields) <= X_FIELDS_ST_LEN, "the room in kernel/mem_state_abs.s");
STATIC_ASSERT(sizeof(struct scaler_fields) <= X_FIELDS_UP_LEN, "the room in mem_state_abs.s");
#else
struct svc_fields XDATA svc_fields;
#endif

/* which of the two known values the CRC has now, or NEITHER */
static uint8_t known(void)
{
	if (scaler_input_same(svc_fields.crc[svc_fields.last]) != 0u)
		return svc_fields.last;
	if (scaler_input_same(svc_fields.crc[svc_fields.last ^ 1u]) != 0u)
		return svc_fields.last ^ 1u;
	return NEITHER;
}

/* nonzero: the last whole field is neither of the two known ones; it takes the older one's place */
static uint8_t moved(void)
{
	uint8_t is = known();

	/* a second look: the value may have changed between two of its bytes */
	if (is == NEITHER)
		is = known();
	if (is == svc_fields.last)
		return 0u;
	svc_fields.last ^= 1u;
	if (is != NEITHER)
		return 0u;
	do {
		(void)scaler_crc_read(SCALER_CRC_INPUT, svc_fields.crc[svc_fields.last]);
	} while (scaler_input_same(svc_fields.crc[svc_fields.last]) == 0u);
	svc_fields.t0 = k_now16();
	return 1u;
}

static void go(uint8_t state)
{
	svc_fields.state = state;
	svc_fields.t0 = k_now16();
	svc_fields.late = svc_fields.t0;
}

/* a still picture has stood long enough */
static void put_together(void)
{
	if (svc_fields.way == FIELDS_WAY_CLEAN) {
		if ((uint8_t)(svc_fields.tick - svc_fields.flip) != STOP_MS)
			return;
		scaler_fields_capture(0u);
		go(FIELDS_KEEP);
		return;
	}
	scaler_fields_show(SCALER_SHOW_BOTH);
	go(FIELDS_BOTH);
}

/*
 * both fields are shown: back to one at a time when something moves, or when the user has chosen
 * the other way. With the capture still off until the display has let go of the whole picture
 */
static void take_apart(uint8_t motion)
{
	uint8_t kept = svc_fields.state == FIELDS_KEPT ? FIELDS_WAY_CLEAN : FIELDS_WAY_FAST;

	if (motion == 0u && svc_fields.way == kept)
		return;
	scaler_fields_show(SCALER_SHOW_LAST);
	svc_fields.turns++;
	go(kept == FIELDS_WAY_CLEAN ? FIELDS_LEAVE : FIELDS_LATE);
}

/**
 * svc_fields_init() - nothing known yet; the values lie in memory that nothing clears
 *
 * Context: main.
 */
void svc_fields_init(void)
{
	svc_fields.state = FIELDS_OFF;
	/* a store loaded later hands it over through the menu (svc_menu_values()) */
	svc_fields.way = SVC_FIELDS_WAY(svc_set_get(SV_FIELDS_WAY));
	svc_fields.turns = 0u;
	scaler_fields.on = 0u;
	scaler_fields.ready = 0u;
	scaler_store = 0u;
	scaler_store_lead = 0u;
	svc_vrr_win.hi = 0u;
	svc_vrr_win.out = 0u;
}

/**
 * svc_fields_pass() - one look at the input's CRC a millisecond, and what follows from it
 *
 * Context: main (svc_mem_pass()), the memory is proven.
 */
void svc_fields_pass(void)
{
	uint16_t since;
	uint8_t motion;

	if (scaler_fields.on == 0u || !svc_disp_shown()) {
		svc_fields.state = FIELDS_OFF;
		return;
	}
	if (svc_fields.state == FIELDS_OFF) {
		(void)scaler_crc_start(SCALER_CRC_INPUT);
		svc_fields.last = 0u;
		go(FIELDS_LATE); /* as scaler_store_in() starts */
		return;
	}
	if (svc_fields.tick == (uint8_t)k_now16())
		return;
	svc_fields.tick = (uint8_t)k_now16();
	since = k_now16() - svc_fields.t0;
	/* not by the CRC: that one stands when both fields are the same */
	if (svc_fields.block != scaler_fields_block()) {
		svc_fields.block = scaler_fields_block();
		svc_fields.flip = svc_fields.tick;
	}
	motion = moved();
	if (svc_fields.state == FIELDS_ONE) {
		if (motion == 0u && since >= STILL_MS)
			put_together();
	} else if (svc_fields.state == FIELDS_LATE) {
		if ((uint16_t)(k_now16() - svc_fields.late) < LATE_MS ||
		    scaler_fields_shown() == 0u)
			return;
		scaler_fields_show(SCALER_SHOW_FIELD);
		svc_fields.state = FIELDS_ONE; /* the time of the last motion goes on */
	} else if (svc_fields.state == FIELDS_LEAVE) {
		/* a new field may come in only when no whole picture is read */
		if (scaler_fields_shown() == 0u)
			return;
		scaler_fields_capture(1u);
		go(FIELDS_AGAIN);
	} else if (svc_fields.state == FIELDS_AGAIN) {
		if ((uint16_t)(k_now16() - svc_fields.late) < AGAIN_MS)
			return;
		scaler_fields_show(SCALER_SHOW_LAST);
		go(FIELDS_LATE);
	} else if (svc_fields.state == FIELDS_KEEP) {
		/* the capture stands, the display still shows one field at a time */
		if (motion != 0u) {
			scaler_fields_capture(1u);
			go(FIELDS_AGAIN);
		} else if (since >= KEEP_MS) {
			scaler_fields_show(SCALER_SHOW_BOTH);
			go(FIELDS_KEPT);
		}
	} else {
		take_apart(motion);
	}
}
