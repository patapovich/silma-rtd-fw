// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The analog (VGA) input behind the input verbs (ip/in/in.h in_vga_*, spec/vga/README.md "From
 * nothing to a picture"): one step machine, a look per main loop pass, no wait inside. It looks for
 * syncs, samples with a trial clock, measures the frame, finds the timing (lib/vga_mode.c) and sets
 * the sampling clock and the window for it. A sync that changed or went starts it anew. The
 * capture input of the scaler is shared with the HDMI receiver: this input takes it only while the
 * input service lets it (in_vga_path_hold()), and waits before the first measure until then.
 */
#include "chip/chip.h"
#include "hal/reg.h"
#include "ip/in/in.h"
#include "ip/measure/measure.h"
#include "ip/vga/vga.h"
#include "kernel/k.h"
#include "lib/long_div.h"
#include "lib/policy_limits.h"
#include "lib/vga_clk.h"
#include "lib/vga_store.h"
#include "lib/xcopy.h"
#include "vga_cfg.h" /* the board's analog port */

STATIC_ASSERT(BOARD_VGA_PORT != 0u, "the board has the port");

/* steps (numbering; from VS_RUN on a description stands) */
#define VS_OFF    0u
#define VS_LOOK   1u /* edges on the H pin */
#define VS_STABLE 2u /* a steady H sync */
#define VS_V      3u /* a V sync edge */
#define VS_TYPE   4u /* the kind of syncs */
#define VS_TRIAL  5u /* the PLL locks to the trial clock */
#define VS_PATH   6u /* waits for the capture input */
#define VS_MEAS   7u /* frame measure */
#define VS_LOCK   8u /* the PLL locks to the clock of the mode */
#define VS_FRAME  9u /* a frame of the stage, for its V edge */
#define VS_RUN    10u
#define VS_BAD    11u /* a signal this input does not take */

/*
 * belief: an H sync gives edges in five looks of 300 us in a row; here one a
 * millisecond
 */
#define LOOKS   5u
#define LOOK_MS 2u /* two ticks: 1 ms or more */
/* belief: the longest waits, one tick more each */
#define STABLE_MS 13u
#define V_MS      91u
#define TYPE_MS   121u
#define PLL_MS    251u /* the delay unit 100 ms, the lock 150 ms */
#define FRAME_MS  61u
/* a shown input without a V sync for this long is gone: over two frames of 20 Hz */
#define V_LOST_MS 120u
/* this many measures in a row have to tell the same */
#define AGREE 2u
/* a measure off by more than this, twice, is another mode with the same H sync */
#define LINES_SLACK 1u
#define LINES_SPAN  (LINES_SLACK + LINES_SLACK)

/* line rates in 100 Hz (the unit) */
#define HF_PER_KHZ 10ul
/* the sampling clock's limit as a refusal names it, kHz */
#define CLOCK_MAX_KHZ (VGA_CLK_MAX / HF_PER_KHZ)

/* 8 bits a colour */
#define VGA_DEPTH 8u

/*
 * The place of the picture in the scaler's capture (measure_active_read() coordinates): the stage
 * hands it on VGA_CAP_H_START clocks behind H and one line before its V start
 */
#define PLACE_V_LESS (1u + CHIP_CAP_V_AUTO_LEAD)

/*
 * the measured sync width is taken as clocks of VGA_COUNT_KHZ: the two clocks are 0.1 % apart
 * (1 / 256 is close enough)
 */
#define COUNT_SLACK (VGA_COUNT_KHZ / 256u)
STATIC_ASSERT((CHIP_SYNCP_KHZ) + COUNT_SLACK > VGA_COUNT_KHZ &&
		      (CHIP_SYNCP_KHZ) < VGA_COUNT_KHZ + COUNT_SLACK,
	      "sync widths are in clocks of the mode table");

