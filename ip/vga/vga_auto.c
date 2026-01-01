// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Adjustment of the analog input (spec/vga/README.md "Automatic adjustment"): clocks of a line,
 * sampling phase and place of the picture for a mode that is not known yet, the converter's black
 * and white when asked, and the same values by hand. One question to the measuring block
 * (ip/vga/vga_meter.c) at a time, a look per main loop pass, no wait inside. A picture that cannot
 * answer, dark, moving or without detail, leaves the values as they are. Called only by
 * ip/vga/in_vga.c while a mode is shown.
 */
#include "chip/chip.h"
#include "ip/in/in.h"
#include "ip/vga/vga.h"
#include "kernel/k.h"
#include "lib/vga_adj.h"
#include "lib/vga_clk.h"
#include "lib/vga_store.h"
#include "lib/video_timing.h"
#include "lib/xcopy.h"

/* what the procedure waits for (numbering) */
#define VW_NOTHING 0u
#define VW_PAUSE   1u /* PAUSE_MS */
#define VW_FRAMES  2u /* va.frames begins of a picture */
#define VW_METER   3u /* one answer of the measuring block */
#define VW_SWEEP   4u /* the sharpness at va.phases phases */
#define VW_CLOCK   5u /* another count of clocks in a line */

/* what comes then (numbering) */
#define VJ_IDLE    0u
#define VJ_LOOK    1u /* a new mode: is there a picture by now */
#define VJ_BOX     2u /* its edges, for the first time */
#define VJ_BOX_2   3u /* and again: does it stand still */
#define VJ_SHARP   4u /* how sharp it is with the clock it has */
#define VJ_ROUGH   5u /* another clock runs: how wide is it now */
#define VJ_WIDE    6u
#define VJ_FINE    7u  /* a clock close to the right one runs */
#define VJ_FINE_2  8u  /* and how sharp it is */
#define VJ_FOUND   9u  /* the best clock runs */
#define VJ_PHASE   10u /* the sharpness at every phase */
#define VJ_PLACE   11u /* the phase is set: where is the picture */
#define VJ_PLACE_2 12u
#define VJ_HAND    13u /* a clock set by hand runs */
#define VJ_BLACK   14u /* the levels: black of the porch, its brightest value */
#define VJ_BLACK_2 15u /* and its darkest */
#define VJ_BLACK_3 16u
#define VJ_WHITE   17u /* the brightest value of the picture */
#define VJ_WHITE_2 18u

/* a new mode is looked at once in this time until it shows something, this often */
#define PAUSE_MS 1000u
#define LOOKS    120u

/* two looks at the edges agree within so much */
#define NEAR_CLOCKS 4u
#define NEAR_LINES  1u
#define STILL_TRIES 5u

/*
 * a picture fills its lines when it is wider than 19 / 20 of them: only then says its width
 * something of the clock
 */
#define FILL_NUM 19u
#define FILL_DEN 20u

/* belief: phases of a look at the clock, and the steps that count */
#define COARSE_PHASES 16u
#define COARSE_STEP   2u /* 4 phases */
#define FINE_STEP     1u /* 2 phases, VGA_ADJ_STEP */
#define DIFF_CLOCK    0x40u
#define DIFF_PHASE    0x80u
/* belief: only steps over most of the range: at a bad phase none is left */
#define DIFF_SHARP 0xA0u
/*
 * the clock is right at once when the picture is as wide as it should be and the worst
 * phase is less than 3 / 4 as sharp as the best one: with a clock off by two every phase is right
 * somewhere in the line, and all are about equally sharp
 */
#define SHARP_SHIFT 2u
/* a picture with less than a step in four lines has no detail to judge a clock by */
#define DETAIL_SHIFT 2u

/* a clock is better when it is sharper by an eighth */
#define BETTER_SHIFT 3u

/* rounds from the width to the clock */
#define ROUGH_TRIES 4u
/*
 * belief (80 to 110 ns): the window ends this long before H sync: 100
 * ns, in 1e-5 of rate x clocks
 */
#define BEFORE_SYNC 100000ul
#define LINE_FIRST  4u /* the first line the search for edges can start at */
#define MARGIN      2u /* clocks and lines kept away from an edge */
#define SIZE_LEAST  8u /* a lit part no larger than this has no inside */
#define CLOCK_STEP  2u /* lines have an even count of clocks */
#define WIDTH_NEAR  1u /* clocks an edge may be off by its phase */
#define PORCH_LEAST 8u /* clocks of the porch between the clamp and the picture */

