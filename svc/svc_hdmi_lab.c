// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB build only (design:lab-sweep, design:cdr-learning; spec/video/lab_write_cdr.tsv,
 * spec/video/hr_lab.tsv): the receiver service's side of the CDR / EQ sweep. INT1 has checked the
 * argument count, the sweep state and, for C5 35 / 36, the row and mask (kernel/int1_lab.h); here
 * the commands run from the main loop: the arm with its count-down, the page-1D (C5 35) and
 * page-02 (C5 36) writes on Silma's own debug slave, the restore of every touched register (sweep
 * safety rules: disarm, arm expiry, C5 30, a lost or out-of-range input) and the HR F4-FF export.
 * Code bank 1 (docs/banking.md): calls only the common area and bank 1, so the HR fields are
 * written here directly, not through the HICODE hr_*() helpers.
 */
#include "ip/hdmi_rx/phy.h"
#include "ip/lab/lab_hw.h"
#include "lib/cdr_learn.h"
#include "kernel/dbg_cmd.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/records.h"
#include "svc/hr_lab.h"
#include "svc/svc_hdmi_hr.h"
#include "svc/svc_hdmi_lab.h"
#include "svc/svc_hdmi_lq.h"
#define SILMA_LAB_TAB_USER 1
#include "dbg_tables.h" /* generated: LAB_CDR_PAGE_PHY / _MAC, the page of C5 35 / 36 */

/*
 * the HR block export window (svc/svc_hdmi_hr.h layout): svc/svc_hdmi_hr.c owns and clears it and
 * is linked in DEBUG builds only; the Makefile refuses LAB=1 without DEBUG=1, checked here again
 */
#if !SILMA_DEBUG
#error "the LAB sweep exports into the HR block of svc/svc_hdmi_hr.c: LAB needs DEBUG"
#endif
STATIC_ASSERT(HR_LAB_BAND0 < HR_SIZE, "the LAB export fields lie inside the HR block");
static volatile uint8_t XDATA __at(X_HDMI_HR) lab_hr[HR_SIZE];
/* C5 34 k passes its bits unchanged as the re-trigger flags */
STATIC_ASSERT(DBG_RETRIG_KEEP_ADAPT == HDMIRX_RETRIG_KEEP_ADAPT, "C5 34 bit 0 = keep adaptation");
STATIC_ASSERT(DBG_RETRIG_SKIP_KOFS == HDMIRX_RETRIG_SKIP_KOFS, "C5 34 bit 1 = skip K-offset");

/* unit change, seconds -> ms (the C5 39 period counts seconds, k_now16 ms) */
#define RXLAB_MS_PER_S 1000u

static struct {
	bool armed;      /* C5 33 holds the sweep armed (mirrored in k_lab_st) */
	bool retrig;     /* a C5 34 re-trigger runs (hdmirx_phy_retrig_step() per look) */
	bool learn_off;  /* C5 38 0: learning switch; no learning before CDR learning reads it */
	uint8_t l1_left; /* C5 39: forced level-1 re-adaptations still due (test L2b) */
	uint16_t t_l1;   /* k_now16() of the last forced level 1 */
	uint8_t left_s;  /* seconds left of the arm */
	uint8_t band0;   /* VCO band read at the arm (row rule band0_near) */
	uint16_t t_tick; /* k_now16() of the last count-down step */
	uint8_t rd[2];   /* the register before the write and its read-back */
	uint16_t t_host; /* k_now16() of C5 3C 1 */
	struct learn_window rt[2]; /* C5 3C 2: the two reads */
} XDATA rx_lab;

/* C5 3C 1: the link-quality monitor does not read the counts (test L2; svc/svc_hdmi_lab.h) */
uint8_t XDATA rx_lab_lq_host;

/* the big-endian 16-bit HR counter at @off one up, saturating */
static void rxlab_inc16(uint8_t off)
{
	uint16_t v = U16(lab_hr[off], lab_hr[(uint8_t)(off + 1u)]);

	if (v == UINT16_MAX)
		return;
	v++;
	lab_hr[off] = HI8(v);
	lab_hr[(uint8_t)(off + 1u)] = LO8(v);
}

static void rxlab_refuse(uint8_t st)
{
	lab_hr[HR_LAB_STATUS] = st;
	rxlab_inc16(HR_LAB_REFUSED);
}

/* disarm: every touched sweep register back (SAFETY restore rule), then a whole re-search */
static uint8_t rxlab_end(void)
{
	hdmirx_phy_lab_restore();
	rx_lab.armed = false;
	rx_lab.retrig = false;
	rx_lab.left_s = 0u;
	lab_hr[HR_LAB_ARM_LEFT_S] = 0u;
	k_lab_st = K_LAB_RESEARCH;
	return RX_LAB_RESEARCH;
}