static struct {
	uint8_t step;
	uint8_t status;
	uint8_t err;
	uint8_t gen;
	uint8_t count; /* looks, agreeing or differing measures */
	uint8_t held;  /* the capture input is not for this input */
	uint8_t path;  /* it is this input's now */
	uint8_t why;   /* POLICY_REASON_* of a refused signal */
	uint8_t v_pin; /* V sync edges come on their own pin */
	uint8_t tried; /* a search found H and no signal since the power-up or the last syncs */
	uint16_t t0;   /* start of the running wait */
	uint16_t t_v;  /* the last V sync edge of a shown input */
	uint16_t trial;
	struct video_timing t; /* of the mode; t.pixel_khz 0: no timing found */
	struct video_timing pop;
} XDATA vga;

static uint8_t late(uint16_t ms)
{
	return (uint16_t)(k_now16() - vga.t0) >= ms ? 1u : 0u;
}

static void go(uint8_t step)
{
	vga.step = step;
	vga.count = 0u;
	vga.t0 = k_now16();
}

/* the end of what stands: the description, the sampling clock and the converter */
static void drop(void)
{
	if (vga.status == IN_ST_VIDEO)
		vga.gen++; /* a description ends */
	if (vga.step >= VS_TRIAL) {
		vga_auto_stop();
		vga_pll_off();
		vga_adc_off();
	}
}

/* the search from its start; @status tells whether a signal is there at all */
static void search(uint8_t status, uint8_t err)
{
	drop();
	if (vga.step > VS_LOOK && vga.step < VS_TRIAL)
		vga.tried = 1u;
	vga.status = status;
	vga.err = err;
	vga_sync_look();
	go(VS_LOOK);
}

/* a description stands: a picture, or a signal refused with vga.why */
static void tell(uint8_t step, uint8_t why)
{
	vga.why = why;
	vga.status = IN_ST_VIDEO;
	vga.err = why == (uint8_t)POLICY_REASON_NONE ? E_OK : E_POLICY;
	vga.gen++;
	vga_sync_clear();
	go(step);
	vga.t_v = vga.t0;
}

/* no H sync, or one that is none: the pin's other sign, then from the start */
static void stable_failed(void)
{
	if (vga_sync.inv != 0u) {
		search(IN_ST_NONE, E_VIDEO);
		return;
	}
	vga_sync_stable(1u);
	go(VS_STABLE);
}

static void step_look(void)
{
	if (late(LOOK_MS) == 0u)
		return;
	if (vga_sync_seen() == 0u) {
		search(IN_ST_NONE, E_VIDEO);
		return;
	}
	vga.count++;
	if (vga.count < LOOKS) {
		vga.t0 = k_now16();
		vga_sync_look();
		return;
	}
	vga_sync_stable(0u);
	go(VS_STABLE);
}

static void step_stable(void)
{
	if (vga_sync_is_stable() == 0u) {
		if (late(STABLE_MS) != 0u)
			stable_failed();
		return;
	}
	if (vga_sync_read() == 0u) {
		stable_failed();
		return;
	}
	vga_sync_clear();
	go(VS_V);
}

static void step_v(void)
{
	vga.v_pin = vga_sync_v();
	if (vga.v_pin == 0u) {
		if (late(V_MS) == 0u)
			return;
		if (vga_sync.inv == 0u) {
			stable_failed();
			return;
		}
		/* no V with either sign: H alone, or both in one, which the detection tells */
	}
	vga_sync_type_start();
	go(VS_TYPE);
}

/* the line rate, then the converter and the PLL with as many clocks in a line as it can make */
static void take_syncs(void)
{
	vga.tried = 0u;
	LDIV.n = CHIP_SYNCP_KHZ * HF_PER_KHZ + (vga_sync.period >> 1);
	LDIV.d = vga_sync.period;
	long_div_far();
	vga_now.m.hf = (uint16_t)LDIV.q;
	vga_now.m.h_sync = vga_sync.pulse;
	vga.trial = vga_clk_trial(vga_now.m.hf);
	vga_adc_on();
	if (vga_store.level_ok == VGA_STORE_LEVELS_OK)
		vga_adc_levels(vga_store.level);
	vga_cap_on();
	vga_pll_start(vga_now.m.hf, vga.trial);
	vga.status = IN_ST_CLOCK;
	go(VS_TRIAL);
}

