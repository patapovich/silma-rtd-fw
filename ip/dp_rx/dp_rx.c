// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DP receiver of the USB-C video input (DP build only): AUX set-up and DPCD memory
 * (seq/dprx_aux_init.tsv), link training answer (seq/dprx_train.tsv, decisions in
 * lib/dp_sink). The stream of a trained link is ip/dp_rx/dp_stream.c. Field meanings of the AUX
 * block rest on the register database and on the factory boot order (until a bench read
 * confirms them); the lane logic's bit order is the spec rows'.
 */
#include "ip/dp_rx/dp_rx.h"
#include "ip/dp_rx/dp_caps.h"
#include "ip/dp_rx/dp_lane.h"
#include "ip/dp_rx/dp_stream.h"
#include "ip/ddc/ddc.h" /* ddc_dp_edid() */
#include "chip_fields.h"
#include "seq_tables_dp.h" /* the chip's AUX step tables */
#include "hal/delay.h"
#include "hal/reg.h"
#include "kernel/k.h" /* k_now16() */
#include "lib/dp_sink.h"
#include "lib/dpcd.h"
#include "lib/seq.h"

/* the source's writes this driver answers: link setting, training pattern, drive levels */
#define WR_TRAIN                                                                   \
	(DPRX_DPCD_WR_FLAG_WR102_INT_MASK | DPRX_DPCD_WR_FLAG_WR100_101_INT_MASK | \
	 DPRX_DPCD_WR_FLAG_WR103_108_INT_MASK)

/* DPCD 0x100-0x106: link rate, lane count, pattern, the four drive bytes */
#define SET_LEN     (DPCD_TRAINING_LANE0_SET + DPCD_LANES_MAX - DPCD_LINK_BW_SET)
#define SET_PATTERN (DPCD_TRAINING_PATTERN_SET - DPCD_LINK_BW_SET)
#define SET_DRIVE   (DPCD_TRAINING_LANE0_SET - DPCD_LINK_BW_SET)
#define SET_LANES   (DPCD_LANE_COUNT_SET - DPCD_LINK_BW_SET)

/* field values: switches, the receive path select */
#define FIELD_OFF 0u
#define FIELD_ON  1u
#define PATH_DP   0u
#define PATH_HDMI 1u
/* final AUX digital PHY value and AUX MAC reference clock divider of the factory boot */
#define AUX_PHY3_FINAL 1u
#define AUX_REF_DIV    1u

static struct {
	uint8_t set[SET_LEN];                   /* DPCD 0x100-0x106 as last read */
	uint8_t status[DPCD_LT_STATUS_LEN];     /* DPCD 0x202-0x207 as last written */
	uint8_t caps[DPCD_MAX_LANE_COUNT + 1u]; /* DPCD 0x000-0x002 as loaded */
	uint8_t held;                           /* the path stays HDMI (dprx_path_hold()) */
	uint8_t taken;  /* a setting took the path (or would, held) since the last release */
	uint8_t was_dp; /* the path was DP since the last dprx_path_look() */
	uint8_t wrote;  /* a training write since the last dprx_path_idle() */
	uint8_t tuned;  /* the lanes are set up for the running pattern and drive, or trained */
	uint8_t missed; /* bad looks in a row at the lanes of a trained link */
	uint8_t again;  /* the second adaptation of a new link is due */
	uint16_t t_end; /* k_now16() at the end of the training, then of the last look at its lanes
			 */
} XDATA dprx;

/* ms from the end of a training to the lanes' second adaptation */
#define AGAIN_MS 30u

#define DBG_CR_ONE   0x10u /* one answer of pattern 1 in the count byte */
#define DBG_CR_SHIFT 4u    /* the clock's lanes in the lane byte, */
#define DBG_CR_LANES 0xF0u /* its high nibble */
#if SILMA_DEBUG
/*
 * DEBUG DP builds: what the lanes do, read by the debug slave from RAM (spec/dp/README.md "Lane
 * errors"). Nothing in the receiver reads it back.
 */