/* belief: the levels */
#define LEVELS_RAISE 16u   /* the offset so much up, or black is cut off */
#define GAIN_LEAST   0xFFu /* nothing is brighter than white with it */
#define OFFSET_ZERO  0x80u
#define WHITE_LEAST  60u /* darker than this is no white */
#define WHITE_TRIES  8u
#define ROUNDS       2u
#define COLOURS      3u
/* in the end so many codes more gain: white is all of the range, noise does not show */
#define WHITE_FULL 2u

/* waits end after this many frames more than they should take */
#define FRAMES_MORE 8u
#define FRAMES_SET  2u /* a new value stands in the whole frame */
/*
 * a sweep starts at a frame's begin, and the first sum stands two frames later
 * (vga_meter_sweep_go())
 */
#define SWEEP_LEAD  2u
#define SWEEP_TRIES 4u

/* the values by hand: this one is the middle, a step is a clock or a line */
#define HAND_MIDDLE 50u
#define HAND_LAST   100u
#define PHASE_LAST  63u

/* V sync comes up to this much later, so that the picture can move both ways */
#define V_LATE_MAX   16u
#define V_START_LAST 0xFFu /* the stored byte */

#define HF_PER_MS 10u /* (unit of struct vga_meas): lines x this / rate = a frame in ms */

struct vga_now XDATA vga_now;

static struct {
	uint8_t wait;   /* VW_* */
	uint8_t job;    /* VJ_*: what the answer is for */
	uint8_t wish;   /* asked for and not begun: IN_VGA_PICTURE or IN_VGA_COLOUR, 0: none */
	uint8_t asked;  /* started by the user: it ends with an answer */
	uint8_t result; /* IN_VGA_AUTO_* */
	uint8_t frames;
	uint8_t frame_ms;
	uint8_t looks;  /* looks left at a new mode */
	uint8_t narrow; /* a new mode was adjusted by a picture with dark edges */
	uint8_t fills;  /* the picture fills its lines */
	uint8_t tries;
	uint8_t span;  /* clocks to try on both sides, 0: on the way */
	uint8_t again; /* sweeps begun again */
	uint8_t phases;
	uint8_t at;    /* frames of the running sweep: see SWEEP_LEAD */
	uint8_t shift; /* the sums of a sweep over the phases fit a byte so */
	uint8_t moved; /* the clock is another one: in_vga.c describes it */
	uint8_t v_to;  /* lines V sync shall come later */
	uint8_t nth;   /* the sum that is taken, from 0 on */
	uint8_t round;
	uint16_t t0;
	uint16_t limit; /* of the wait, ms */
	uint16_t t_end; /* the last begin of a picture */
	uint16_t total; /* the clock tried */
	uint16_t last;  /* the last one to try */
	uint16_t best_total;
	uint16_t hand; /* clocks of a line asked for by hand, 0: none */
	uint32_t l;    /* scratch: a temporary would spill into internal RAM */
	uint32_t hi;
	uint32_t lo;
	uint32_t best;
	union {
		struct { /* clock, phase and place */
			struct vga_box box;
			struct vga_box old;
		} p;
		struct { /* the levels */
			uint8_t level[VGA_STORE_LEVELS];
			uint8_t seen[COLOURS];
			uint8_t dark[COLOURS];
		} c;
	} u;
	uint8_t sums[VGA_ADJ_PHASES];
	struct vga_tune tune;
} XDATA va;

static void wait_for(uint8_t wait, uint8_t job, uint8_t frames)
{
	va.wait = wait;
	va.job = job;
	va.frames = frames;
	va.t0 = k_now16();
	va.limit = (uint16_t)va.frame_ms * (uint8_t)(frames + FRAMES_MORE);
	va.t_end = va.t0;
	vga_cap_frame_clear();
}

/* the end: with an answer for the user, or a new mode is looked at again later */
static void end(uint8_t result)
{
	vga_meter_stop();
	va.job = VJ_IDLE;
	va.wait = VW_NOTHING;
	if (va.asked != 0u)
		va.result = result;
	va.asked = 0u;
	if (va.looks != 0u) {
		va.looks--;
		wait_for(VW_PAUSE, VJ_LOOK, 0u);
	}
}

/* H sync in sampling clocks */
static uint16_t sync_clocks(void)
{
	return (uint16_t)((uint32_t)vga_sync.pulse * vga_now.mode.h_total / vga_sync.period);
}

/* the phase, and the clock edge that goes with it at the clock there is */
static void phase_set(void)
{
	vga_cap_h_edge(vga_pll_phase(vga_now.phase));
}

/* a value by hand has its middle at the table's, or at the one there is when that is far off */
static uint16_t centre(uint16_t base, uint16_t is)
{
	return (uint16_t)(is - base + HAND_MIDDLE) > HAND_LAST ? is : base;
}