static void step_type(void)
{
	uint8_t r = vga_sync_type();

	if (r == VGA_STEP_OK) {
		take_syncs();
	} else if (r == VGA_STEP_BAD) {
		vga.t.pixel_khz = 0u;
		tell(VS_BAD, POLICY_REASON_STREAM);
	} else if (r == VGA_STEP_NONE || late(TYPE_MS) != 0u) {
		search(IN_ST_NONE, E_VIDEO);
	}
}

/* 1 once the PLL has locked; a PLL that does not lock starts the search anew */
static uint8_t locked(void)
{
	uint8_t r = vga_pll_step();

	if (r == VGA_STEP_OK)
		return 1u;
	if (r == VGA_STEP_BAD || late(PLL_MS) != 0u)
		search(IN_ST_CLOCK, E_CLK);
	return 0u;
}

static void step_path(void)
{
	if (vga.path == 0u && vga.held != 0u)
		return;
	vga.path = 1u;
	measure_input_vga();
	go(VS_MEAS);
}

/* clocks of the sync processor to pixels and to kHz */
static void vga_clocks(void)
{
	vga.t.h_total = vga_now.mode.h_total;
	LDIV.n = (uint32_t)vga_sync.pulse * vga_now.mode.h_total;
	LDIV.d = vga_sync.period;
	long_div_far();
	vga.t.h_sync = (uint16_t)LDIV.q;
	LDIV.n = CHIP_SYNCP_KHZ * vga_now.mode.h_total;
	long_div_far();
	vga.t.pixel_khz = LDIV.q;
}

/* the timing as the other inputs give it, from the syncs and the mode found */
static void vga_describe(void)
{
	vga.t.v_total = vga.pop.v_total;
	vga.t.v_period = vga.pop.v_total;
	vga.t.h_active = vga_now.mode.width;
	vga.t.v_active = vga_now.mode.height;
	vga.t.v_sync = vga.pop.v_sync;
	vga.t.polarity = vga_now.m.polarity;
	vga_clocks();
	/* and to clocks of the measure */
	LDIV.n = CHIP_MEAS_CLK_KHZ * vga_sync.period;
	LDIV.d = CHIP_SYNCP_KHZ;
	long_div_far();
	vga.t.h_period = (uint16_t)LDIV.q;
}

/* the frame is known: the mode, its clock and its clamp, or the reason why not */
static void choose(void)
{
	uint16_t porch;

	vga_now.m.lines = vga.pop.v_total;
	vga_now.m.v_sync = vga.pop.v_sync > UINT8_MAX ? UINT8_MAX : (uint8_t)vga.pop.v_sync;
	vga_now.m.polarity = vga.pop.polarity & VIDEO_VSYNC_POSITIVE;
	if (vga_sync.positive != 0u)
		vga_now.m.polarity |= VIDEO_HSYNC_POSITIVE;
	if (vga_mode_find(&vga_now.m, &vga_now.mode) == VGA_FROM_NONE) {
		vga.t.pixel_khz = 0u;
		tell(VS_BAD, POLICY_REASON_STREAM);
		return;
	}
	vga_auto_mode();
	vga_describe();
	if (!vga_clk_fits(vga_now.m.hf, vga_now.mode.h_total)) {
		tell(VS_BAD, POLICY_REASON_LINK_BW);
		return;
	}
	porch = 0u;
	if (vga_now.mode.h_start > vga.t.h_sync)
		porch = vga_now.mode.h_start - vga.t.h_sync;
	vga_adc_clamp(porch);
	vga_pll_start(vga_now.m.hf, vga_now.mode.h_total);
	go(VS_LOCK);
}

