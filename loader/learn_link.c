// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The learner: link training and plain colours (spec/learn/README.md "Link and colours") with
 * the data its host made of what the panel answered and of how the factory firmware drove it. The
 * transmitter is that of the full images (ip/edp/), the training their decisions (lib/dp_link.c);
 * the display side follows seq/display_freerun.tsv. The backlight is a pin like the others:
 * nothing here moves it.
 */
#include "chip_fields.h"
#include "chip_seq.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "ip/edp/edp.h"
#include "ip/edp/edp_int.h"
#include "ip/scaler/dport_idx.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/dp_link.h"
#include "lib/dpcd.h"
#include "loader/first_aux.h"
#include "loader/first_link.h"
#include "loader/learn.h"
#include "lib/panel.h"

/* requests: a read, then native writes */
#define RQ_ERRORS  0x10u /* DPCD 210-21F; a read clears the counts */
#define RQ_POWER   0x18u /* DPCD 600 */
#define RQ_RATE    0x19u /* DPCD 100 */
#define RQ_LANES   0x1Au /* DPCD 101 */
#define RQ_EDP     0x1Bu /* DPCD 10A */
#define RQ_SPREAD  0x1Cu /* DPCD 107 */
#define RQ_PATTERN 0x1Du /* DPCD 102-106: pattern, levels */
#define RQ_LEVELS  0x1Eu /* DPCD 103-106 */
#define RQ_END     0x1Fu /* DPCD 102: no pattern */

/* the times and counts of svc/svc_panel_int.h */
#define LINK_CMU_MS    2u   /* spec/edp/edp_phy.md: the link clock settles */
#define LINK_PHY_MS    10u  /* spec/edp/edp_phy.md */
#define LINK_D0_MS     10u  /* spec/edp/link_training.md */
#define LINK_READ_MS   1u   /* spec/edp/link_training.md: >= 400 us */
#define LINK_GAP_MS    5u   /* after every training */
#define LINK_TRIES     5u   /* spec/edp/link_training.md attempts */
#define LINK_TU_MS     45u  /* seq/video_on.tsv step 44 */
#define LINK_ANSWER_MS 700u /* as loader/learn_panel.c */
#define DPLL_SETTLE_US 150u /* seq/display_freerun.tsv step 42 */

#define FRAME_MS     60u /* no display V sync for this long = none at all */
#define FRAME_LOCK_N 3u  /* frames before a new setting counts */
#define FRAME_N      10u /* the frames that are timed */
#define CRC_MS       2u  /* the result is there after the V sync */
#define CRC_LEN      (SCALER_DCRC_5_REG - SCALER_DCRC_0_REG + 1u)

/* places in first_look_buf after a read from DPCD 200 or 210 */
#define SINK_LEN  8u
#define AT_STATUS (DPCD_LANE0_1_STATUS - DPCD_SINK_COUNT)

/* what the data may be; the times keep a panel from being switched faster than any does */
#define DATA_T_MAX    1000u /* ms, every time */
#define DATA_OFF_MIN  500u  /* ms, supply off to on */
#define DATA_IDLE_MIN 20u   /* ms, idle pattern before the supply goes */

static uint8_t XDATA __at(LD_BASE) ld[LD_LEN];
static uint8_t XDATA lk_out[DPCD_LANES_MAX + 1u]; /* the data of the next write */
static uint8_t XDATA lk_next;                     /* DP_LT_*: what lib/dp_link.c said last */

STATIC_ASSERT(sizeof(struct panel_profile) == LD_PORT, "LD_PORT: size of struct panel_profile");

/* ---- requests to the panel */
/* the only DPCD bytes this image can write are 100-107, 10A and 600 */
void first_link_request(uint8_t rq)
{
	uint8_t n = 1u;
	uint8_t i;

	if (rq < FIRST_LINK_RQ_WRITE) {
		reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_NATIVE_RD);
		reg_wr(EDPTX_AUX_ADDR_M_REG, DPCD_ADDR_MID(DPCD_ERRORS));
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_ERRORS));
		reg_wr(EDPTX_AUX_LEN_REG, FL_AUX_LEN(FIRST_LOOK_LEN));
		return;
	}
	reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_NATIVE_WR);
	if (rq == RQ_POWER)
		reg_wr(EDPTX_AUX_ADDR_M_REG, DPCD_ADDR_MID(DPCD_SET_POWER));
	else
		/* of all the others */
		reg_wr(EDPTX_AUX_ADDR_M_REG, DPCD_ADDR_MID(DPCD_LINK_BW_SET));
	if (rq == RQ_POWER || rq == RQ_RATE) {
		/* of DPCD_SET_POWER too */
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_LINK_BW_SET));
	} else if (rq == RQ_LANES) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_LANE_COUNT_SET));
	} else if (rq == RQ_EDP) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_EDP_CONFIGURATION_SET));
	} else if (rq == RQ_SPREAD) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_DOWNSPREAD_CTRL));
	} else if (rq == RQ_LEVELS) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_TRAINING_LANE0_SET));
		n = DPCD_LANES_MAX;
	} else {
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_TRAINING_PATTERN_SET));
		if (rq == RQ_PATTERN)
			n = DPCD_LANES_MAX + 1u;
	}
	reg_wr(EDPTX_AUX_LEN_REG, FL_AUX_LEN(n));
	for (i = 0u; i < n; i++)
		reg_wr(EDPTX_AUX_WDATA_REG, lk_out[i]);
}