/* the values of the mode are kept, and in_vga.c tells it */
static void tune_keep(void)
{
	vga_now.base_total = centre(vga_now.base_total, vga_now.mode.h_total);
	vga_now.base_h = centre(vga_now.base_h, vga_now.mode.h_start);
	vga_now.base_v = centre(vga_now.base_v, vga_now.mode.v_start);
	va.tune.h_total = vga_now.mode.h_total;
	va.tune.h_start = vga_now.mode.h_start;
	va.tune.v_start = (uint8_t)vga_now.mode.v_start;
	va.tune.phase = vga_now.phase;
	vga_store_put(&vga_now.m, &va.tune);
	vga_now.kept++;
}

/* the picture starts at @h, @v, as far as the stage can move it */
static void place_set(uint16_t h, uint16_t v)
{
	uint16_t n = vga_now.mode.h_total - vga_now.mode.width;

	if (h > n)
		h = n;
	if (h <= VGA_CAP_H_START)
		h = VGA_CAP_H_START + 1u;
	n = vga_now.m.lines - vga_now.mode.height;
	if (n > V_START_LAST)
		n = V_START_LAST;
	if (v > n)
		v = n;
	if (v < vga_now.v_window)
		v = vga_now.v_window;
	vga_now.mode.h_start = h;
	vga_now.mode.v_start = v;
	vga_cap_h_place(h);
	va.v_to = (uint8_t)(v - vga_now.v_window);
	n = sync_clocks();
	if (h > n)
		h -= n;
	else
		h = 0u;
	vga_adc_clamp(h);
}

/* the edges of the picture are searched for in all of the frame but the syncs and the clamp */
static void box_start(uint8_t job)
{
	uint16_t n = sync_clocks() + vga_adc_clamp_end() + MARGIN;

	vga_meter_area.left = n;
	n = (uint16_t)((uint32_t)vga_now.m.hf * vga_now.mode.h_total / BEFORE_SYNC);
	vga_meter_area.right = vga_now.mode.h_total - n - MARGIN;
	vga_meter_area.top = LINE_FIRST;
	if (vga_now.m.v_sync >= LINE_FIRST)
		vga_meter_area.top = vga_now.m.v_sync + 1u;
	vga_meter_area.bottom = vga_now.m.lines - MARGIN;
	vga_meter_edges();
	wait_for(VW_METER, job, COLOURS + FRAMES_SET);
}

/* the sharpness inside the edges found; the steps to the dark on both sides count at every phase */
static void sweep_start(uint8_t phases, uint8_t step, uint8_t diff, uint8_t job)
{
	vga_meter_area.left = va.u.p.box.left - MARGIN;
	vga_meter_area.right = va.u.p.box.right + MARGIN;
	vga_meter_area.top = va.u.p.box.top;
	vga_meter_area.bottom = va.u.p.box.bottom;
	va.phases = phases;
	va.at = 0u;
	va.hi = 0u;
	va.lo = UINT32_MAX;
	/* the chip counts its own steps: half ones with the output divided once more */
	vga_meter_sweep(phases, step + vga_pll_slow(), diff);
	wait_for(VW_SWEEP, job, phases + SWEEP_LEAD + 1u);
}

static void coarse_start(uint8_t job)
{
	sweep_start(COARSE_PHASES, COARSE_STEP, job == VJ_SHARP ? DIFF_SHARP : DIFF_CLOCK, job);
}

static void fine_start(void)
{
	va.shift = 0u;
	sweep_start(VGA_ADJ_PHASES, FINE_STEP, DIFF_PHASE, VJ_PHASE);
}

/* another clock, when the converter and the picture allow it: 1 = it is on its way */
static uint8_t clock_start(uint16_t total, uint8_t job)
{
	if (!vga_clk_fits(vga_now.m.hf, total) || total < vga_now.mode.width + VGA_CAP_H_START)
		return 0u;
	va.total = total;
	vga_pll_move(total);
	wait_for(VW_CLOCK, job, FRAMES_SET);
	return 1u;
}

/* the clock runs: what depends on it follows */
static void clock_done(void)
{
	vga_now.mode.h_total = va.total;
	va.moved = 1u;
	phase_set();
}

/* the next clock around the one the width says, or the best of them */
static void fine_next(void)
{
	while (va.total < va.last) {
		va.total += CLOCK_STEP;
		if (clock_start(va.total, VJ_FINE) != 0u)
			return;
	}
	if (clock_start(va.best_total, VJ_FOUND) == 0u)
		end(IN_VGA_AUTO_UNSURE); /* not reached: it ran before */
}

