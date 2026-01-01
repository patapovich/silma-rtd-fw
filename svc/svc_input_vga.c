// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Input service of an image with HDMI and the analog input (make trial VGA=1, for the emulator:
 * spec/vga/README.md "Builds"): the one owner of the display feed and of the scaler's capture
 * input, as svc/svc_input.c is with the DP receiver, and the same hooks of svc/svc.h. Each receiver
 * publishes its own copy (svc_in_hdmi, svc_in_vga); the shown one goes into svc_in.
 *
 * The select (spec/vga/README.md "Which input is shown"): with auto the input that is shown stays
 * until it is lost, then the other one is shown; with one input selected only that one is. The two
 * share the capture input and the measure, so only one can be measured at a time: with auto the
 * analog input takes them while the HDMI receiver has no source it verified for HDMI_GONE_MS, and
 * keeps them until its signal is lost or refused; with the analog input selected they are its own.
 * The HDMI receiver waits before its measure meanwhile (SVC_PATH_DP: the path is not its own) and
 * measures anew when they come back.
 *
 * SVC_INPUT_DP and SVC_NAMED_DP are the input beside HDMI: the analog one here.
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

/*
 * with both sources there at the start the HDMI one is shown: so long its receiver has to
 * find one before the analog input may take the capture input
 */
#define START_MS 1500u

/*
 * a select takes the HDMI picture away: it is black before the analog input takes the
 * capture input under it, two frames of 24 Hz
 */
#define PARK_MS 84u

/* the shown input's timing for the display path, and the analog input's published one */
struct svc_in_timing XDATA svc_in;
struct svc_in_timing XDATA svc_in_vga;

/**
 * struct svc_input_state - the service's state
 * @shown: SHOWN_*
 * @hdmi_src: it works on a source it verified
 * @hdmi_out: it was told that the capture input is not its own
 * @wait: ms from @t_wait on in which the analog input leaves the capture input alone, 0 if none
 * @t_wait: when that began
 * @sel: SVC_INPUT_* in force
 * @ask: the one asked for, plus 1; 0 if none
 * @last_vga: the input shown last was the analog one
 * @vga_has: the analog input has a description, accepted or refused
 * @vga_ref: that is a refused one
 * @vga_glitch: its picture parked by the EV_IN_GLITCH on its way to the display path
 * @lost_due: the shown input went at @t_lost, not told to the power look yet (power.md D2)
 * @t_lost: when it went
 */
static struct svc_input_state {
	uint8_t shown;
	uint8_t hdmi_src;
	uint8_t hdmi_out;
	uint16_t wait;
	uint16_t t_wait;
	uint8_t sel;
	uint8_t ask;
	uint8_t last_vga;
	uint8_t vga_has;
	uint8_t vga_ref;
	uint8_t vga_glitch;
	uint8_t lost_due;
	uint16_t t_lost;
} XDATA inp;

/* the HDMI input may be shown; with auto a refused card gives way to a picture */
static uint8_t hdmi_may(void)
{
	if (inp.sel != SVC_INPUT_AUTO)
		return inp.sel == SVC_INPUT_HDMI ? 1u : 0u;
	return (inp.shown != SHOWN_VGA || inp.vga_ref != 0u) ? 1u : 0u;
}

/* the analog input may be shown */
static uint8_t vga_may(void)
{
	if (inp.sel != SVC_INPUT_AUTO)
		return inp.sel == SVC_INPUT_DP ? 1u : 0u;
	return inp.shown != SHOWN_HDMI ? 1u : 0u;
}

/* the analog input leaves the capture input alone for @ms from now */
static void vga_waits(uint16_t ms)
{
	inp.wait = ms;
	inp.t_wait = k_now16();
}

static void show_hdmi(void)
{
	inp.shown = SHOWN_HDMI;
	inp.last_vga = 0u;
	inp.lost_due = 0u; /* a picture again: no loss left to tell (D2) */
	XDATA_COPY(svc_in, svc_in_hdmi);
}

