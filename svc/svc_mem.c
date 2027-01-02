// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The start of the frame memory (spec/board/rtd2556t_97.md "Frame memory"): supply, clock,
 * controller, the search of its seven delays and a proof over the whole memory, one short step a
 * pass of the main loop. Until the proof has passed, and for ever when it fails, the picture goes
 * through the line buffer. Images with SILMA_FRAMEMEM only; main context only.
 */
#include "hal/delay.h"
#include "ip/mem/frame_mem.h"
#include "ip/scaler/scaler.h"
#include "kernel/dbg_cmd.h" /* DBG_RX_PORT_* */
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/phase_window.h"
#include "svc/svc.h"

#define SUPPLY_MS  50u  /* from the switch to the first command */
#define RESET_MS   5u   /* between the two resets of the start */
#define GATE_STEPS 128u /* the delay of the gate is 7 bits wide */
#define PROOF_LAST 255u /* blocks 0 to 255, spread over the whole memory */

#define OFF_WAIT_US 1000u /* the wait inside FRAME_MEM_SEQ_OFF */

/* the steps (software codes; MEM_READY and MEM_FAILED: svc/svc.h) */
#define MEM_OFF     0u
#define MEM_CLOCK   2u
#define MEM_CTRL    3u
#define MEM_MEASURE 4u
#define MEM_SET     5u
#define MEM_RESET   6u
#define MEM_TRY     7u
#define MEM_SETTLE  8u
#define MEM_WRITE   9u
#define MEM_READ    10u
#define MEM_STOP    11u
#define MEM_START   12u
#define MEM_KEEP    13u
#define MEM_ASLEEP  14u

/*
 * blocks of the proof a pass behind a sleep. A pass of the main loop takes 1 to 2 ms with
 * one block or with these: the proof is over before the picture is set up
 */
#define KEPT_BLOCKS 16u

STATIC_ASSERT(sizeof(svc_mem.delay) == FRAME_MEM_DELAYS, "a delay of the memory each");

uint8_t XDATA svc_mem_state;

struct svc_mem XDATA svc_mem;

volatile uint8_t XDATA k_mem_req;

/* play the table of this state, nonzero: it has ended */
static uint8_t table_done(uint8_t n)
{
	svc_mem.wait = frame_mem_seq(n, svc_mem.more ^ 1u);
	svc_mem.more = svc_mem.wait != 0u ? 1u : 0u;
	return svc_mem.more ^ 1u;
}

/* one delay is chosen: set it and go to the next one, or to the proof */
static void delay_found(void)
{
	uint8_t which = svc_mem.which;
	uint8_t v;

	if (which == FRAME_MEM_CLOCK)
		v = phase_window_clock(svc_mem.end);
	else if (which == FRAME_MEM_WRITE)
		v = phase_window_write(svc_mem.half);
	else if (which == FRAME_MEM_GATE)
		v = phase_window_gate(GATE_STEPS);
	else
		v = phase_window_read(svc_mem.half);
	svc_mem.delay[which] = v;
	frame_mem_delay(which, v);
	svc_mem.which = which + 1u;
	svc_mem_state = MEM_MEASURE;
	if (which == FRAME_MEM_CLOCK) {
		frame_mem_clock_end();
	} else if (which == FRAME_MEM_WRITE) {
		frame_mem_load(which);
		svc_mem_state = MEM_SETTLE;
	} else if (svc_mem.which == FRAME_MEM_DELAYS) {
		/*
		 * read strobes that all came out 0 or a clock that had to move
		 * (the factory firmware goes on then) ask for a second search
		 * from the delays of the first. With all seven at 0 it would begin where the first
		 * one did and find the same: no memory answers, the proof says so
		 */
		v = svc_mem.delay[FRAME_MEM_DQS0_RISE] | svc_mem.delay[FRAME_MEM_DQS0_FALL] |
		    svc_mem.delay[FRAME_MEM_DQS1_RISE] | svc_mem.delay[FRAME_MEM_DQS1_FALL];
		svc_mem.at = 0u;
		if (svc_mem.twice == 0u && (svc_mem.delay[FRAME_MEM_CLOCK] != 0u ||
					    (v == 0u && (svc_mem.delay[FRAME_MEM_WRITE] |
							 svc_mem.delay[FRAME_MEM_GATE]) != 0u))) {
			svc_mem.twice = 1u;
			svc_mem.which = FRAME_MEM_CLOCK;
		} else {
			svc_mem_state = MEM_WRITE;
		}
	}
}

