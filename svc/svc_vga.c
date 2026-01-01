// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Analog input service (make trial VGA=1, for the emulator: spec/vga/README.md "Builds"): what
 * svc/svc_dp.c is to the DP receiver. It starts the input once the HDMI receiver's init has run
 * (its power group holds the analog blocks too), looks at it once per main loop pass, and gives
 * each new description the verdict of the receiver policy (design:refusal-facts). An accepted
 * timing goes to the input service (svc/svc_input.c) as svc_in_vga with EV_IN_TIMING; a loss
 * parks a shown picture at once and is told after VGA_HOLD_MS, so a source that changes its mode
 * leaves no card in between.
 *
 * No event and no timer: the kernel calls svc_vga_pass() in each of its passes, after the DP
 * receiver's in an image that has both.
 */
#include "svc/svc.h"
#include "ip/ddc/ddc.h" /* ddc_vga_edid() */
#include "ip/edp/edp.h" /* edp_adc_bandgap() */
#include "ip/in/in.h"
#include "kernel/k.h"            /* k_get_mode(), k_now16() */
#include "lib/mode_policy.h"     /* mode_policy_decide() */
#include "lib/policy_limits.h"   /* POLICY_PIC_NONE, POLICY_ASPECT_DEFAULT */
#include "lib/records.h"         /* MODE_RUN, E_* */
#include "lib/settings_values.h" /* VCP_* */
#include "lib/xcopy.h"           /* XDATA_COPY */
#include "lib/panel.h"           /* panel: the geometry of the policy */

/* service phases */
#define VP_WAIT 0u /* not in run mode yet, or the HDMI receiver's init has not run */
#define VP_RUN  1u

/* a loss or a refusal stands this long before it is told, as on the DP input */
#define VGA_HOLD_MS 1000u

/**
 * struct svc_vga_state - the service's state
 * @phase: VP_*
 * @rx_up: the HDMI receiver's init has run
 * @edid: the EDID is served, or could not be
 * @gen: in_vga_gen() of the last verdict
 * @verdict: E_OK shown by the policy, E_POLICY refused with @dec, E_VIDEO nothing
 * @fed: the input service has a description of this input
 * @kept: in_vga_kept() that the settings service knows
 * @asked: the action row of the menu page that asked for the last automatic adjustment,
 * SVC_VGA_ROWS once its end was seen
 * @hold: a loss or a refusal waits since @t_hold
 * @t_hold: its start
 * @in: the description for the policy
 * @pan: the panel for the policy
 * @dec: its decision, or the input's own refusal
 */
static struct svc_vga_state {
	uint8_t phase;
	uint8_t rx_up;
	uint8_t edid;
	uint8_t gen;
	uint8_t verdict;
	uint8_t fed;
	uint8_t hold;
	uint8_t kept;
	uint8_t asked;
	uint16_t t_hold;
	struct policy_in in;
	struct policy_panel pan;
	struct mode_decision dec;
} XDATA svc_vga;

uint8_t XDATA svc_vga_away;

/* the facts of svc_in_vga an analog signal leaves open */
static void vga_facts(void)
{
	svc_in_vga.pixel_rep = 1u;
	svc_in_vga.pic_aspect = POLICY_PIC_NONE;
	svc_in_vga.avmute = false;
	svc_in_vga.fmt = in_vga_fmt();
	svc_in_vga.src_polarity = svc_in_vga.t.polarity;
	svc_vga.fed = 1u;
	svc_vga.hold = 0u;
}

/* a loss or a refusal begins to stand; a shown picture parks black meanwhile */
static void vga_hold_start(void)
{
	if (svc_vga.hold != 0u || (svc_vga.fed == 0u && svc_vga.verdict == E_VIDEO))
		return;
	svc_vga.hold = 1u;
	svc_vga.t_hold = k_now16();
	if (svc_vga.fed != 0u)
		svc_input_vga(EV_IN_GLITCH);
}

/* it has stood for VGA_HOLD_MS: the input service hears it */
static void vga_hold(void)
{
	if (svc_vga.hold == 0u || (uint16_t)(k_now16() - svc_vga.t_hold) < VGA_HOLD_MS)
		return;
	svc_vga.hold = 0u;
	if (svc_vga.verdict == E_POLICY) {
		svc_in_vga.known = in_vga_refused(&svc_in_vga.t);
		vga_facts();
		svc_input_vga_refused();
		return;
	}
	svc_vga.fed = 0u;
	svc_in_vga.known = false;
	svc_input_vga(EV_IN_LOST);
}

