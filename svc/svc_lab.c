// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB build only (SILMA_LAB=1 with DEBUG=1; spec/edp/lab.md, rules M1A.LABOPT and M1A.LAB): the
 * options record and its option steps, the CMU restart of C5 22 and the deferred register write of
 * C5 23, and the command fields of the LAB block. The panel service calls these from the main loop
 * only, after its own checks; nothing here runs in an interrupt handler. The LAB block is export
 * only: no decision is taken from its content.
 */
#include "svc/svc_cmu.h"
#include "hal/delay.h"
#include "ip/edp/edp.h"
#include "ip/lab/lab_hw.h"
#include "kernel/kirq.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "kernel/bootrec.h"
#include "svc/svc_hdmi_lab.h"
#include "svc/svc_lab.h"
#include "svc/svc.h"
/* lab_cdr_tab is read by INT1, so it is defined here, in the common area (docs/banking.md) */
#define SILMA_LAB_TAB_HERE     1
#define SILMA_LAB_CDR_TAB_HERE 1
#include "dbg_tables.h" /* generated: lab_tab (spec/edp/debug_lab_write_allow.tsv) */

/* ================================================================ options record */

/* outcomes in LAB_REC_OUTCOME (spec/edp/lab.md, rule M1A.LABOPT) */
#define LAB_REC_OUT_NONE      0u /* no valid record */
#define LAB_REC_OUT_IN_EFFECT 1u
#define LAB_REC_OUT_IGNORED   2u /* ignored and invalidated */
#define LAB_REC_OUT_KEPT      3u /* kept (E_CLK) */

#define LAB_MAGIC_L ((uint8_t)'L') /* spec/edp/lab.md: block magic 'L' */
#define LAB_MAGIC_B ((uint8_t)'B') /* spec/edp/lab.md: block magic 'B' */

/**
 * svc_lab_blk_init() - clear the LAB block D8C0-D8FF and write its header (spec/edp/lab.md)
 *
 * Context: main, once at boot before the debug slave connects (phase 05).
 */
void svc_lab_blk_init(void)
{
	uint8_t i;

	for (i = 0u; i < LAB_SIZE; i++)
		lab_blk[i] = 0u;
	lab_blk[LAB_MAGIC] = LAB_MAGIC_L;
	lab_blk[LAB_MAGIC + 1u] = LAB_MAGIC_B;
	lab_blk[LAB_VERSION] = LAB_VERSION_V;
	svc_hdmi_tcrc_init(); /* the TMDS CRC-48 export block DB40-DB4F, also cleared at boot */
	svc_hdmi_ring_init(); /* the receiver event ring DE00-DEFF, armed at boot */
}

uint8_t lab_options(uint8_t runclk)
{
	uint8_t m;
	uint8_t o;
	uint8_t c;
	uint8_t out = LAB_REC_OUT_NONE;
	uint8_t opts = 0u;

	k_int1_off(); /* the record lies in the DEBUG poke range (row PO.RAM.REC) */
	m = lab_rec[0];
	o = lab_rec[1];
	c = lab_rec[2];
	k_int1_on();
	if (m == LAB_REC_MAGIC && c == (uint8_t)(LAB_REC_KEY ^ m ^ o) && (o & LABO_INVALID) == 0u) {
		if (bootrec_cause() != CAUSE_DELIBERATE) {
			k_int1_off();
			/* any other restart: ignored and invalidated before any option step */
			lab_rec[0] = LAB_REC_CLEARED;
			k_int1_on();
			out = LAB_REC_OUT_IGNORED;
		} else if (!runclk) {
			/* E_CLK: no option takes effect, the record is kept (rule M1A.LABOPT) */
			out = LAB_REC_OUT_KEPT;
		} else {
			out = LAB_REC_OUT_IN_EFFECT;
			opts = o;
		}
	}
	lab_blk[LAB_OPTS] = opts;
	lab_blk[LAB_REC_OUTCOME] = out;
	return opts;
}

/*
 * option bits 2, 3, 4: the vendor values only (rule M1A.LABOPT; the caller runs this only with the
 * RUN clock)
 */
