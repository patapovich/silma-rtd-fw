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
#include "svc/svc_calib.h"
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

/* small values share a byte: in some images they are in the IDATA area, which is full */
#define PIC_NIBBLE 4u
#define PIC_HALF   2u
STATIC_ASSERT(((RANGE_SETTING_MAX | DITHER_SETTING_MAX | SVC_HDR_HLG) >> PIC_HALF) == 0u,
	      "three values share a byte");

static struct {
	uint8_t range : PIC_NIBBLE; /* RANGE_* */
	uint8_t dither : PIC_HALF;  /* DITHER_* */
	uint8_t hdr : PIC_HALF;     /* SVC_HDR_* of the input, as taken for the picture */
	uint8_t sharp;              /* SHARP_OFF or a step up to SHARP_SETTING_MAX */
	uint8_t cts;    /* the Contrast setting minus CONTRAST_UNITY (mod 256): zero = default */
	uint8_t colour; /* COLOUR_PRESET_* */
	uint8_t seek;   /* passes left that look for the blank of a change */
	uint8_t todo;   /* PIC_TODO_*: settings changed, not written yet */
	uint8_t form;   /* the conversions as written last, COLOUR_CSC_* */
} XDATA pic;

STATIC_ASSERT(SVC_FMT_LIMITED - COLOUR_CSC_EXPAND == 0u && SVC_FMT_YCC - COLOUR_CSC_YCC == 0u &&
		      SVC_FMT_YCC_601 - COLOUR_CSC_YCC_601 == 0u &&
		      SVC_FMT_YCC_709 - COLOUR_CSC_YCC_709 == 0u &&
		      SVC_FMT_YCC_2020 - COLOUR_CSC_YCC_2020 == 0u &&
		      SVC_FMT_HALF - COLOUR_CSC_HALF == 0u,
	      "the format bits of an input are those of the conversions");

/*
 * pic_form() - the form of the two colour conversions: what the input sends, its range by the
 * setting unless that is auto, and the luma form of a sharpness step, which a YCbCr input has
 * already
 */
static uint8_t pic_form(void)
{
	uint8_t form = svc_in.fmt;

	if (pic.range != RANGE_AUTO) {
		form |= COLOUR_CSC_EXPAND;
		if (pic.range == RANGE_FULL)
			form ^= COLOUR_CSC_EXPAND;
	}
	if (pic.sharp != SHARP_OFF && (form & COLOUR_CSC_YCC) == 0u)
		form |= COLOUR_CSC_LUMA;
	return form;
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

#if SILMA_DEBUG || !SILMA_TARGET /* called by svc_dbg.c alone; host tests */
uint8_t svc_disp_range_set(uint8_t id) BANKED
{
	if (id > RANGE_SETTING_MAX)
		return E_ARG;
	pic.range = id;
	pic.todo |= PIC_TODO_CSC;
	pic_change();
	return E_OK;
}
#endif

#if SILMA_COLOUR_USER
STATIC_ASSERT(SV_BLACK_RED - SV_GAIN_RED == COLOUR_USER_BLACK &&
		      SV_SATURATION - SV_GAIN_RED == COLOUR_USER_SAT &&
		      SV_HUE - SV_GAIN_RED == COLOUR_USER_HUE &&
		      SV_GAMMA - SV_GAIN_RED == COLOUR_USER_GAMMA,
	      "colour_user[] in the order of the store");

/* the store value whose byte of colour_user[] is 0: the default of each */
static const uint8_t CODE user_zero[COLOUR_USER_VALUES] = {
	U8_MAX,
	U8_MAX,
	U8_MAX,
	CONTRAST_BLACK_ZERO,
	CONTRAST_BLACK_ZERO,
	CONTRAST_BLACK_ZERO,
	COLOUR_SATHUE_OFF,
	COLOUR_SATHUE_OFF,
	COLOUR_GAMMA_NATIVE,
};

/* the user colours, saturation, hue and gamma of the store */
static void user_take(const uint8_t XDATA *live)
{
	uint8_t i;
	uint8_t v;

	live += SV_GAIN_RED;
	for (i = 0u; i < COLOUR_USER_VALUES; i++) {
		v = *live++ ^ user_zero[i];
		if (v != colour_user[i]) {
			colour_user[i] = v;
			pic.todo |= PIC_TODO_GAIN;
		}
	}
}
#else
#define user_take(live) ((void)(live))
#endif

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
	v = live[SV_INPUT_RANGE];
	if (v != pic.range) {
		pic.range = v;
		pic.todo |= PIC_TODO_CSC;
	}
	user_take(live);
	if (pic.todo != 0u)
		pic_change();
}

