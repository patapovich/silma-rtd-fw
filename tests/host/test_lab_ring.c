// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the LAB receiver event ring (spec/video/lab_ring.tsv, svc/svc_hdmi_ring_lab.c) with
 * a fake millisecond tick and the ring and HR2 blocks in host memory. Cases: the header after boot,
 * no record before a published timing, the record start at the first leave (entry fields, HR2
 * range copy), a short lit gap in the same record, the skipped state entries, full and dropped
 * (saturating), a new record after REARM_MS of a published timing (also past the 16-bit wrap) and
 * none just before it, the event count saturating; layout 2: measure runs folded (count in the
 * next entry, saturating, cleared by a new record), display states inside a record only.
 *
 * The source path can be replaced (RING_SVC_C) to run the cases against a mutated copy.
 */
#include <string.h>
#include "tests/host/expect.h"

#define __at(a)
#define SILMA_LAB 1
/* kernel/kshared.h is target-only (bit variables, handler prototypes): the two names used here */
#define SILMA_KERNEL_KSHARED_H
#define X_LAB_RING 0xDE00u
#define X_HDMI_HR2 0xDB00u
#include "kernel/k.h"

static uint32_t now;
uint16_t k_now16(void)
{
	return (uint16_t)now;
}

void k_now32(uint8_t *out4)
{
	out4[0] = (uint8_t)(now >> 24);
	out4[1] = (uint8_t)(now >> 16);
	out4[2] = (uint8_t)(now >> 8);
	out4[3] = (uint8_t)now;
}

/* the re-arm clock counts TICK_STEP_MS steps: a hold is judged to +-1 step */
#define STEP LAB_RING_TICK_STEP_MS

#ifndef RING_SVC_C
#define RING_SVC_C "svc/svc_hdmi_ring_lab.c"
#endif
#include RING_SVC_C

#define B(o)  ring_blk[(o)]
#define E(n)  (LAB_RING_ENTRY0 + (n) * LAB_RING_ENTRY_SIZE)
#define W(o)  ((uint16_t)(ring_blk[(o)] << 8 | ring_blk[(o) + 1u]))
#define RIGHT 0
#define BAD   1

static struct video_timing tm[2];

static void reset(void)
{
	memset(&ring, 0xA5, sizeof(ring));
	memset((void *)ring_blk, 0xEE, sizeof(ring_blk));
	memset((void *)ring_hr2, 0, sizeof(ring_hr2));
	memset(tm, 0, sizeof(tm));
	tm[RIGHT].h_total = 2128u;
	tm[RIGHT].v_total = 1545u;
	tm[BAD].h_total = 133u;
	tm[BAD].v_total = 27u;
	now = 100000u;
	svc_hdmi_ring_init();
}

/* a steady picture: measure, publish, locked */
static void lock_up(void)
{
	svc_hdmi_ring_ev(RXS_MEASURE, 0u, &tm[RIGHT]);
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0u, &tm[RIGHT]);
	svc_hdmi_ring_ev(LAB_RING_EV_PUBLISH, 1u, &tm[RIGHT]);
	svc_hdmi_ring_ev(RXS_LOCKED, 0u, &tm[RIGHT]);
}

static void test_init(void)
{
	reset();
	EXPECT(B(LAB_RING_TAG) == 'R' && B(LAB_RING_TAG + 1u) == 'G', "tag RG");
	EXPECT(B(LAB_RING_LAYOUT) == LAB_RING_LAYOUT_VERSION, "layout version");
	EXPECT(B(LAB_RING_RUN) == LAB_RING_RUN_ARMED, "armed after boot");
	EXPECT(B(LAB_RING_ENTRY_SIZE_AT) == 10u && B(LAB_RING_ENTRIES_AT) == 24u, "layout bytes");
	EXPECT(LAB_RING_LAYOUT_VERSION == 2u && B(LAB_RING_FOLD) == 0u, "layout 2, no fold");
	EXPECT(B(LAB_RING_COUNT) == 0u && W(LAB_RING_EVENTS) == 0u && B(E(0)) == 0u &&
		       B(LAB_RING_SIZE - 1u) == 0u,
	       "block cleared");
}