#define DBG_TRY   3u /* bytes of an entry */
#define DBG_TRIES 4u /* link settings kept (a laptop tried 3) */
static struct {
	uint8_t at; /* place of the running link setting's entry in @tries */
	/*
	 * per link setting: rate code << 3 | lane count; answers of pattern 1 (high nibble) and of
	 * pattern 2 / 3; good lanes of the last answer of each: clock (high nibble), equalizer
	 */
	uint8_t tries[DBG_TRIES * DBG_TRY];
} XDATA dp_dbg;

/* the next entry of the training record, for the link setting just written */
static void dbg_new_try(void)
{
	uint8_t XDATA *p;

	dp_dbg.at += DBG_TRY;
	if (dp_dbg.at >= DBG_TRIES * DBG_TRY)
		dp_dbg.at = 0u;
	p = &dp_dbg.tries[dp_dbg.at];
	*p++ = (uint8_t)((uint8_t)(dprx.set[0] << 3u) |
			 (uint8_t)(dprx.set[SET_LANES] & DPCD_LANE_COUNT_M));
	*p++ = 0u;
	*p = 0u;
}

/* an answer to a write of a pattern: its count and its good lanes, the @keep lanes stay */
static void dbg_answer(uint8_t count, uint8_t lanes, uint8_t keep)
{
	uint8_t XDATA *p = &dp_dbg.tries[dp_dbg.at];

	p++;
	*p += count;
	p++;
	*p = (uint8_t)((uint8_t)(*p & keep) | lanes);
}

#else
#define dbg_new_try()                  ((void)0)
#define dbg_answer(count, lanes, keep) ((void)(count), (void)(lanes), (void)(keep))
#endif

/* step player context of the AUX tables */
static struct seq_ctx XDATA dprx_seq;

/*
 * Point the DPCD access port at a 20-bit address. The port counts up by itself after every data
 * access (auto-increment on, set by dprx_aux_init()).
 */
static void dpcd_port_at(uint8_t hi, uint8_t mid, uint8_t lo)
{
	reg_fwr_rt(DPRX_DPCD_ADDR_HI_ADDR_PORT_H, hi);
	reg_wr(DPRX_DPCD_ADDR_MID_REG, mid);
	reg_wr(DPRX_DPCD_ADDR_LO_REG, lo);
}

/* read n DPCD bytes from address a of the first 64 KiB */
static void dpcd_read(uint16_t a, uint8_t XDATA *buf, uint8_t n)
{
	uint8_t i;

	dpcd_port_at(0u, HI8(a), LO8(a));
	for (i = 0u; i < n; i++)
		buf[i] = reg_rd(DPRX_DPCD_DATA_REG);
}

/* write n DPCD bytes to address a of the first 64 KiB */
static void dpcd_write(uint16_t a, const uint8_t XDATA *buf, uint8_t n)
{
	uint8_t i;

	dpcd_port_at(0u, HI8(a), LO8(a));
	for (i = 0u; i < n; i++)
		reg_wr(DPRX_DPCD_DATA_REG, buf[i]);
}

/* the capability table into the DPCD memory, the training answer started from what it declares */
static void dpcd_setup(void)
{
	uint8_t i;

	dprx_caps_load();
	dpcd_read(DPCD_RX_CAP_BASE, dprx.caps, (uint8_t)sizeof(dprx.caps));
	dp_sink_begin(dprx.caps[DPCD_MAX_LINK_RATE],
		      (uint8_t)(dprx.caps[DPCD_MAX_LANE_COUNT] & DPCD_MAX_LANE_COUNT_M));
	/* the load wrote the board's four lanes, whatever the port has connected */
	dprx_lanes_offer();
	/*
	 * the EDID the AUX block serves as the I2C device 0x50; after the capabilities, which say
	 * what it says about it (dprx_caps_features())
	 */
	ddc_dp_edid(0u);
	for (i = 0u; i < DPCD_LT_STATUS_LEN; i++)
		dprx.status[i] = 0u;
	/* the memory too: it may keep the bytes of an earlier life over a warm restart */
	dpcd_write(DPCD_LANE0_1_STATUS, dprx.status, DPCD_LT_STATUS_LEN);
}