/* C5 33 s: arm for s seconds (only locked), renew a running arm, or 0 = disarm */
static uint8_t rxlab_arm(uint8_t s, bool locked)
{
	if (s == DBG_SWEEP_DISARM)
		return rx_lab.armed ? rxlab_end() : RX_LAB_NONE;
	if (!locked)
		return RX_LAB_NONE;
	rx_lab.left_s = s;
	rx_lab.t_tick = k_now16();
	lab_hr[HR_LAB_ARM_LEFT_S] = s;
	if (rx_lab.armed)
		return RX_LAB_NONE; /* REC (spec/debug_cmds.tsv): a new C5 33 renews the arm */
	rx_lab.armed = true;
	rx_lab.band0 = hdmirx_phy_lab_band();
	lab_hr[HR_LAB_BAND0] = rx_lab.band0;
	k_lab_st = K_LAB_ARMED;
	return RX_LAB_PARK;
}

/*
 * C5 35 lo v (page 1D) / C5 36 lo v (page 02): one write of the LAB write table, exported to HR
 * F4-FC (the export holds the low address byte; the command code names the page)
 */
static void rxlab_write(uint8_t pg, uint8_t lo, uint8_t v, bool locked)
{
	uint8_t err;

	lab_hr[HR_LAB_ADDR_LO] = lo;
	lab_hr[HR_LAB_VALUE] = v;
	if (!rx_lab.armed || !locked) {
		rxlab_refuse(HR_LAB_ST_REFUSED_GATE);
		return;
	}
	if (rx_lab.retrig) {
		rxlab_refuse(HR_LAB_ST_REFUSED_BUSY);
		return;
	}
	/* INT1 checked the row and the mask already; the row rule runs on a fresh read */
	err = hdmirx_phy_lab_write(pg, lo, v, rx_lab.band0, rx_lab.rd);
	if (err != E_OK) {
		if (err == E_ARG_MASK)
			rxlab_refuse(HR_LAB_ST_REFUSED_MASK);
		else if (err == E_ARG_RULE)
			rxlab_refuse(HR_LAB_ST_REFUSED_RULE);
		else
			rxlab_refuse(HR_LAB_ST_REFUSED_ROW);
		return;
	}
	lab_hr[HR_LAB_READ_BEFORE] = rx_lab.rd[0];
	lab_hr[HR_LAB_READ_AFTER] = rx_lab.rd[1];
	rxlab_inc16(HR_LAB_SERVED);
	lab_hr[HR_LAB_STATUS] = HR_LAB_ST_DONE;
}

/*
 * C5 34 k: re-trigger the CDR with the knob bytes as they stand (design:lab-sweep,
 * spec/seq/rx_phy_retrig.tsv, gate ARMED); k bit 0 keeps the adaptation on (E13), bit 1
 * skips the K-offset restart (K1), other bits are refused. The steps run in the next looks
 * (svc_hdmi_lab_tick()).
 */
static void rxlab_retrig(uint8_t k, bool locked)
{
	lab_hr[HR_LAB_VALUE] = k;
	if (!rx_lab.armed || !locked) {
		rxlab_refuse(HR_LAB_ST_REFUSED_GATE);
		return;
	}
	if (rx_lab.retrig) {
		rxlab_refuse(HR_LAB_ST_REFUSED_BUSY);
		return;
	}
	if ((k & (uint8_t)~HDMIRX_RETRIG_FLAGS) != 0u) {
		rxlab_refuse(HR_LAB_ST_REFUSED_RULE);
		return;
	}
	hdmirx_phy_retrig_begin(NULL, k);
	rx_lab.retrig = true;
	lab_hr[HR_LAB_STATUS] = HR_LAB_ST_POSTED;
}

/*
 * C5 38 n: the learning switch, recorded for CDR learning. This build has no learning
 * and no learned cache, so "off" is already the state and there is nothing to empty; DONE says
 * only that the switch is recorded (spec/debug_cmds.tsv LAB_LEARN).
 */
static void rxlab_learn(uint8_t n)
{
	lab_hr[HR_LAB_VALUE] = n;
	/* if, not "= n == ...": a compared bool kept as a bit costs a direct IRAM byte (LAB full)
	 */
	rx_lab.learn_off = false;
	if (n == DBG_LEARN_OFF)
		rx_lab.learn_off = true;
	rxlab_inc16(HR_LAB_SERVED);
	lab_hr[HR_LAB_STATUS] = HR_LAB_ST_DONE;
}