static void test_no_record_before_lit(void)
{
	reset();
	svc_hdmi_ring_ev(RXS_HPD, 0u, &tm[RIGHT]);
	svc_hdmi_ring_ev(RXS_WAIT_CLK, 0u, &tm[RIGHT]);
	svc_hdmi_ring_ev(LAB_RING_EV_LOSS, E_MEAS, &tm[BAD]);
	svc_hdmi_ring_ev(RXS_MEASURE, 0u, &tm[RIGHT]);
	EXPECT(B(LAB_RING_RUN) == LAB_RING_RUN_ARMED && B(LAB_RING_COUNT) == 0u, "no record yet");
	EXPECT(W(LAB_RING_EVENTS) == 4u && B(LAB_RING_ARMS) == 0u, "events counted, no arm");
}

static void test_record_start(void)
{
	reset();
	lock_up();
	EXPECT(W(LAB_RING_EVENTS) == 3u, "LOCKED after the publish skipped");
	now += 40000u;
	ring_hr2[HR2_RANGE_FLAGS] = 0x02u;
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, HR2_TRIG_RANGE, &tm[BAD]);
	EXPECT(B(LAB_RING_RUN) == LAB_RING_RUN_FILLING && B(LAB_RING_ARMS) == 1u, "record started");
	EXPECT(W(LAB_RING_T0) == (uint16_t)now && B(LAB_RING_COUNT) == 1u, "t0, one entry");
	EXPECT(W(E(0) + LAB_RING_E_DT) == 0u, "dt 0");
	EXPECT(B(E(0) + LAB_RING_E_KIND) == LAB_RING_EV_GLITCH &&
		       B(E(0) + LAB_RING_E_ARG) == HR2_TRIG_RANGE,
	       "kind, arg");
	EXPECT(W(E(0) + LAB_RING_E_H_TOTAL) == 133u && W(E(0) + LAB_RING_E_V_TOTAL) == 27u,
	       "totals");
	EXPECT(B(E(0) + LAB_RING_E_RANGE) == 0x02u && B(E(0) + LAB_RING_E_FOLD) == 0u,
	       "HR2 range copy, nothing folded");
	EXPECT(B(E(1)) == 0u && B(LAB_RING_SIZE - 1u) == 0u, "the rest cleared");
	now += 1234u;
	ring_hr2[HR2_RANGE_FLAGS] = 0x00u;
	svc_hdmi_ring_ev(RXS_MEASURE, E_MEAS, &tm[RIGHT]);
	EXPECT(B(LAB_RING_COUNT) == 2u && W(E(1) + LAB_RING_E_DT) == 1234u, "second entry dt");
	EXPECT(B(E(1) + LAB_RING_E_KIND) == RXS_MEASURE && B(E(1) + LAB_RING_E_ARG) == E_MEAS &&
		       W(E(1) + LAB_RING_E_H_TOTAL) == 2128u &&
		       W(E(1) + LAB_RING_E_V_TOTAL) == 1545u && B(E(1) + LAB_RING_E_RANGE) == 0u,
	       "state entry fields");
}

static void test_window_same_record(void)
{
	reset();
	lock_up();
	now += 60000u;
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, HR2_TRIG_OTHER_TIMING, &tm[BAD]);
	svc_hdmi_ring_ev(RXS_GLITCH, 0u, &tm[BAD]); /* skipped: the glitch kind says it */
	svc_hdmi_ring_ev(RXS_GLITCH, 0u, &tm[BAD]); /* skipped: same state */
	svc_hdmi_ring_ev(RXS_MEASURE, E_MEAS, &tm[BAD]);
	svc_hdmi_ring_ev(RXS_MEASURE, E_MEAS, &tm[BAD]); /* skipped: same state */
	lock_up();                                       /* MEASURE skipped, MEAS_NEW, PUBLISH */
	now += 5000u;                                    /* a short lit gap of the same window */
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, HR2_TRIG_RANGE, &tm[BAD]);
	svc_hdmi_ring_ev(LAB_RING_EV_LOSS, E_MEAS, &tm[BAD]);
	EXPECT(B(LAB_RING_ARMS) == 1u, "one record for the window");
	EXPECT(B(LAB_RING_COUNT) == 6u, "glitch, measure, new, publish, glitch, loss");
	EXPECT(B(E(2) + LAB_RING_E_KIND) == LAB_RING_EV_MEAS_NEW &&
		       B(E(3) + LAB_RING_E_KIND) == LAB_RING_EV_PUBLISH &&
		       B(E(3) + LAB_RING_E_ARG) == 1u &&
		       B(E(4) + LAB_RING_E_KIND) == LAB_RING_EV_GLITCH &&
		       W(E(4) + LAB_RING_E_DT) == 5000u &&
		       B(E(5) + LAB_RING_E_KIND) == LAB_RING_EV_LOSS,
	       "the order of the window");
}

