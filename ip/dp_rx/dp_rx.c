// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DP receiver of the USB-C video input (DP build only): AUX set-up and DPCD memory
 * (spec/seq/dprx_aux_init.tsv), link training answer (spec/seq/dprx_train.tsv, decisions in
 * lib/dp_sink), the stream's attributes into the mode record (spec/seq/dprx_mac_msa.tsv, check in
 * lib/dp_msa). Field meanings of the AUX block and of the stream attribute registers rest on the
 * register database and on the factory boot order (until a bench read confirms them); the
 * lane logic's bit order is the spec rows'.
 */
#include "ip/dp_rx/dp_rx.h"
#include "ip/dp_rx/dp_lane.h"
#include "chip_fields.h"
#include "dpcd_caps.h"     /* the board's capability stream */
#include "seq_tables_dp.h" /* the chip's AUX step tables */
#include "hal/delay.h"
#include "hal/reg.h"
#include "lib/dp_msa.h"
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

/*
 * a run head of the capability stream: the count, then the address bits 19:16, 15:8 and 7:0
 * (of tools/gen_dpcd.py, which writes the stream in this order)
 */
#define RUN_HI   1u
#define RUN_MID  2u
#define RUN_LO   3u
#define RUN_HEAD 4u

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
	uint8_t missed; /* passes in a row that saw a trained link without its lane alignment */
} XDATA dprx;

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

/*
 * Load the board's DPCD capability stream (board/pcb800869/dpcd_caps.h): runs of a byte count, the
 * address bits 19:16, 15:8 and 7:0, then the bytes; a count of 0 ends it. The factory firmware
 * loads its own table at 394-399 ms of its boot, byte by byte; the values are Silma's
 * (spec/dp/dpcd_caps.tsv).
 */
static void dpcd_load(void)
{
	const uint8_t CODE *s = board_dpcd_caps;
	uint8_t n;

	for (n = *s; n != 0u; n = *s) {
		dpcd_port_at(s[RUN_HI], s[RUN_MID], s[RUN_LO]);
		s += RUN_HEAD;
		for (; n != 0u; n--) {
			reg_wr(DPRX_DPCD_DATA_REG, *s);
			s++;
		}
	}
}