/* va.l: a sum that says something of the clock */
static void detail(void)
{
	va.l = vga_now.mode.width;
	va.l *= vga_now.mode.height;
	va.l >>= DETAIL_SHIFT;
}

/* the clock that runs, then the ones around it, as far as the width can be wrong by a pixel or two
 */
static void fine_range(void)
{
	uint16_t n = (uint16_t)(vga_now.mode.h_total / vga_now.mode.width) + 1u;

	va.span = (uint8_t)(n << 1);
	va.total = vga_now.mode.h_total;
	va.best_total = va.total;
	va.last = va.total + va.span;
	detail();
	va.best = va.l;
	va.again = 0u;
	coarse_start(VJ_FINE_2);
}

/*
 * the contrast of the phases with this clock is known. The one the width says is the first, another
 * has to be clearly better: a picture with nothing but its edges is equally sharp with all of them
 */
static void fine_judge(void)
{
	va.hi -= va.lo;
	va.l = va.hi;
	va.l >>= BETTER_SHIFT;
	va.l = va.hi - va.l;
	if (va.l > va.best) {
		va.best = va.hi;
		va.best_total = va.total;
	}
	if (va.span != 0u) {
		va.total -= va.span + CLOCK_STEP;
		va.span = 0u;
	}
	fine_next();
}

/* @a and @b differ by at most @d */
static uint8_t near_by(uint16_t a, uint16_t b, uint8_t d)
{
	return (uint16_t)(a - b + d) <= (uint16_t)d + d ? 1u : 0u;
}

/* not 0: the picture is as wide as it should be, within a clock */
static uint8_t width_ok(void)
{
	uint16_t n = va.u.p.box.right - va.u.p.box.left + 1u;

	return near_by(n, vga_now.mode.width, WIDTH_NEAR);
}

static void rough_next(void)
{
	uint16_t n = va.u.p.box.right - va.u.p.box.left + 1u;

	n = vga_adj_total(vga_now.mode.h_total, vga_now.mode.width, n);
	if (width_ok() != 0u || n == vga_now.mode.h_total) {
		fine_range();
		return;
	}
	va.tries++;
	if (va.tries > ROUGH_TRIES || clock_start(n, VJ_ROUGH) == 0u) {
		/* no clock makes it as wide: the table's again */
		if (clock_start(vga_now.base_total, VJ_FOUND) == 0u)
			end(IN_VGA_AUTO_UNSURE);
	}
}

/* not 0: the clock is right as it is */
static uint8_t sharp(void)
{
	if (va.u.p.box.right - va.u.p.box.left + 1u != vga_now.mode.width)
		return 0u;
	detail();
	if (va.hi <= va.l)
		return 0u;
	va.l = va.hi;
	va.l >>= SHARP_SHIFT;
	va.l = va.hi - va.l;
	return va.lo < va.l ? 1u : 0u;
}

/* the edges are read: 0 = nothing is lit */
static uint8_t box_read(void)
{
	XDATA_COPY(va.u.p.old, va.u.p.box);
	return vga_meter_box(&va.u.p.box);
}

static uint8_t box_same(void)
{
	return near_by(va.u.p.box.left, va.u.p.old.left, NEAR_CLOCKS) &&
			       near_by(va.u.p.box.right, va.u.p.old.right, NEAR_CLOCKS) &&
			       near_by(va.u.p.box.top, va.u.p.old.top, NEAR_LINES) &&
			       near_by(va.u.p.box.bottom, va.u.p.old.bottom, NEAR_LINES) ?
		       1u :
		       0u;
}

/* the edges stand still */
static void box_steady(void)
{
	uint16_t n = va.u.p.box.right - va.u.p.box.left + 1u;

	/* both under 2^16: a line has at most VGA_CLK_LINE_MAX clocks */
	va.fills = n * FILL_DEN >= vga_now.mode.width * FILL_NUM ? 1u : 0u;
	/* a new mode with dark edges is adjusted once by what there is, then it waits for more */
	if (va.asked == 0u && va.fills == 0u && va.narrow != 0u) {
		end(IN_VGA_AUTO_UNSURE);
		return;
	}
	if (n <= SIZE_LEAST || va.u.p.box.bottom <= va.u.p.box.top + SIZE_LEAST) {
		end(IN_VGA_AUTO_UNSURE);
		return;
	}
	va.again = 0u;
	coarse_start(VJ_SHARP);
}

