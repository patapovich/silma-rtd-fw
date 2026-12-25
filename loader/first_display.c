// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The display side of the input look (spec/first.md "The display side"): display PLL and display
 * timing for the captured picture by the plan of loader/first_dplan.c, first running free, then
 * started by the V sync of the input. The active parts of an input frame and of a display frame
 * are measured with one clock, and the display clock is corrected until both frames last the same.
 * What the display makes is first a plain colour of its own, whose CRC is known (spec/first.md
 * "The colour look"), then the picture (loader/first_scale.c). No interrupt. Panel and link are the
 * show look's (loader/first_show.c); all it asks of this file is a warning before the clock goes.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "loader/first_core.h"
#include "loader/first_dplan.h"
#include "loader/first_input.h"

/* record number after those of loader/first_rxcap.c */
#define DI_T_DISPLAY 0x51u /* goes on changing in the log */

/* bytes of the record 51, high byte first; counters of one byte stop at 255 */
#define DI_STATE  0u  /* DI_* bits */
#define DI_FLAGS  1u  /* SYS_STATUS1 at this look */
#define DI_M      2u  /* PLL register M */
#define DI_OFFSET 3u  /* 2: divider in bits 15:12, offset */
#define DI_DH     5u  /* 2: display clocks of a line */
#define DI_DV     7u  /* 2: lines of a frame */
#define DI_LINES  9u  /* V sync delay, whole input lines */
#define DI_REST   10u /* 2: input clocks beyond them */
#define DI_SHIFT  12u /* display lines the windows lie lower */
#define DI_IN     13u /* 3: measured length of the input's active part */
#define DI_OUT    16u /* 3: of the display's */
#define DI_WANT   19u /* 3: what it has to be */
#define DI_CRC    22u /* 3: upper half of the display CRC */
#define DI_COLOUR 25u /* the colour of that CRC, place in di_colour, or DI_PICTURE */
#define DI_GOOD   26u /* 2: rounds in frame sync with length and colour right, wraps */
#define DI_LENGTH 28u /* rounds with a wrong length */
#define DI_WRONG  29u /* rounds with a wrong CRC */
#define DI_TRIMS  30u /* corrections of the display clock */
#define DI_STARTS 31u /* times the display was set up */
#define DI_LOW    32u /* 2: clocks of the last line in frame sync, the fewest and the most */
#define DI_HIGH   34u
#define DI_LATE   36u /* rounds without a display V sync or without a length */
#define DI_N      37u

#define DI_FREE    0x01u /* the display timing runs */
#define DI_SYNC    0x02u /* started by the input's V sync */
#define DI_RIGHT   0x04u /* the last round was right */
#define DI_EVER    0x08u /* one was */
#define DI_REFUSED 0x10u /* the panel cannot show this picture */

/* phases, one look of 64 ms or more each */
#define DI_PH_IDLE    0u
#define DI_PH_PLL     1u /* M is written; N, loop and power at the next look */
#define DI_PH_SETTLE  2u /* the PLL runs */
#define DI_PH_START   3u /* a round begins */
#define DI_PH_WAIT    4u /* the lengths are being measured */
#define DI_PH_REFUSED 5u

#define DI_SETTLE_LOOKS 2u /* 75 ms, in looks */
#define DI_WAIT_LOOKS   2u /* spec/seq/meas_region.tsv step 7: two frames, of 24 Hz as well */
#define DI_LOCK_MS      8u
#define DI_WDSET_MS     2u
#define DI_CAL_V        0xA0u /* VCO default mode 2, calibration bypassed */
#define DI_WDOG_LINES   65u   /* spec/seq/disp_timing.tsv: watchdog V total above the frame */
#define DI_H_REG_LESS   4u    /* spec/seq/display_freerun.tsv steps 4-32 */
#define DI_NEAR_SHIFT   15u   /* DPLAN_OFFSET_ONE, a length is right within one step */
#define DI_FINE_STEP    16u   /* spec/seq/disp_sync_delay.tsv: input clocks of the coarse part */
#define DI_BYTE         8u    /* bits */

