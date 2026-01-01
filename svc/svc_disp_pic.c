// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The picture settings of the display path service: input RGB range (design:range), sharpness,
 * contrast, the colour preset, the gamma choice, saturation and hue (design:colour "Sharpness",
 * "Contrast", "Colour presets", "Gamma", "Saturation and hue") and D-dither (design:dither).
 * svc/svc_disp.c writes them all at every show; one that changes while the picture shows is written
 * in the next vertical blank (the dither at once). Range and sharpness meet in the YCbCr
 * to RGB block (ip/colour/csc.h), so one place forms its setting. A part of svc_disp in its own
 * bank: calls it and the BANKED colour and scaler verbs only.
 */
#include "ip/colour/colour_contrast.h" /* CONTRAST_* */
#include "ip/colour/colour_dither.h"   /* DITHER_* settings */
#include "ip/colour/colour_presets.h"  /* COLOUR_PRESET_* */
#include "ip/colour/colour_range.h"    /* RANGE_* settings */
#include "ip/colour/colour_sharp.h"    /* SHARP_* settings */
#include "ip/colour/colour_srgb.h"     /* COLOUR_GAMMA_*, COLOUR_TABLES_* */
#include "ip/colour/contrast.h"
#include "ip/colour/csc.h"
#include "ip/colour/dither.h"
#include "ip/colour/sathue.h"
#include "ip/colour/sharp.h"
#include "ip/colour/srgb.h"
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
/* Native until the store hands its values over: a DEBUG image shows the exact picture before */
STATIC_ASSERT(!COLOUR_PRESET_NATIVE, "colour preset zero = native");

/* pic.todo: what a shown picture still waits for (interface codes) */
#define PIC_TODO_GAIN  0x01u /* the gain stage: Contrast, the colour preset */
#define PIC_TODO_CSC   0x02u /* the conversions and the sharpness block: range, Sharpness */
#define PIC_TODO_LATCH 0x04u /* the chip has to take the enables: the blank of a frame passes */

/* two settings share a byte of the IDATA area, which is full */
#define PIC_NIBBLE 4u
STATIC_ASSERT(((RANGE_SETTING_MAX | DITHER_SETTING_MAX) >> PIC_NIBBLE) == 0u, "both fit a nibble");

static struct {
	uint8_t range : PIC_NIBBLE;  /* RANGE_* */
	uint8_t dither : PIC_NIBBLE; /* DITHER_* */
	uint8_t sharp;               /* SHARP_OFF or a step up to SHARP_SETTING_MAX */
	uint8_t cts;    /* the Contrast setting minus CONTRAST_UNITY (mod 256): zero = default */
	uint8_t colour; /* COLOUR_PRESET_* */
	uint8_t seek;   /* passes left that look for the blank of a change */
	uint8_t todo;   /* PIC_TODO_*: settings changed, not written yet */
	uint8_t form;   /* the conversions as written last, COLOUR_CSC_* */
} IDATA pic;            /* DEBUG DP images have no XDATA left */

/* pic_expand() - the range setting says limited, or auto and the source sends limited range */
static bool pic_expand(void)
{
	return pic.range == RANGE_LIMITED || (pic.range == RANGE_AUTO && svc_in.limited);
}

/*
 * pic_form() - the form of the two colour conversions: 16-235 to 0-255 and the luma form of a
 * sharpness step. The receivers take RGB only (E_FMT_CS), so no other input form exists here.
 */
static uint8_t pic_form(void)
{
	return (uint8_t)((pic_expand() ? COLOUR_CSC_EXPAND : 0u) |
			 (pic.sharp != SHARP_OFF ? COLOUR_CSC_LUMA : 0u));
}

/* pic_seek() - the next pass looks for a blank, with the whole time again */
static void pic_seek(void)
{
	pic.seek = CONTRAST_SEEK_PASSES;
	k_post(SVC_SET, EV_SET_PICTURE);
}

/*
 * pic_change() - a setting of pic.todo changed: under a shown picture the write waits for the
 * vertical blank: every byte of the gain port acts at the next pixel. The
 * newest values go there.
 * Without a picture the next show writes them.
 */