/* the clock and the phase stand: the place, and all of it is kept */
static void place_found(void)
{
	va.total = vga_adj_place(vga_now.mode.h_start, vga_now.mode.width, va.u.p.box.left,
				 va.u.p.box.right);
	va.last = vga_adj_place(vga_now.mode.v_start, vga_now.mode.height, va.u.p.box.top,
				va.u.p.box.bottom);
	place_set(va.total, va.last);
	if (va.fills != 0u)
		va.looks = 0u;
	else
		va.narrow = 1u;
	/* a mode adjusted by a part of its picture is a new one again the next time */
	if (va.fills != 0u || va.asked != 0u)
		tune_keep();
	va.looks = va.asked != 0u ? 0u : va.looks;
	end(IN_VGA_AUTO_DONE);
}

static void levels_give_up(uint8_t result)
{
	uint8_t i;

	for (i = 0u; i < VGA_STORE_LEVELS; i++)
		va.u.c.level[i] = vga_store.level_ok == VGA_STORE_LEVELS_OK ? vga_store.level[i] :
									      OFFSET_ZERO;
	vga_adc_levels(va.u.c.level);
	end(result);
}

/* black is looked at with every offset a little up */
static void black_start(void)
{
	uint8_t i;

	for (i = COLOURS; i < VGA_STORE_LEVELS; i++)
		va.u.c.level[i] += LEVELS_RAISE;
	vga_adc_levels(va.u.c.level);
	wait_for(VW_FRAMES, VJ_BLACK, FRAMES_SET);
}

/* the porch between the clamp and the picture */
static void porch_peak(uint8_t bright, uint8_t job)
{
	vga_meter_area.left = sync_clocks() + vga_adc_clamp_end() + MARGIN;
	vga_meter_area.right = vga_now.mode.h_start - MARGIN - MARGIN;
	vga_meter_area.top = vga_now.mode.v_start;
	vga_meter_area.bottom = vga_now.mode.v_start + vga_now.mode.height - 1u;
	if (vga_meter_area.right < vga_meter_area.left + PORCH_LEAST) {
		/* a short porch: the clocks right before the picture */
		vga_meter_area.left = vga_meter_area.right - MARGIN;
	}
	vga_meter_peak(bright);
	wait_for(VW_METER, job, FRAMES_SET);
}

static void white_start(void)
{
	vga_adc_levels(va.u.c.level);
	wait_for(VW_FRAMES, VJ_WHITE, FRAMES_SET);
}

/* the darkest and the brightest value of the porch are known: their middle is black */
static void black_found(void)
{
	uint8_t i;
	uint8_t n;

	for (i = 0u; i < COLOURS; i++) {
		n = (uint8_t)(((uint16_t)va.u.c.dark[i] + va.u.c.seen[i] + 1u) >> 1);
		if (n == 0u || n > va.u.c.level[COLOURS + i]) {
			levels_give_up(IN_VGA_AUTO_UNSURE);
			return;
		}
		va.u.c.level[COLOURS + i] -= n;
	}
	va.tries = 0u;
	white_start();
}

static void white_found(void)
{
	uint8_t i;
	uint8_t off = 0u;

	for (i = 0u; i < COLOURS; i++) {
		if (va.u.c.seen[i] < WHITE_LEAST) {
			levels_give_up(IN_VGA_AUTO_UNSURE);
			return;
		}
		if ((uint8_t)(va.u.c.seen[i] - VGA_ADJ_WHITE + 1u) <= 1u)
			continue;
		va.u.c.level[i] = vga_adj_gain(va.u.c.level[i], va.u.c.seen[i]);
		off = 1u;
	}
	va.tries++;
	if (off != 0u) {
		if (va.tries < WHITE_TRIES)
			white_start();
		else
			levels_give_up(IN_VGA_AUTO_UNSURE);
		return;
	}
	va.round++;
	if (va.round < ROUNDS) {
		black_start();
		return;
	}
	for (i = 0u; i < COLOURS; i++)
		if (va.u.c.level[i] >= WHITE_FULL)
			va.u.c.level[i] -= WHITE_FULL;
	vga_adc_levels(va.u.c.level);
	for (i = 0u; i < VGA_STORE_LEVELS; i++)
		vga_store.level[i] = va.u.c.level[i];
	vga_store.level_ok = VGA_STORE_LEVELS_OK;
	vga_store_gen++;
	vga_now.kept++;
	end(IN_VGA_AUTO_DONE);
}

/* the answer to the question of the levels */
static void next_level(void)
{
	if (va.job == VJ_BLACK) {
		porch_peak(1u, VJ_BLACK_2);
	} else if (va.job == VJ_BLACK_2) {
		vga_meter_colours(va.u.c.seen);
		porch_peak(0u, VJ_BLACK_3);
	} else if (va.job == VJ_BLACK_3) {
		vga_meter_colours(va.u.c.dark);
		black_found();
	} else if (va.job == VJ_WHITE) {
		vga_meter_area.left = vga_now.mode.h_start + MARGIN;
		vga_meter_area.right = vga_now.mode.h_start + vga_now.mode.width - MARGIN;
		vga_meter_area.top = vga_now.mode.v_start + MARGIN;
		vga_meter_area.bottom = vga_now.mode.v_start + vga_now.mode.height - MARGIN;
		vga_meter_peak(1u);
		wait_for(VW_METER, VJ_WHITE_2, FRAMES_SET);
	} else {
		vga_meter_colours(va.u.c.seen);
		white_found();
	}
}