static uint8_t put(uint8_t rq, uint8_t v)
{
	lk_out[0] = v;
	return first_look_aux(rq);
}

/* the levels of lib/dp_link.c, after the pattern if there is one */
static uint8_t put_levels(uint8_t pattern)
{
	const uint8_t XDATA *set = dp_lt_lane_set();
	uint8_t at = 0u;
	uint8_t i;

	if (pattern != 0u) {
		lk_out[0] = pattern;
		at = 1u;
	}
	for (i = 0u; i < DPCD_LANES_MAX; i++) {
		learn_res[(uint8_t)(LR_LEVELS + i)] = set[i];
		lk_out[(uint8_t)(at + i)] = set[i];
	}
	return first_look_aux(pattern != 0u ? RQ_PATTERN : RQ_LEVELS);
}

/* ---- the panel's data */
uint8_t learn_data(uint8_t at, uint8_t n)
{
	uint8_t i;

	if (learn_blk[LB_LINK] == LK_ON)
		return LE_STATE;
	if (n == 0u || at >= LD_LEN || n > (uint8_t)(LD_LEN - at))
		return LE_ARG;
	learn_blk[LB_LINK] = LK_NONE;
	for (i = 0u; i < n; i++)
		ld[(uint8_t)(at + i)] = learn_rq[(uint8_t)(i + LN_RQ_DATA)];
	return LE_OK;
}

/* the profile of this data; the drivers read it as they read the one of a full image */
static void profile_take(void)
{
	uint8_t XDATA *to = (uint8_t XDATA *)&panel;
	uint8_t i;

	for (i = 0u; i < LD_PORT; i++)
		to[i] = ld[i];
}

static bool profile_good(void)
{
	return panel.lanes == DPCD_LANES_MAX &&
	       (panel.link_rate == DPCD_LINK_BW_1_62 || panel.link_rate == DPCD_LINK_BW_2_7) &&
	       panel.t_vcc_settle <= DATA_T_MAX && panel.t_lt_after_hpd <= DATA_T_MAX &&
	       panel.t_video_after_bl_off <= DATA_T_MAX && panel.t_vcc_after_idle <= DATA_T_MAX &&
	       panel.t_vcc_after_idle >= DATA_IDLE_MIN && panel.t_vcc_off_min >= DATA_OFF_MIN &&
	       panel.t_vcc_off_min <= LN_REST_MS;
}

uint8_t learn_setup(uint8_t n, uint16_t sum)
{
	uint8_t i;
	uint8_t a = n;
	uint8_t b = n;

	if (learn_blk[LB_LINK] == LK_ON)
		return LE_STATE;
	if (n != LD_USED)
		return LE_ARG;
	for (i = 0u; i < n; i++) {
		a = (uint8_t)(a + ld[i]);
		b = (uint8_t)(b + a);
	}
	learn_blk[LB_LINK] = LK_NONE;
	if (U16(b, a) != sum)
		return LE_SUM;
	profile_take();
	if (!profile_good())
		return LE_DATA;
	learn_blk[LB_LINK] = LK_READY;
	return LE_OK;
}

/* ---- the display side: free run, a plain colour (seq/display_freerun.tsv) */
static void colour_put(uint8_t r, uint8_t g, uint8_t b)
{
	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK,
		COLOR_OVERLAY_CTRL_BGACC_OFF);
	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK, COLOR_OVERLAY_CTRL_BGACC_ON);
	reg_wr(COLOR_BG_DATA_REG, r);
	reg_wr(COLOR_BG_DATA_REG, g);
	reg_wr(COLOR_BG_DATA_REG, b);
	reg_wr(COLOR_BG_DATA_REG, COLOR_BG_DATA_DATA_LOW_ZERO);
	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK,
		COLOR_OVERLAY_CTRL_BGACC_OFF);
}