/* the firmware order of a loss: EV_LOSS (no rx_go()), then rx_go() of the clock wait */
static void test_loss_then_state(void)
{
	reset();
	svc_hdmi_ring_ev(RXS_WAIT_CLK, 0u, &tm[RIGHT]);
	lock_up();
	now += 60000u;
	svc_hdmi_ring_ev(LAB_RING_EV_LOSS, E_MEAS, &tm[BAD]);
	svc_hdmi_ring_ev(RXS_WAIT_CLK, E_MEAS, &tm[BAD]);
	EXPECT(B(LAB_RING_COUNT) == 2u && B(E(1) + LAB_RING_E_KIND) == RXS_WAIT_CLK,
	       "the clock wait after a loss is taken");
	svc_hdmi_ring_ev(RXS_MEASURE, 0u, &tm[RIGHT]);
	svc_hdmi_ring_ev(LAB_RING_EV_LOSS, E_MEAS, &tm[BAD]);
	svc_hdmi_ring_ev(RXS_MEASURE, 0u, &tm[RIGHT]);
	EXPECT(B(LAB_RING_COUNT) == 5u && B(E(4) + LAB_RING_E_KIND) == RXS_MEASURE,
	       "the same state again after a loss is taken");
}

/* a glitch return: RXS_LOCKED without a publish is taken and holds the timing */
static void test_glitch_return(void)
{
	reset();
	lock_up();
	now += 60000u;
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, HR2_TRIG_RANGE, &tm[BAD]);
	svc_hdmi_ring_ev(RXS_GLITCH, 0u, &tm[BAD]);
	svc_hdmi_ring_ev(RXS_LOCKED, 0u, &tm[RIGHT]);
	EXPECT(B(LAB_RING_COUNT) == 2u && B(E(1) + LAB_RING_E_KIND) == RXS_LOCKED, "return taken");
	now += LAB_RING_REARM_MS + 2u * STEP;
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, HR2_TRIG_RANGE, &tm[BAD]);
	EXPECT(B(LAB_RING_ARMS) == 2u && B(LAB_RING_COUNT) == 1u, "held REARM_MS: a new record");
}

static void test_full_dropped(void)
{
	uint16_t i;

	reset();
	lock_up();
	now += 60000u;
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, 0u, &tm[BAD]);
	for (i = 1u; i < LAB_RING_ENTRIES; i++)
		svc_hdmi_ring_ev(LAB_RING_EV_MEAS_FAIL, (uint8_t)i, &tm[BAD]);
	EXPECT(B(LAB_RING_RUN) == LAB_RING_RUN_FULL && B(LAB_RING_COUNT) == LAB_RING_ENTRIES,
	       "full");
	EXPECT(B(E(LAB_RING_ENTRIES - 1u) + LAB_RING_E_ARG) == LAB_RING_ENTRIES - 1u, "last slot");
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_FAIL, 0x77u, &tm[BAD]);
	EXPECT(B(LAB_RING_DROPPED) == 1u && B(LAB_RING_COUNT) == LAB_RING_ENTRIES, "dropped 1");
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0x77u, &tm[BAD]);
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0x77u, &tm[BAD]);
	EXPECT(B(LAB_RING_DROPPED) == 3u && B(LAB_RING_FOLD) == 0u, "full: a run drops, no fold");
	for (i = 0u; i < 300u; i++)
		svc_hdmi_ring_ev(LAB_RING_EV_MEAS_FAIL, 0x77u, &tm[BAD]);
	EXPECT(B(LAB_RING_DROPPED) == 0xFFu, "dropped saturates");
	EXPECT(B(LAB_RING_TAG) == 'R' && B(LAB_RING_ENTRY_SIZE_AT) == 10u &&
		       B(LAB_RING_ENTRY0 - 1u) == 0u,
	       "header intact");
}