/* the edges are measured: what they say depends on when it was asked */
static void next_box(void)
{
	if (box_read() == 0u) {
		if (va.job == VJ_PLACE_2 || va.job == VJ_WIDE)
			end(IN_VGA_AUTO_UNSURE);
		else
			end(IN_VGA_AUTO_DARK);
		return;
	}
	if (va.job == VJ_BOX) {
		box_start(VJ_BOX_2);
	} else if (va.job == VJ_BOX_2) {
		if (box_same() != 0u) {
			box_steady();
			return;
		}
		va.tries++;
		if (va.tries < STILL_TRIES)
			box_start(VJ_BOX_2);
		else
			end(IN_VGA_AUTO_UNSURE);
	} else if (va.job == VJ_WIDE) {
		rough_next();
	} else {
		place_found();
	}
}

/* what was waited for is there */
static void next(void)
{
	if (va.job >= VJ_BLACK) {
		next_level();
	} else if (va.job == VJ_LOOK) {
		va.tries = 0u;
		box_start(VJ_BOX);
	} else if (va.job == VJ_BOX || va.job == VJ_BOX_2 || va.job == VJ_WIDE ||
		   va.job == VJ_PLACE_2) {
		next_box();
	} else if (va.job == VJ_SHARP) {
		phase_set(); /* the sweep left another one */
		va.tries = 0u;
		if (va.fills == 0u || sharp() != 0u)
			fine_start();
		else
			rough_next();
	} else if (va.job == VJ_ROUGH) {
		clock_done();
		box_start(VJ_WIDE);
	} else if (va.job == VJ_FINE) {
		clock_done();
		va.again = 0u;
		coarse_start(VJ_FINE_2);
	} else if (va.job == VJ_FINE_2) {
		fine_judge();
	} else if (va.job == VJ_FOUND) {
		clock_done();
		va.again = 0u;
		fine_start();
	} else if (va.job == VJ_PHASE) {
		/* too little detail for a phase: the old one stays */
		va.l = vga_now.mode.height;
		if (va.hi > va.l)
			vga_now.phase = vga_adj_phase(va.sums);
		phase_set();
		wait_for(VW_FRAMES, VJ_PLACE, FRAMES_SET);
	} else if (va.job == VJ_PLACE) {
		box_start(VJ_PLACE_2);
	} else { /* VJ_HAND */
		clock_done();
		place_set(vga_now.mode.h_start, vga_now.mode.v_start);
		tune_keep();
		end(IN_VGA_AUTO_DONE);
	}
}

/* a sum of the sweep over the phases; the ones before it are halved until it fits a byte too */
static void sum_keep(uint32_t n)
{
	uint8_t i;

	va.l = n >> va.shift;
	while (va.l > U8_MAX) {
		va.l >>= 1;
		va.shift++;
		for (i = 0u; i < va.nth; i++)
			va.sums[i] = va.sums[i] >> 1;
	}
	i = (uint8_t)va.l;
	va.sums[va.nth] = i;
}

/* the sum of the frame that has just ended: 1 = the last one is in */
static uint8_t sweep_look(void)
{
	uint32_t n;

	if (va.at == 0u)
		vga_meter_sweep_go();
	va.at++;
	if (va.at <= SWEEP_LEAD)
		return 0u;
	va.nth = va.at - SWEEP_LEAD - 1u;
	n = vga_meter_sum();
	if (n > va.hi)
		va.hi = n;
	if (n < va.lo)
		va.lo = n;
	if (va.phases == VGA_ADJ_PHASES)
		sum_keep(n);
	if (va.nth + 1u < va.phases)
		return 0u;
	vga_meter_stop();
	return 1u;
}

/* the look came too late to know which phase the sum is of: the sweep begins again */
static void sweep_again(void)
{
	va.again++;
	if (va.again > SWEEP_TRIES) {
		phase_set();
		end(IN_VGA_AUTO_UNSURE);
	} else if (va.phases == VGA_ADJ_PHASES) {
		sweep_start(VGA_ADJ_PHASES, FINE_STEP, DIFF_PHASE, VJ_PHASE);
	} else {
		coarse_start(va.job);
	}
}

