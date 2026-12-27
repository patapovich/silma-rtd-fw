// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Input service of an image with HDMI and the analog input (make trial VGA=1, for the emulator:
 * spec/vga/README.md "Builds"): the one owner of the display feed and of the scaler's capture
 * input, as svc/svc_input.c is with the DP receiver, and the same hooks of svc/svc.h. Each receiver
 * publishes its own copy (svc_in_hdmi, svc_in_vga); the shown one goes into svc_in.
 *
 * There is no input select yet (spec/vga/README.md "Which input is shown"): the input that is
 * shown stays until it is lost, then the other one is shown. The two share the capture input and
 * the measure, so only one can be measured at a time: the analog input takes them while the HDMI
 * receiver has no source it verified for HDMI_GONE_MS, and keeps them until its signal is lost or
 * refused. The HDMI receiver waits before its measure meanwhile (SVC_PATH_DP: the path is not its
 * own).
 *
 * Power and LED as in svc/svc_input.c (spec/power/power.md "Two inputs" D1-D4). No timer, no event
 * of its own: main context.
 */
#include "svc/svc.h"
#include "ip/in/in.h"
#include "kernel/k.h" /* k_post(), k_now16() */
#include "lib/mode_policy.h"
#include "lib/xcopy.h" /* XDATA_COPY */

/* shown input */
#define SHOWN_NONE 0u
#define SHOWN_HDMI 1u
#define SHOWN_VGA  2u

/*
 * an HDMI source that changes its mode is away for a moment; the analog input does not take
 * its place for so long
 */
#define HDMI_GONE_MS 3000u

/* the shown input's timing for the display path, and the analog input's published one */
struct svc_in_timing XDATA svc_in;
struct svc_in_timing XDATA svc_in_vga;

/**
 * struct svc_input_state - the service's state
 * @shown: SHOWN_*
 * @hdmi_has: the HDMI receiver has a published timing
 * @hdmi_src: it works on a source it verified
 * @hdmi_was: the last one left at @t_hdmi, less than HDMI_GONE_MS ago
 * @t_hdmi: when it left
 * @vga_has: the analog input has a description, accepted or refused
 * @vga_ref: that is a refused one
 * @vga_glitch: its picture parked by the EV_IN_GLITCH on its way to the display path
 * @lost_due: the shown input went at @t_lost, not told to the power look yet (power.md D2)
 * @t_lost: when it went
 */
static struct svc_input_state {
	uint8_t shown;
	uint8_t hdmi_has;
	uint8_t hdmi_src;
	uint8_t hdmi_was;
	uint16_t t_hdmi;
	uint8_t vga_has;
	uint8_t vga_ref;
	uint8_t vga_glitch;
	uint8_t lost_due;
	uint16_t t_lost;
} XDATA inp;

/* the HDMI input may be shown: a refused card gives way to a picture */
static uint8_t hdmi_may(void)
{
	return (inp.shown != SHOWN_VGA || inp.vga_ref != 0u) ? 1u : 0u;
}

static void show_hdmi(void)
{
	inp.shown = SHOWN_HDMI;
	inp.lost_due = 0u; /* a picture again: no loss left to tell (D2) */
	XDATA_COPY(svc_in, svc_in_hdmi);
}

static void show_vga(void)
{
	if (inp.shown != SHOWN_VGA)
		k_post(SVC_HDMI, EV_IN_PWR); /* a saving panel wakes now (power.md P4) */
	inp.shown = SHOWN_VGA;
	inp.lost_due = 0u;
	XDATA_COPY(svc_in, svc_in_vga);
	k_post(SVC_DISP, EV_IN_TIMING);
}

/* nothing to show; svc_in keeps the last timing but says it is none */
static void show_none(void)
{
	inp.shown = SHOWN_NONE;
	svc_in.known = false;
	k_post(SVC_DISP, EV_IN_LOST);
}

/**
 * svc_input_hdmi() - an event of the HDMI receiver for the display path
 * @ev: EV_IN_*
 *
 * Context: main.
 */
void svc_input_hdmi(uint8_t ev) BANKED
{
	if (ev == EV_IN_TIMING || ev == EV_IN_SHOW) {
		inp.hdmi_src = 1u;
		inp.hdmi_has = 1u;
		if (hdmi_may() == 0u)
			return;
		show_hdmi();
	} else if (ev == EV_IN_LOST) {
		inp.hdmi_has = 0u;
		if (inp.shown != SHOWN_HDMI)
			return;
		inp.shown = SHOWN_NONE;
		if (inp.vga_has != 0u)
			show_vga(); /* a refused signal kept its card */
		else
			show_none();
		return;
	} else if (hdmi_may() == 0u) {
		return; /* its copy has the state when it is shown */
	} else if (ev == EV_IN_AVMUTE) {
		svc_in.avmute = svc_in_hdmi.avmute;
	}
	k_post(SVC_DISP, ev);
}

/**
 * svc_input_hdmi_idle() - the HDMI receiver has no source that needs the capture input
 * @err: why (E_*), not needed here
 *
 * Context: main.
 */
void svc_input_hdmi_idle(uint8_t err) BANKED
{
	(void)err;
	if (inp.hdmi_src == 0u)
		return;
	inp.hdmi_src = 0u;
	inp.hdmi_was = 1u;
	inp.t_hdmi = k_now16();
}