/* index of the display format port (spec/seq/display_freerun.tsv) */
#define DI_X_HTOTAL   0x00u /* its low byte loads the timing */
#define DI_X_HSYNC    0x02u
#define DI_X_BG_H     0x03u
#define DI_X_ACT_H    0x05u
#define DI_X_ACT_HEND 0x07u
#define DI_X_BG_HEND  0x09u
#define DI_X_WDOG     0x0Bu
#define DI_X_VSYNC    0x0Du
#define DI_X_BG_V     0x0Eu
#define DI_X_ACT_V    0x10u
#define DI_X_ACT_VEND 0x12u
#define DI_X_BG_VEND  0x14u
#define DI_X_FRC      0x25u
#define DI_X_FREE     0x30u
#define DI_X_LAST     0x32u

/* the primaries in turn, so that the CRC shows new frames, and their CRC */
#define DI_COLOURS 3u
#define DI_PICTURE DI_COLOURS /* the picture is shown, no colour: its CRC is not known here */
#define DI_BEFORE  8u         /* rounds right in a row, every colour twice, then the picture */
#define DI_CRC_N   3u
static const uint8_t CODE di_colour[DI_COLOURS][DI_CRC_N] = {
	{ 0x0Du, 0x6Bu, 0xB3u },
	{ 0x51u, 0x0Du, 0x6Bu },
	{ 0x99u, 0xC8u, 0xC5u },
};

static uint8_t XDATA di_rec[DI_N];
static uint8_t XDATA di_phase;
static uint8_t XDATA di_looks; /* looks of this phase */
static uint8_t XDATA di_shown; /* the colour of this round, place in di_colour */
static uint8_t XDATA di_row;   /* colours right in a row, up to DI_BEFORE */
static uint16_t XDATA di_at;   /* place of the record's bytes in the log */

static void di_count(uint8_t at)
{
	if (di_rec[at] != U8_MAX)
		di_rec[at]++;
}

static void di_put(uint8_t at, uint16_t v)
{
	di_rec[at] = HI8(v);
	di_rec[at + 1u] = LO8(v);
}

static void di_put3(uint8_t at, uint32_t v)
{
	di_rec[at] = HI8_24(v);
	di_put(at + 1u, (uint16_t)v);
}

static uint16_t di_get(uint8_t at)
{
	return U16(di_rec[at], di_rec[at + 1u]);
}

static void di_phase_to(uint8_t phase)
{
	di_phase = phase;
	di_looks = 0u;
}

/* the display side as it comes up */
static void di_off(void)
{
	reg_wr(DTG_CTRL_REG, DTG_CTRL_FORCE_BG_EN_ON);
	reg_wr(SCALER_DCRC_CTRL_REG,
	       SCALER_DCRC_CTRL_POINT_AFTER_DDITHER | SCALER_DCRC_CTRL_START_STOP);
	reg_wr(MEAS_REGION_IN_CTRL_REG, MEAS_REGION_IN_CTRL_START_STOP);
	reg_wr(MEAS_REGION_DISP_CTRL_REG, MEAS_REGION_DISP_CTRL_START_STOP);
	reg_upd(DTG_DPLL_DDS_REG, DTG_DPLL_DDS_DDS_MASK, DTG_DPLL_DDS_DDS_OFF);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_DOWN);
	first_scale_off();
	di_rec[DI_STATE] &= DI_EVER;
	di_phase_to(DI_PH_IDLE);
}

/* the picture of the measure and of the search into di_in; false without one */
static bool di_picture(uint16_t clock)
{
	const uint8_t XDATA *size = first_rxmac_size();
	const uint8_t XDATA *start = first_rxcap_start_at();

	if (size == 0 || start == 0)
		return false;
	first_dplan_in.clock = clock;
	first_dplan_in.width = U16(size[0], size[1]);
	first_dplan_in.height = U16(size[2], size[3]);
	size -= FIRST_SIZE_N; /* the totals lie before it */
	first_dplan_in.h_total = U16(size[0], size[1]);
	first_dplan_in.v_total = U16(size[2], size[3]);
	first_dplan_in.h_start = U16(start[0], start[1]);
	first_dplan_in.v_start = U16(start[2], start[3]);
	return true;
}

