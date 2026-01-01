// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The picture settings of the display path service: input RGB range (design:range), sharpness
 * (design:colour "Sharpness") and D-dither (design:dither). svc/svc_disp.c writes them all at
 * every show; a setting that changes while the picture shows is written at once. Range and
 * sharpness meet in the YCbCr to RGB block (ip/colour/csc.h), so one place forms its setting.
 * A part of svc_disp in its own bank: calls it and the BANKED colour and scaler verbs only.
 */
#include "ip/colour/colour_dither.h" /* DITHER_* settings */
#include "ip/colour/colour_range.h"  /* RANGE_* settings */
#include "ip/colour/colour_sharp.h"  /* SHARP_* settings */
#include "ip/colour/csc.h"
#include "ip/colour/dither.h"
#include "ip/colour/sharp.h"
#include "ip/scaler/scaler.h"
#include "lib/records.h"
#include "svc/svc.h"
#include "svc/svc_disp_int.h"

/* no EV_START reaches the display service at boot: the zero of the cleared memory = default */
STATIC_ASSERT(!RANGE_AUTO && !RANGE_SETTING_DEFAULT, "range setting zero = auto");
STATIC_ASSERT(!DITHER_ON && !DITHER_SETTING_DEFAULT, "dither setting zero = on");
STATIC_ASSERT(!SHARP_OFF && !SHARP_SETTING_DEFAULT, "sharpness setting zero = off");

static struct {
	uint8_t range;  /* RANGE_* */
	uint8_t dither; /* DITHER_* */
	uint8_t sharp;  /* SHARP_OFF or a step up to SHARP_SETTING_MAX */
} IDATA pic;            /* DEBUG DP images have no XDATA left */

/* pic_expand() - the range setting says limited, or auto and the source sends limited range */
static bool pic_expand(void)
{
	return pic.range == RANGE_LIMITED || (pic.range == RANGE_AUTO && svc_in.limited);
}

/*
 * pic_csc() - the two colour conversions: 16-235 to 0-255 and the luma form of a sharpness step.
 * The receivers take RGB only (E_FMT_CS), so no other input form exists here.
 */
static void pic_csc(void)
{
	colour_csc_set((uint8_t)((pic_expand() ? COLOUR_CSC_EXPAND : 0u) |
				 (pic.sharp != SHARP_OFF ? COLOUR_CSC_LUMA : 0u)));
}

/*
 * The enables of the conversions and of the sharpness block are double-buffered: with the display
 * double buffer on a write waits for the ready bit (OF-RANGE-DBUF), so
 * they are written with it off, where they act by themselves; disp_show() turns it on again
 */
static void pic_show(void)
{
	scaler_double_buffer(false);
	pic_csc();
	colour_sharp(pic.sharp);
	colour_dither(pic.dither == DITHER_ON);
}

void svc_disp_pic_show(void) BANKED
{
	pic_show(); /* a plain helper: a BANKED function must not end with a BANKED call */
}

uint8_t svc_disp_range_set(uint8_t id) BANKED
{
	if (id > RANGE_SETTING_MAX)
		return E_ARG;
	pic.range = id;
	if (svc_disp_shown()) { /* the expansion follows at once */
		scaler_double_buffer(false);
		pic_csc();
		scaler_double_buffer(true);
	}
	return E_OK;
}

uint8_t svc_disp_sharp_set(uint8_t id) BANKED
{
	if (id > SHARP_SETTING_MAX)
		return E_ARG;
	pic.sharp = id;
	if (svc_disp_shown()) {
		scaler_double_buffer(false);
		pic_csc(); /* from step to step the same bytes again: no change in the picture */
		colour_sharp(pic.sharp);
		scaler_double_buffer(true);
	}
	return E_OK;
}

uint8_t svc_disp_dither_set(uint8_t id) BANKED
{
	if (id > DITHER_SETTING_MAX)
		return E_ARG;
	pic.dither = id;
	/* off at once in any state (a steady display CRC from now on) */
	if (id == DITHER_OFF || svc_disp_shown())
		colour_dither(id == DITHER_ON);
	return E_OK;
}