/* a picture began: V sync follows by a line, a sweep has its next sum. 1 = nothing to wait for */
static uint8_t frame(void)
{
	uint16_t t = k_now16();
	uint8_t late = (uint16_t)(t - va.t_end) > va.frame_ms + (va.frame_ms >> 1) ? 1u : 0u;

	va.t_end = t;
	if (vga_now.v_late != va.v_to) {
		if (vga_now.v_late < va.v_to)
			vga_now.v_late++;
		else
			vga_now.v_late--;
		vga_cap_v_place(vga_now.v_late);
	}
	if (va.wait == VW_SWEEP) {
		if (late != 0u && va.at != 0u) {
			sweep_again();
			return 0u;
		}
		return sweep_look();
	}
	if (va.wait != VW_FRAMES)
		return 0u;
	va.frames--;
	return va.frames == 0u ? 1u : 0u;
}

/* 1 = what is waited for is there */
static uint8_t waited(void)
{
	uint8_t there = 0u;

	if (vga_cap_frame_seen() != 0u) {
		vga_cap_frame_clear();
		there = frame();
	}
	if (va.wait == VW_PAUSE)
		return (uint16_t)(k_now16() - va.t0) >= PAUSE_MS ? 1u : 0u;
	if (va.wait == VW_METER)
		there = vga_meter_busy() == 0u ? 1u : 0u;
	else if (va.wait == VW_CLOCK)
		there = vga_pll_moved() == VGA_STEP_OK ? 1u : 0u;
	return there;
}

/**
 * vga_auto_mode() - a mode was found: how is it sampled
 *
 * vga_now.m and vga_now.mode are those of the search. A mode that is kept gets its values.
 * Context: main.
 */
void vga_auto_mode(void)
{
	va.looks = 0u;
	va.hand = 0u;
	va.narrow = 0u;
	vga_now.phase = VGA_PHASE_START;
	vga_now.base_total = vga_now.mode.h_total;
	vga_now.base_h = vga_now.mode.h_start;
	vga_now.base_v = vga_now.mode.v_start;
	vga_now.known = 0u;
	if (vga_store_find(&vga_now.m, &va.tune) != 0u &&
	    vga_clk_fits(vga_now.m.hf, va.tune.h_total) && va.tune.h_start > VGA_CAP_H_START &&
	    va.tune.h_start + vga_now.mode.width <= va.tune.h_total &&
	    va.tune.v_start > LINE_FIRST &&
	    va.tune.v_start + vga_now.mode.height <= vga_now.m.lines) {
		vga_now.known = 1u;
		vga_now.phase = va.tune.phase;
		vga_now.mode.h_total = va.tune.h_total;
		vga_now.mode.h_start = va.tune.h_start;
		vga_now.mode.v_start = va.tune.v_start;
		vga_now.base_total = centre(vga_now.base_total, va.tune.h_total);
		vga_now.base_h = centre(vga_now.base_h, va.tune.h_start);
		vga_now.base_v = centre(vga_now.base_v, va.tune.v_start);
	}
	vga_now.v_late = vga_now.mode.v_start > V_LATE_MAX + V_LATE_MAX ?
				 V_LATE_MAX :
				 (uint8_t)vga_now.mode.v_start >> 1;
	vga_now.v_window = (uint8_t)(vga_now.mode.v_start - vga_now.v_late);
	va.v_to = vga_now.v_late;
	va.frame_ms = (uint8_t)(vga_now.m.lines * HF_PER_MS / vga_now.m.hf + 1u);
	va.job = VJ_IDLE;
	va.wait = VW_NOTHING;
}

/**
 * vga_auto_new() - the mode is shown: one that is not kept is adjusted by itself
 *
 * Context: main.
 */
void vga_auto_new(void)
{
	if (vga_now.known != 0u || va.job != VJ_IDLE)
		return;
	va.looks = LOOKS;
	wait_for(VW_PAUSE, VJ_LOOK, 0u);
}

/**
 * vga_auto_stop() - the signal changed or went
 *
 * Context: main.
 */
void vga_auto_stop(void)
{
	va.looks = 0u;
	va.hand = 0u;
	if (va.wish != 0u)
		va.asked = 1u; /* it gets its answer */
	va.wish = 0u;
	end(IN_VGA_AUTO_UNSURE);
}

/* the adjustment that was asked for begins */
static void wish_start(void)
{
	uint8_t i;

	va.asked = 1u;
	va.tries = 0u;
	va.looks = 0u;
	if (va.wish == IN_VGA_PICTURE) {
		box_start(VJ_BOX);
	} else {
		for (i = 0u; i < COLOURS; i++) {
			va.u.c.level[i] = GAIN_LEAST;
			va.u.c.level[COLOURS + i] = OFFSET_ZERO;
		}
		va.round = 0u;
		black_start();
	}
	va.wish = 0u;
}

