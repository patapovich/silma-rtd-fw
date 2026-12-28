// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The input verbs of the USB-C DP input (ip/in/in.h, DP builds only): the DP receiver's power,
 * answer, training and mode record (ip/dp_rx/dp_rx.h) in the codes every input kind gives the
 * receiver policy. The record is the source's own description of its stream (the attributes it
 * sends); a refused one becomes a policy reason with its facts (lib/dp_msa dp_msa_refusal()), an
 * accepted one the policy's input.
 */
#include "ip/in/in.h"
#include "ip/colour/csc.h" /* COLOUR_CSC_* */
#include "ip/dp_rx/dp_rx.h"
#include "chip/chip.h"   /* chip_dp_pwr_up() */
#include "chip_fields.h" /* DPRX_VBID_* */
#include "hal/reg.h"     /* REG_VTEST */
#include "lib/dp_clk.h"  /* the made syncs */
#include "lib/dp_msa.h"
#include "lib/dp_sink.h" /* dp_sink_phase() */
#include "lib/dpcd.h"    /* DPCD_SET_POWER */
#include "lib/xcopy.h"   /* XDATA_COPY */

/* the DP colour codes are the input codes (lib/dp_msa.h DP_MSA_COMP_*) */
#if DP_MSA_COMP_RGB != IN_COLOUR_RGB || DP_MSA_COMP_YCC422 != IN_COLOUR_YCC422 ||           \
	DP_MSA_COMP_YCC444 != IN_COLOUR_YCC444 || DP_MSA_COMP_Y_ONLY != IN_COLOUR_Y_ONLY || \
	DP_MSA_COMP_RESERVED != IN_COLOUR_UNKNOWN
#error "DP_MSA_COMP_* and IN_COLOUR_* differ"
#endif

/* the receiver's path look codes are the input codes */
#if DPRX_PATH_HDMI != IN_PATH_HDMI || DPRX_PATH_DP != IN_PATH_DP || DPRX_PATH_BACK != IN_PATH_BACK
#error "DPRX_PATH_* and IN_PATH_* differ"
#endif

/* no pixel repetition on DP: the attributes give the transported size */
#define PIXEL_REP_NONE 1u
/* bits a component the line buffer keeps in its 24-bit format */
#define DEPTH_PLAIN 8u

/* the stream carries a description, accepted or refused */
static bool rec_video(void)
{
	return dprx_mode.state == DPRX_MODE_OK || dprx_mode.state == DPRX_MODE_BAD;
}

#if POLICY_BOB
/* the receiver's codes of the field are the input codes */
#if DPRX_FIELD_NONE != IN_FIELD_NONE || DPRX_FIELD_VBID != IN_FIELD_MAC || \
	DPRX_FIELD_COUNT != IN_FIELD_CAPTURE
#error "DPRX_FIELD_* and IN_FIELD_* differ"
#endif

uint8_t in_dp_field(void)
{
	return dprx_mode.field;
}

/* the picture is made of fields; a marked stream whose fields are of one length is not */
static bool rec_interlaced(void)
{
	return dprx_mode.field != DPRX_FIELD_NONE;
}

/* the display can show fields */
static void may_bob(struct policy_in XDATA *p)
{
	p->bob = true;
}

/* the blank without the lines to the made V sync (the record's own, dp_stream.c) and @more */
#define MADE_V_REST(blank, more) ((blank) - (dprx_mode.less + (more)))
#else
static bool rec_interlaced(void)
{
	return REG_VTEST(DPRX_VBID_INTERLACE_MD, dprx_mode.vbid) != 0u;
}

#define may_bob(p)               ((void)(p))
#define MADE_V_REST(blank, more) ((blank) - (DP_CLK_V_LESS(blank) + (more)))
#endif

uint8_t in_dp_power_up(void)
{
	uint8_t err = chip_dp_pwr_up();

	if (err == E_OK)
		dprx_aux_init();
	return err;
}

void in_dp_answer(void)
{
	dprx_aux_on();
}

void in_dp_path_release(void)
{
	dprx_path_hdmi();
}

void in_dp_path_hold(uint8_t held)
{
	dprx_path_hold(held);
}

uint8_t in_dp_path_look(void)
{
	return dprx_path_look();
}

uint8_t in_dp_path_idle(void)
{
	return dprx_path_idle();
}

/* address bits 19:16 of the first 64 KiB of the DPCD */
#define DPCD_BITS_19_16 0u

/* the DPCD access port at 0x600: the source's last write, else the start value of dpcd_caps.tsv */
bool in_dp_awake(void)
{
	reg_fwr_rt(DPRX_DPCD_ADDR_HI_ADDR_PORT_H, DPCD_BITS_19_16);
	reg_wr(DPRX_DPCD_ADDR_MID_REG, HI8(DPCD_SET_POWER));
	reg_wr(DPRX_DPCD_ADDR_LO_REG, LO8(DPCD_SET_POWER));
	return (reg_rd(DPRX_DPCD_DATA_REG) & DPCD_POWER_M) == DPCD_POWER_D0;
}

void in_dp_defer(void)
{
	dprx_defer();
}

void in_dp_link_end(void)
{
	dprx_link_end();
}

uint8_t in_dp_lock_step(void)
{
	dprx_poll();
	return in_dp_status();
}

uint8_t in_dp_status(void)
{
	if (rec_video())
		return IN_ST_VIDEO;
	if (dprx_trained())
		return IN_ST_LOCKED;
	/* a training under way; after one (END) the link is down, or the source left */
	switch (dp_sink_phase()) {
	case DP_SINK_CR:
	case DP_SINK_EQ:
		return IN_ST_CLOCK;
	default:
		return IN_ST_NONE;
	}
}