#if SILMA_STUDY
/* the images with C5 49 (svc/svc_colour_dbg.c) */
void svc_disp_setting(uint8_t id, uint8_t v) BANKED
{
	uint8_t todo = PIC_TODO_GAIN;

	if (id == SV_CONTRAST) {
		v -= CONTRAST_UNITY;
		if (v == pic.cts)
			return;
		pic.cts = v;
	} else if (id == SV_COLOUR) {
		pic.colour = v;
	} else if (id == SV_SHARPNESS) {
		pic.sharp = v;
		todo = PIC_TODO_CSC;
	} else {
		id -= SV_GAIN_RED;
		colour_user[id] = v ^ user_zero[id];
	}
	pic.todo |= todo;
	pic_change();
}
#endif

#if SILMA_HDR_IN
#define PIC_IS_HDR()   (pic.hdr != SVC_HDR_NONE)
#define PIC_HDR_LOOK() pic_hdr_look()
#else
#define PIC_IS_HDR()   false
#define PIC_HDR_LOOK() ((void)0)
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

/* pic_tables() - the tables an HDR signal, else the colour preset and the gamma choice ask for */
static uint8_t pic_tables(void)
{
	uint8_t t;

	if (PIC_IS_HDR())
		return (uint8_t)(COLOUR_TABLES_HDR - SVC_HDR_PQ + pic.hdr);
	if (SILMA_CALIB && pic.colour == COLOUR_PRESET_CALIBRATED) {
		t = svc_calib_table();
		/* cppcheck-suppress knownConditionTrueFalse ; 0 in an image without the table */
		if (t != 0u)
			return t + (COLOUR_TABLES_CAL_A - 1u);
	}
	return pic_forms[pic.colour == COLOUR_PRESET_SRGB][colour_user[COLOUR_USER_GAMMA]];
}
#else
#define pic_tables() COLOUR_TABLES_NONE
#endif

#if SILMA_CALIB
STATIC_ASSERT(SVC_CALIB_PARTS - COLOUR_CAL_PARTS == 0u &&
		      SVC_CALIB_PART_POINTS - COLOUR_CAL_PART_POINTS == 0u,
	      "the parts of the store are those of the stage");

/* the matrix of a stored table goes with its first part, there or not */
static void pic_rows(uint8_t load)
{
	uint8_t i;

	if (load != COLOUR_LOAD_POINTS)
		return;
	for (i = 0u; i < COLOUR_PRESET_CHANNELS; i++)
		colour_sathue_row(i, svc_calib_row(i));
}

/* a show without a table whose parts are not in: without its matrix */
static void pic_rows_skip(uint8_t tables)
{
	if (tables >= COLOUR_TABLES_LIGHT)
		colour_sathue_skip();
}

/* the answer of colour_srgb_load(): the part of a stored table that it asks for goes there */
static uint8_t pic_points(uint8_t load)
{
	if (load < COLOUR_LOAD_POINTS)
		return load;
	pic_rows(load);
	return colour_srgb_points(svc_calib_points(load - COLOUR_LOAD_POINTS));
}

void svc_disp_calib(void) BANKED
{
	if (pic.colour != COLOUR_PRESET_CALIBRATED)
		return;
	pic.todo |= PIC_TODO_GAIN;
	pic_change();
}
#else
#define pic_points(load)      (load)
#define pic_rows_skip(tables) ((void)(tables))
#endif

/*
 * pic_white() - the preset of the gain stage with the tables @tables: a preset without its tables
 * has the white of Neutral, a calibration table has its white in it, the chain of an HDR signal the
 * white and the range of its picture
 */
static uint8_t pic_white(uint8_t tables)
{
	uint8_t colour = PIC_IS_HDR() ? COLOUR_PRESET_SRGB : pic.colour;

	if (colour == COLOUR_PRESET_CALIBRATED)
		/* cppcheck-suppress knownConditionTrueFalse ; DEBUG DP: no tables */
		return tables < COLOUR_TABLES_CAL_A ? COLOUR_PRESET_NEUTRAL : COLOUR_PRESET_NATIVE;
	/* cppcheck-suppress knownConditionTrueFalse ; DEBUG DP: no tables */
	if (colour == COLOUR_PRESET_SRGB && tables == COLOUR_TABLES_NONE)
		return COLOUR_PRESET_NEUTRAL;
	return colour;
}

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
 * parts of the new ones, on in the second. No frame is mixed. The matrix goes off and on with them.
 *
 * New values of the matrix in use go in a blank of their own: the white of a preset is in them, and
 * the rest of the change does not depend on when the main loop finds the next blank. A plain
 * helper: a BANKED function must not end with a BANKED call (docs/banking.md).
 */