static void test_rearm(void)
{
	reset();
	lock_up();
	now += 60000u;
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, 0u, &tm[BAD]);
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 9u, &tm[BAD]);
	lock_up();
	now += LAB_RING_REARM_MS - 2u * STEP; /* short: the same window */
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, 0u, &tm[BAD]);
	EXPECT(B(LAB_RING_ARMS) == 1u && B(LAB_RING_COUNT) == 6u,
	       "REARM_MS - 2 steps: same record");
	lock_up();
	now += 70000u; /* past the 16-bit tick wrap */
	svc_hdmi_ring_ev(LAB_RING_EV_LOSS, E_MEAS, &tm[BAD]);
	EXPECT(B(LAB_RING_ARMS) == 2u && B(LAB_RING_COUNT) == 1u && B(LAB_RING_DROPPED) == 0u,
	       "70 s lit: a new record");
	EXPECT(B(E(0) + LAB_RING_E_KIND) == LAB_RING_EV_LOSS && W(LAB_RING_T0) == (uint16_t)now &&
		       B(E(1)) == 0u,
	       "new record from its first entry, the rest cleared");
	lock_up();
	now += LAB_RING_REARM_MS + 2u * STEP;
	svc_hdmi_ring_ev(RXS_PHY, 0u, &tm[RIGHT]); /* a level-2 re-set leaves the timing too */
	EXPECT(B(LAB_RING_ARMS) == 3u && B(E(0) + LAB_RING_E_KIND) == RXS_PHY,
	       "REARM_MS: new record");
}

/* layout 2: a run of measure results takes one entry, the next entry carries the folded count */
static void test_fold(void)
{
	uint16_t i;

	reset();
	lock_up();
	now += 60000u;
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, HR2_TRIG_RANGE, &tm[RIGHT]);
	svc_hdmi_ring_ev(RXS_MEASURE, E_MEAS, &tm[BAD]);
	now += 50u;
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0u, &tm[BAD]);
	for (i = 0u; i < 4u; i++) {
		now += 37u;
		svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 1u, &tm[i & 1u]);
	}
	EXPECT(B(LAB_RING_COUNT) == 3u && B(LAB_RING_FOLD) == 4u, "run of 5: one entry, 4 folded");
	EXPECT(B(E(2) + LAB_RING_E_KIND) == LAB_RING_EV_MEAS_NEW &&
		       W(E(2) + LAB_RING_E_H_TOTAL) == 133u && W(E(2) + LAB_RING_E_DT) == 50u,
	       "the first result of the run is the entry");
	EXPECT(W(LAB_RING_EVENTS) == 3u + 2u + 5u, "folded events counted");
	now += 300u;
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_FAIL, 0x21u, &tm[RIGHT]);
	EXPECT(B(LAB_RING_COUNT) == 4u && B(E(3) + LAB_RING_E_FOLD) == 4u &&
		       B(LAB_RING_FOLD) == 0u && B(E(2) + LAB_RING_E_FOLD) == 0u,
	       "the next entry takes the fold count");
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0u, &tm[BAD]);
	EXPECT(B(LAB_RING_COUNT) == 5u && B(LAB_RING_FOLD) == 0u,
	       "after another kind a result is an entry again");
	svc_hdmi_ring_ev((uint8_t)(LAB_RING_EV_DISP + 5u), E_MEAS, &tm[RIGHT]);
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0u, &tm[BAD]);
	EXPECT(B(LAB_RING_COUNT) == 7u && B(LAB_RING_FOLD) == 0u, "a display state ends a run");
	for (i = 0u; i < 300u; i++)
		svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0u, &tm[BAD]);
	EXPECT(B(LAB_RING_COUNT) == 7u && B(LAB_RING_FOLD) == 0xFFu, "fold saturates");
	svc_hdmi_ring_ev(LAB_RING_EV_LOSS, E_MEAS, &tm[BAD]);
	EXPECT(B(E(7) + LAB_RING_E_FOLD) == 0xFFu && B(LAB_RING_FOLD) == 0u,
	       "saturated count taken");
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0u, &tm[BAD]);
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0u, &tm[BAD]);
	lock_up();
	EXPECT(B(LAB_RING_COUNT) == 12u && B(E(9) + LAB_RING_E_FOLD) == 1u,
	       "MEASURE after a run takes its count");
	now += 60000u;
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0u, &tm[BAD]);
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0u, &tm[BAD]);
	EXPECT(B(LAB_RING_ARMS) == 2u && B(LAB_RING_COUNT) == 1u && B(LAB_RING_FOLD) == 1u,
	       "a new record starts its own fold count");
}