bool in_dp_info(struct in_info XDATA *i)
{
	if (!rec_video()) {
		i->colour = IN_COLOUR_UNKNOWN;
		i->depth = 0u;
		i->interlaced = false;
		return false;
	}
	i->colour = dp_msa_comp(dprx_mode.msa.misc0, dprx_mode.msa.misc1);
	i->depth = dp_msa_depth(dprx_mode.msa.misc0);
	i->interlaced = rec_interlaced();
	return true;
}

uint8_t in_dp_error(void)
{
	return dprx_mode.err;
}

uint8_t in_dp_meas_src(void)
{
	return IN_MEAS_SRC_NONE;
}

uint8_t in_dp_gen(void)
{
	return dprx_mode.gen;
}

/* the receiver's check of an accepted stream: RGB or YCbCr of any depth; E_OK or E_FMT_CS */
static uint8_t rec_format(void)
{
	if (dp_msa_comp(dprx_mode.msa.misc0, dprx_mode.msa.misc1) > DP_MSA_COMP_YCC444)
		return E_FMT_CS;
	return E_OK;
}

uint8_t in_dp_policy_in(struct policy_in XDATA *p, struct mode_decision XDATA *d)
{
	uint8_t err;

	if (dprx_mode.state == DPRX_MODE_BAD)
		return dp_msa_refusal(dprx_mode.why, &dprx_mode.msa, dprx_mode.link_bw,
				      dprx_mode.lanes, d);
	if (dprx_mode.state != DPRX_MODE_OK)
		return E_VIDEO;
	err = rec_format();
	if (err != E_OK)
		return err;
	p->interlaced = rec_interlaced();
	may_bob(p);
	p->pixel_khz = dprx_mode.t.pixel_khz;
	p->h_total = dprx_mode.t.h_total;
	p->v_total = dprx_mode.t.v_total;
	p->h_active = dprx_mode.t.h_active;
	p->v_active = dprx_mode.t.v_active;
	p->pixel_rep = PIXEL_REP_NONE;
	return E_OK;
}

/*
 * The capture window of an accepted stream: the DP receiver makes its own syncs, both positive,
 * with a fixed place of the active area (lib/dp_clk.h; OF-DP-11), whatever
 * starts the attributes name. Coordinates as the HDMI receiver's measure gives them
 * (measure_active_read()): the H start as pixels from the sync's leading edge, the V start one line
 * before the first active line (CHIP_CAP_V_AUTO_LEAD, chip/rl6492/chip_cfg.h). The capture counts
 * that line one less than the made V start says.
 */
#define MADE_V_AT 1u
/* the same place behind the V sync that comes right before the picture (variable refresh) */
#define VARY_V_AT 0u
bool in_dp_timing(struct video_timing XDATA *t, struct video_window XDATA *w)
{
	uint16_t v;

	if (dprx_mode.state != DPRX_MODE_OK)
		return false;
	XDATA_COPY(*t, dprx_mode.t);
	/* the numbers from the record: a field behind a pointer costs its address each time */
	v = DP_CLK_VARY_H_START;
	w->v_start = VARY_V_AT;
	if (dprx_mode.vary == 0u) {
		v = dprx_mode.t.v_total - dprx_mode.t.v_active;
		v = MADE_V_REST(v, CHIP_CAP_V_AUTO_LEAD + MADE_V_AT);
		w->v_start = v;
		v = dprx_mode.t.h_total - dprx_mode.t.h_active - DP_CLK_H_START_LESS;
	}
	w->h_start = v;
	w->h_end = v + dprx_mode.t.h_active - 1u;
	w->v_end = w->v_start + dprx_mode.t.v_active - 1u;
	return true;
}

bool in_dp_refused(struct video_timing XDATA *t)
{
	if (dprx_mode.state != DPRX_MODE_BAD ||
	    (dprx_mode.why != DP_MSA_BW && dprx_mode.why != DP_MSA_MADE))
		return false;
	XDATA_COPY(*t, dprx_mode.t);
	return true;
}

uint8_t in_dp_fmt(void)
{
	uint8_t misc0 = dprx_mode.msa.misc0;
	uint8_t fmt;

	if (dprx_mode.state != DPRX_MODE_OK)
		return 0u;
	fmt = misc0 & DP_MSA_MISC0_FMT_M;
	if (fmt == 0u)
		return (misc0 & DP_MSA_MISC0_CEA_M) != 0u ? COLOUR_CSC_EXPAND : 0u;
	/* YCbCr is 16-235 / 16-240 with the CEA bit and without it, as xvYCC */
	fmt = (fmt == DP_MSA_MISC0_YCC422) ? (COLOUR_CSC_HALF | COLOUR_CSC_EXPAND) :
					     COLOUR_CSC_EXPAND;
	if ((dprx_mode.msa.misc1 & DP_MSA_MISC1_BT2020) != 0u)
		return fmt | COLOUR_CSC_YCC_2020;
	fmt |= (misc0 & DP_MSA_MISC0_BT709_M) != 0u ? COLOUR_CSC_YCC_709 : COLOUR_CSC_YCC_601;
	return fmt;
}

bool in_dp_deep(void)
{
	return dprx_mode.state == DPRX_MODE_OK && dp_msa_depth(dprx_mode.msa.misc0) > DEPTH_PLAIN;
}