/* the PLL from off, up to the 30 ms after M (spec/first.md "The colour look") */
static void di_pll_begin(void)
{
	reg_upd(DTG_DPLL_REF_REG, DTG_DPLL_REF_REF_SEL_MASK, DTG_DPLL_REF_REF_SEL_XTAL);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_DOWN);
	reg_upd(DTG_DPLL_CAL_REG, DTG_DPLL_CAL_CAL_MASK, DI_CAL_V);
	reg_wr(DTG_DPLL_M_REG, first_dplan.m);
	reg_wr(DTG_DPLL_MN_HI_REG, DTG_DPLL_MN_HI_MN_HI_APPLY_BY_N);
}

static void di_offset(void)
{
	reg_wr(DTG_DPLL_OFFSET_H_REG,
	       DTG_DPLL_OFFSET_H_UP_DOWN_DOWN |
		       REG_VPUT(DTG_DPLL_OFFSET_H_OFFSET, HI8(first_dplan.offset)));
	reg_wr(DTG_DPLL_OFFSET_L_REG, LO8(first_dplan.offset));
	reg_upd(DTG_DPLL_APPLY_REG, DTG_DPLL_APPLY_SPREAD_MASK | DTG_DPLL_APPLY_READY_MASK,
		DTG_DPLL_APPLY_SPREAD_OFF | DTG_DPLL_APPLY_READY_OFF);
	reg_upd(DTG_DPLL_APPLY_REG, DTG_DPLL_APPLY_READY_MASK, DTG_DPLL_APPLY_READY_ON);
}

static void di_pll_run(void)
{
	reg_wr(DTG_DPLL_N_REG, DTG_DPLL_N_O_DIV1 | DTG_DPLL_N_N_N2);
	reg_upd(DTG_DPLL_DIV_REG, DTG_DPLL_DIV_DIV_MASK, first_dplan.div);
	reg_wr(DTG_DPLL_LOOP_REG, first_dplan.loop);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_UP);
	first_input_wait(DI_LOCK_MS);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_WDSET_MASK, DTG_DPLL_PWR_WDSET_SET);
	first_input_wait(DI_WDSET_MS);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_WDSET_MASK, DTG_DPLL_PWR_WDSET_IDLE);
	di_offset();
	reg_upd(DTG_DPLL_DDS_REG, DTG_DPLL_DDS_DDS_MASK, DTG_DPLL_DDS_DDS_ON);
}

static void di_byte(uint8_t index, uint8_t v)
{
	reg_wr(DTG_FMT_IDX_REG, index);
	reg_wr(DTG_FMT_DATA_REG, v);
}

static void di_word(uint8_t index, uint16_t v)
{
	di_byte(index, HI8(v));
	di_byte(index + 1u, LO8(v));
}

/* the timing of the plan, running free with the background colour (spec/seq/disp_timing.tsv) */
static void di_timing(void)
{
	uint16_t top = DPLAN_V_START + first_dplan.shift;
	uint16_t end = top + DPLAN_HEIGHT;

	reg_upd(DTG_FMT_DB_REG, DTG_FMT_DB_DB_MASK, DTG_FMT_DB_DB_OFF);
	reg_wr(COLOR_DDITHER_REG, COLOR_DDITHER_BYTE_OFF);
	di_byte(DI_X_HSYNC, DPLAN_H_SYNC);
	di_word(DI_X_BG_H, DPLAN_H_START);
	di_word(DI_X_BG_HEND, DPLAN_H_START + DPLAN_WIDTH);
	di_word(DI_X_ACT_H, DPLAN_H_START);
	di_word(DI_X_ACT_HEND, DPLAN_H_START + DPLAN_WIDTH);
	di_byte(DI_X_VSYNC, DPLAN_V_SYNC);
	di_word(DI_X_BG_V, top);
	di_word(DI_X_BG_VEND, end);
	di_word(DI_X_ACT_V, top);
	di_word(DI_X_ACT_VEND, end);
	di_byte(DI_X_FRC, 0u);
	di_word(DI_X_LAST, first_dplan.dh - DI_H_REG_LESS);
	di_word(DI_X_WDOG, first_dplan.dv + DI_WDOG_LINES);
	di_word(DI_X_FREE, first_dplan.dv + 1u);
	di_word(DI_X_HTOTAL, first_dplan.dh - DI_H_REG_LESS);
	reg_fwr(DTG_LAST_LINE_H_SEL, 0u); /* its clocks, not the lines of a frame */
	reg_wr(DTG_CTRL_REG, DTG_CTRL_FORCE_EN_ON | DTG_CTRL_FORCE_BG_EN_ON | DTG_CTRL_DOUT_EN_ON |
				     DTG_CTRL_DTIME_EN_ON);
	reg_wr(SCALER_DCRC_CTRL_REG,
	       SCALER_DCRC_CTRL_POINT_AFTER_DDITHER | SCALER_DCRC_CTRL_START_STOP);
	reg_wr(SCALER_DCRC_CTRL_REG,
	       SCALER_DCRC_CTRL_POINT_AFTER_DDITHER | SCALER_DCRC_CTRL_START_RUN);
	first_scale_set(); /* for the picture to come */
}