static void pic_write(void)
{
	uint8_t form = pic_form();
	uint8_t tables = pic_tables();
	bool plain = false; /* a picture without the tables and the matrix, then the new ones */
	uint8_t load;
	uint8_t cts;
	uint8_t matrix = COLOUR_MATRIX_READY;

	do {
		/* the matrix has the white too: other tables take a picture without both */
		if ((pic.todo & PIC_TODO_GAIN) != 0u &&
		    colour_sathue_plan(tables, pic.seek != 0u)) {
			plain = true;
			tables = COLOUR_TABLES_NONE;
		}
		/* tables: a pass for each part under a shown picture, then the blank */
		while (COLOUR_SRGB_IMAGE && !plain) {
			load = pic_points(colour_srgb_load(tables, false));
			if (load == COLOUR_LOAD_READY)
				break;
			if (load == COLOUR_LOAD_CLEAR) {
				if (pic.seek == 0u) {
					colour_srgb_set(COLOUR_TABLES_NONE);
					continue;
				}
				colour_sathue_skip();
				plain = true;
				tables = COLOUR_TABLES_NONE;
				break;
			}
			if (pic.seek != 0u) {
				k_post(SVC_SET, EV_SET_PICTURE);
				return;
			}
			/* a stored table takes too long for a show: the rest under the picture */
			if (SILMA_CALIB && !PIC_IS_HDR() &&
			    pic.colour == COLOUR_PRESET_CALIBRATED) {
				pic_rows_skip(tables);
				plain = true;
				break;
			}
		}
		/* the long part, before the blank */
		if ((pic.todo & PIC_TODO_GAIN) != 0u) {
			cts = PIC_IS_HDR() ? 0u : pic.cts; /* the chain has its own white */
			/* cppcheck-suppress duplicateValueTernary ; DEBUG DP: no tables */
			load = plain ? COLOUR_TABLES_NONE : tables;
			colour_contrast_prepare((uint8_t)(cts + CONTRAST_UNITY), pic_white(load),
						tables);
			matrix = colour_sathue_prepare();
		}
		/* cppcheck-suppress knownConditionTrueFalse ; DEBUG DP: no matrix */
		if (matrix == COLOUR_MATRIX_MORE && pic.seek != 0u) {
			k_post(SVC_SET, EV_SET_PICTURE);
			return;
		}
		/* cppcheck-suppress knownConditionTrueFalse ; DEBUG DP: no matrix */
	} while (matrix == COLOUR_MATRIX_MORE);
	if (pic.seek == 0u) {
		/* cppcheck-suppress knownConditionTrueFalse ; DEBUG DP: no matrix */
		if (matrix == COLOUR_MATRIX_BLANK)
			colour_sathue_load();
		pic_write_now(form, tables);
		if (plain) {
			pic.todo = PIC_TODO_GAIN;
			pic_seek();
		}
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
	/* cppcheck-suppress knownConditionTrueFalse ; DEBUG DP: no matrix */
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
	pic.todo = plain ? PIC_TODO_GAIN : 0u;
	if (plain)
		pic_seek(); /* the parts of the new tables */
	if (form != pic.form)
		pic_latch(form);
}

void svc_disp_pic_show(void) BANKED
{
	colour_dither(pic.dither == DITHER_ON);
	pic.hdr = svc_in.hdr;
	pic.seek = 0u; /* the background is still forced: no blank needed */
	colour_sathue_forget();
	pic.todo = PIC_TODO_GAIN | PIC_TODO_CSC;
	pic_write();
}

#if SILMA_HDR_IN
/* the source changed its transfer function: no input event, the picture stays */
static void pic_hdr_look(void)
{
	if (pic.hdr == svc_in.hdr)
		return;
	pic.hdr = svc_in.hdr;
	pic.todo |= PIC_TODO_GAIN;
	pic_change();
}
#endif

void svc_disp_pic_sync(void) BANKED
{
	PIC_HDR_LOOK();
	if (svc_disp_shown()) {
		if (pic.todo != 0u)
			pic_write();
	} else if (COLOUR_SRGB_IMAGE &&
		   pic_points(colour_srgb_load(pic_tables(), true)) == COLOUR_LOAD_MORE) {
		k_post(SVC_SET, EV_SET_PICTURE);
	}
}

#if SILMA_DEBUG || !SILMA_TARGET /* called by svc_dbg.c alone; host tests */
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
#endif