void lab_opt_steps(uint8_t opts)
{
	if ((opts & LABO_ADD_CLKREST) != 0u)
		lab_hw_clk_restore(); /* sync processor and measure clocks */
	if ((opts & LABO_ADD_AUXPSCLK) != 0u)
		lab_hw_auxps_iosc(); /* DP-Rx AUX power-saving clock: internal oscillator */
	if ((opts & LABO_ADD_SBUIN) != 0u)
		lab_hw_sbu_input(); /* pins 7/8 (Type-C SBU): input */
}

/* ================================================================ LAB block command fields */

void lab_cmd_begin(uint8_t cmd)
{
	lab_blk[LAB_SEQ]++;
	lab_blk[LAB_CMD] = cmd;
	lab_blk[LAB_STATE] = LABS_RUNNING;
}

void lab_cmd_end(uint8_t st)
{
	lab_blk[LAB_STATE] = st;
}

/* ================================================================ C5 22: CMU restart */

/* step numbers of the CMU restart step machine */
#define CP_IDLE    0u
#define CP_OFFWAIT 1u /* >= OFF_MS after the CMU off */
#define CP_SETTLE  2u /* >= SETTLE_MS after the power-on (v 0, 1, 2) */
#define CP_LATE    3u /* >= LATE_MS after the power-on without the watchdog (v 4) */
#define CP_POLL    4u
#define CP_SAMPLES 5u
/* waits and windows of the restart in ms (spec/edp/lab.md, spec/seq/dptx_cmu.tsv) */
#define OFF_MS        1u
#define SETTLE_MS     2u
#define LATE_MS       10u
#define NOWD_END_MS   20u /* v 1: the poll ends 20 ms after the power-on */
#define WIN_WD_MS     3u  /* the advisory CMU poll (v 0, v 4; v 3 without a watchdog) */
#define WIN_R2_MS     12u /* the round-2 poll (v 2) */
#define SAMP_10MS_AT  10u /* the samples after the power-on */
#define SAMP_100MS_AT 100u
#define SAMP_1S_AT    1000u
/* NOWD_WINDOW: v 1 polls from SETTLE_MS up to NOWD_END_MS after the power-on */
#define WIN_NOWD_MS (NOWD_END_MS - SETTLE_MS)
/* TICK_EDGE: ms + 1 ticks of the 1 ms tick span at least ms milliseconds */
#define AT_LEAST(ms) ((ms) + 1u)
/* bits of c_samp, the samples taken */
#define SAMP_10MS  0x01u
#define SAMP_100MS 0x02u
#define SAMP_1S    0x04u
#define SAMP_ALL   (SAMP_10MS | SAMP_100MS | SAMP_1S)

static uint8_t XDATA c_v;
static uint8_t XDATA c_ph;
static uint8_t XDATA c_wd;    /* the watchdog is on now */
static uint8_t XDATA c_win;   /* poll window, ticks after c_t_w */
static uint8_t XDATA c_samp;  /* samples taken (SAMP_*) */
static uint8_t XDATA c_first; /* first ready read, 100 us units after c_t_w (CMU_FIRST_NONE: none)
			       */
static uint8_t XDATA c_reads;
static uint8_t XDATA c_ready;
static uint8_t XDATA c_last;
static uint16_t XDATA c_t;    /* start of the current wait */
static uint16_t XDATA c_t_on; /* the CMU power-on (v 3: the command) */
/* the poll window start (the watchdog on; v 1: 2 ms after the power-on) */
static uint16_t XDATA c_t_w;

static uint16_t el(uint16_t t)
{
	return (uint16_t)(k_now16() - t);
}

static void c_wait(uint8_t ph, uint8_t ms)
{
	c_ph = ph;
	c_t = k_now16();
	k_timer_start(TMR_PNL_LAB, ms);
}

/*
 * the samples at 10 ms, 100 ms and 1 s after the power-on, each read with the watchdog off (tick
 * differences of 11, 101, 1001: at least 10, 100, 1000 ms)
 */
static void samples(void)
{
	uint16_t e;

	if (c_wd)
		return;
	e = el(c_t_on);
	if ((c_samp & SAMP_10MS) == 0u && e >= AT_LEAST(SAMP_10MS_AT)) {
		lab_blk[LAB_CMU_D4_10MS] = edptx_cmu_status();
		c_samp |= SAMP_10MS;
	}
	if ((c_samp & SAMP_100MS) == 0u && e >= AT_LEAST(SAMP_100MS_AT)) {
		lab_blk[LAB_CMU_D4_100MS] = edptx_cmu_status();
		c_samp |= SAMP_100MS;
	}
	if ((c_samp & SAMP_1S) == 0u && e >= AT_LEAST(SAMP_1S_AT)) {
		lab_blk[LAB_CMU_D4_1S] = edptx_cmu_status();
		c_samp |= SAMP_1S;
	}
}