static void pic_change(void)
{
	if (svc_disp_shown())
		pic_seek();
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
	v = live[SV_COLOUR];
	if (v != pic.colour) {
		pic.colour = v;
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

#if SILMA_COLOUR_USER
void svc_disp_user(void) BANKED
{
	pic.todo |= PIC_TODO_GAIN;
	pic_change();
}
#endif

#if SILMA_STUDY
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

uint8_t svc_disp_colour_set(uint8_t id) BANKED
{
	if (id >= COLOUR_PRESETS)
		return E_ARG;
	pic.colour = id;
	pic.todo |= PIC_TODO_GAIN;
	pic_change();
	return E_OK;
}
#endif

#if COLOUR_SRGB_IMAGE
STATIC_ASSERT(!COLOUR_GAMMA_NATIVE, "gamma choice zero = native");

/* the tables of each gamma choice: under every preset but sRGB, then under sRGB */
static const uint8_t CODE pic_forms[2][COLOUR_GAMMA_CHOICES] = {
	{ COLOUR_TABLES_NONE, COLOUR_TABLES_LOW, COLOUR_TABLES_NONE, COLOUR_TABLES_HIGH,
	  COLOUR_TABLES_SRGB },
	{ COLOUR_TABLES_CHAIN, COLOUR_TABLES_CHAIN_LOW, COLOUR_TABLES_CHAIN_MID,
	  COLOUR_TABLES_CHAIN_HIGH, COLOUR_TABLES_CHAIN },
};

/* pic_tables() - the tables the colour preset and the gamma choice ask for */
static uint8_t pic_tables(void)
{
	return pic_forms[pic.colour == COLOUR_PRESET_SRGB][colour_user_gamma];
}
#else
#define pic_tables() COLOUR_TABLES_NONE
#endif

/* pic_stages() - the prepared gain codes and the stages of @form, the last writes of a change */
static void pic_stages(uint8_t form)
{
	if ((pic.todo & PIC_TODO_GAIN) != 0u) {
		colour_contrast();
		if (COLOUR_SRGB_IMAGE)
			colour_srgb_set(form);
		colour_sathue_set();
	}
}

/*
 * pic_latch() - the conversions of @form under a shown picture
 *
 * The enables wait in the double buffer until the ready bit is set, then the chip takes both
 * between two frames. No blank is needed for these writes. The next change
 * waits until a blank has passed.
 */
static void pic_latch(uint8_t form)
{
	scaler_double_buffer_ready(false);
	colour_csc_prepare(form);
	colour_csc_first(form);
	colour_csc_set(form);
	scaler_double_buffer_ready(true);
	pic.form = form;
	pic.todo |= PIC_TODO_LATCH;
	pic_seek();
}

/* pic_write_now() - every setting at once: the background is forced, or no frames come */
static void pic_write_now(uint8_t form, uint8_t tables)
{
	/* the enables act by themselves with the double buffer off (OF-RANGE-DBUF) */
	scaler_double_buffer(false);
	colour_csc_prepare(form);
	colour_csc_first(form);
	colour_csc_set(form);
	colour_sharp(pic.sharp);
	pic_stages(tables);
	pic.form = form;
	pic.todo = 0u;
	scaler_double_buffer(true); /* as in every shown picture */
}

/*
 * pic_write() - the settings of pic.todo to the chip, under a shown picture while pic.seek counts
 *
 * The peaking works on luma, so it runs only while the luma form does: on after the chip took the
 * conversions, off before. The peaking, the gains and a change of the offsets act at once and go in
 * the display blank.
 *
 * Gamma tables have no second buffer. Under a shown picture other tables than those in use take two
 * blanks: the stages off in the first (the panel's own gamma, sRGB as Neutral: the same white), the
 * parts of the new ones, on in the second. No frame is mixed.
 *
 * The matrix in use changes one frame after the gains written in the same blank, so new values go a
 * blank before the rest of the change. A plain helper: a BANKED function must not end with a BANKED
 * call (docs/banking.md).
 */
static void pic_write(void)
{
	uint8_t form = pic_form();
	uint8_t tables = pic_tables();
	uint8_t colour = pic.colour;
	uint8_t left = 0u; /* what stays in pic.todo */
	uint8_t load;
	uint8_t matrix = COLOUR_MATRIX_READY;

	/* tables: a pass for each part under a shown picture, then the search for the blank */
	while (COLOUR_SRGB_IMAGE) {
		load = colour_srgb_load(tables, false);
		if (load == COLOUR_LOAD_READY)
			break;
		if (load == COLOUR_LOAD_CLEAR) {
			if (pic.seek == 0u) {
				colour_srgb_set(COLOUR_TABLES_NONE);
				continue;
			}
			tables = COLOUR_TABLES_NONE;
			if (colour == COLOUR_PRESET_SRGB)
				colour = COLOUR_PRESET_NEUTRAL;
			left = PIC_TODO_GAIN;
			break;
		}
		if (pic.seek != 0u) {
			k_post(SVC_SET, EV_SET_PICTURE);
			return;
		}
	}
	/* the long part, before the blank */
	if ((pic.todo & PIC_TODO_GAIN) != 0u) {
		colour_contrast_prepare((uint8_t)(pic.cts + CONTRAST_UNITY), colour, tables);
		matrix = colour_sathue_prepare(tables);
		if (matrix == COLOUR_MATRIX_MORE) {
			if (pic.seek != 0u) {
				k_post(SVC_SET, EV_SET_PICTURE);
				return;
			}
			matrix = colour_sathue_prepare(tables);
		}
	}
	if (pic.seek == 0u) {
		if (matrix == COLOUR_MATRIX_BLANK)
			colour_sathue_load();
		pic_write_now(form, tables);
		return;
	}
	if ((pic.todo & (PIC_TODO_CSC | PIC_TODO_LATCH)) == PIC_TODO_CSC &&
	    (form & COLOUR_CSC_LUMA) != 0u && (pic.form & COLOUR_CSC_LUMA) == 0u) {
		/* the offsets in use stay: a change of them follows in the blank */
		pic_latch(pic.form != 0u ? (uint8_t)(pic.form | COLOUR_CSC_LUMA) : form);
		return;
	}
	if (!scaler_blank_enter(PIC_EDGE_WAIT_MS)) {
		pic.seek--;
		k_post(SVC_SET, EV_SET_PICTURE);
		return;
	}
	if ((pic.todo & PIC_TODO_LATCH) != 0u) {
		scaler_blank_leave();
		pic.todo &= (uint8_t)(UINT8_MAX ^ PIC_TODO_LATCH);
		if (pic.todo != 0u)
			pic_seek();
		return;
	}
	scaler_blank_show();
	if (matrix == COLOUR_MATRIX_BLANK) {
		colour_sathue_load();
		scaler_blank_leave();
		pic_seek();
		return;
	}
	if ((pic.todo & PIC_TODO_CSC) != 0u) {
		colour_sharp(pic.sharp);
		if (form != 0u && pic.form != 0u)
			colour_csc_set(form); /* its offsets; the enables wait */
	}
	pic_stages(tables);
	scaler_blank_leave();
	pic.todo = left;
	if (left != 0u)
		pic_seek(); /* the parts of the new tables */
	if (form != pic.form)
		pic_latch(form);
}

void svc_disp_pic_show(void) BANKED
{
	colour_dither(pic.dither == DITHER_ON);
	pic.seek = 0u; /* the background is still forced: no blank needed */
	colour_sathue_forget();
	pic.todo = PIC_TODO_GAIN | PIC_TODO_CSC;
	pic_write();
}

void svc_disp_pic_sync(void) BANKED
{
	if (svc_disp_shown()) {
		if (pic.todo != 0u)
			pic_write();
	} else if (COLOUR_SRGB_IMAGE && colour_srgb_load(pic_tables(), true) == COLOUR_LOAD_MORE) {
		k_post(SVC_SET, EV_SET_PICTURE);
	}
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