static void step_meas(void)
{
	uint8_t r;

	if (vga_sync_changed() != 0u) {
		search(IN_ST_CLOCK, E_VIDEO);
		return;
	}
	if (late(MEASURE_RESET_MS) == 0u)
		return;
	if (late(MEASURE_WAIT_MS) != 0u) {
		search(IN_ST_CLOCK, E_MEAS);
		return;
	}
	/* the first call starts it; a result with an error starts anew by itself */
	r = measure_watch_poll(&vga.t);
	if (r != MEASURE_WATCH_POP)
		return;
	if (vga.count == 0u || vga.t.v_total != vga.pop.v_total || vga.t.v_sync != vga.pop.v_sync ||
	    vga.t.polarity != vga.pop.polarity) {
		vga.count = 1u;
		XDATA_COPY(vga.pop, vga.t);
		return;
	}
	vga.count++;
	if (vga.count >= AGREE)
		choose();
}

static void step_lock(void)
{
	if (locked() == 0u)
		return;
	vga_cap_signs(vga_now.m.polarity & VIDEO_VSYNC_POSITIVE);
	vga_cap_window(&vga_now.mode, vga_now.v_late);
	vga_cap_h_edge(vga_pll_phase(vga_now.phase));
	/* the display watchdog takes a V timeout of the on-line measure for a lost input */
	measure_watch_dp(&vga.t, 0u); /* its V total stays */
	vga_cap_v_clear();
	go(VS_FRAME);
}

static void step_frame(void)
{
	if (vga_cap_v_seen() == 0u) {
		if (late(FRAME_MS) != 0u)
			search(IN_ST_CLOCK, E_VIDEO);
		return;
	}
	if (vga_cap_v_edge(vga.count) == 0u) {
		vga_cap_v_clear();
		vga.count = 1u;
		return;
	}
	measure_watch_dp_go();
	tell(VS_RUN, POLICY_REASON_NONE);
	vga_auto_new();
}

/* a shown input: the same syncs, V sync comes, and the frame is still the one it was */
static void step_run(void)
{
	uint8_t r;

	if (vga_sync_v() != 0u)
		vga.t_v = k_now16();
	else if (vga.v_pin == 0u)
		vga.t_v = k_now16(); /* a refused signal without a V pin: only H can go */
	if (vga_sync_changed() != 0u || (uint16_t)(k_now16() - vga.t_v) >= V_LOST_MS) {
		search(IN_ST_NONE, E_VIDEO);
		return;
	}
	if (vga.step != VS_RUN || vga.path == 0u)
		return;
	/* another clock changes no time of the frame: it is no new description */
	if (vga_auto_step() != 0u)
		vga_clocks();
	r = measure_watch_poll(&vga.pop);
	if (r != MEASURE_WATCH_POP)
		return;
	if ((uint16_t)(vga.pop.v_total - vga.t.v_total + LINES_SLACK) <= LINES_SPAN) {
		vga.count = 0u;
		return;
	}
	vga.count++;
	if (vga.count >= AGREE)
		search(IN_ST_CLOCK, E_VIDEO);
}

void in_vga_power_up(void)
{
	vga_sync_on();
	vga.held = 1u;
	vga.tried = 0u;
	search(IN_ST_NONE, E_VIDEO);
}

void in_vga_power_down(void)
{
	drop();
	vga_sync_off();
	vga.path = 0u;
	vga.status = IN_ST_NONE;
	vga.err = E_VIDEO;
	vga.step = VS_OFF;
}

uint8_t in_vga_away(void)
{
	if (vga.step >= VS_TRIAL)
		return 0u;
	return vga.step <= VS_LOOK || vga.tried != 0u ? 1u : 0u;
}

uint8_t in_vga_lock_step(void)
{
	switch (vga.step) {
	case VS_OFF:
		break;
	case VS_LOOK:
		step_look();
		break;
	case VS_STABLE:
		step_stable();
		break;
	case VS_V:
		step_v();
		break;
	case VS_TYPE:
		step_type();
		break;
	case VS_TRIAL:
		if (locked() != 0u) {
			vga_sync_clear();
			vga.status = IN_ST_LOCKED;
			go(VS_PATH);
		}
		break;
	case VS_PATH:
		if (vga_sync_changed() != 0u)
			search(IN_ST_CLOCK, E_VIDEO);
		else
			step_path();
		break;
	case VS_MEAS:
		step_meas();
		break;
	case VS_LOCK:
		step_lock();
		break;
	case VS_FRAME:
		step_frame();
		break;
	default: /* VS_RUN, VS_BAD */
		step_run();
		break;
	}
	return vga.status;
}