/* C5 39 s: a forced level 1 every DBG_L1_FORCE_PERIOD_S for s seconds; refused while armed */
static void rxlab_l1_force(uint8_t s)
{
	lab_hr[HR_LAB_VALUE] = s;
	if (rx_lab.armed) {
		rxlab_refuse(HR_LAB_ST_REFUSED_GATE);
		return;
	}
	rx_lab.l1_left = s / DBG_L1_FORCE_PERIOD_S;
	rx_lab.t_l1 = k_now16();
	rxlab_inc16(HR_LAB_SERVED);
	lab_hr[HR_LAB_STATUS] = HR_LAB_ST_DONE;
}

/* the HR opts byte from the option state (HR FF) */
static void rxlab_opts(void)
{
	uint8_t o = 0u;

	if (lab_hw_range_drop != 0u)
		o |= HR_LAB_OPT_L15;
	if (rx_lab_lq_host != 0u)
		o |= HR_LAB_OPT_LQ_HOST;
	lab_hr[HR_LAB_OPTS] = o;
}

/* C5 3A v: the ride-through option of test L15 */
static void rxlab_l15(uint8_t v)
{
	lab_hr[HR_LAB_VALUE] = v;
	lab_hw_ride_through(v == DBG_L15_RIDE);
	rxlab_opts();
	rxlab_inc16(HR_LAB_SERVED);
	lab_hr[HR_LAB_STATUS] = HR_LAB_ST_DONE;
}

/* a 16-bit HR field, big-endian like the other HR counters */
static void rxlab_put16(uint8_t off, uint16_t v)
{
	lab_hr[off] = HI8(v);
	lab_hr[(uint8_t)(off + 1u)] = LO8(v);
}

/*
 * C5 3C n: LQ-host of test L2 (tests_m1b L2, record 2 bit 5): on, the monitor stops reading the
 * PHY / MAC error counts; READ2 reads them twice back to back (does a read clear the count?),
 * only while on and locked (else refused, gate); the age says how long the counts gathered.
 */
static void rxlab_lq_host(uint8_t n, bool locked)
{
	uint16_t age;

	lab_hr[HR_LAB_VALUE] = n;
	if (n == DBG_LQ_HOST_READ2) {
		if (rx_lab_lq_host == 0u || !locked) {
			rxlab_refuse(HR_LAB_ST_REFUSED_GATE);
			return;
		}
		age = (uint16_t)(k_now16() - rx_lab.t_host);
		svc_hdmi_lq_learn_drop();
		svc_hdmi_lq_learn_poll(&rx_lab.rt[0]);
		svc_hdmi_lq_learn_counts(&rx_lab.rt[0]);
		svc_hdmi_lq_learn_drop();
		svc_hdmi_lq_learn_poll(&rx_lab.rt[1]);
		svc_hdmi_lq_learn_counts(&rx_lab.rt[1]);
		rxlab_put16(HR_LAB_RT_PHY1, rx_lab.rt[0].phy_errors);
		rxlab_put16(HR_LAB_RT_PHY2, rx_lab.rt[1].phy_errors);
		lab_hr[HR_LAB_RT_BED1] = rx_lab.rt[0].bed_errors;
		lab_hr[HR_LAB_RT_BED2] = rx_lab.rt[1].bed_errors;
		rxlab_put16(HR_LAB_RT_AGE, age);
	} else {
		rx_lab_lq_host = 0u;
		if (n == DBG_LQ_HOST_ON) {
			rx_lab_lq_host = 1u;
			rx_lab.t_host = k_now16();
		}
		rxlab_opts();
	}
	rxlab_inc16(HR_LAB_SERVED);
	lab_hr[HR_LAB_STATUS] = HR_LAB_ST_DONE;
}

/* one step of a running C5 34 re-trigger; at its end the HR status says done */
static void rxlab_retrig_step(void)
{
	if (hdmirx_phy_retrig_step() != STEP_DONE)
		return;
	rx_lab.retrig = false;
	rxlab_inc16(HR_LAB_SERVED);
	lab_hr[HR_LAB_STATUS] = HR_LAB_ST_DONE;
}

/**
 * svc_hdmi_lab_cmd() - run the LAB sweep command INT1 posted (EV_LAB)
 * @locked: the receiver is in RXS_LOCKED (an arm and a write need it)
 *
 * Runs C5 30 (restore, re-search), C5 33 (arm / renew / disarm), C5 34 (begin a re-trigger), C5
 * 35 / 36 (one write), C5 38 (learning off / on), C5 39 (level-1 force), C5 3A (ride-through, test
 * L15) or C5 3C (LQ-host, test L2 read-twice), then frees k_lab_req.
 * Context: main loop (receiver service), LAB builds.
 * Return: RX_LAB_NONE, RX_LAB_PARK (newly armed) or RX_LAB_RESEARCH (disarmed and restored).
 */
