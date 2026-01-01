// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The picture settings of the display path service: input RGB range (design:range), sharpness
 * and contrast (design:colour "Sharpness", "Contrast") and D-dither (design:dither).
 * svc/svc_disp.c writes them all at every show; one that changes while the picture shows is written
 * in the next vertical blank (the dither at once). Range and sharpness meet in the YCbCr
 * to RGB block (ip/colour/csc.h), so one place forms its setting. A part of svc_disp in its own
 * bank: calls it and the BANKED colour and scaler verbs only.
 */
#include "ip/colour/colour_contrast.h" /* CONTRAST_* */
#include "ip/colour/colour_dither.h"   /* DITHER_* settings */
#include "ip/colour/colour_range.h"    /* RANGE_* settings */
#include "ip/colour/colour_sharp.h"    /* SHARP_* settings */
#include "ip/colour/contrast.h"
#include "ip/colour/csc.h"
#include "ip/colour/dither.h"
#include "ip/colour/sharp.h"
#include "ip/scaler/scaler.h"
#include "kernel/k.h"
#include "lib/records.h"
#include "lib/settings_values.h"
#include "svc/svc.h"
#include "svc/svc_disp_int.h"

/* as svc_osd: the longest edge wait of one pass, under the 5 ms of a handler */
#define PIC_EDGE_WAIT_MS 4u

/* no EV_START reaches the display service at boot: the zero of the cleared memory = default */
STATIC_ASSERT(!RANGE_AUTO && !RANGE_SETTING_DEFAULT, "range setting zero = auto");
STATIC_ASSERT(!DITHER_ON && !DITHER_SETTING_DEFAULT, "dither setting zero = on");
STATIC_ASSERT(!SHARP_OFF && !SHARP_SETTING_DEFAULT, "sharpness setting zero = off");

/* pic.todo: what a shown picture still waits for (interface codes) */
#define PIC_TODO_GAIN 0x01u /* the gain stage: Contrast */
#define PIC_TODO_CSC  0x02u /* the conversions and the sharpness block: range, Sharpness */

static struct {
	uint8_t range;  /* RANGE_* */
	uint8_t dither; /* DITHER_* */
	uint8_t sharp;  /* SHARP_OFF or a step up to SHARP_SETTING_MAX */
	uint8_t cts;    /* the Contrast setting minus CONTRAST_UNITY (mod 256): zero = default */
	uint8_t seek;   /* passes left that look for the blank of a change */
	uint8_t todo;   /* PIC_TODO_*: settings changed, not written yet */
} IDATA pic;            /* DEBUG DP images have no XDATA left */

/* the Contrast setting to the gain stage: in the blank or while the background is forced */
static void pic_contrast(void)
{
	colour_contrast((uint8_t)(pic.cts + CONTRAST_UNITY));
}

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

/* the tables of the luma form, while it does not run yet (nothing in the picture changes) */
static void pic_prepare(void)
{
	if (pic.sharp != SHARP_OFF)
		colour_csc_prepare();
}

/*
 * The enables of the conversions and of the sharpness block are double-buffered: with the display
 * double buffer on a write waits for the ready bit (OF-RANGE-DBUF), so
 * they are written with it off, where they act by themselves; disp_show() turns it on again
 */
static void pic_show(void)
{
	scaler_double_buffer(false);
	pic_prepare();
	pic_csc();
	colour_sharp(pic.sharp);
	pic_contrast(); /* the background is still forced: no blank needed */
	colour_dither(pic.dither == DITHER_ON);
	pic.todo = 0u;
}

void svc_disp_pic_show(void) BANKED
{
	pic_show(); /* a plain helper: a BANKED function must not end with a BANKED call */
}

/*
 * pic_change() - a setting of pic.todo changed: under a shown picture the write waits for the
 * vertical blank. Every byte of the gain port acts at the next pixel, and
 * the picture is wrong while only one of the two conversions runs. The newest values go there.
 * Without a picture the next show writes them.
 */
static void pic_change(void)
{
	if (svc_disp_shown()) {
		pic.seek = CONTRAST_SEEK_PASSES;
		k_post(SVC_SET, EV_SET_PICTURE);
	}
}

uint8_t svc_disp_range_set(uint8_t id) BANKED
{
	if (id > RANGE_SETTING_MAX)
		return E_ARG;
	pic.range = id;
	pic.todo |= PIC_TODO_CSC;
	pic_change();
	return E_OK;
}

void svc_disp_values(const uint8_t XDATA *live) BANKED
{
	uint8_t v = (uint8_t)(live[SV_CONTRAST] - CONTRAST_UNITY);

	if (v != pic.cts) {
		pic.cts = v;
		pic.todo |= PIC_TODO_GAIN;
	}
	v = live[SV_SHARPNESS];
	if (v != pic.sharp) {
		pic.sharp = v;
		pic.todo |= PIC_TODO_CSC;
	}
	if (pic.todo != 0u)
		pic_change();
}

#if SILMA_DEBUG && !SILMA_LAB && !SILMA_DP
/* the images with C5 49 (svc/svc_colour_dbg.c) */
uint8_t svc_disp_sharp_set(uint8_t id) BANKED
{
	if (id > SHARP_SETTING_MAX)
		return E_ARG;
	pic.sharp = id;
	pic.todo |= PIC_TODO_CSC;
	pic_change();
	return E_OK;
}

uint8_t svc_disp_contrast_set(uint8_t v) BANKED
{
	if (v > CONTRAST_SETTING_MAX)
		return E_ARG;
	v -= CONTRAST_UNITY;
	if (v == pic.cts)
		return E_OK;
	pic.cts = v;
	pic.todo |= PIC_TODO_GAIN;
	pic_change();
	return E_OK;
}
#endif

/*
 * The pending changes, in the blank. A plain helper: a BANKED function must not end with a BANKED
 * call (docs/banking.md).
 */
static void pic_write(void)
{
	if ((pic.todo & PIC_TODO_CSC) != 0u) {
		scaler_double_buffer(false);
		pic_prepare(); /* the long part, before the blank */
	}
	if (pic.seek != 0u && !scaler_den_stop_wait(PIC_EDGE_WAIT_MS)) {
		pic.seek--;
		k_post(SVC_SET, EV_SET_PICTURE);
	} else {
		if ((pic.todo & PIC_TODO_CSC) != 0u) {
			pic_csc();
			colour_sharp(pic.sharp);
		}
		if ((pic.todo & PIC_TODO_GAIN) != 0u)
			pic_contrast();
		pic.todo = 0u;
	}
	scaler_double_buffer(true); /* as in every shown picture */
}

void svc_disp_pic_sync(void) BANKED
{
	if (pic.todo != 0u && svc_disp_shown())
		pic_write();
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
