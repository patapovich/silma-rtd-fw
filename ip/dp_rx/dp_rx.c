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
#include "kernel/k.h" /* k_now16() */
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
	uint16_t passes;   /* passes with a trained link */
	uint16_t no_video; /* those that read "no video" (VB-ID) */
	uint16_t errors; /* symbol errors of logical lane 0 between the last two attribute reads */
	uint8_t align;   /* DPRX_DESKEW at the last attribute read (bit 1 = the alignment fell) */
	uint8_t at;      /* place of the running link setting's entry in @tries */
	/*
	 * per link setting: rate code << 3 | lane count; answers of pattern 1 (high nibble) and of
	 * pattern 2 / 3; good lanes of the last answer of each: clock (high nibble), equalizer
	 */
	uint8_t tries[DBG_TRIES * DBG_TRY];
} XDATA dp_dbg;

/* DPCD 0x68028-0x68029 (HDCP capability and status) as found before the table's load */
static uint8_t XDATA dp_hdcp[2];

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

/* the lanes at an attribute read */
static void dbg_lanes(void)
{
	dp_dbg.errors = dp_lane_errors();
	dp_dbg.align = reg_rd(DPRX_DESKEW_REG);
}

/* not every used lane is good: good = the lanes that are after the test of the other P / N swap */
#define dbg_swap(good, used)                         \
	do {                                         \
		if ((good) != (used))                \
			(good) = dp_lane_swap_try(); \
	} while (0)

/* a pass with a trained link and its VB-ID */
static void dbg_vbid(uint8_t vbid)
{
	dp_dbg.passes++;
	if (REG_VTEST(DPRX_VBID_NO_VIDEO, vbid) != 0u)
		dp_dbg.no_video++;
}
#else
#define dbg_new_try()                  ((void)0)
#define dbg_answer(count, lanes, keep) ((void)(count), (void)(lanes), (void)(keep))
#define dbg_lanes()                    ((void)0)
#define dbg_vbid(vbid)                 ((void)(vbid))
#define dbg_swap(good, used)           ((void)(good), (void)(used))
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

#if SILMA_DEBUG
#define HDCP_CAPS_HI 0x06u   /* DP1.2 the HDCP capability cell 0x68028: address bits 19:16 */
#define HDCP_CAPS_LO 0x8028u /* DP1.2 and bits 15:0; the status cell follows */
/* what the two HDCP cells hold before the table's load */
static void dbg_hdcp(void)
{
	dpcd_port_at(HDCP_CAPS_HI, HI8(HDCP_CAPS_LO), LO8(HDCP_CAPS_LO));
	dp_hdcp[0] = reg_rd(DPRX_DPCD_DATA_REG);
	dp_hdcp[1] = reg_rd(DPRX_DPCD_DATA_REG);
}
#else
#define dbg_hdcp() ((void)0)
#endif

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

	dbg_hdcp();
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

static void mode_drop(uint8_t state);

