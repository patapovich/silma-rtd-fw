// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB build only (spec/video/lab_ring.tsv): the receiver event ring DE00-DEFF. The receiver service
 * reports its events here (svc/svc_hdmi_lab.h); one entry per event of a return window, so the
 * bench reads the order and the measured values of the window once. An observer only: no register
 * access, no kernel event, no state of the receiver service is read or changed; the entry copies
 * the timing the caller holds and the HR2 range flags. The display service reports the states it
 * enters too (layout 2, EV_DISP), so the record holds both paths on one clock. The firmware takes
 * no decision from the block. LAB bank 5 (Makefile LAB_BANK5_SRCS), every entry point BANKED, main
 * context only.
 */
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "svc/hr2.h"
#include "svc/lab_ring.h"
#include "svc/svc_hdmi_hr.h"
#include "svc/svc_hdmi_lab.h"

STATIC_ASSERT(LAB_RING_ENTRY0 + LAB_RING_ENTRIES * LAB_RING_ENTRY_SIZE <= LAB_RING_SIZE,
	      "the entries lie inside the block");
STATIC_ASSERT(LAB_RING_E_FOLD < LAB_RING_ENTRY_SIZE, "the entry fields lie inside an entry");
STATIC_ASSERT(LAB_RING_EVENTS + sizeof(uint16_t) <= LAB_RING_ENTRY0,
	      "the header ends before entry 0");
STATIC_ASSERT(RXS_GLITCH < LAB_RING_EV_PUBLISH, "every receiver state is a kind below EV_PUBLISH");
STATIC_ASSERT(LAB_RING_EV_GLITCH < LAB_RING_EV_DISP,
	      "the display kinds lie above the receiver kinds");
STATIC_ASSERT(HR2_RANGE_FLAGS < HR2_SIZE, "the range flags lie in HR2");

static volatile uint8_t XDATA __at(X_LAB_RING) ring_blk[LAB_RING_SIZE];
/* the HR2 export block (DEBUG builds; svc/svc_hdmi_hr.c writes it): read only here */
static volatile uint8_t XDATA __at(X_HDMI_HR2) ring_hr2[HR2_SIZE];

static struct {
	uint8_t state;  /* last receiver state reported (RXS_*) */
	uint8_t last;   /* kind of the last event taken */
	uint8_t lit;    /* 1 while a published timing holds (EV_PUBLISH or RXS_LOCKED last) */
	uint16_t t0;    /* k_now16() at the record start */
	uint16_t t_lit; /* ring_clock() when the published timing began */
	uint8_t now4[K_NOW32_BYTES]; /* k_now32() bytes, big-endian */
	uint8_t e;                   /* block offset of the entry ring_put() writes */
} XDATA ring;

/**
 * svc_hdmi_ring_init() - clear the ring, write its header: armed, no record
 *
 * Context: main, once at boot (svc_lab_blk_init(), before the debug slave connects), LAB builds.
 */
void svc_hdmi_ring_init(void) BANKED
{
	uint16_t i;

	for (i = 0u; i < LAB_RING_SIZE; i++)
		ring_blk[i] = 0u;
	ring_blk[LAB_RING_TAG] = LAB_RING_TAG_HI;
	ring_blk[LAB_RING_TAG + 1u] = LAB_RING_TAG_LO;
	ring_blk[LAB_RING_LAYOUT] = LAB_RING_LAYOUT_VERSION;
	ring_blk[LAB_RING_ENTRY_SIZE_AT] = LAB_RING_ENTRY_SIZE;
	ring_blk[LAB_RING_ENTRIES_AT] = LAB_RING_ENTRIES;
	ring.state = RXS_OFF;
	ring.last = RXS_OFF;
	ring.lit = 0u;
}

static void ring_put16(uint8_t off, uint16_t v)
{
	ring_blk[off] = (uint8_t)(v >> 8);
	ring_blk[off + 1u] = (uint8_t)v;
}

static void ring_inc8(uint8_t off)
{
	if (ring_blk[off] != LAB_RING_SAT8)
		ring_blk[off]++;
}

/*
 * A state entry that adds nothing: the same state again (a look restarting its timer), RXS_GLITCH
 * (EV_GLITCH says more), RXS_LOCKED right after the publish that set it. EV_LOSS and EV_GLITCH set
 * the state they enter: the service enters RXS_LOST without rx_go() (svc_hdmi rx_lost()), so the
 * entry of the state before the loss is not taken for a repeat
 */
static bool ring_skip(uint8_t kind)
{
	uint8_t prev;

	if (kind == LAB_RING_EV_LOSS)
		ring.state = RXS_LOST;
	else if (kind == LAB_RING_EV_GLITCH)
		ring.state = RXS_GLITCH;
	if (kind >= LAB_RING_EV_PUBLISH)
		return false;
	prev = ring.state;
	ring.state = kind;
	if (kind == prev || kind == RXS_GLITCH)
		return true;
	if (kind == RXS_LOCKED && ring.last == LAB_RING_EV_PUBLISH)
		return true;
	return false; /* constant returns: no compare bit in the internal RAM (DEBUG / LAB images)
		       */
}

/* a new record: entries cleared, t0 = now */
static void ring_start(void)
{
	uint16_t i;

	for (i = LAB_RING_ENTRY0; i < LAB_RING_SIZE; i++)
		ring_blk[i] = 0u;
	ring_blk[LAB_RING_COUNT] = 0u;
	/* FOLD is 0 here: the lit event before a start was an entry and took the count */
	ring_blk[LAB_RING_DROPPED] = 0u;
	ring_inc8(LAB_RING_ARMS);
	ring.t0 = k_now16();
	ring_put16(LAB_RING_T0, ring.t0);
	ring_blk[LAB_RING_RUN] = LAB_RING_RUN_FILLING;
}