static void show_vga(void)
{
	if (inp.shown != SHOWN_VGA)
		k_post(SVC_HDMI, EV_IN_PWR); /* a saving panel wakes now (power.md P4) */
	inp.shown = SHOWN_VGA;
	inp.last_vga = 1u;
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

/* the shown input goes and no other one is there: the no-signal time counts from now (D2) */
static void shown_gone(void)
{
	inp.lost_due = 1u;
	inp.t_lost = k_now16();
	k_post(SVC_LED, EV_RUN); /* searching, as the HDMI receiver's loss (power.md P1) */
	show_none();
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
		if (hdmi_may() == 0u)
			return;
		show_hdmi();
	} else if (ev == EV_IN_LOST) {
		if (inp.shown != SHOWN_HDMI)
			return;
		inp.shown = SHOWN_NONE;
		if (inp.vga_has != 0u && vga_may() != 0u)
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
	if (inp.sel == SVC_INPUT_AUTO)
		vga_waits(HDMI_GONE_MS);
}

/**
 * svc_input_hdmi_path() - whose the capture input is, asked before the HDMI receiver measures
 *
 * Asking says that the receiver has a source. With auto a refused analog signal gives the input
 * back. A timing the receiver holds is not shown any more once the input was another's: it measures
 * anew.
 * Context: main.
 *
 * Return: SVC_PATH_HDMI, SVC_PATH_DP while it is the analog input's, SVC_PATH_BACK once after that.
 */
uint8_t svc_input_hdmi_path(void) BANKED
{
	inp.hdmi_src = 1u;
	if (inp.sel == SVC_INPUT_DP || (in_vga_path() != 0u && inp.vga_ref == 0u)) {
		inp.hdmi_out = 1u;
		return SVC_PATH_DP;
	}
	if (in_vga_path() != 0u)
		in_vga_path_release();
	if (inp.hdmi_out == 0u)
		return SVC_PATH_HDMI;
	inp.hdmi_out = 0u;
	return SVC_PATH_BACK;
}

/**
 * svc_input_hdmi_counts() - the HDMI input may be shown
 *
 * Context: main.
 *
 * Return: 1, or 0 while the analog input's picture is shown or that input is selected.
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
		if (vga_may() != 0u)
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
	if (inp.shown == SHOWN_VGA)
		shown_gone();
}

/**
 * svc_input_vga_refused() - the analog input's signal is refused, svc_vga_refusal() says why
 *
 * Its card is shown when the input may be shown and no HDMI picture is. Context: main
 * (svc/svc_vga.c).
 */
void svc_input_vga_refused(void) BANKED
{
	inp.vga_has = 1u;
	inp.vga_ref = 1u;
	if (vga_may() != 0u)
		show_vga();
}

/**
 * svc_input_vga_start() - the analog input's first search begins: the HDMI receiver's goes first
 *
 * Context: main (svc/svc_vga.c).
 */
void svc_input_vga_start(void) BANKED
{
	vga_waits(START_MS);
}

/* a new select: the shown input that it does not allow goes, the other one is looked for */
static void take_select(uint8_t sel)
{
	if (sel == inp.sel)
		return;
	inp.sel = sel;
	inp.wait = 0u;
	if (sel == SVC_INPUT_HDMI) {
		inp.vga_has = 0u;
		inp.vga_ref = 0u;
		in_vga_path_release(); /* a waiting HDMI source is measured now */
		if (inp.shown == SHOWN_VGA)
			shown_gone();
	} else if (sel == SVC_INPUT_DP && inp.shown == SHOWN_HDMI) {
		vga_waits(PARK_MS);
		shown_gone();
	}
}

/**
 * svc_input_vga_pass() - take an asked select; may the analog input take the capture input
 *
 * Context: main, once per pass before the input's look (svc/svc_vga.c).
 */
void svc_input_vga_pass(void) BANKED
{
	uint8_t held = 0u;

	if (inp.ask != 0u) {
		take_select(inp.ask - 1u);
		inp.ask = 0u;
	}
	if (inp.wait != 0u || inp.sel == SVC_INPUT_HDMI ||
	    (inp.sel == SVC_INPUT_AUTO && inp.hdmi_src != 0u))
		held = 1u;
	in_vga_path_hold(held); /* not the last: no BANKED call ends a BANKED entry */
	/* the tick wraps after a minute: the wait ends once */
	if (inp.wait != 0u && (uint16_t)(k_now16() - inp.t_wait) >= inp.wait)
		inp.wait = 0u;
}

/**
 * svc_input_select() - ask for an input select
 * @sel: SVC_INPUT_AUTO, SVC_INPUT_HDMI or SVC_INPUT_DP (the analog input); others are ignored
 *
 * Taken at the next pass. Context: main (the DDC/CI service).
 */
void svc_input_select(uint8_t sel) BANKED
{
	if (sel <= SVC_INPUT_DP)
		inp.ask = sel + 1u;
}

/**
 * svc_input_asked() - the select asked for, or the one in force
 *
 * Context: main.
 *
 * Return: SVC_INPUT_*.
 */
uint8_t svc_input_asked(void) BANKED
{
	return inp.ask != 0u ? inp.ask - 1u : inp.sel;
}

/**
 * svc_input_named() - the input a host or the OSD is told
 *
 * The shown one; with nothing shown the selected one, with auto the one shown last (HDMI before
 * any).
 * Context: main.
 *
 * Return: SVC_NAMED_HDMI or SVC_NAMED_DP (the analog input).
 */
uint8_t svc_input_named(void) BANKED
{
	if (inp.shown == SHOWN_VGA)
		return SVC_NAMED_DP;
	if (inp.shown == SHOWN_HDMI || inp.sel == SVC_INPUT_HDMI)
		return SVC_NAMED_HDMI;
	return (inp.sel == SVC_INPUT_DP || inp.last_vga != 0u) ? SVC_NAMED_DP : SVC_NAMED_HDMI;
}

/**
 * svc_input_nopic() - the no-signal time is over with nothing shown (power.md D4)
 *
 * A select does not keep the panel dark while the other input has a source that waits for the
 * capture input: auto is asked for.
 * Context: main (svc/svc_hdmi_pwr.c).
 *
 * Return: 1 when auto was asked for, else 0.
 */
uint8_t svc_input_nopic(void) BANKED
{
	if (inp.sel == SVC_INPUT_AUTO || inp.shown != SHOWN_NONE)
		return 0u;
	if (inp.sel == SVC_INPUT_DP ? inp.hdmi_src == 0u : in_vga_status() < IN_ST_LOCKED)
		return 0u;
	svc_input_select(SVC_INPUT_AUTO);
	return 1u;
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