static void format_put(uint8_t i, uint8_t end)
{
	do {
		reg_wr(DTG_FMT_IDX_REG, dport_idx[i]);
		reg_wr(DTG_FMT_DATA_REG, panel.dport[i]);
	} while (++i != end);
}

/* steps 2-32 */
static void timing_up(void)
{
	reg_wr_byte(DTG_FMT_DB, DTG_FMT_DB_DB_OFF);
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_OFF);
	format_put(0u, PANEL_DPORT_A_LEN);
	reg_upd(DTG_LAST_LINE_H_REG, DTG_LAST_LINE_H_SEL_MASK, DTG_LAST_LINE_H_SEL_DV_TOTAL);
	reg_wr_byte(DTG_CTRL, DTG_CTRL_FORCE_EN_ON | DTG_CTRL_FORCE_BG_EN_ON | DTG_CTRL_DOUT_EN_ON |
				      DTG_CTRL_DTIME_EN_ON);
	format_put(PANEL_DPORT_A_LEN, PANEL_DPORT_LEN);
}

/* steps 34-47, the clock from off with the codes of the data */
static void clock_up(void)
{
	reg_upd(DTG_DPLL_CLK_REG, DTG_DPLL_CLK_BYPASS2_MASK | DTG_DPLL_CLK_REF_MASK,
		DTG_DPLL_CLK_BYPASS2_OFF | DTG_DPLL_CLK_REF_XTAL);
	reg_upd(DTG_DPLL_BIAS_REG, DTG_DPLL_BIAS_LDO_EN_MASK, DTG_DPLL_BIAS_LDO_EN_OFF);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PD_MASK, DTG_DPLL_PWR_PD_DOWN);
	reg_upd(DTG_DPLL_DIV_REG, DTG_DPLL_DIV_DIV_MASK, panel.dpll_div);
	reg_wr(DTG_DPLL_CP_REG, panel.dpll_cp);
	reg_upd(DTG_DPLL_BIAS_REG,
		DTG_DPLL_BIAS_PI_BYPASS_MASK | DTG_DPLL_BIAS_PI_CURRENT_MASK |
			DTG_DPLL_BIAS_LDO_VOLT_MASK,
		panel.dpll_bias);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PD_MASK, DTG_DPLL_PWR_PD_RUN);
	reg_upd(DTG_DPLL_BIAS_REG, DTG_DPLL_BIAS_LDO_EN_MASK, DTG_DPLL_BIAS_LDO_EN_ON);
	hal_delay_us(DPLL_SETTLE_US);
	reg_wr(DTG_DPLL_NF2_REG, panel.dpll_nf[PANEL_DPLL_NF2_IDX]);
	reg_wr(DTG_DPLL_NF3_REG, panel.dpll_nf[PANEL_DPLL_NF3_IDX]);
	reg_wr(DTG_DPLL_NF4_REG, panel.dpll_nf[PANEL_DPLL_NF4_IDX]);
	reg_upd(DTG_DPLL_NF1_REG, DTG_DPLL_NF1_APPLY_MASK | DTG_DPLL_NF1_NHI_MASK,
		panel.dpll_nf[PANEL_DPLL_NF1_IDX]);
	reg_wr_byte(DTG_DPLL_SSC, DTG_DPLL_SSC_BYTE_OFF);
}

/* wait for @n display V syncs; how many came */
static uint8_t frames(uint8_t n)
{
	uint8_t i;
	uint16_t t;

	for (i = 0u; i < n; i++) {
		reg_wr_byte(SYS_STATUS1, SYS_STATUS1_DVS_CLEAR);
		t = k_now16();
		while ((reg_rd(SYS_STATUS1_REG) & SYS_STATUS1_DVS_MASK) == 0u) {
			if ((uint16_t)(k_now16() - t) > FRAME_MS)
				return i;
			first_look_wait(0u);
		}
	}
	return n;
}

/* ---- the link */
/* one bit of the panel's capabilities */
static bool has(uint8_t at, uint8_t bit)
{
	return (learn_res[(uint8_t)(LR_CAPS + at)] & bit) != 0u;
}

#define HAS_ENHANCED has(DPCD_CAP_LANES_IDX, DPCD_ENHANCED_FRAME_CAP)
#define HAS_FRAMING  has(DPCD_EDP_CONFIG_CAP_OFS, DPCD_EDP_FRAMING_CHANGE_CAP)
#define HAS_ASSR     has(DPCD_EDP_CONFIG_CAP_OFS, DPCD_EDP_ASSR_CAP)