/* REARM_MS in TICK_STEP_MS steps, rounded up. lab_ring rearm / tick_step */
#define RING_REARM_STEPS \
	((uint16_t)((LAB_RING_REARM_MS + LAB_RING_TICK_STEP_MS - 1u) / LAB_RING_TICK_STEP_MS))

/*
 * The re-arm clock: bits 8-23 of the ms tick (spec/video/lab_ring.tsv tick_step), read with
 * k_now32() of the common area. k_now_ms() is no choice: HICODE, which banked code cannot reach
 */
static uint16_t ring_clock(void)
{
	k_now32(ring.now4);
	return (uint16_t)((uint16_t)ring.now4[1] << 8 | ring.now4[2]);
}

/*
 * Arming (spec/video/lab_ring.tsv): a published timing begins at EV_PUBLISH or RXS_LOCKED; the
 * first other event leaves it and starts a record when none has run since boot or when the timing
 * held REARM_MS or more (a new window), on the 256 ms clock of ring_clock(). Display states neither
 * begin nor leave a published timing
 */
static void ring_arm(uint8_t kind)
{
	if (kind >= LAB_RING_EV_DISP)
		return; /* display states: inside a record only, no arming */
	if (kind == LAB_RING_EV_PUBLISH || kind == RXS_LOCKED) {
		if (ring.lit == 0u) {
			ring.lit = 1u;
			ring.t_lit = ring_clock();
		}
		return;
	}
	if (ring.lit == 0u)
		return;
	ring.lit = 0u;
	if (ring_blk[LAB_RING_RUN] == LAB_RING_RUN_ARMED ||
	    (uint16_t)(ring_clock() - ring.t_lit) >= RING_REARM_STEPS)
		ring_start();
}

/* one byte / one big-endian 16-bit value of the entry at ring.e (constant offsets: no spill) */
static void ring_e8(uint8_t off, uint8_t v)
{
	ring_blk[(uint8_t)(ring.e + off)] = v;
}

static void ring_e16(uint8_t off, uint16_t v)
{
	ring_blk[(uint8_t)(ring.e + off)] = (uint8_t)(v >> 8);
	ring_blk[(uint8_t)(ring.e + off + 1u)] = (uint8_t)v;
}

/*
 * One entry at the next slot of the record. The entry offset lives in the module state and every
 * write is a helper call with a constant offset: SDCC put the computed offsets and pointers of an
 * inline version into spill temporaries of the internal RAM, which DEBUG / LAB images do not have
 */
static void ring_put(uint8_t kind, uint8_t arg, const struct video_timing XDATA *t)
{
	uint8_t n;

	ring.e = (uint8_t)(LAB_RING_ENTRY0 + ring_blk[LAB_RING_COUNT] * LAB_RING_ENTRY_SIZE);
	ring_e16(LAB_RING_E_DT, (uint16_t)(k_now16() - ring.t0));
	ring_e8(LAB_RING_E_KIND, kind);
	ring_e8(LAB_RING_E_ARG, arg);
	ring_e16(LAB_RING_E_H_TOTAL, t->h_total);
	ring_e16(LAB_RING_E_V_TOTAL, t->v_total);
	ring_e8(LAB_RING_E_RANGE, ring_hr2[HR2_RANGE_FLAGS]);
	ring_e8(LAB_RING_E_FOLD, ring_blk[LAB_RING_FOLD]); /* the run folded before this entry */
	ring_blk[LAB_RING_FOLD] = 0u;
	n = (uint8_t)(ring_blk[LAB_RING_COUNT] + 1u);
	ring_blk[LAB_RING_COUNT] = n;
	if (n == LAB_RING_ENTRIES)
		ring_blk[LAB_RING_RUN] = LAB_RING_RUN_FULL;
}

/**
 * svc_hdmi_ring_ev() - one receiver event for the ring
 * @kind: LAB_RING_EV_* or, below LAB_RING_EV_PUBLISH, the receiver state entered (RXS_*), or
 *        LAB_RING_EV_DISP + DS_*, the display state entered
 * @arg: argument of the kind (spec/video/lab_ring.tsv EV_* rows)
 * @t: the timing of the event (the caller's own copy, read only)
 *
 * Counts the event, arms a record (ring_arm()), then writes the entry while a record fills, folds
 * an EV_MEAS_NEW right after an EV_MEAS_NEW into the FOLD count, or counts the event as dropped
 * once the record is full. No register access, no event posted.
 *
 * Context: main (svc_hdmi, svc_hdmi_glitch, svc_disp), LAB builds.
 */
void svc_hdmi_ring_ev(uint8_t kind, uint8_t arg, const struct video_timing XDATA *t) BANKED
{
	uint16_t ev;

	if (ring_skip(kind))
		return;
	ev = (uint16_t)((uint16_t)ring_blk[LAB_RING_EVENTS] << 8 | ring_blk[LAB_RING_EVENTS + 1u]);
	if (ev != LAB_RING_SAT16)
		ring_put16(LAB_RING_EVENTS, (uint16_t)(ev + 1u));
	ring_arm(kind);
	if (ring_blk[LAB_RING_RUN] == LAB_RING_RUN_FULL) {
		ring_inc8(LAB_RING_DROPPED);
	} else if (ring_blk[LAB_RING_RUN] == LAB_RING_RUN_FILLING) {
		if (kind == LAB_RING_EV_MEAS_NEW && ring.last == LAB_RING_EV_MEAS_NEW)
			ring_inc8(LAB_RING_FOLD);
		else
			ring_put(kind, arg, t);
	}
	ring.last = kind;
}