/*
 * Both step tables (dprx_aux_init(), dprx_aux_on()) are plain writes (no poll), so seq_play() runs
 * each to its end and cannot fail; the results are not checked.
 */
void dprx_aux_init(void) BANKED
{
	/* resets, AUX PHY and analog set-up, AUX engine on with the hardware replies still off */
	(void)seq_play(seq_dp_aux_setup, &dprx_seq);
	/*
	 * the AUX power-saving clock from the internal oscillator; the SCDC clock bit beside it
	 * keeps its value (never-write rule M1A.LABOPT, amendment M4.AUXPS)
	 */
	reg_upd(CLK_AUX_SCDC_SEL_AUXPS_REG, CLK_AUX_SCDC_SEL_AUXPS_MASK,
		CLK_AUX_SCDC_SEL_AUXPS_IOSC);
	/* final AUX digital PHY value, AUX MAC reference clock divider */
	reg_fwr(DPRX_AUX_DIG_3_RSV_AUX_DIG_PHY3, AUX_PHY3_FINAL);
	reg_fwr(DPRX_AUX_CLK_DIV_AUX_MAC_REF_CLK_DIV, AUX_REF_DIV);
	/*
	 * the access port counts up after each data byte (the factory firmware points the
	 * port at every byte; without this bit the address stays, belief OF-DP-15)
	 */
	reg_fwr(DPRX_DPCD_CTRL_DPCD_ACCESS_PORT_AUTO_INC, FIELD_ON);
	/* a bit of the lanes' FIFO the factory sets here, meaning open */
	reg_fwr(DPRX_CHFIFO_CTRL_FIFO_OPT, FIELD_ON);
	dpcd_setup();
}

void dprx_aux_on(void) BANKED
{
	/* replies from the DPCD memory, AUX FIFO, write interrupts, the address match */
	(void)seq_play(seq_dp_aux_on, &dprx_seq);
}

/*
 * A link setting the answer accepted, or a later write of its training after the path was given
 * back: the lane count of the digital PHY, and the shared receive
 * path to DP unless the input service holds it for HDMI (dprx_path_hold(); then the setting is
 * answered without the path: whether the lanes lock without it is open, OF-DP-12)
 */
static void link_take(uint8_t lanes)
{
	if (lanes == 1u)
		reg_fwr_name(DPRX_PHY_CTRL_LANE_NUM, DPRX_PHY_CTRL_LANE_NUM_X1);
	else if (lanes == DPCD_LANES_MAX)
		reg_fwr_name(DPRX_PHY_CTRL_LANE_NUM, DPRX_PHY_CTRL_LANE_NUM_X4);
	else
		reg_fwr_name(DPRX_PHY_CTRL_LANE_NUM, DPRX_PHY_CTRL_LANE_NUM_X2);
	dprx.taken = 1u;
	if (dprx.held == 0u) {
		reg_fwr(SYS_RXPATH_SEL_HDMI, PATH_DP);
		dprx.was_dp = 1u;
	}
}

/*
 * times the lane check is repeated after a set-up before the source gets its answer: the
 * pattern 1 flags every 5 us for 500 us, the pattern CRC (0.4 ms a time) three times
 */
#define CR_TRIES   100u
#define CR_STEP_US 5u
#define EQ_TRIES   3u

/*
 * Pattern 1 or pattern 2 / 3 with the drive the source sends now: the lanes set up for it. In
 * pattern 1 only from swing level 1 up: at level 0 the factory firmware leaves the lanes alone,
 * reports no clock and asks for level 2. A path held for HDMI: no set-up, no
 * lane done.
 */