/* the capability table into the DPCD memory, the training answer started from what it declares */
static void dpcd_setup(void)
{
	uint8_t i;

	dpcd_load();
	dpcd_read(DPCD_RX_CAP_BASE, dprx.caps, (uint8_t)sizeof(dprx.caps));
	dp_sink_begin(dprx.caps[DPCD_MAX_LINK_RATE],
		      (uint8_t)(dprx.caps[DPCD_MAX_LANE_COUNT] & DPCD_MAX_LANE_COUNT_M));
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
	reg_upd(P00_0B_AUXPS_REG, P00_0B_AUXPS_MASK, P00_0B_AUXPS_IOSC);
	/* final AUX digital PHY value, AUX MAC reference clock divider */
	reg_fwr(DPRX_AUX_DIG_3_RSV_AUX_DIG_PHY3, AUX_PHY3_FINAL);
	reg_fwr(DPRX_AUX_CLK_DIV_AUX_MAC_REF_CLK_DIV, AUX_REF_DIV);
	/*
	 * the access port counts up after each data byte (the factory firmware points the
	 * port at every byte; without this bit the address stays, belief OF-DP-15)
	 */
	reg_fwr(DPRX_DPCD_CTRL_DPCD_ACCESS_PORT_AUTO_INC, FIELD_ON);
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
 * reports no clock and asks for level 2. A path held for HDMI: no set-up, no lane done.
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

/* the lanes whose pattern 2 / 3 check passes */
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
 * passes in a row without the lane alignment that end a trained link. One bad read ended a
 * link whose stream went on (emulator; whether the flag drops so on the board is open, OF-DP-16)
 */
#define LOST_PASSES 8u

/* the lanes of a trained link: aligned, or not for fewer than LOST_PASSES passes */
static bool link_stands(void)
{
	if (dprx.tuned == 0u || dprx.held != 0u)
		return false;
	if (dp_lane_aligned()) {
		dprx.missed = 0u;
		return true;
	}
	if (!dp_sink_trained())
		return false;
	dprx.missed++;
	return dprx.missed < LOST_PASSES;
}

/*
 * The lanes now: status bytes of lib/dp_sink, written when they change. Pattern 2 / 3 is checked
 * once per write of the source (wrote), as the factory firmware does: its answer holds until the
 * next write, also when the source has ended the pattern and that write is not taken yet. After
 * the training the lane alignment stands for every lane.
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
	} else if (i == DP_SINK_EQ) {
		if (!wrote)
			return;
		eq = eq_lanes(act);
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
 * The stream attributes as read (spec/seq/dprx_mac_msa.tsv): MISC0 and MISC1, then the block from
 * the horizontal total to N in register order. AT(R) = the place of register R's byte.
 */
#define AT_MISC0  0u
#define AT_MISC1  (DPRX_MSA_MISC1_REG - DPRX_MSA_MISC0_REG)
#define MISC_LEN  (AT_MISC1 + 1u)
#define BLOCK_LEN (DPRX_MSA_NVID_LO_REG - DPRX_MSA_HTOTAL_HI_REG + 1u)
#define RAW_LEN   (MISC_LEN + BLOCK_LEN)
#define AT(R)     (MISC_LEN + (R##_REG - DPRX_MSA_HTOTAL_HI_REG))
/* a word of the block: register HI holds bits 15:8, LO bits 7:0 (see msa_decode()) */
#define WORD(b, HI, LO) U16((b)[AT(HI)], (b)[AT(LO)])
/* M and N are 24-bit values: the top byte sits above a 16-bit word */
#define MN_TOP_SHIFT 16u

static struct dprx_mode XDATA mode;
static uint8_t XDATA msa_raw[RAW_LEN]; /* the bytes of the last read (msa_read()) */

/*
 * The pop-up that copies the received attributes and M / N into their registers, which read 0
 * before it (a trained laptop stream, every byte 0 without it). The byte the
 * factory writes before each read: the three pop-ups, the automatic M / N
 * clear and the error check on (their reset values), the W1C flag left alone.
 */
#define MSA_POPUP                                                                                \
	(DPRX_MSA_CTRL_STRM_ATTR_POPUP_POPUP | DPRX_MSA_CTRL_MN_VIDEO_POPUP_POPUP |              \
	 DPRX_MSA_CTRL_MN_AUDIO_POPUP_POPUP | reg_fval(DPRX_MSA_CTRL_AUTO_CLR_MN_EN, FIELD_ON) | \
	 reg_fval(DPRX_MSA_CTRL_STRM_ATTR_ERRC_EN, FIELD_ON))

/*
 * a pop-up, then MISC and the attribute block into msa_raw; returns 1 when a byte differs from the
 * read before it
 */
static uint8_t msa_read(void)
{
	uint8_t i;
	uint8_t v;
	uint8_t diff = 0u;
	uint16_t a = DPRX_MSA_MISC0_REG;

	reg_wr_byte(DPRX_MSA_CTRL, MSA_POPUP);
	for (i = 0u; i < RAW_LEN; i++) {
		if (i == MISC_LEN)
			a = DPRX_MSA_HTOTAL_HI_REG;
		v = reg_rd(a);
		a++;
		if (msa_raw[i] != v) {
			msa_raw[i] = v;
			diff = 1u;
		}
	}
	return diff;
}

/* a 24-bit value from its three bytes, top byte first */
static uint32_t u24(uint8_t top, uint8_t mid, uint8_t low)
{
	return ((uint32_t)top << MN_TOP_SHIFT) | U16(mid, low);
}

/*
 * The read bytes into the record's attributes. Byte order of the words: lower address = high byte
 * (spec rows PB6.08-PB6.1F, OF-DP-9; the emulator's model makes the same assumption, so
 * only a bench read with a DP source proves it)
 */
static void msa_decode(const uint8_t XDATA *b)
{
	struct dp_msa XDATA *m = &mode.msa;
	uint8_t hs = b[AT(DPRX_MSA_HSYNC_HI)];
	uint8_t vs = b[AT(DPRX_MSA_VSYNC_HI)];

	m->misc0 = b[AT_MISC0];
	m->misc1 = b[AT_MISC1];
	m->h_total = WORD(b, DPRX_MSA_HTOTAL_HI, DPRX_MSA_HTOTAL_LO);
	m->h_start = WORD(b, DPRX_MSA_HSTART_HI, DPRX_MSA_HSTART_LO);
	m->h_active = WORD(b, DPRX_MSA_HWIDTH_HI, DPRX_MSA_HWIDTH_LO);
	m->h_sync = U16(REG_VGET(DPRX_MSA_HSYNC_HI_HSW, hs), b[AT(DPRX_MSA_HSYNC_LO)]);
	/* the even-field total (the same as the odd one for a progressive stream) */
	m->v_total = WORD(b, DPRX_MSA_VTOTAL_EVEN_HI, DPRX_MSA_VTOTAL_EVEN_LO);
	mode.v_total_odd = WORD(b, DPRX_MSA_VTOTAL_ODD_HI, DPRX_MSA_VTOTAL_ODD_LO);
	m->v_start = WORD(b, DPRX_MSA_VSTART_HI, DPRX_MSA_VSTART_LO);
	m->v_active = WORD(b, DPRX_MSA_VHEIGHT_HI, DPRX_MSA_VHEIGHT_LO);
	m->v_sync = U16(REG_VGET(DPRX_MSA_VSYNC_HI_VSW, vs), b[AT(DPRX_MSA_VSYNC_LO)]);
	m->mvid = u24(b[AT(DPRX_MSA_MVID_HI)], b[AT(DPRX_MSA_MVID_MID)], b[AT(DPRX_MSA_MVID_LO)]);
	m->nvid = u24(b[AT(DPRX_MSA_NVID_HI)], b[AT(DPRX_MSA_NVID_MID)], b[AT(DPRX_MSA_NVID_LO)]);
	/* a polarity bit of 1 = the sync pulse is active low */
	m->polarity = 0u;
	if (REG_VTEST(DPRX_MSA_HSYNC_HI_HSP, hs) == 0u)
		m->polarity |= VIDEO_HSYNC_POSITIVE;
	if (REG_VTEST(DPRX_MSA_VSYNC_HI_VSP, vs) == 0u)
		m->polarity |= VIDEO_VSYNC_POSITIVE;
}

/* no trained link (state NONE) or no stream on it (NO_VIDEO): nothing held */
static void mode_drop(uint8_t state)
{
	if (mode.state != state)
		mode.gen++;
	mode.state = state;
	mode.why = DP_MSA_OK;
	mode.err = E_VIDEO;
}

/*
 * The stream side, after the training answer of the pass (spec/seq/dprx_mac_msa.tsv): a stream's
 * attributes are taken from two equal reads and checked by lib/dp_msa. An accepted record is held
 * while the link, its rate and lane count and the stream stay; a refused one is read again on
 * every pass (the block may not hold the source's values yet when the stream starts). Each read
 * starts with its own pop-up (msa_read()), so two reads that differ (the source changed them in
 * between) leave the record without video for this pass. So does a size, M or N of 0: the VB-ID
 * says video before the source's first attributes are in, which is no refusal;
 * @why keeps that check.
 */
static void stream_poll(void)
{
	uint8_t vbid;
	uint8_t why;
	uint8_t i;

	if (!dp_sink_trained()) {
		mode_drop(DPRX_MODE_NONE);
		return;
	}
	vbid = reg_rd(DPRX_VBID_REG);
	if (REG_VTEST(DPRX_VBID_NO_VIDEO, vbid) != 0u) {
		mode_drop(DPRX_MODE_NO_VIDEO);
		return;
	}
	if (mode.state == DPRX_MODE_OK && mode.link_bw == dp_sink_rate() &&
	    mode.lanes == dp_sink_lanes())
		return;
	i = msa_read();
	if (msa_read() != 0u) {
		mode_drop(DPRX_MODE_NO_VIDEO);
		return;
	}
	/*
	 * a refused record counts as new unless state, reason, link and bytes are all as before (in
	 * state BAD the read before is the one of the last pass)
	 */
	if (mode.state != DPRX_MODE_BAD || mode.link_bw != dp_sink_rate() ||
	    mode.lanes != dp_sink_lanes())
		i = 1u;
	msa_decode(msa_raw);
	mode.vbid = vbid;
	mode.link_bw = dp_sink_rate();
	mode.lanes = dp_sink_lanes();
	why = dp_msa_check(&mode.msa, mode.link_bw, mode.lanes, &mode.t);
	if (why == DP_MSA_OK) {
		mode.state = DPRX_MODE_OK;
		mode.err = E_OK;
		mode.gen++;
	} else if (why == DP_MSA_ZERO) {
		mode_drop(DPRX_MODE_NO_VIDEO);
	} else {
		if (i != 0u || mode.why != why)
			mode.gen++;
		mode.state = DPRX_MODE_BAD;
		mode.err = E_MEAS;
	}
	mode.why = why;
}

const struct dprx_mode XDATA *dprx_mode(void) BANKED
{
	return &mode;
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

/* take the raised write flags; returns whether a training write was among them */
static bool writes_taken(void)
{
	uint8_t flags = reg_rd(DPRX_DPCD_WR_FLAG_REG);

	if (flags == 0u)
		return false;
	/*
	 * every raised flag is cleared, also of the writes nothing answers yet (power state, test
	 * and sink-specific ranges), so an enabled flag never holds the AUX block's interrupt;
	 * write 1 clears (the clear method is open, OF-DP-3)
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

void dprx_poll(void) BANKED
{
	uint8_t n;
	bool took = false;

	for (n = NEXT_WRITES; n != 0u && writes_taken(); n--) {
		took = true;
		if (dp_sink_lanes() == 0u || dp_sink_phase() == DP_SINK_END || dprx.held != 0u ||
		    !next_write())
			break;
	}
	if (!took && dp_sink_phase() != DP_SINK_IDLE)
		answer(false);
	stream_poll();
}

void dprx_path_hdmi(void) BANKED
{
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
	if (wrote != 0u || dprx.taken == 0u || dprx.held != 0u)
		return 0u;
	return dp_sink_trained() ? 0u : 1u;
}

bool dprx_trained(void) BANKED
{
	return dp_sink_trained();
}