static void poll_begin(uint8_t wd, uint8_t win)
{
	if (wd)
		edp_cmu_wdt(1u); /* CMU watchdog on */
	c_wd = wd;
	c_win = win;
	c_t_w = k_now16();
	c_ph = CP_POLL;
}

static void count_read(uint8_t d4, uint8_t at)
{
	c_last = d4;
	if (c_reads != U8_MAX)
		c_reads++;
	if (edptx_cmu_ready(d4)) {
		if (c_ready != U8_MAX)
			c_ready++;
		if (c_first == CMU_FIRST_NONE)
			c_first = at;
	}
}

void lab_cmu_start(uint8_t v) BANKED
{
	uint8_t i;

	for (i = LAB_CMU_V; i <= LAB_CMU_D4_LATE; i++)
		lab_blk[i] = 0u;
	lab_blk[LAB_CMU_V] = v;
	lab_blk[LAB_CMU_FIRST] = CMU_FIRST_NONE;
	lab_blk[LAB_CMU_D4_PRE] = edptx_cmu_status(); /* CMU status before the restart */
	lab_blk[LAB_CMU_P00_PRE] = edptx_txa_pwr();
	lab_blk[LAB_CMU_P73_PRE] = edptx_cmu_mode();
	c_v = v;
	c_samp = 0u;
	c_first = CMU_FIRST_NONE;
	c_reads = 0u;
	c_ready = 0u;
	c_last = 0u;
	c_wd = 0u;
	if (v == LAB_CMU_V_READ) { /* no write, no flag change */
		c_t_on = k_now16();
		poll_begin(0u, WIN_WD_MS);
		k_post(SVC_PANEL, EV_CMD);
		return;
	}
	edptx_cmu_off(); /* CMU off (the caller cleared CMU programmed and CMU locked) */
	c_wait(CP_OFFWAIT, OFF_MS);
}

/*
 * one pass of the ready poll: busy reads every 10 us for at most 1 ms (as the CMU clock ready poll,
 * spec/seq/dptx_cmu.tsv step 20), until the first ready read; true when the window is over
 * and its results are in the block
 */
static bool cmu_poll_pass(void)
{
	uint8_t i;
	uint8_t d4;
	uint8_t base;
	uint16_t e;

	if (c_first == CMU_FIRST_NONE) {
		e = el(c_t_w);
		base = (e >= CMU_FIRST_CAP_MS) ? CMU_FIRST_CAP : (uint8_t)(e * CMU_UNITS_PER_MS);
		for (i = 0u; i < CMU_POLL_10US; i++) {
			d4 = edptx_cmu_status();
			count_read(d4, (uint8_t)(base + (uint8_t)(i / CMU_READS_PER_UNIT)));
			if (edptx_cmu_ready(d4))
				break;
			hal_delay_us(CMU_READ_US);
		}
	}
	samples();
	if (c_first == CMU_FIRST_NONE && el(c_t_w) < c_win) {
		k_post(SVC_PANEL, EV_CMD); /* the next pass */
		return false;
	}
	if (c_wd) {
		edp_cmu_wdt(0u); /* the watchdog never stays on */
		c_wd = 0u;
	}
	lab_blk[LAB_CMU_FIRST] = c_first;
	lab_blk[LAB_CMU_D4_END] = c_last;
	lab_blk[LAB_CMU_READY_N] = c_ready;
	lab_blk[LAB_CMU_READS] = c_reads;
	return true;
}

/* timer to the next fixed sample: 10 ms, 100 ms, then 1 s after the CMU on */
static void cmu_next_sample(void)
{
	uint16_t e = el(c_t_on);

	if ((c_samp & SAMP_10MS) == 0u)
		e = (uint16_t)(AT_LEAST(SAMP_10MS_AT) - e);
	else if ((c_samp & SAMP_100MS) == 0u)
		e = (uint16_t)(AT_LEAST(SAMP_100MS_AT) - e);
	else
		e = (uint16_t)(AT_LEAST(SAMP_1S_AT) - e);
	k_timer_start(TMR_PNL_LAB, e);
}