/* before the sweep of a delay: its length */
static void measure(void)
{
	uint8_t n = GATE_STEPS;

	if (svc_mem.which != FRAME_MEM_GATE) {
		n = frame_mem_half(svc_mem.which);
		svc_mem.half = n;
		/* the clock's line is swept over a whole clock */
		if (svc_mem.which == FRAME_MEM_CLOCK)
			n <<= 1;
		n++;
	}
	svc_mem.end = n;
	svc_mem.at = 0u;
	phase_window_start();
	svc_mem_state = MEM_SET;
}

/* the delays of before the sleep, as the search leaves them (delay_found()) */
static void delays_again(void)
{
	uint8_t i;

	frame_mem_hold();
	for (i = 0u; i != FRAME_MEM_DELAYS; i++) {
		frame_mem_delay(i, svc_mem.delay[i]);
		if (i == FRAME_MEM_CLOCK)
			frame_mem_clock_end();
		else
			frame_mem_load(i);
	}
}

/* a whole search from the first delay */
static void search_all(void)
{
	svc_mem.which = 0u;
	svc_mem.at = 0u;
	svc_mem.twice = 0u;
	svc_mem.kept = 0u;
}

bool svc_mem_sleep(void) BANKED
{
	uint8_t ms;

	if (svc_mem_state == MEM_READY) {
		/* the plan of the next picture writes its set-up again (disp.setup_stale) */
		(void)scaler_store_out();
		/* its one wait is a millisecond: no step of its own */
		for (ms = frame_mem_seq(FRAME_MEM_SEQ_OFF, 1u); ms != 0u;
		     ms = frame_mem_seq(FRAME_MEM_SEQ_OFF, 0u))
			hal_delay_us(OFF_WAIT_US);
		svc_mem_state = MEM_ASLEEP;
	}
	return svc_mem_state == MEM_ASLEEP || svc_mem_state == MEM_FAILED;
}

void svc_mem_wake(void) BANKED
{
	if (svc_mem_state != MEM_ASLEEP && svc_mem_state != MEM_FAILED)
		return;
	svc_mem.more = 0u;
	svc_mem.wait = 0u;
	svc_mem.at = 0u;
	svc_mem.kept = 1u;
	/* no memory answered: the group came back with its reset values, so off once more */
	svc_mem_state = svc_mem_state == MEM_FAILED ? MEM_STOP : MEM_CLOCK;
}

bool svc_mem_returns(void) BANKED
{
	return svc_mem_state < MEM_READY && svc_mem.kept != 0u;
}

void svc_mem_turn(uint8_t on) BANKED
{
	k_mem_req = on != 0u ? SCALER_STORE_TURN + 1u : 1u;
}

/*
 * the path of the picture, for the menu's Turn picture and the bench (C5 4F); a picture that is
 * there is planned again
 */
static void path_ask(void)
{
	uint8_t s = k_mem_req;

	if (s == 0u)
		return;
	k_mem_req = 0u; /* taken: the next one may come */
	if (SILMA_DEBUG && HDMI2_IMAGE && s >= K_MEM_REQ_PORT) {
		/* C5 50: not the memory's, only on its way: the menu's row Input */
		s -= K_MEM_REQ_PORT;
		svc_input_select(s == DBG_RX_PORT_AUTO ? SVC_INPUT_AUTO :
							 (uint8_t)(s + SVC_INPUT_HDMI));
		return;
	}
	s--;
	if (svc_mem_state != MEM_READY || s == scaler_store)
		return;
	scaler_store = s;
	scaler_store_flags_clear();
	k_post(SVC_DISP, EV_DISP_ASPECT);
}

/**
 * svc_mem_pass() - one step of the memory's start; behind it the path asked for by the bench and
 * the look at an interlaced picture (svc/svc_fields.c)
 *
 * Context: main (the kernel's pass); BANKED: code bank 7; at most 3 ms.
 */