/* take the source's writes of the link setting, pattern and drive levels */
static void take_writes(uint8_t flags)
{
	uint8_t was;
	uint8_t phase;

	dpcd_read(DPCD_LINK_BW_SET, dprx.set, SET_LEN);
	if ((flags & DPRX_DPCD_WR_FLAG_WR100_101_INT_MASK) != 0u) {
		dprx.tuned = 0u;
		/* also when the whole training ends within this pass: a new link, a new stream */
		mode_drop(DPRX_MODE_NONE);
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
 * the lanes whose pattern 2 / 3 check passes; DEBUG builds try the bad ones with P and N the other
 * way round (dp_lane_swap_try())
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
	dbg_swap(v, act);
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
/*
 * M or N, a 24-bit value from its three bytes, byte by byte into the record: the image
 * and the host tests keep the low byte first; SDCC's 32-bit shifts take 90 bytes more of the full
 * common area
 */
#define PUT_MN(to, HI, MID, LO)                                 \
	do {                                                    \
		((uint8_t XDATA *)&(to))[0] = msa_raw[AT(LO)];  \
		((uint8_t XDATA *)&(to))[1] = msa_raw[AT(MID)]; \
		((uint8_t XDATA *)&(to))[2] = msa_raw[AT(HI)];  \
		((uint8_t XDATA *)&(to))[3] = 0u;               \
	} while (0)

/*
 * how long the VB-ID says "no video" on every pass before an accepted stream ends. A wrong
 * bit made single passes read it 5 to 9 times a second on a stream that went on, and each one
 * started the picture anew. The factory firmware has no such time: its look at a
 * shown stream ends the picture at one such read
 */
#define NO_VIDEO_MS 50u
/*
 * a description counts when READ_N reads in a row agree, READ_MS apart: more than one
 * frame at 50 Hz and above, as the source sends its attributes once a frame. Of a
 * laptop's M values 45 % were right, 8 % were 0 and the others had one of about 20 wrong middle
 * bytes: three in a row take 0.2 s in the middle and are wrong in 1 of 100
 * cases. To change a shown picture READ_SHOWN reads must agree: that corrects such a wrong M, and
 * five equal wrong ones come once in hours.
 */
#define READ_MS    20u
#define READ_N     3u
#define READ_SHOWN 5u
/*
 * how far apart two M may be and still agree, in steps of their low 16 bits: a source with
 * its own pixel clock changes the last bits from frame to frame; a wrong middle byte is
 * 256 steps or more off
 */
#define M_TOL 63u

static struct dprx_mode XDATA mode;
/* the reads of the running stream */
static struct {
	uint16_t m;       /* the low 16 bits of M in the first read of this run */
	uint16_t t_read;  /* tick of the last read */
	uint16_t t_video; /* tick of the last pass without "no video" */
	uint8_t agree;    /* reads in a row that agree, up to READ_SHOWN + 1; 0 = none yet */
	uint8_t vbid;     /* the VB-ID bits that every one of them saw */
} XDATA rd;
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

/* place i is not in the word whose first byte is register R */
#define OTHER_WORD(i, R) ((uint8_t)((i) - AT(R)) > 1u)

/*
 * a pop-up, then MISC and the attribute block into msa_raw; returns 1 when a byte differs from the
 * read before it, two words left out: the lower two bytes of M (msa_agree() compares them as a
 * number) and the vertical total of the odd field, which holds changing junk on a progressive
 * stream (it started the picture anew about once a second); not looked at
 * on an interlaced one either, where another odd total comes with another even one
 */
static uint8_t msa_read(void)
{
	uint8_t i;
	uint8_t v;
	uint8_t diff = 0u;

	reg_wr_byte(DPRX_MSA_CTRL, MSA_POPUP);
	for (i = 0u; i < RAW_LEN; i++) {
		if (i < MISC_LEN)
			v = reg_rd(DPRX_MSA_MISC0_REG + i);
		else
			v = reg_rd(DPRX_MSA_HTOTAL_HI_REG - MISC_LEN + i);
		if (msa_raw[i] == v)
			continue;
		msa_raw[i] = v;
		if (OTHER_WORD(i, DPRX_MSA_MVID_MID) && OTHER_WORD(i, DPRX_MSA_VTOTAL_ODD_HI))
			diff = 1u;
	}
	return diff;
}

/* 1 = msa_decode() changed the record */
static uint8_t XDATA msa_new;

static void put_byte(uint8_t XDATA *to, uint8_t v)
{
	if (*to != v) {
		*to = v;
		msa_new = 1u;
	}
}

/* the words of the block, from the horizontal total to the vertical sync */
#define N_WORDS ((uint8_t)((uint8_t)(DPRX_MSA_MVID_HI_REG - DPRX_MSA_HTOTAL_HI_REG) >> 1u))
/* the words left at the odd field's vertical total, itself among them (junk, see msa_read()) */
#define ODD_LEFT ((uint8_t)((uint8_t)(DPRX_MSA_MVID_HI_REG - DPRX_MSA_VTOTAL_ODD_HI_REG) >> 1u))

/*
 * The read bytes into the record's attributes, M and N left out; msa_new = 1 when a size (not the
 * odd field's total), a sync, the format or the interlace mark is another than before. The words of
 * the block stand in the order of struct dp_msa. Byte order of the words: lower address = high byte
 * (spec rows PB6.08-PB6.1F, OF-DP-9; the emulator's model makes the same assumption, so
 * only a bench read with a DP source proves it)
 */
static void msa_decode(void)
{
	struct dp_msa XDATA *m = &mode.msa;
	const uint8_t XDATA *b = &msa_raw[MISC_LEN];
	uint16_t XDATA *to = &m->h_total;
	uint8_t hi;
	uint16_t v;
	uint8_t i;

	msa_new = 0u;
	for (i = N_WORDS; i != 0u; i--) {
		/* the top bit of a sync word is its polarity; no size reaches that bit */
		hi = REG_VGET(DPRX_MSA_HSYNC_HI_HSW, *b);
		b++;
		v = U16(hi, *b);
		b++;
		if (*to != v) {
			*to = v;
			if (i != ODD_LEFT)
				msa_new = 1u;
		}
		to++;
	}
	put_byte(&mode.vbid, (uint8_t)(rd.vbid & DPRX_VBID_INTERLACE_MD_MASK));
	put_byte(&m->misc0, msa_raw[AT_MISC0]);
	put_byte(&m->misc1, msa_raw[AT_MISC1]);
	/* a polarity bit of 1 = the sync pulse is active low */
	i = 0u;
	if (REG_VTEST(DPRX_MSA_HSYNC_HI_HSP, msa_raw[AT(DPRX_MSA_HSYNC_HI)]) == 0u)
		i = VIDEO_HSYNC_POSITIVE;
	if (REG_VTEST(DPRX_MSA_VSYNC_HI_VSP, msa_raw[AT(DPRX_MSA_VSYNC_HI)]) == 0u)
		i |= VIDEO_VSYNC_POSITIVE;
	put_byte(&m->polarity, i);
}

/* no trained link (state NONE) or no stream on it (NO_VIDEO): nothing held, the reads start anew */
static void mode_drop(uint8_t state)
{
	rd.agree = 0u;
	if (mode.state != state)
		mode.gen++;
	mode.state = state;
	mode.why = DP_MSA_OK;
	mode.err = E_VIDEO;
}

/* the low 16 bits of an M are not those of the running reads (rd.m) */
static bool m_other(uint16_t m)
{
	/* from -M_TOL to M_TOL, as one compare over the wrap */
	return (uint16_t)(m - rd.m + M_TOL) > M_TOL + M_TOL;
}

/*
 * one read of the attributes, READ_MS after the last: true when enough reads in a row agree (@need
 * of them), once for each such run
 */
static bool msa_agree(uint16_t tick, uint8_t vbid, uint8_t need)
{
	uint8_t diff;
	uint16_t m;

	if (rd.agree != 0u && (uint16_t)(tick - rd.t_read) < READ_MS)
		return false;
	rd.t_read = tick;
	dbg_lanes();
	diff = msa_read();
	m = WORD(msa_raw, DPRX_MSA_MVID_MID, DPRX_MSA_MVID_LO);
	if (rd.agree == 0u || diff != 0u || m_other(m)) {
		rd.agree = 0u;
		rd.m = m;
		rd.vbid = vbid;
	}
	rd.vbid &= vbid;
	if (rd.agree > READ_SHOWN)
		return false;
	rd.agree++;
	return rd.agree == need;
}

/*
 * The stream side, after the training answer of the pass (spec/seq/dprx_mac_msa.tsv): the
 * attributes are read every READ_MS, and a description that READ_N reads agree on is checked by
 * lib/dp_msa. An accepted record is held while the link stays, "no video" stands for less than
 * NO_VIDEO_MS and no READ_SHOWN reads agree on another size, format or M. A size, M or N of 0
 * before that is no description yet and no refusal: the VB-ID says video before the source's first
 * attributes are in; @why keeps that check. Each read starts with its own pop-up
 * (msa_read()).
 */
static void stream_poll(void)
{
	uint16_t tick = k_now16();
	uint8_t vbid;
	uint8_t why;
	bool shown = mode.state == DPRX_MODE_OK;

	if (!dp_sink_trained()) {
		mode_drop(DPRX_MODE_NONE);
		return;
	}
	vbid = reg_rd(DPRX_VBID_REG);
	dbg_vbid(vbid);
	if (REG_VTEST(DPRX_VBID_NO_VIDEO, vbid) != 0u) {
		if (!shown || (uint16_t)(tick - rd.t_video) >= NO_VIDEO_MS)
			mode_drop(DPRX_MODE_NO_VIDEO);
		return;
	}
	rd.t_video = tick;
	if (!msa_agree(tick, vbid, shown ? READ_SHOWN : READ_N))
		return;
	/* no description, or M of 0, says nothing about the held one */
	if (shown && rd.m == 0u)
		return;
	msa_decode();
	if (shown && msa_new == 0u && !m_other((uint16_t)mode.msa.mvid))
		return;
	PUT_MN(mode.msa.mvid, DPRX_MSA_MVID_HI, DPRX_MSA_MVID_MID, DPRX_MSA_MVID_LO);
	PUT_MN(mode.msa.nvid, DPRX_MSA_NVID_HI, DPRX_MSA_NVID_MID, DPRX_MSA_NVID_LO);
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
		/* a refused record counts as new unless state, reason and sizes are the same */
		if (mode.state != DPRX_MODE_BAD || mode.why != why || msa_new != 0u)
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
	if (wrote != 0u || dprx.taken == 0u || dprx.held != 0u)
		return 0u;
	return dp_sink_trained() ? 0u : 1u;
}

bool dprx_trained(void) BANKED
{
	return dp_sink_trained();
}