/**
 * vga_auto_step() - one look
 *
 * Context: main, once per main loop pass while a mode is shown.
 * Return: 1: the clocks of a line are others now, vga_now.mode has them.
 */
uint8_t vga_auto_step(void)
{
	va.moved = 0u;
	if (waited() != 0u) {
		va.wait = VW_NOTHING;
		next();
	} else if (va.wait > VW_PAUSE && (uint16_t)(k_now16() - va.t0) > va.limit) {
		phase_set();
		if (va.job >= VJ_BLACK)
			levels_give_up(IN_VGA_AUTO_UNSURE);
		else
			end(IN_VGA_AUTO_UNSURE);
	}
	if (va.hand != 0u && (va.job == VJ_IDLE || va.job == VJ_LOOK)) {
		if (clock_start(va.hand, VJ_HAND) != 0u)
			va.looks = 0u;
		va.hand = 0u;
	}
	if (va.wish != 0u && (va.job == VJ_IDLE || va.job == VJ_LOOK))
		wish_start();
	return va.moved;
}

/**
 * vga_auto_ask() - the adjustment, asked for
 * @what: IN_VGA_PICTURE or IN_VGA_COLOUR
 *
 * It begins when nothing else runs, at the next look at the soonest; the last wish counts.
 * Context: main.
 */
void vga_auto_ask(uint8_t what)
{
	va.wish = what;
	va.result = IN_VGA_AUTO_RUNS;
}

/**
 * vga_auto_result() - what became of the last adjustment that was asked for
 *
 * Context: main.
 * Return: IN_VGA_AUTO_*.
 */
uint8_t vga_auto_result(void)
{
	return va.result;
}

static uint8_t hand_value(uint16_t is, uint16_t base)
{
	is = is - base + HAND_MIDDLE;
	return is > HAND_LAST ? HAND_MIDDLE : (uint8_t)is;
}

/* the middle at @base, @v by hand: no place before the sync */
static uint16_t hand_place(uint16_t base, uint8_t v)
{
	base += v;
	return base > HAND_MIDDLE ? base - HAND_MIDDLE : 0u;
}

/**
 * vga_auto_get() - a value as a hand sets it
 * @what: IN_VGA_CLOCK, _H, _V: 0 ... 100, 50 the middle; _PHASE: 0 ... 63
 *
 * Context: main.
 * Return: the value.
 */
uint8_t vga_auto_get(uint8_t what)
{
	if (what == IN_VGA_PHASE)
		return vga_now.phase;
	if (what == IN_VGA_CLOCK)
		return hand_value(va.hand != 0u ? va.hand : vga_now.mode.h_total,
				  vga_now.base_total);
	if (what == IN_VGA_H)
		return hand_value(vga_now.base_h, vga_now.mode.h_start); /* more = to the right */
	return hand_value(vga_now.mode.v_start, vga_now.base_v);
}

/**
 * vga_auto_put() - a value set by hand; the mode is a known one from then on
 * @what: IN_VGA_CLOCK, IN_VGA_PHASE, IN_VGA_H or IN_VGA_V
 * @v: the value, as vga_auto_get()
 *
 * What the stage or the converter cannot do is done as far as it goes.
 * Context: main.
 * Return: E_OK, E_ARG: no such value, E_BUSY: an adjustment runs.
 */
uint8_t vga_auto_put(uint8_t what, uint8_t v)
{
	uint16_t h = vga_now.mode.h_start;
	uint16_t l = vga_now.mode.v_start;

	if (v > (what == IN_VGA_PHASE ? PHASE_LAST : HAND_LAST))
		return E_ARG;
	if (va.job > VJ_LOOK && va.job != VJ_HAND)
		return E_BUSY;
	if (what == IN_VGA_CLOCK) {
		h = vga_now.base_total + v - HAND_MIDDLE;
		if (!vga_clk_fits(vga_now.m.hf, h) || h < vga_now.mode.width + vga_now.mode.h_start)
			return E_ARG;
		va.hand = h; /* the next look takes it */
		return E_OK;
	}
	va.looks = 0u;
	if (what == IN_VGA_PHASE) {
		vga_now.phase = v;
		phase_set();
	} else {
		if (what == IN_VGA_H)
			h = hand_place(vga_now.base_h, HAND_LAST - v);
		else
			l = hand_place(vga_now.base_v, v);
		place_set(h, l);
	}
	tune_keep();
	if (va.job == VJ_LOOK)
		end(IN_VGA_AUTO_DONE);
	return E_OK;
}