static void lanes_tune(uint8_t phase)
{
	dprx.tuned = 0u;
	if (dprx.held != 0u)
		return;
	if (phase == DP_SINK_EQ) {
		dp_lane_eq(dp_sink_rate(), dp_sink_lanes(), dprx.set[SET_LANES],
			   dprx.set[SET_PATTERN]);
	} else {
		if ((dprx.set[SET_DRIVE] & DPCD_SWING_M) == 0u)
			return;
		dp_lane_cr(dp_sink_rate(), dp_sink_lanes());
	}
	dprx.tuned = 1u;
}

/* take the source's writes of the link setting, pattern and drive levels */
static void take_writes(uint8_t flags)
{
	uint8_t was;
	uint8_t phase;

	dpcd_read(DPCD_LINK_BW_SET, dprx.set, SET_LEN);
	if ((flags & DPRX_DPCD_WR_FLAG_WR100_101_INT_MASK) != 0u) {
		dprx.tuned = 0u;
		/* also when the whole training ends within this pass: a new link, a new stream */
		dprx_stream_drop();
		dbg_new_try();
		if (dp_sink_link(dprx.set[0], dprx.set[SET_LANES]))
			link_take(dp_sink_lanes());
	}
	was = dp_sink_phase();
	if ((flags & DPRX_DPCD_WR_FLAG_WR103_108_INT_MASK) != 0u)
		dp_sink_drive(&dprx.set[SET_DRIVE]);
	/* new drive levels restart the answer of their pattern: the lanes are set up again */
	if ((flags & DPRX_DPCD_WR_FLAG_WR102_INT_MASK) != 0u || was == DP_SINK_CR ||
	    was == DP_SINK_EQ)
		(void)dp_sink_pattern(dprx.set[SET_PATTERN]);
	phase = dp_sink_phase();
	if (phase == DP_SINK_CR || phase == DP_SINK_EQ) {
		/*
		 * a source that goes on training with an accepted setting whose path was given back
		 * (dprx_path_hdmi() after a silent time) takes it again: its lanes lock only on it
		 * (OF-DP-12)
		 */
		if (dprx.taken == 0u)
			link_take(dp_sink_lanes());
		lanes_tune(phase);
	} else if (phase == DP_SINK_END && was != DP_SINK_END) {
		dp_lane_end();
		/* a training the source gave up leaves no lanes to look at */
		dprx.tuned = dp_sink_trained() ? 1u : 0u;
		dprx.missed = 0u;
		dprx.again = 1u;
		dprx.t_end = k_now16();
	}
}

/* the lanes that see pattern 1; after a set-up (wait) the lanes get some time for it */
static uint8_t cr_lanes(uint8_t act, bool wait)
{
	uint8_t n = wait ? CR_TRIES : 1u;
	uint8_t v;

	if (dprx.tuned == 0u)
		return 0u;
	for (;;) {
		v = dp_lane_cr_ok();
		if (v == act || --n == 0u)
			return v;
		hal_delay_us(CR_STEP_US);
	}
}

/*
 * the lanes whose pattern 2 / 3 check passes
 */
static uint8_t eq_lanes(uint8_t act)
{
	uint8_t n = EQ_TRIES;
	uint8_t v;

	if (dprx.tuned == 0u)
		return 0u;
	do {
		v = dp_lane_eq_ok();
	} while (v != act && --n != 0u);
	return v;
}

/*
 * A trained link ends after LOST_LOOKS bad looks at its lanes in a row, 100 ms: a burst of errors
 * or a short gap does not end it
 */
#define LOOK_MS    10u /* ms between two looks at the lanes of a trained link */
#define LOST_LOOKS 10u /* see above */

/*
 * the lanes of a trained link: before their second adaptation not judged, then looked at every
 * LOOK_MS; between two looks the link is what it was. A lost one whose lanes come back stands again
 */