/* the verdict of a new description, or the end of one (once per change) */
static void vga_verdict(void)
{
	svc_vga.gen = in_vga_gen();
	svc_vga.verdict = in_vga_policy_in(&svc_vga.in, &svc_vga.dec);
	if (svc_panel_none() != 0u)
		svc_vga.verdict = E_PANEL_DATA;
	if (svc_vga.verdict != E_OK) {
		vga_hold_start();
		return;
	}
	svc_vga.pan.width = panel.h_active;
	svc_vga.pan.height = panel.v_active;
	svc_vga.pan.dv_start = panel.v_start;
	svc_vga.verdict =
		mode_policy_decide(&svc_vga.in, POLICY_ASPECT_DEFAULT, &svc_vga.pan, &svc_vga.dec);
	/* the display path makes the same decision and shows a refusal of it by itself */
	if (!in_vga_timing(&svc_in_vga.t, &svc_in_vga.w))
		return; /* not reached: E_OK has a timing */
	svc_in_vga.known = true;
	vga_facts();
	svc_input_vga(EV_IN_TIMING);
}

/**
 * svc_vga_refusal() - why the analog input refused the signal it told last
 * @d: the reason and the facts of the refusal (design:refusal-facts)
 *
 * Context: main (the input service).
 */
void svc_vga_refusal(struct mode_decision XDATA *d) BANKED
{
	XDATA_COPY(*d, svc_vga.dec);
}

/* the codes of the analog input over DDC/CI (spec/ddcci/README.md "Analog input") */
static const struct {
	uint8_t code;
	uint8_t what; /* IN_VGA_* */
	uint8_t max;
} CODE vga_vcp[] = {
	{ VCP_CLOCK, IN_VGA_CLOCK, VCP_CLOCK_MAX },
	{ VCP_CLOCK_PHASE, IN_VGA_PHASE, VCP_CLOCK_PHASE_MAX },
	{ VCP_HORIZONTAL_POSITION, IN_VGA_H, VCP_HORIZONTAL_POSITION_MAX },
	{ VCP_VERTICAL_POSITION, IN_VGA_V, VCP_VERTICAL_POSITION_MAX },
	{ VCP_AUTO_SETUP, IN_VGA_PICTURE, VCP_AUTO_SETUP_MAX },
	{ VCP_AUTO_COLOUR_SETUP, IN_VGA_COLOUR, VCP_AUTO_COLOUR_SETUP_MAX },
};

#define VGA_VCPS ((uint8_t)ARRAY_LEN(vga_vcp))

static uint8_t vga_vcp_at(uint8_t code)
{
	uint8_t i;

	for (i = 0u; i < VGA_VCPS; i++)
		if (vga_vcp[i].code == code)
			break;
	return i;
}

/**
 * svc_vga_max() - is a VCP code one of the analog input's
 * @code: the code
 *
 * Context: main.
 * Return: its largest value, 0: it is not.
 */
uint8_t svc_vga_max(uint8_t code) BANKED
{
	uint8_t i = vga_vcp_at(code);

	return i == VGA_VCPS ? 0u : vga_vcp[i].max;
}

/**
 * svc_vga_get() - an adjustment of the analog picture
 * @code: its VCP code
 *
 * An automatic adjustment reads 1 while it runs.
 * Context: main.
 * Return: the value, SV_NONE: no such code, or no analog picture.
 */
uint8_t svc_vga_get(uint8_t code) BANKED
{
	uint8_t i = vga_vcp_at(code);

	if (i == VGA_VCPS || in_vga_adjustable() == 0u)
		return SV_NONE;
	if (vga_vcp[i].what >= IN_VGA_PICTURE)
		return in_vga_auto_result() == IN_VGA_AUTO_RUNS ? 1u : 0u;
	return in_vga_get(vga_vcp[i].what);
}

/**
 * svc_vga_put() - set an adjustment of the analog picture, or begin the automatic one
 * @code: its VCP code
 * @v: the value
 *
 * Without an analog picture, or while an automatic adjustment runs, nothing happens.
 * Context: main.
 */
void svc_vga_put(uint8_t code, uint8_t v) BANKED
{
	uint8_t i = vga_vcp_at(code);

	if (i == VGA_VCPS)
		return;
	if (vga_vcp[i].what < IN_VGA_PICTURE)
		(void)in_vga_put(vga_vcp[i].what, v);
	else if (v != 0u)
		(void)in_vga_auto(vga_vcp[i].what);
}