uint8_t lab_cmu_run(void) BANKED
{
	uint8_t d4;

	switch (c_ph) {
	case CP_OFFWAIT:
		if (el(c_t) < AT_LEAST(OFF_MS))
			return LAB_BUSY;
		/* the ready bit with the CMU off and the watchdog off */
		lab_blk[LAB_CMU_D4_OFF] = edptx_cmu_status();
		/* program the CMU, power it on (spec/seq/dptx_cmu.tsv steps 2-17) */
		edptx_cmu_start();
		c_t_on = k_now16();
		if (c_v == LAB_CMU_V_LATE)
			c_wait(CP_LATE, LATE_MS);
		else
			c_wait(CP_SETTLE, SETTLE_MS);
		return LAB_BUSY;
	case CP_SETTLE:
		if (el(c_t) < AT_LEAST(SETTLE_MS))
			return LAB_BUSY;
		if (c_v == LAB_CMU_V_NOWD)
			poll_begin(0u, WIN_NOWD_MS);
		else
			poll_begin(1u, (c_v == LAB_CMU_V_R2) ? WIN_R2_MS : WIN_WD_MS);
		break;
	case CP_LATE:
		if (el(c_t) < AT_LEAST(LATE_MS))
			return LAB_BUSY;
		lab_blk[LAB_CMU_D4_10MS] = edptx_cmu_status(); /* right before the watchdog on */
		c_samp |= SAMP_10MS;
		poll_begin(1u, WIN_WD_MS);
		d4 = edptx_cmu_status(); /* within 20 us of the watchdog write */
		lab_blk[LAB_CMU_D4_LATE] = d4;
		count_read(d4, 0u);
		break;
	case CP_POLL:
	case CP_SAMPLES:
		break;
	default:
		return LABS_FAILED;
	}
	if (c_ph == CP_POLL) {
		if (!cmu_poll_pass())
			return LAB_BUSY;
		c_ph = CP_SAMPLES;
	}
	samples();
	if (c_samp == SAMP_ALL) {
		c_ph = CP_IDLE;
		return LABS_DONE;
	}
	cmu_next_sample();
	return LAB_BUSY;
}

/*
 * ================================================================ C5 23: deferred LAB register
 * write
 */

/* no table row */
#define ROW_NONE 0xFFu

uint8_t lab_write(uint8_t lo, uint8_t hi, uint8_t v, uint8_t gates)
{
	uint8_t j;
	uint8_t row = ROW_NONE;
	uint8_t mask;
	uint16_t t;
	const uint8_t CODE *p = lab_tab;

	lab_blk[LAB_W_ADDR] = hi;
	lab_blk[(uint8_t)(LAB_W_ADDR + 1u)] = lo;
	lab_blk[LAB_W_VALUE] = v;
	lab_blk[LAB_W_BEFORE] = 0u;
	lab_blk[LAB_W_AFTER] = 0u;
	for (j = 0u; j < LAB_ENTRIES; j++) {
		if (p[0] == hi && p[1] == lo) {
			row = j;
			break;
		}
		p += LAB_ENTRY_SIZE;
	}
	if (row == ROW_NONE) {
		lab_blk[LAB_W_RESULT] = LAB_W_REFUSED; /* refused at the second check: no row */
		return LABS_REFUSED;
	}
	mask = p[2];
	if ((v & (uint8_t)(U8_MAX ^ mask)) != 0u || (p[4] & (uint8_t)(U8_MAX ^ gates)) != 0u) {
		/* a value bit outside the mask, or the row's gate closed */
		lab_blk[LAB_W_RESULT] = LAB_W_REFUSED;
		return LABS_REFUSED;
	}
	t = U16(p[0], p[1]); /* the address of the table row, never the argument */
	/* write 1 to clear: bits outside the mask are 0 */
	lab_blk[LAB_W_BEFORE] = lab_hw_poke(t, mask, p[3] == LAB_MODE_W1C, v);
	lab_blk[LAB_W_AFTER] = lab_hw_peek(t);
	lab_blk[LAB_W_RESULT] = LAB_W_OK;
	return LABS_DONE;
}