void in_vga_path_hold(uint8_t held) BANKED
{
	if (vga.held == held)
		return;
	vga.held = held;
	/* a picture whose input was taken from it is set up again */
	if (held == 0u && vga.path == 0u && vga.step == VS_RUN)
		search(IN_ST_CLOCK, E_VIDEO);
}

void in_vga_path_release(void) BANKED
{
	vga.path = 0u;
	/* a set-up that measures or waits for a frame has nothing to look at any more */
	if (vga.step >= VS_MEAS && vga.step <= VS_FRAME)
		search(IN_ST_CLOCK, E_VIDEO);
}

uint8_t in_vga_path(void) BANKED
{
	return vga.path;
}

uint8_t in_vga_status(void) BANKED
{
	return vga.status;
}

uint8_t in_vga_error(void)
{
	return vga.err;
}

uint8_t in_vga_gen(void)
{
	return vga.gen;
}

uint8_t in_vga_info(struct in_info XDATA *info)
{
	info->colour = IN_COLOUR_RGB;
	info->depth = VGA_DEPTH;
	info->interlaced = false;
	return vga.status == IN_ST_VIDEO ? E_OK : E_VIDEO;
}

uint8_t in_vga_policy_in(struct policy_in XDATA *p, struct mode_decision XDATA *d)
{
	if (vga.status != IN_ST_VIDEO)
		return E_VIDEO;
	if (vga.err != E_OK) {
		d->reason = vga.why;
		d->unit = POLICY_UNIT_NONE;
		d->meas = 0u;
		d->lim_lo = 0u;
		d->lim_hi = 0u;
		if (vga.why == (uint8_t)POLICY_REASON_LINK_BW) {
			d->unit = POLICY_UNIT_KHZ;
			d->meas = vga.t.pixel_khz;
			d->lim_hi = CLOCK_MAX_KHZ;
		}
		return vga.err;
	}
	p->pixel_khz = vga.t.pixel_khz;
	p->h_total = vga.t.h_total;
	p->v_total = vga.t.v_total;
	p->h_active = vga.t.h_active;
	p->v_active = vga.t.v_active;
	p->pixel_rep = 1u;
	p->interlaced = false;
	p->bob = false;
	p->pic_aspect = POLICY_PIC_NONE;
	return E_OK;
}

bool in_vga_timing(struct video_timing XDATA *t, struct video_window XDATA *w)
{
	if (vga.status != IN_ST_VIDEO || vga.err != E_OK)
		return false;
	XDATA_COPY(*t, vga.t);
	w->h_start = VGA_CAP_H_START;
	w->h_end = VGA_CAP_H_START + vga.t.h_active - 1u;
	w->v_start = vga_now.v_window - PLACE_V_LESS;
	w->v_end = vga_now.v_window - PLACE_V_LESS + vga.t.v_active - 1u;
	return true;
}

bool in_vga_refused(struct video_timing XDATA *t)
{
	if (vga.status != IN_ST_VIDEO || vga.err == E_OK || vga.t.pixel_khz == 0u)
		return false;
	XDATA_COPY(*t, vga.t);
	return true;
}

uint8_t in_vga_adjustable(void)
{
	return vga.step == VS_RUN && vga.path != 0u ? 1u : 0u;
}

uint8_t in_vga_get(uint8_t what)
{
	return in_vga_adjustable() != 0u ? vga_auto_get(what) : 0u;
}

uint8_t in_vga_put(uint8_t what, uint8_t v)
{
	return in_vga_adjustable() != 0u ? vga_auto_put(what, v) : E_VIDEO;
}

uint8_t in_vga_auto(uint8_t what)
{
	if (in_vga_adjustable() == 0u)
		return E_VIDEO;
	vga_auto_ask(what);
	return E_OK;
}

uint8_t in_vga_auto_result(void)
{
	return vga_auto_result();
}

uint8_t in_vga_kept(void)
{
	return vga_now.kept;
}