/* layout 2: display states (EV_DISP + DS_*) are entries of a record, never its start or end */
static void test_disp(void)
{
	reset();
	lock_up();
	now += 60000u;
	svc_hdmi_ring_ev(LAB_RING_EV_DISP, 0u, &tm[RIGHT]); /* DS_FREERUN, the lowest display kind
							     */
	svc_hdmi_ring_ev((uint8_t)(LAB_RING_EV_DISP + 4u), 0u, &tm[RIGHT]);
	svc_hdmi_ring_ev((uint8_t)(LAB_RING_EV_DISP + 5u), E_MEAS, &tm[RIGHT]);
	EXPECT(B(LAB_RING_RUN) == LAB_RING_RUN_ARMED && B(LAB_RING_ARMS) == 0u &&
		       W(LAB_RING_EVENTS) == 6u,
	       "display states start no record, counted");
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, HR2_TRIG_RANGE, &tm[RIGHT]);
	EXPECT(B(LAB_RING_ARMS) == 1u && B(LAB_RING_COUNT) == 1u,
	       "the receiver leave after display states starts it");
	now += 20u;
	ring_hr2[HR2_RANGE_FLAGS] = 0x02u;
	svc_hdmi_ring_ev((uint8_t)(LAB_RING_EV_DISP + 7u), E_OK, &tm[RIGHT]);
	EXPECT(B(LAB_RING_COUNT) == 2u && B(E(1) + LAB_RING_E_KIND) == LAB_RING_EV_DISP + 7u &&
		       B(E(1) + LAB_RING_E_ARG) == E_OK && W(E(1) + LAB_RING_E_DT) == 20u &&
		       W(E(1) + LAB_RING_E_H_TOTAL) == 2128u && B(E(1) + LAB_RING_E_RANGE) == 0x02u,
	       "display entry fields");
	lock_up();
	svc_hdmi_ring_ev((uint8_t)(LAB_RING_EV_DISP + 1u), E_OK, &tm[RIGHT]);
	svc_hdmi_ring_ev((uint8_t)(LAB_RING_EV_DISP + 1u), E_OK, &tm[RIGHT]);
	EXPECT(B(LAB_RING_COUNT) == 7u, "display states are no skipped repeats");
	now += LAB_RING_REARM_MS - 2u * STEP;
	svc_hdmi_ring_ev((uint8_t)(LAB_RING_EV_DISP + 4u), E_OK, &tm[RIGHT]);
	now += 4u * STEP; /* the hold counts from the publish, not from a display state */
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, HR2_TRIG_RANGE, &tm[RIGHT]);
	EXPECT(B(LAB_RING_ARMS) == 2u && B(LAB_RING_COUNT) == 1u,
	       "held REARM_MS across display states: a new record");
}

static void test_events_saturate(void)
{
	uint32_t i;

	reset();
	for (i = 0u; i < 70000u; i++)
		svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, 0u, &tm[RIGHT]);
	EXPECT(W(LAB_RING_EVENTS) == 0xFFFFu, "events saturate");
}

int main(void)
{
	test_init();
	test_no_record_before_lit();
	test_record_start();
	test_window_same_record();
	test_loss_then_state();
	test_glitch_return();
	test_full_dropped();
	test_rearm();
	test_fold();
	test_disp();
	test_events_saturate();
	return expect_summary("test_lab_ring");
}