void svc_mem_pass(void) BANKED
{
	if (svc_mem_state >= MEM_READY) {
		path_ask();
		if (svc_mem_state == MEM_READY)
			svc_fields_pass();
		return;
	}
	if (svc_mem_state == MEM_ASLEEP)
		return;
	if (svc_mem_state == MEM_OFF) {
		/* the first step: nothing else gives these a value */
		search_all();
		svc_mem.more = 0u;
		svc_mem.wait = 0u;
		svc_fields_init();
	}
	/* one tick more: the first one may end at once */
	if (svc_mem.wait != 0u) {
		if ((uint16_t)(k_now16() - svc_mem.t0) <= svc_mem.wait)
			return;
		svc_mem.wait = 0u;
	}
	switch (svc_mem_state) {
	case MEM_OFF:
		frame_mem_supply();
		svc_mem.wait = SUPPLY_MS;
		svc_mem_state = MEM_CLOCK;
		break;
	case MEM_CLOCK:
		/*
		 * the PLL drops every write until display group A is up: no time
		 * tells that, another service may hold the loop longer than SUPPLY_MS
		 */
		if (k_display_up() && table_done(FRAME_MEM_SEQ_CLOCK))
			svc_mem_state = MEM_CTRL;
		break;
	case MEM_CTRL:
		if (table_done(FRAME_MEM_SEQ_CTRL))
			svc_mem_state = MEM_START;
		break;
	case MEM_START:
		if (!table_done(FRAME_MEM_SEQ_RESET))
			break;
		/* behind one reset alone half of every block reads wrong */
		if (svc_mem.at++ == 0u)
			svc_mem.wait = RESET_MS;
		else
			svc_mem_state = !frame_mem_ready() ? MEM_STOP :
					svc_mem.kept != 0u ? MEM_KEEP :
							     MEM_MEASURE;
		break;
	case MEM_KEEP:
		delays_again();
		svc_mem.at = 0u;
		svc_mem.which = FRAME_MEM_DELAYS;
		svc_mem_state = MEM_SETTLE;
		break;
	case MEM_MEASURE:
		measure();
		break;
	case MEM_SET:
		frame_mem_delay(svc_mem.which, svc_mem.at);
		frame_mem_load(svc_mem.which);
		svc_mem_state = svc_mem.which <= FRAME_MEM_WRITE ? MEM_RESET : MEM_TRY;
		break;
	case MEM_RESET:
		if (table_done(FRAME_MEM_SEQ_RESET))
			svc_mem_state = MEM_TRY;
		break;
	case MEM_TRY:
		frame_mem_put(svc_mem.at);
		phase_window_add(svc_mem.at, frame_mem_get(svc_mem.at));
		svc_mem_state = MEM_SET;
		if (++svc_mem.at == svc_mem.end)
			delay_found();
		break;
	case MEM_SETTLE:
		if (table_done(FRAME_MEM_SEQ_RESET))
			svc_mem_state = svc_mem.kept != 0u ? MEM_WRITE : MEM_MEASURE;
		break;
	case MEM_WRITE:
		if (svc_mem.kept != 0u) /* the last block ends a group of them */
			for (; ((svc_mem.at + 1u) & (KEPT_BLOCKS - 1u)) != 0u; svc_mem.at++)
				frame_mem_put(svc_mem.at);
		frame_mem_put(svc_mem.at);
		if (svc_mem.at++ == PROOF_LAST)
			svc_mem_state = MEM_READ;
		break;
	case MEM_READ:
		if (svc_mem.kept != 0u)
			while (((svc_mem.at + 1u) & (KEPT_BLOCKS - 1u)) != 0u &&
			       frame_mem_get(svc_mem.at))
				svc_mem.at++;
		if (!frame_mem_get(svc_mem.at)) {
			svc_mem_state = MEM_STOP;
			if (svc_mem.kept != 0u) {
				/* warmer or colder than at the search: once more from the start */
				search_all();
				svc_mem_state = MEM_CLOCK;
			}
		} else if (svc_mem.at++ == PROOF_LAST) {
			svc_mem_state = MEM_READY;
			if (svc_disp_undecided())
				k_post(SVC_DISP, EV_DISP_ASPECT);
		}
		break;
	default: /* MEM_STOP: the clock and the pads off, the supply stays */
		if (k_display_up() && table_done(FRAME_MEM_SEQ_OFF)) {
			svc_mem_state = MEM_FAILED;
			/*
			 * the EDID stops offering what only the memory shows (rx_replug()); known
			 * already when this is the end of a sleep
			 */
			if (SVC_RX_REPLUG && svc_mem.kept == 0u)
				k_post(SVC_HDMI, EV_REPLUG);
		}
		break;
	}
	svc_mem.t0 = k_now16();
}