/* rate, lanes, framing, spread, on both sides (seq/link_training.tsv steps 7-29) */
static uint8_t train_setup(void)
{
	uint8_t v = panel.lanes;
	uint8_t r;

	if (HAS_ENHANCED && !HAS_FRAMING)
		v |= DPCD_ENHANCED_FRAME_EN;
	r = put(RQ_RATE, panel.link_rate);
	if (r == FL_OK)
		r = put(RQ_LANES, v);
	if (r == FL_OK && HAS_FRAMING)
		r = put(RQ_EDP, DPCD_EDP_FRAMING_CHANGE_EN);
	if (r != FL_OK)
		return r;
	edptx_set_link(HAS_FRAMING || HAS_ENHANCED);
	/* the lanes as this board has them, over those of the board that call knows */
	reg_upd(EDPTX_PNSWAP_REG, EDPTX_PNSWAP_SWAP_MASK, ld[LD_SWAP]);
	reg_wr(EDPTX_LANESEL32_REG, ld[LD_SEL32]);
	reg_wr(EDPTX_LANESEL10_REG, ld[LD_SEL10]);
	reg_wr(EDPTX_SFIFO_ORDER_REG, ld[LD_ORDER]);
	/* the factory firmware's drive on this very board: the chip's eFuse is in it already */
	edptx_set_drive(panel.drive, panel.preemph);
	(void)seq_play(seq_lt_bist, &edptx_seq_ctx);
	v = 0u;
	if (panel.ssc != 0u && has(DPCD_CAP_SPREAD_IDX, DPCD_MAX_DOWNSPREAD_05))
		v = DPCD_SPREAD_AMP;
	if (panel.msa_timing_par_ignore != 0u &&
	    has(DPCD_DOWN_STREAM_PORT_COUNT, DPCD_MSA_TIMING_PAR_IGNORED))
		v |= DPCD_MSA_TIMING_PAR_IGNORE_EN;
	r = put(RQ_SPREAD, v);
	if (r == FL_OK)
		edptx_send_tps1((v & DPCD_SPREAD_AMP) != 0u);
	return r;
}

/* the patterns, until lib/dp_link.c has decided (steps 30-41): FL_*, its word in lk_next */
static uint8_t train_loop(void)
{
	uint8_t r;

	dp_lt_begin();
	r = put_levels(DPCD_TPS1);
	while (r == FL_OK) {
		first_look_wait(LINK_READ_MS);
		r = first_look_aux(RQ_STATUS);
		if (r != FL_OK)
			break;
		lk_next = dp_lt_next(&first_look_buf[AT_STATUS]);
		if (lk_next == DP_LT_SEND_TPS2) {
			edptx_send_tps2();
			r = put_levels(DPCD_TPS2);
		} else if (lk_next == DP_LT_SET_DRIVE) {
			r = put_levels(0u);
		} else {
			break;
		}
	}
	return r;
}

/* one training: 0 or what stopped it, as LB_TRAIN has it */
static uint8_t train(void)
{
	uint8_t r = train_setup();
	uint8_t e;

	lk_next = DP_LT_SET_DRIVE;
	if (r == FL_OK)
		r = train_loop();
	e = put(RQ_END, DPCD_TP_OFF);
	if (r == FL_OK && lk_next == DP_LT_DONE) {
		r = e;
		if (r == FL_OK && HAS_ASSR)
			r = put(RQ_EDP, DPCD_EDP_ASSR_FRAMING);
		edptx_scrambler_on(HAS_ASSR);
	}
	edptx_training_off();
	first_look_wait(LINK_GAP_MS);
	if (r != FL_OK)
		return (uint8_t)(LB_TRAIN_AUX | r);
	if (lk_next != DP_LT_DONE)
		return lk_next;
	return 0u;
}

/* seq/panel_off.tsv; the clock gate stays on for the next request */
static void lanes_down(void)
{
	edptx_send_idle();
	first_look_wait(panel.t_vcc_after_idle);
	edptx_port_off();
	edptx_lanes_off();
}

void learn_link_off(void)
{
	uint8_t i = learn_blk[LB_LINKPIN];

	if (learn_blk[LB_LINK] != LK_ON)
		return;
	/* a backlight that went off just now still has its picture for the time the panel wants */
	learn_since(panel.t_video_after_bl_off);
	lanes_down();
	learn_blk[LB_LINK] = LK_READY; /* before the pin: learn_off() asks */
	if (i != LN_NO_PIN)
		(void)learn_off(i);
}