/**
 * svc_input_hdmi_path() - whose the capture input is, asked before the HDMI receiver measures
 *
 * Asking says that the receiver has a source. A refused analog signal gives the input back.
 * Context: main.
 *
 * Return: SVC_PATH_HDMI, or SVC_PATH_DP while it is the analog input's.
 */
uint8_t svc_input_hdmi_path(void) BANKED
{
	inp.hdmi_src = 1u;
	if (in_vga_path() == 0u)
		return SVC_PATH_HDMI;
	if (inp.vga_ref == 0u)
		return SVC_PATH_DP;
	in_vga_path_release();
	return SVC_PATH_HDMI;
}

/**
 * svc_input_hdmi_counts() - the HDMI input may be shown
 *
 * Context: main.
 *
 * Return: 1, or 0 while the analog input's picture is shown.
 */
uint8_t svc_input_hdmi_counts(void) BANKED
{
	return hdmi_may();
}

/**
 * svc_input_vga() - the analog input's news
 * @ev: EV_IN_TIMING (svc_in_vga holds an accepted timing), EV_IN_GLITCH (it went, the picture
 *      parks) or EV_IN_LOST (it is gone)
 *
 * Context: main (svc/svc_vga.c).
 */
void svc_input_vga(uint8_t ev) BANKED
{
	if (ev == EV_IN_TIMING) {
		inp.vga_ref = 0u;
		inp.vga_has = 1u;
		if (inp.shown != SHOWN_HDMI)
			show_vga();
		return;
	}
	inp.vga_has = 0u;
	if (ev == EV_IN_GLITCH) {
		if (inp.shown == SHOWN_VGA) {
			inp.vga_glitch = 1u;
			k_post(SVC_DISP, EV_IN_GLITCH);
		}
		return;
	}
	inp.vga_ref = 0u;
	in_vga_path_release(); /* an HDMI source that waits is measured now */
	if (inp.shown != SHOWN_VGA)
		return;
	inp.lost_due = 1u;
	inp.t_lost = k_now16();
	k_post(SVC_LED, EV_RUN); /* searching, as the HDMI receiver's loss (power.md P1) */
	show_none();
}

/**
 * svc_input_vga_refused() - the analog input's signal is refused, svc_vga_refusal() says why
 *
 * Its card is shown when no HDMI picture is. Context: main (svc/svc_vga.c).
 */
void svc_input_vga_refused(void) BANKED
{
	inp.vga_has = 1u;
	inp.vga_ref = 1u;
	if (inp.shown != SHOWN_HDMI)
		show_vga();
}

/**
 * svc_input_vga_pass() - may the analog input take the capture input
 *
 * Context: main, once per pass before the input's look (svc/svc_vga.c).
 */
void svc_input_vga_pass(void) BANKED
{
	/* the tick wraps after a minute: the wait ends once */
	if (inp.hdmi_was != 0u && (uint16_t)(k_now16() - inp.t_hdmi) >= HDMI_GONE_MS)
		inp.hdmi_was = 0u;
	in_vga_path_hold((inp.hdmi_src != 0u || inp.hdmi_was != 0u) ? 1u : 0u);
}

/**
 * svc_input_refused() - the shown input is a signal its receiver refused
 * @d: the refusal (svc_vga_refusal()), only when it is
 *
 * Context: main (the display path, before its own decision).
 *
 * Return: 1 with @d written, else 0.
 */
uint8_t svc_input_refused(struct mode_decision XDATA *d) BANKED
{
	if (inp.shown != SHOWN_VGA || inp.vga_ref == 0u)
		return 0u;
	svc_vga_refusal(d);
	return 1u;
}

/**
 * svc_input_glitch_old() - an EV_IN_GLITCH the display path takes now is of a picture that is
 * replaced already
 *
 * Context: main (the display path).
 *
 * Return: 1 for an old one, else 0.
 */
uint8_t svc_input_glitch_old(void) BANKED
{
	if (inp.vga_glitch == 0u)
		return 0u;
	inp.vga_glitch = 0u;
	return (inp.shown == SHOWN_VGA && inp.vga_has == 0u) ? 0u : 1u;
}

/**
 * svc_input_armed() - the display path shows a picture: EV_DISP_ARMED to its receiver
 *
 * Context: main (the display path).
 */
void svc_input_armed(void) BANKED
{
	if (inp.shown == SHOWN_VGA)
		k_post(SVC_LED, EV_LED_ACTIVE);
	else
		k_post(SVC_HDMI, EV_DISP_ARMED);
}

/**
 * svc_input_nosig() - the power look's question: is an input shown
 * @t_nosig: the start of the no-signal time; now for the analog input's picture, the time of its
 *           loss once after it, else left
 *
 * Context: main (svc/svc_hdmi_pwr.c).
 *
 * Return: 1 while an input is shown, else 0.
 */
uint8_t svc_input_nosig(uint16_t XDATA *t_nosig) BANKED
{
	if (inp.shown == SHOWN_VGA) {
		*t_nosig = k_now16();
		return 1u;
	}
	if (inp.shown == SHOWN_HDMI)
		return 1u; /* the origin is the receiver's (P1) */
	if (inp.lost_due != 0u) {
		inp.lost_due = 0u;
		*t_nosig = inp.t_lost;
	}
	return 0u;
}
