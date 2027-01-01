// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The show look (spec/first.md "The show look"): panel and link on the display side of the input
 * look. The panel is started once a start of the image, and only when the display side has a
 * picture in frame sync, so that it never waits long for one. After that supply and link stay; only
 * the stream follows the display timing. A link that goes wrong is counted, not mended: how long it
 * holds is the question. The backlight is not touched but to switch it off; with LIGHT=1 it is on
 * for SILMA_FIRST_LIGHT seconds, for somebody to look at, once a time the frames go on the link.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/dpcd.h"
#include "loader/first_core.h"
#include "loader/first_input.h"
#include "loader/first_light.h"
#include "loader/first_link.h"
#include "loader/first_look.h"
#include "loader/first_show.h"
#include "loader/first_stream.h"

/* record number after those of loader/first_scale.c */
#define SH_T_SHOW 0x54u /* goes on changing in the log */

/* bytes of the record 54, high byte first; counters of one byte stop at 255 */
#define SH_STATE   0u  /* SH_* bits */
#define SH_ANSWER  1u  /* FL_* of the last look at the link */
#define SH_DPCD    2u  /* 4: DPCD 202 to 205 of the last look with an answer */
#define SH_MVID    6u  /* 2: Mvid of the stream */
#define SH_COUNTED 8u  /* 2: the same, counted by the transmitter */
#define SH_TU      10u /* symbols of a transfer unit, in 1 / 8 */
#define SH_VIDEOS  11u /* times the frames were put on the link */
#define SH_LOOKS   12u /* 2: looks at the link with frames on it, once a second, wraps */
#define SH_LANES   14u /* of them with a lane or the alignment lost */
#define SH_SYNC    15u /* with the panel not in sync */
#define SH_SILENT  16u /* without an answer */
#define SH_FIFOS   17u /* with a flag of the transmitter's FIFOs */
#define SH_FIFO    18u /* those flags, all together */
#define SH_ERRORS  19u /* 4: looks with symbol errors, a byte a lane */
#define SH_BAD     23u /* 2: the first look with one of them, 0 = none */
#define SH_LAST    25u /* 2: the last one */
#if FIRST_LIGHT_IMAGE
/* the same with a backlight */
#define SH_LIGHTS 27u /* times the backlight was switched on */
#define SH_LIT    28u /* 2: looks since the last time, one a second */
#define SH_N      30u
#else
#define SH_N 27u /* of them */
#endif

/* bits of SH_STATE */
#define SH_TRIED 0x01u /* the panel was started, or its start was left out */
#define SH_LINK  0x02u /* supply on, link trained */
#define SH_VIDEO 0x04u /* the frames are on the link */
#define SH_RIGHT 0x08u /* the last look found nothing wrong */
#define SH_EVER  0x10u /* one did */
#define SH_DEAD  0x20u /* left out: an earlier start of this build died there */
#define SH_LIGHT 0x40u /* the backlight is on */

#define SH_VALID    0x80u /* the symbol error count is valid, high byte 0 */
#define SH_LANE_N   DPCD_LANES_MAX
#define SH_LOOK_MS  1000u
#define SH_FIFO_ERR EDPTX_PG_FIFO_ERR_MASK

static uint8_t XDATA sh_rec[SH_N];
static uint16_t XDATA sh_at;   /* place of the record's bytes in the log */
static uint16_t XDATA sh_from; /* tick of the last look at the link */
static bool XDATA sh_fresh;    /* the counts since the frames came on are still to be cleared */

static void sh_count(uint8_t at)
{
	if (sh_rec[at] != U8_MAX)
		sh_rec[at]++;
}

static void sh_put(uint8_t at, uint16_t v)
{
	sh_rec[at] = HI8(v);
	sh_rec[at + 1u] = LO8(v);
}

#if FIRST_LIGHT_IMAGE
static bool XDATA sh_shown; /* the light had its time with these frames */
static bool XDATA sh_kept;  /* the record of the light off is in the log */

static void sh_light_off(void)
{
	if ((sh_rec[SH_STATE] & SH_LIGHT) == 0u)
		return;
	first_light_off();
	sh_rec[SH_STATE] &= (uint8_t)~SH_LIGHT;
	if (!sh_kept) {
		sh_kept = true;
		first_light_rec(1u);
	}
}

/*
 * once a look: on at the first one with nothing wrong, at least a second of video after the frames
 * came on, off after its time
 */
static void sh_light(void)
{
	uint16_t n;

	if ((sh_rec[SH_STATE] & SH_LIGHT) != 0u) {
		n = U16(sh_rec[SH_LIT], sh_rec[SH_LIT + 1u]) + 1u;
		sh_put(SH_LIT, n);
		if (n >= SILMA_FIRST_LIGHT)
			sh_light_off();
		return;
	}
	if (sh_shown || (sh_rec[SH_STATE] & SH_RIGHT) == 0u)
		return;
	sh_shown = true;
	first_light_on();
	sh_rec[SH_STATE] |= SH_LIGHT;
	sh_put(SH_LIT, 0u);
	if (sh_rec[SH_LIGHTS] == 0u)
		first_light_rec(0u);
	sh_count(SH_LIGHTS);
}