/* the supply is on: until the panel answers, then the training */
static uint8_t panel_up(void)
{
	uint16_t from = k_now16();
	uint8_t r;
	uint8_t i;

	first_look_wait(panel.t_vcc_settle);
	edptx_phy_on();
	first_look_wait(LINK_PHY_MS);
	learn_blk[LB_CMU] = edptx_cmu_status();
	learn_blk[LB_PHY] = edptx_phy_check();
	while (first_look_aux(RQ_CAPS) != FL_OK) {
		if ((uint16_t)(k_now16() - from) >= LINK_ANSWER_MS)
			return LE_SILENT;
		first_look_wait(LINK_GAP_MS);
	}
	for (i = 0u; i < FIRST_LOOK_LEN; i++)
		learn_res[(uint8_t)(LR_CAPS + i)] = first_look_buf[i];
	first_look_wait(panel.t_lt_after_hpd);
	for (i = 1u; i <= LINK_TRIES; i++) {
		learn_blk[LB_TRIES] = i;
		r = put(RQ_POWER, DPCD_POWER_D0);
		first_look_wait(LINK_D0_MS);
		if (r == FL_OK)
			r = train();
		else
			r |= LB_TRAIN_AUX;
		learn_blk[LB_TRAIN] = r;
		if (r == 0u)
			return LE_OK;
	}
	return LE_TRAIN;
}

/* what the panel says to the colour shown now, over whole frames */
static uint8_t look(void)
{
	uint8_t i;
	uint8_t r;
	uint16_t t;

	if (frames(FRAME_LOCK_N) != FRAME_LOCK_N)
		return LE_FRAME;
	(void)first_look_aux(RQ_ERRORS); /* the counts of before: cleared */
	edptx_fifo_clear();
	reg_wr_byte(SCALER_DCRC_CTRL,
		    SCALER_DCRC_CTRL_POINT_AFTER_DDITHER | SCALER_DCRC_CTRL_START_STOP);
	reg_wr_byte(SCALER_DCRC_CTRL,
		    SCALER_DCRC_CTRL_POINT_AFTER_DDITHER | SCALER_DCRC_CTRL_START_RUN);
	(void)frames(1u);
	t = k_now16();
	if (frames(FRAME_N) != FRAME_N)
		return LE_FRAME;
	learn_blk[LB_FRAMES] = LO8(k_now16() - t);
	first_look_wait(CRC_MS);
	for (i = 0u; i < CRC_LEN; i++)
		learn_res[(uint8_t)(LR_CRC + i)] = reg_rd(SCALER_DCRC_0_REG + i);
	learn_blk[LB_FIFO] = edptx_fifo_flags();
	learn_blk[LB_PATTERN] = edptx_pattern();
	r = first_look_aux(RQ_STATUS);
	if (r != FL_OK)
		return LE_SILENT;
	for (i = 0u; i < SINK_LEN; i++)
		learn_res[(uint8_t)(LR_SINK + i)] = first_look_buf[i];
	r = first_look_aux(RQ_ERRORS);
	if (r != FL_OK)
		return LE_SILENT;
	for (i = 0u; i < SINK_LEN; i++)
		learn_res[(uint8_t)(LR_ERRORS + i)] = first_look_buf[i];
	return LE_OK;
}

uint8_t learn_link(uint8_t i)
{
	uint8_t r;

	if (learn_blk[LB_STATE] != LS_HELD || learn_blk[LB_LINK] != LK_READY)
		return LE_STATE;
	r = learn_side_up();
	if (r != LE_OK)
		return r;
	timing_up();
	edptx_cmu_start();
	first_look_wait(LINK_CMU_MS);
	clock_up();
	colour_put(0u, 0u, 0u);
	learn_blk[LB_TRIES] = 0u;
	learn_blk[LB_TRAIN] = 0u;
	learn_blk[LB_LINKPIN] = i;
	if (i != LN_NO_PIN) {
		r = learn_on(i);
		if (r != LE_OK)
			return r;
	}
	learn_blk[LB_LINK] = LK_ON;
	r = panel_up();
	if (r == LE_OK) {
		edptx_video_setup();
		first_look_wait(LINK_TU_MS);
		edptx_send_video();
		r = look();
	}
	if (r != LE_OK)
		learn_link_off();
	return r;
}

uint8_t learn_colour(uint8_t r, uint8_t g, uint8_t b)
{
	if (learn_blk[LB_LINK] != LK_ON)
		return LE_STATE;
	colour_put(r, g, b);
	return look();
}