/* the delay of the plan, then a display frame begins with an input frame (disp_fsync.tsv) */
static void di_sync(void)
{
	uint16_t coarse = first_dplan.rest / DI_FINE_STEP;

	if (coarse != 0u)
		coarse--; /* the chip adds one */
	reg_fwr_name(DTG_SYNC_CTRL_LINE_SKIP, DTG_SYNC_CTRL_LINE_SKIP_ON);
	reg_wr(DTG_SYNC_DELAY_LINE_HI_REG,
	       REG_VPUT(DTG_SYNC_DELAY_LINE_HI_LINES_HI, HI8(first_dplan.lines)));
	reg_wr(DTG_SYNC_DELAY_LINE_REG, LO8(first_dplan.lines));
	reg_wr(DTG_SYNC_DELAY_16CLK_HI_REG,
	       REG_VPUT(DTG_SYNC_DELAY_16CLK_HI_CLK16_1_HI, HI8(coarse)));
	reg_wr(DTG_SYNC_DELAY_16CLK_REG, LO8(coarse));
	reg_wr(DTG_SYNC_DELAY_16CLK_2_REG, 0u);
	reg_wr(DTG_SYNC_DELAY_FINE_REG,
	       REG_VPUT(DTG_SYNC_DELAY_FINE_CLK1, LO8(first_dplan.rest) & (DI_FINE_STEP - 1u)));
	reg_wr(DTG_WDOG_CTRL_REG, 0u);
	reg_wr(DTG_CTRL_REG, DTG_CTRL_FORCE_BG_EN_ON | DTG_CTRL_FRAME_SYNC_EN_ON |
				     DTG_CTRL_DOUT_EN_ON | DTG_CTRL_DTIME_EN_ON);
	di_rec[DI_STATE] |= DI_SYNC;
	di_row = 0u;
	di_put(DI_LOW, U16_MAX);
	di_put(DI_HIGH, 0u);
}

/* the background: a primary, place in di_colour, or with DI_COLOURS black */
static void di_background(uint8_t lit)
{
	uint8_t i;

	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK,
		COLOR_OVERLAY_CTRL_BGACC_OFF);
	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK, COLOR_OVERLAY_CTRL_BGACC_ON);
	for (i = 0u; i < DI_COLOURS; i++)
		reg_wr(COLOR_BG_DATA_REG, i == lit ? U8_MAX : 0u);
	reg_wr(COLOR_BG_DATA_REG, COLOR_BG_DATA_DATA_LOW_ZERO);
	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK,
		COLOR_OVERLAY_CTRL_BGACC_OFF);
}

/* the next colour as the background */
static void di_next_colour(void)
{
	di_shown++;
	if (di_shown >= DI_COLOURS)
		di_shown = 0u;
	di_background(di_shown);
}

#if FIRST_SHOW_IMAGE
/*
 * the picture is gone: a panel that gets frames goes on getting them, black and with the timing of
 * before, now running free
 */