static bool link_stands(void)
{
	if (dprx.tuned == 0u || dprx.held != 0u)
		return false;
	if (dprx.again != 0u) {
		dprx.missed = 0u;
		if ((uint16_t)(k_now16() - dprx.t_end) >= AGAIN_MS) {
			dprx.again = 0u;
			dp_lane_again();
			dprx.t_end = k_now16();
		}
		return true;
	}
	if ((uint16_t)(k_now16() - dprx.t_end) < LOOK_MS)
		return dp_sink_trained();
	dprx.t_end = k_now16();
	if (dp_lane_alive()) {
		dprx.missed = 0u;
		return true;
	}
	if (!dp_sink_trained())
		return false;
	dprx.missed++;
	return dprx.missed < LOST_LOOKS;
}

/*
 * The lanes now: status bytes of lib/dp_sink, written when they change. Pattern 2 / 3 is checked
 * once per write of the source (wrote), as the factory firmware does: its answer holds until the
 * next write, also when the source has ended the pattern and that write is not taken yet. After
 * the training one look at the lanes stands for all of them (link_stands()).
 */
static void answer(bool wrote)
{
	uint8_t act = (uint8_t)((1u << dp_sink_lanes()) - 1u);
	uint8_t cr = act;
	uint8_t eq = 0u;
	const uint8_t XDATA *st;
	uint8_t i;
	bool diff = false;

	i = dp_sink_phase();
	if (i == DP_SINK_CR) {
		/* a lane that reported its clock in this pattern 1 phase keeps it */
		cr = dp_sink_cr(act, cr_lanes(act, wrote));
		if (wrote)
			dbg_answer(DBG_CR_ONE, (uint8_t)(cr << DBG_CR_SHIFT), 0u);
	} else if (i == DP_SINK_EQ) {
		if (!wrote)
			return;
		eq = eq_lanes(act);
		dbg_answer(1u, eq, DBG_CR_LANES);
	} else if (i == DP_SINK_END) {
		if (link_stands())
			eq = act;
		cr = eq;
	}
	st = dp_sink_update(cr, eq, eq, act != 0u && eq == act);
	for (i = 0u; i < DPCD_LT_STATUS_LEN; i++) {
		if (st[i] != dprx.status[i]) {
			dprx.status[i] = st[i];
			diff = true;
		}
	}
	if (diff)
		dpcd_write(DPCD_LANE0_1_STATUS, dprx.status, DPCD_LT_STATUS_LEN);
}

/*
 * The source's next write of a running training: it comes 0.1 to 1 ms after the answer of the last
 * one, sooner than the next main loop pass may, and its status read follows 100 us later. So the
 * pass waits for it, 1 ms at a time, for at most as many writes as a training takes that reaches
 * its lock at the first request (link setting, pattern 1, one drive change, pattern 2): the pass
 * stays under 30 ms, so that a USB PD message meanwhile still gets its answer in time.
 */
#define NEXT_WRITES 4u   /* see above */
#define NEXT_TRIES  200u /* see above */
#define NEXT_US     5u   /* see above */

/*
 * A source that put the display in power down ended its link, before its lanes stop. Its next
 * training may end sooner than the next pass comes, and the status bytes of this link would tell
 * that training "done" (the source then stops, on lanes nobody set up). A laptop
 * powers down for 8 ms or more before every training. The state is read once per
 * pass: the write flag of DPCD 0x600 was never seen on the board.
 */
static void power_look(void)
{
	if (dp_sink_phase() != DP_SINK_END)
		return;
	dpcd_port_at(0u, HI8(DPCD_SET_POWER), LO8(DPCD_SET_POWER));
	if ((reg_rd(DPRX_DPCD_DATA_REG) & DPCD_POWER_M) != DPCD_POWER_D0)
		dprx.tuned = 0u;
}

/* take the raised write flags; returns whether a training write was among them */
static bool writes_taken(void)
{
	uint8_t flags = reg_rd(DPRX_DPCD_WR_FLAG_REG);

	if (flags == 0u)
		return false;
	/*
	 * every raised flag is cleared, also of the writes nothing answers yet (power state, test
	 * and sink-specific ranges), so an enabled flag never holds the AUX block's interrupt;
	 * write 1 clears
	 */
	reg_wr(DPRX_DPCD_WR_FLAG_REG, flags);
	if ((flags & WR_TRAIN) == 0u)
		return false;
	dprx.wrote = 1u;
	/*
	 * the replies are off (the source gets DEFER and asks again) until the status bytes of this
	 * write stand, so it never reads the old ones; also a refused setting clears them
	 */
	reg_fwr(DPRX_AUX_MODE_DP_AUX_AUTO_EN, FIELD_OFF);
	take_writes((uint8_t)(flags & WR_TRAIN));
	answer(true);
	reg_fwr(DPRX_AUX_MODE_DP_AUX_AUTO_EN, FIELD_ON);
	return true;
}