uint8_t svc_hdmi_lab_cmd(bool locked) BANKED
{
	uint8_t act = RX_LAB_NONE;
	uint8_t b = k_lab_req;

	if (b == DBG_CMD_LAB_RX_RESET)
		act = rxlab_end();
	else if (b == DBG_CMD_LAB_SWEEP_ARM)
		act = rxlab_arm(k_lab_arg1, locked);
	else if (b == DBG_CMD_LAB_SWEEP_WRITE)
		rxlab_write(LAB_CDR_PAGE_PHY, k_lab_arg1, k_lab_arg2, locked);
	else if (b == DBG_CMD_LAB_SWEEP_WRITE_MAC)
		rxlab_write(LAB_CDR_PAGE_MAC, k_lab_arg1, k_lab_arg2, locked);
	else if (b == DBG_CMD_LAB_SWEEP_RETRIG)
		rxlab_retrig(k_lab_arg1, locked);
	else if (b == DBG_CMD_LAB_LEARN)
		rxlab_learn(k_lab_arg1);
	else if (b == DBG_CMD_LAB_L1_FORCE)
		rxlab_l1_force(k_lab_arg1);
	else if (b == DBG_CMD_LAB_L15)
		rxlab_l15(k_lab_arg1);
	else if (b == DBG_CMD_LAB_LQ_HOST)
		rxlab_lq_host(k_lab_arg1, locked);
	k_lab_req = 0u;
	return act;
}

/**
 * svc_hdmi_lab_tick() - count the sweep arm down, step a running re-trigger
 *
 * One step per HR_LAB_TICK_MS (one second, HR F4-FF field arm_left); at 0 the arm ends like a
 * disarm (restore, re-search). Context: main loop, the RXS_LOCKED look while armed, LAB builds.
 * Return: RX_LAB_NONE, or RX_LAB_RESEARCH when the arm ran out.
 */
uint8_t svc_hdmi_lab_tick(void) BANKED
{
	if (rx_lab.retrig)
		rxlab_retrig_step();
	if (!rx_lab.armed || (uint16_t)(k_now16() - rx_lab.t_tick) < HR_LAB_TICK_MS)
		return RX_LAB_NONE;
	rx_lab.t_tick += HR_LAB_TICK_MS;
	rx_lab.left_s--;
	lab_hr[HR_LAB_ARM_LEFT_S] = rx_lab.left_s;
	return rx_lab.left_s == 0u ? rxlab_end() : RX_LAB_NONE;
}

/**
 * svc_hdmi_lab_drop() - the input was lost or left the range: end a running arm
 *
 * Restores every touched sweep register (sweep safety rule: also on a lost link); the caller's
 * loss path is the re-search. No-op when not armed.
 * Context: main loop, the receiver loss and out-of-range paths, LAB builds.
 */
void svc_hdmi_lab_drop(void) BANKED
{
	if (!rx_lab.armed)
		return;
	(void)rxlab_end();
	lab_hr[HR_LAB_STATUS] = HR_LAB_ST_DROPPED;
}

/**
 * svc_hdmi_lab_settled() - the search after a disarm ended (locked again or out of range)
 *
 * Context: main loop, the receiver publish and out-of-range paths, LAB builds.
 */
void svc_hdmi_lab_settled(void) BANKED
{
	k_lab_st = (uint8_t)(k_lab_st & (uint8_t)~K_LAB_RESEARCH);
}

/**
 * svc_hdmi_lab_armed() - the sweep is armed (the receiver pauses its looks)
 *
 * Context: main loop, LAB builds.
 * Return: true while C5 33 holds the arm.
 */
bool svc_hdmi_lab_armed(void) BANKED
{
	return rx_lab.armed;
}

/**
 * svc_hdmi_lab_l1_due() - a forced level-1 re-adaptation of C5 39 is due (test L2b)
 *
 * One every DBG_L1_FORCE_PERIOD_S seconds while C5 39 holds tries; never while the sweep is armed.
 * Context: main loop, the link-quality feed of a shown picture, LAB builds.
 * Return: true when the caller starts level 1 now (one try used).
 */
bool svc_hdmi_lab_l1_due(void) BANKED
{
	if (rx_lab.l1_left == 0u || rx_lab.armed ||
	    (uint16_t)(k_now16() - rx_lab.t_l1) < DBG_L1_FORCE_PERIOD_S * RXLAB_MS_PER_S)
		return false;
	rx_lab.t_l1 = k_now16();
	rx_lab.l1_left--;
	return true;
}