/* what each value row of the menu page adjusts, in the order SVC_VGA_ROW_* */
static const uint8_t CODE vga_rows[SVC_VGA_ROWS] = {
	IN_VGA_PICTURE, IN_VGA_COLOUR, IN_VGA_H, IN_VGA_V, IN_VGA_CLOCK, IN_VGA_PHASE,
};

/**
 * svc_vga_page() - a page Source opens: is it the analog input's
 *
 * The end of an earlier automatic adjustment is not shown again.
 * Context: main (the menu service).
 * Return: 1 while an analog picture stands, else 0.
 */
uint8_t svc_vga_page(void) BANKED
{
	if (in_vga_auto_result() != IN_VGA_AUTO_RUNS)
		svc_vga.asked = SVC_VGA_ROWS;
	return in_vga_adjustable();
}

/**
 * svc_vga_row() - the value of a row of the menu page
 * @row: SVC_VGA_ROW_*
 *
 * Context: main (the menu service).
 * Return: the adjustment; for an action row what became of it (IN_VGA_AUTO_*), IN_VGA_AUTO_NONE
 * when the page did not ask for it; SV_NONE without an analog picture.
 */
uint8_t svc_vga_row(uint8_t row) BANKED
{
	if (row >= SVC_VGA_ROWS || in_vga_adjustable() == 0u)
		return SV_NONE;
	if (row > SVC_VGA_ROW_COLOUR)
		return in_vga_get(vga_rows[row]);
	return row == svc_vga.asked ? in_vga_auto_result() : IN_VGA_AUTO_NONE;
}

/**
 * svc_vga_row_put() - a key changed a row of the menu page
 * @row: SVC_VGA_ROW_*
 * @v: the new value; an action row begins its adjustment, whatever it is
 *
 * Context: main (the menu service).
 * Return: E_OK, or why nothing changed: E_BUSY (an automatic adjustment runs), E_ARG (a clock the
 * converter cannot make), E_VIDEO (no analog picture).
 */
uint8_t svc_vga_row_put(uint8_t row, uint8_t v) BANKED
{
	uint8_t err;

	if (row >= SVC_VGA_ROWS)
		return E_ARG;
	if (row > SVC_VGA_ROW_COLOUR)
		return in_vga_put(vga_rows[row], v);
	if (in_vga_auto_result() == IN_VGA_AUTO_RUNS)
		return E_BUSY;
	err = in_vga_auto(vga_rows[row]);
	if (err == E_OK)
		svc_vga.asked = row;
	return err;
}

/**
 * svc_vga_rx_up() - the HDMI receiver's init has run: the input group has its power
 *
 * Context: main.
 */
void svc_vga_rx_up(void) BANKED
{
	svc_vga.rx_up = 1u;
}

/**
 * svc_vga_rx_off() - the HDMI receiver switches the input group off now (power.md P9)
 *
 * The analog blocks lie in it: they go first. The next look of the receiver brings both back
 * (svc_vga_rx_up()). Also asked when the group is off already.
 * Context: main.
 */
void svc_vga_rx_off(void) BANKED
{
	svc_vga.rx_up = 0u;
	if (svc_vga.phase != VP_RUN)
		return;
	in_vga_power_down();
	svc_vga.phase = VP_WAIT;
}

/**
 * svc_vga_pass() - one main loop pass of the analog input
 *
 * Context: main (the kernel's pass, after the services).
 */
void svc_vga_pass(void) BANKED
{
	if (svc_vga.edid == 0u) {
		svc_vga.edid = 1u;
		ddc_vga_edid();
		svc_input_vga_start();
	}
	if (svc_vga.phase == VP_WAIT) {
		/* the run-mode rule of the receivers: never in safe mode or the hold-off */
		if (svc_vga.rx_up == 0u || k_get_mode() != MODE_RUN)
			return;
		/*
		 * the panel start did this before the receiver's group had its power, and belief:
		 * the converter's registers lose what is written without it
		 */
		edp_adc_bandgap();
		in_vga_power_up();
		svc_vga.gen = in_vga_gen();
		svc_vga.verdict = E_VIDEO;
		svc_vga.phase = VP_RUN;
		return;
	}
	svc_input_vga_pass();
	(void)in_vga_lock_step();
	svc_vga_away = in_vga_away();
	if (in_vga_kept() != svc_vga.kept) {
		svc_vga.kept = in_vga_kept();
		svc_set_vga();
	}
	if (in_vga_gen() != svc_vga.gen)
		vga_verdict();
	vga_hold();
}