/* wait for the source's next write; returns whether one came */
static bool next_write(void)
{
	uint8_t n;

	for (n = NEXT_TRIES; n != 0u; n--) {
		if (reg_rd(DPRX_DPCD_WR_FLAG_REG) != 0u)
			return true;
		hal_delay_us(NEXT_US);
	}
	return false;
}

void dprx_defer(void) BANKED
{
	if (!dp_sink_trained())
		reg_fwr(DPRX_AUX_MODE_DP_AUX_AUTO_EN, FIELD_OFF);
}

/*
 * The replies on again after dprx_defer(). The source asks again 0.4 to 0.6 ms after a DEFER and
 * may have a long job of every pass in its way, so it gets the time of one write (NEXT_TRIES) here.
 * A write from before the long job is waiting: writes_taken() answers it and turns them on.
 */
static void defer_end(void)
{
	if (reg_frd(DPRX_AUX_MODE_DP_AUX_AUTO_EN) != FIELD_OFF ||
	    reg_rd(DPRX_DPCD_WR_FLAG_REG) != 0u)
		return;
	reg_fwr(DPRX_AUX_MODE_DP_AUX_AUTO_EN, FIELD_ON);
	(void)next_write();
}

/* a static helper: a BANKED function must not end with a BANKED call (docs/banking.md) */
static void stream_pass(void)
{
	dprx_stream_poll();
}

void dprx_poll(void) BANKED
{
	uint8_t n;
	bool took = false;

	power_look();
	defer_end();
	for (n = NEXT_WRITES; n != 0u && writes_taken(); n--) {
		took = true;
		if (dp_sink_lanes() == 0u || dp_sink_phase() == DP_SINK_END || dprx.held != 0u ||
		    !next_write())
			break;
	}
	if (!took && dp_sink_phase() != DP_SINK_IDLE)
		answer(false);
	stream_pass();
}

void dprx_link_end(void) BANKED
{
	dprx.tuned = 0u;
}

void dprx_path_hdmi(void) BANKED
{
	/* its lanes count as lost, whatever their sticky alignment flag says */
	dprx.tuned = 0u;
	dprx.taken = 0u;
	reg_fwr(SYS_RXPATH_SEL_HDMI, PATH_HDMI);
}

void dprx_path_hold(uint8_t held) BANKED
{
	dprx.held = held;
	if (held != 0u) {
		reg_fwr(SYS_RXPATH_SEL_HDMI, PATH_HDMI);
	} else if (dprx.taken != 0u) {
		reg_fwr(SYS_RXPATH_SEL_HDMI, PATH_DP);
		dprx.was_dp = 1u;
	}
}

uint8_t dprx_path_look(void) BANKED
{
	if (dprx.taken != 0u && dprx.held == 0u) {
		dprx.was_dp = 1u;
		return DPRX_PATH_DP;
	}
	if (dprx.was_dp == 0u)
		return DPRX_PATH_HDMI;
	dprx.was_dp = 0u;
	return DPRX_PATH_BACK;
}

uint8_t dprx_path_idle(void) BANKED
{
	uint8_t wrote = dprx.wrote;

	dprx.wrote = 0u;
	if (wrote != 0u)
		return DPRX_WROTE;
	if (dprx.taken == 0u || dprx.held != 0u || dp_sink_trained())
		return DPRX_QUIET;
	return DPRX_IDLE;
}

bool dprx_trained(void) BANKED
{
	return dp_sink_trained();
}