static void di_lost(void)
{
	if (!first_show_video()) {
		di_off();
		return;
	}
	di_background(DI_COLOURS);
	reg_wr(DTG_CTRL_REG, DTG_CTRL_FORCE_EN_ON | DTG_CTRL_FORCE_BG_EN_ON | DTG_CTRL_DOUT_EN_ON |
				     DTG_CTRL_DTIME_EN_ON);
	first_scale_off();
	di_rec[DI_STATE] &= DI_EVER | DI_FREE;
	di_phase_to(DI_PH_IDLE);
}

/* the panel off the frames before their clock goes, then the display side as it comes up */
static void di_clear(void)
{
	first_show_idle();
	if ((di_rec[DI_STATE] & DI_FREE) != 0u)
		di_off();
}
#else
#define di_lost()  di_off()
#define di_clear() ((void)0)
#endif

/* a round: a colour or the picture, both lengths from the 0 to 1 edge of their start bits */
static void di_round(void)
{
	if (first_scale_on())
		first_scale_round();
	else
		di_next_colour();
	reg_wr(SYS_STATUS1_REG, SYS_STATUS1_DVS_CLEAR);
	reg_wr(MEAS_REGION_IN_CTRL_REG, MEAS_REGION_IN_CTRL_START_STOP);
	reg_wr(MEAS_REGION_IN_CTRL_REG, MEAS_REGION_IN_CTRL_START_START);
	reg_wr(MEAS_REGION_DISP_CTRL_REG, MEAS_REGION_DISP_CTRL_START_STOP);
	reg_wr(MEAS_REGION_DISP_CTRL_REG, MEAS_REGION_DISP_CTRL_START_START);
}

/* the length and the CRC of a round; true when the lengths are there */
static bool di_result(void)
{
	uint32_t in;
	uint32_t out;

	reg_wr(MEAS_REGION_IN_CTRL_REG,
	       MEAS_REGION_IN_CTRL_POP_UP_MASK | MEAS_REGION_IN_CTRL_START_START);
	reg_wr(MEAS_REGION_DISP_CTRL_REG,
	       MEAS_REGION_DISP_CTRL_POP_UP_MASK | MEAS_REGION_DISP_CTRL_START_START);
	di_rec[DI_COLOUR] = first_scale_on() ? DI_PICTURE : di_shown;
	di_rec[DI_CRC] = reg_rd(SCALER_DCRC_0_REG);
	di_rec[DI_CRC + 1u] = reg_rd(SCALER_DCRC_1_REG);
	di_rec[DI_CRC + 2u] = reg_rd(SCALER_DCRC_2_REG);
	if (reg_ftest(MEAS_REGION_IN_STATUS_OVERFLOW) != 0u ||
	    reg_ftest(MEAS_REGION_DISP_STATUS_OVERFLOW) != 0u)
		return false;
	in = (uint32_t)reg_rd(MEAS_REGION_IN_COUNT_H_REG) << (2u * DI_BYTE) |
	     U16(reg_rd(MEAS_REGION_IN_COUNT_M_REG), reg_rd(MEAS_REGION_IN_COUNT_L_REG));
	out = (uint32_t)reg_rd(MEAS_REGION_DISP_COUNT_H_REG) << (2u * DI_BYTE) |
	      U16(reg_rd(MEAS_REGION_DISP_COUNT_M_REG), reg_rd(MEAS_REGION_DISP_COUNT_L_REG));
	di_put3(DI_IN, in);
	di_put3(DI_OUT, out);
	return in != 0u && out != 0u;
}

/* the display clock corrected by a measured length; true when it changed */
static bool di_trim(uint32_t out, uint32_t want)
{
	uint16_t was = first_dplan.offset;

	if (!first_dplan_trim(out, want)) {
		di_count(DI_LENGTH);
		return true; /* not the display's clock: no frame sync on it */
	}
	if (first_dplan.offset == was)
		return false;
	di_offset();
	di_count(DI_TRIMS);
	return true;
}

static bool di_crc_right(void)
{
	uint8_t i;

	for (i = 0u; i < DI_CRC_N; i++)
		if (di_rec[DI_CRC + i] != di_colour[di_shown][i])
			return false;
	return true;
}

