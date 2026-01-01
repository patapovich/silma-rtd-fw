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
#include "ip/dp_rx/dp_rx.h"
#include "chip/chip.h"   /* chip_dp_pwr_up() */
#include "chip_fields.h" /* DPRX_VBID_* */
#include "hal/reg.h"     /* REG_VTEST */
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

/* the capture path takes 8 bits per component, as from the HDMI receiver (OF-DP-10) */
#define DEPTH_CAPTURE 8u
/* no pixel repetition on DP: the attributes give the transported size */
#define PIXEL_REP_NONE 1u

/*
 * The record as the verbs read it, copied once per verb: fields at fixed addresses, so SDCC keeps
 * no record pointer in internal RAM across a call (the DP image has none left)
 */
static struct dprx_mode XDATA rec;

static void rec_take(void)
{
	XDATA_COPY(rec, *dprx_mode());
}

/* the stream carries a description, accepted or refused */
static bool rec_video(void)
{
	return rec.state == DPRX_MODE_OK || rec.state == DPRX_MODE_BAD;
}

static bool rec_interlaced(void)
{
	return REG_VTEST(DPRX_VBID_INTERLACE_MD, rec.vbid) != 0u;
}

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

uint8_t in_dp_lock_step(void)
{
	dprx_poll();
	return in_dp_status();
}

uint8_t in_dp_status(void)
{
	rec_take();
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
	rec_take();
	if (!rec_video()) {
		i->colour = IN_COLOUR_UNKNOWN;
		i->depth = 0u;
		i->interlaced = false;
		return false;
	}
	i->colour = dp_msa_comp(rec.msa.misc0, rec.msa.misc1);
	i->depth = dp_msa_depth(rec.msa.misc0);
	i->interlaced = rec_interlaced();
	return true;
}

uint8_t in_dp_error(void)
{
	return dprx_mode()->err;
}

uint8_t in_dp_meas_src(void)
{
	return IN_MEAS_SRC_NONE;
}

uint8_t in_dp_gen(void)
{
	return dprx_mode()->gen;
}

/* the receiver's checks of an accepted stream: E_OK, E_FMT_CS or E_FMT_DEPTH */
static uint8_t rec_format(void)
{
	if (dp_msa_comp(rec.msa.misc0, rec.msa.misc1) != DP_MSA_COMP_RGB)
		return E_FMT_CS;
	if (dp_msa_depth(rec.msa.misc0) != DEPTH_CAPTURE)
		return E_FMT_DEPTH;
	return E_OK;
}

uint8_t in_dp_policy_in(struct policy_in XDATA *p, struct mode_decision XDATA *d)
{
	uint8_t err;

	rec_take();
	if (rec.state == DPRX_MODE_BAD)
		return dp_msa_refusal(rec.why, &rec.msa, rec.link_bw, rec.lanes, d);
	if (rec.state != DPRX_MODE_OK)
		return E_VIDEO;
	err = rec_format();
	if (err != E_OK)
		return err;
	p->interlaced = rec_interlaced();
	p->pixel_khz = rec.t.pixel_khz;
	p->h_total = rec.t.h_total;
	p->v_total = rec.t.v_total;
	p->h_active = rec.t.h_active;
	p->v_active = rec.t.v_active;
	p->pixel_rep = PIXEL_REP_NONE;
	return E_OK;
}

/*
 * The capture window of an accepted stream, from the source's attributes alone (OF-DP-11):
 * the DP receiver is taken to hand the capture path the source's syncs, so the window has the
 * attributes' starts in the coordinates of the window the HDMI receiver's measure gives
 * (measure_active_read()): the H start as pixels from the sync's leading edge, which is already
 * the auto-function result + CHIP_CAP_H_AUTO_OFS there (auto H 70 = H start 71), so H takes no
 * offset here; the V start one line before the first active line (CHIP_CAP_V_AUTO_LEAD,
 * chip/rl6492/chip_cfg.h). The bench read of the auto-function on a DP stream (cable batch)
 * proves or corrects it
 */
bool in_dp_timing(struct video_timing XDATA *t, struct video_window XDATA *w)
{
	uint16_t v;

	rec_take();
	if (rec.state != DPRX_MODE_OK)
		return false;
	XDATA_COPY(*t, rec.t);
	w->h_start = rec.msa.h_start;
	w->h_end = rec.msa.h_start + rec.msa.h_active - 1u;
	v = rec.msa.v_start;
	if (v >= CHIP_CAP_V_AUTO_LEAD)
		v -= CHIP_CAP_V_AUTO_LEAD;
	w->v_start = v;
	w->v_end = v + rec.msa.v_active - 1u;
	return true;
}