/* the next frames on the link have a time of their own, also one that was cut short */
static void sh_light_new(void)
{
	sh_shown = false;
}

static void sh_light_start(void)
{
	sh_shown = false;
	sh_kept = false;
}
#else
#define sh_light()       ((void)0)
#define sh_light_off()   ((void)0)
#define sh_light_new()   ((void)0)
#define sh_light_start() ((void)0)
#endif

/* the panel's supply, its data and the training, blocking; once */
static void sh_panel(void)
{
	sh_rec[SH_STATE] |= SH_TRIED;
	if (!first_core_look_begin()) {
		sh_rec[SH_STATE] |= SH_DEAD;
		return;
	}
	if (first_look())
		sh_rec[SH_STATE] |= SH_LINK;
	first_core_look_end();
}

/* the frames of the display side in place of the idle pattern */
static void sh_video(void)
{
	first_dstream_make();
	first_stream_set();
	first_stream_video();
	sh_rec[SH_STATE] |= SH_VIDEO;
	sh_put(SH_MVID, first_stream.mvid);
	sh_rec[SH_COUNTED] = first_stream_seen[2];
	sh_rec[SH_COUNTED + 1u] = first_stream_seen[3];
	sh_rec[SH_TU] = LO8(first_stream.tu);
	sh_count(SH_VIDEOS);
	sh_fresh = true;
	sh_from = k_now16();
}

/* what the panel says of the link: true when there is nothing wrong */
static bool sh_link_right(void)
{
	uint8_t i;
	bool ok = true;

	if (sh_rec[SH_ANSWER] != FL_OK) {
		sh_count(SH_SILENT);
		return false;
	}
	for (i = 0u; i < SH_LANE_N; i++)
		sh_rec[SH_DPCD + i] = first_link_seen[FIRST_SEEN_LANES + i];
	if (first_link_seen[2] != DPCD_LANE01_DONE || first_link_seen[3] != DPCD_LANE23_DONE ||
	    (first_link_seen[4] & 1u) == 0u) {
		sh_count(SH_LANES);
		ok = false;
	}
	if ((first_link_seen[5] & 1u) == 0u) {
		sh_count(SH_SYNC);
		ok = false;
	}
	for (i = 0u; i < SH_LANE_N; i++) {
		/* a count without its valid bit counts as well */
		if (first_link_seen[FIRST_SEEN_ERR_LO(i)] != 0u ||
		    first_link_seen[FIRST_SEEN_ERR_HI(i)] != SH_VALID) {
			sh_count(SH_ERRORS + i);
			ok = false;
		}
	}
	return ok;
}

static void sh_look(void)
{
	uint8_t fifo;
	uint16_t n;
	bool ok;

	sh_rec[SH_ANSWER] = first_link_state();
	fifo = reg_rd(EDPTX_PG_FIFO_REG) & SH_FIFO_ERR;
	reg_wr(EDPTX_PG_FIFO_REG,
	       EDPTX_PG_FIFO_ERR_CLEAR_ALL | EDPTX_PG_FIFO_WL_CLEAR | EDPTX_PG_FIFO_RSV0_MASK);
	if (sh_fresh) { /* the change itself is not judged */
		sh_fresh = false;
		return;
	}
	n = U16(sh_rec[SH_LOOKS], sh_rec[SH_LOOKS + 1u]) + 1u;
	sh_put(SH_LOOKS, n);
	ok = sh_link_right();
	if (fifo != 0u) {
		sh_count(SH_FIFOS);
		sh_rec[SH_FIFO] |= fifo;
		ok = false;
	}
	if (ok) {
		sh_rec[SH_STATE] |= SH_RIGHT | SH_EVER;
		return;
	}
	sh_rec[SH_STATE] &= (uint8_t)~SH_RIGHT;
	if (sh_rec[SH_BAD] == 0u && sh_rec[SH_BAD + 1u] == 0u)
		sh_put(SH_BAD, n);
	sh_put(SH_LAST, n);
}

void first_show_start(void)
{
	uint8_t i;

	for (i = 0u; i < SH_N; i++)
		sh_rec[i] = 0u;
	sh_fresh = false;
	sh_from = 0u;
	sh_light_start();
	sh_at = first_input_rec(SH_T_SHOW, sh_rec, SH_N);
}

bool first_show_video(void)
{
	return (sh_rec[SH_STATE] & SH_VIDEO) != 0u;
}

void first_show_idle(void)
{
	if (!first_show_video())
		return;
	sh_light_off();
	first_stream_idle();
	sh_rec[SH_STATE] &= (uint8_t)~(SH_VIDEO | SH_RIGHT);
	sh_light_new();
}

void first_show_pass(bool picture)
{
	uint8_t i;

	if (first_show_video()) {
		if ((uint16_t)(k_now16() - sh_from) >= SH_LOOK_MS) {
			sh_from = k_now16();
			sh_look();
			sh_light();
		}
	} else if (picture) {
		/* the stream at the look after the panel's start: the picture may have gone */
		if ((sh_rec[SH_STATE] & SH_TRIED) == 0u)
			sh_panel();
		else if ((sh_rec[SH_STATE] & SH_LINK) != 0u)
			sh_video();
	}
	for (i = 0u; i < SH_N; i++)
		first_core_log[sh_at + i] = sh_rec[i];
}