/* the numbers of a round against what they have to be */
static void di_judge(void)
{
	uint32_t want;
	uint32_t out;
	uint16_t n;

	di_rec[DI_STATE] &= (uint8_t)~DI_RIGHT;
	if (!di_result() || reg_ftest(SYS_STATUS1_DVS) == 0u) {
		di_count(DI_LATE);
		return;
	}
	out = (uint32_t)di_rec[DI_IN] << (2u * DI_BYTE) | di_get(DI_IN + 1u);
	want = first_dplan_want(out);
	di_put3(DI_WANT, want);
	out = (uint32_t)di_rec[DI_OUT] << (2u * DI_BYTE) | di_get(DI_OUT + 1u);
	if ((di_rec[DI_STATE] & DI_SYNC) == 0u) {
		/* free running until the offset is the nearest one */
		if (!di_trim(out, want))
			di_sync();
		return;
	}
	n = U16(reg_frd(DTG_LAST_LINE_H_SEL_MEAS_VALUE), reg_rd(DTG_LAST_LINE_L_REG));
	if (n < di_get(DI_LOW))
		di_put(DI_LOW, n);
	if (n > di_get(DI_HIGH))
		di_put(DI_HIGH, n);
	if ((out > want ? out - want : want - out) > want >> DI_NEAR_SHIFT) {
		di_count(DI_LENGTH);
		(void)di_trim(out, want);
		return;
	}
	if (first_scale_on()) {
		first_scale_judge(&di_rec[DI_CRC]);
	} else if (!di_crc_right()) {
		di_count(DI_WRONG);
		di_row = 0u;
		return;
	} else if (++di_row == DI_BEFORE) {
		first_scale_show();
	}
	di_rec[DI_STATE] |= DI_RIGHT | DI_EVER;
	di_put(DI_GOOD, di_get(DI_GOOD) + 1u);
}

/* the plan into the record */
static void di_show(void)
{
	di_rec[DI_M] = first_dplan.m;
	di_put(DI_OFFSET, first_dplan.offset);
	di_rec[DI_OFFSET] |= (uint8_t)(first_dplan.div << 4);
	di_put(DI_DH, first_dplan.dh);
	di_put(DI_DV, first_dplan.dv);
	di_rec[DI_LINES] = LO8(first_dplan.lines);
	di_put(DI_REST, first_dplan.rest);
	di_rec[DI_SHIFT] = LO8(first_dplan.shift);
}

/* a picture has come: its plan, and the display clock for it */
static void di_begin(void)
{
	if (!first_dplan_make()) {
		di_rec[DI_STATE] |= DI_REFUSED;
		di_phase_to(DI_PH_REFUSED);
		return;
	}
	di_clear();
	di_count(DI_STARTS);
	di_pll_begin();
	di_phase_to(DI_PH_PLL);
}

static void di_step(void)
{
	di_looks++;
	switch (di_phase) {
	case DI_PH_IDLE:
		di_begin();
		break;
	case DI_PH_PLL:
		di_pll_run();
		di_phase_to(DI_PH_SETTLE);
		break;
	case DI_PH_SETTLE:
		if (di_looks != DI_SETTLE_LOOKS)
			break;
		di_timing();
		di_rec[DI_STATE] |= DI_FREE;
		di_phase_to(DI_PH_START);
		break;
	case DI_PH_START:
		di_round();
		di_phase_to(DI_PH_WAIT);
		break;
	case DI_PH_WAIT:
		if (di_looks != DI_WAIT_LOOKS)
			break;
		di_judge();
		di_phase_to(DI_PH_START);
		break;
	default:
		break;
	}
	di_show();
}

void first_display_start(void)
{
	uint8_t i;

	for (i = 0u; i < DI_N; i++)
		di_rec[i] = 0u;
	di_shown = 0u;
	di_phase_to(DI_PH_IDLE);
	di_at = first_input_rec(DI_T_DISPLAY, di_rec, DI_N);
	first_scale_start();
}

void first_display_pass(uint16_t clock)
{
	uint8_t i;

	if (di_picture(clock))
		di_step();
	else if (di_phase != DI_PH_IDLE)
		di_lost();
	di_rec[DI_FLAGS] = reg_rd(SYS_STATUS1_REG);
	for (i = 0u; i < DI_N; i++)
		first_core_log[di_at + i] = di_rec[i];
	first_scale_log();
}
