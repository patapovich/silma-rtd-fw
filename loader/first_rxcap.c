// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The capture of the input look (spec/first.md "The capture"): the measured picture goes into the
 * scaler's input. The boundary search tells where its active area lies, the capture window of
 * seq/disp_capture.tsv is laid on it, and the CRC right behind the window is compared with
 * the one the HDMI decoder makes of the same picture: they are the same only when every pixel is
 * captured and none beside them. No memory, no display, no interrupt.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "loader/first_core.h"
#include "loader/first_input.h"

/* record numbers after those of loader/first_rxmac.c */
#define CP_T_CAPTURE 0x4Fu /* the capture and its CRC: goes on changing in the log */
#define CP_T_LIST    0x50u /* the last different pictures, oldest first */

/* bytes of the record 4F, high byte first; counters of one byte stop at 255 */
#define CP_STATE    0u /* CP_* bits */
#define CP_FLAGS    1u /* SYS_STATUS1 at this look: input V sync, input active area */
#define CP_WINDOW   2u /* 8: H start, V start, width, height the search found */
#define CP_V_START  4u
#define CP_WIDTH    6u
#define CP_HEIGHT   8u
#define CP_INPUT    10u /* 6: CRC behind the capture window */
#define CP_DECODER  16u /* 6: CRC of the decoder */
#define CP_SAME     22u /* 2: still pictures with both the same, wraps */
#define CP_OTHER    24u /* still pictures with a difference */
#define CP_MOVED    25u /* the picture changed between two reads of the CRC */
#define CP_SEARCHES 26u /* searches begun */
#define CP_MISFIT   27u /* searches that found another size than the measure */
#define CP_LATE     28u /* no V sync or no CRC of the decoder in time */
#define CP_N        29u
#define CP_CRC_N    6u

/* bits of CP_STATE */
#define CP_RUNNING 0x01u /* the window is set and the capture runs */
#define CP_EQUAL   0x02u /* the last still picture had the same CRC twice */
#define CP_EVER    0x04u /* one of them had */

/* one row of the record 50, all 0 = none; the low half of a CRC is 0 with 8 bits a colour
 */
#define CL_CRC   0u /* 3: bytes 0 to 2 of the CRC */
#define CL_TIMES 3u /* how often in a row, stops at 255 */
#define CL_CLOCK 4u /* 2: count of the TMDS clock */
#define CL_ROW_N 6u
#define CL_ROOM  8u /* rows; one record holds no more (CORE_TEST_SIZE) */
#define CL_N     (CL_ROOM * CL_ROW_N)
#define CL_LAST  (CL_N - CL_ROW_N)
#define CL_CRC_N 3u
#define CL_CLK_N 8u /* counts of 27 kHz that make no other clock, as in the record 4D */

/* phases, one look of 64 ms each or more */
#define CP_PH_IDLE   0u
#define CP_PH_SEARCH 1u
#define CP_PH_SETTLE 2u /* the window is set, the first whole pictures go by */
#define CP_PH_FIRST  3u
#define CP_PH_DECODE 4u /* the decoder makes its CRC */
#define CP_PH_SECOND 5u /* one look later: the input CRC may come a moment after the decoder's */

/*
 * looks with a V sync until a result is of whole pictures; two V syncs are enough by
 * seq/rx_measure.tsv step 48
 */
#define CP_V_LOOKS 3u
#define CP_GIVE_UP 16u /* looks in one phase, 1 s */
#define CP_ASTRAY  4u  /* differences in a row until the area is searched anew */

/* seq/disp_capture.tsv step 3: smallest start, longest H sync delay before it */
#define CP_H_START_MIN 10u
#define CP_H_DELAY_MAX 973u
#define CP_H_START_OFS 2u
/* spec/video/disp_plan.tsv cap_h_auto_ofs; the V start is the one the search gives */
#define CP_H_AUTO_OFS 1u

#define CP_FLAGS_ALL \
	(SYS_STATUS1_IVS_START_MASK | SYS_STATUS1_IENA_START_MASK | SYS_STATUS1_IENA_STOP_MASK)

#define CP_SEARCH_FROM 2u /* seq/rx_measure.tsv step 40: H start of the search */

static uint8_t XDATA cp_rec[CP_N];
static uint8_t XDATA cp_list[CL_N];
static uint8_t XDATA cp_first[CP_CRC_N]; /* the input CRC before the decoder's */
static uint8_t XDATA cp_phase;
static uint8_t XDATA cp_looks;  /* looks of this phase that count */
static uint8_t XDATA cp_waited; /* all looks of this phase */
static uint8_t XDATA cp_row;    /* searches in a row that found another size, wraps */
static uint8_t XDATA cp_astray; /* still pictures with a difference in a row, stops at 255 */
static uint16_t XDATA cp_at;    /* place of the record 4F's bytes in the log */
static uint16_t XDATA cp_ls_at; /* the same of the record 50 */

static void cp_count(uint8_t at)
{
	if (cp_rec[at] != U8_MAX)
		cp_rec[at]++;
}

static void cp_phase_to(uint8_t phase)
{
	cp_phase = phase;
	cp_looks = 0u;
	cp_waited = 0u;
}

static void cp_stop(void)
{
	reg_fwr(SCALER_CAP_INPUT_CTRL_IVRUN_EN, 0u);
	reg_wr_byte(SCALER_ICRC_CTRL, SCALER_ICRC_CTRL_START_STOP);
	reg_wr(HDMIRX_VIDEO_SEEN_REG, REG_FIELDS_OFF);
	cp_rec[CP_STATE] &= CP_EVER;
	cp_phase_to(CP_PH_IDLE);
}

/*
 * the receiver into the capture, no delay, no inversion, and the boundary search over the whole
 * frame (seq/rx_measure.tsv steps 35 to 46). P31.0C stays as it comes up
 */
static void cp_search(void)
{
	reg_wr(SCALER_DBUF_CTRL_REG, REG_FIELDS_OFF); /* every write applies at once */
	reg_fwr_name(SCALER_FMTCONV_IN_SEL_PATH0_INPUT, SCALER_FMTCONV_IN_SEL_PATH0_INPUT_HDMI_D2);
	reg_wr(SCALER_CAP_SYNC_INV_REG, REG_FIELDS_OFF);
	reg_wr(SCALER_CAP_DELAY_CTRL_REG, REG_FIELDS_OFF);
	/* no fields; it can come up set */
	reg_wr(SCALER_CAP_ODD_CTRL_REG, REG_FIELDS_OFF);
	reg_wr(SCALER_CAP_HS_DELAY_REG, REG_FIELDS_OFF);
	reg_wr(SCALER_CAP_VS_DELAY_REG, REG_FIELDS_OFF);
	reg_fwr(MEAS_AUTO_CTRL1_NOW_AF, 0u);
	reg_wr(SCALER_CAP_HV_DELAY_REG, REG_FIELDS_OFF);
	reg_wr(SCALER_CAP_INPUT_CTRL_REG,
	       SCALER_CAP_INPUT_CTRL_IN_SEL_MASK | SCALER_CAP_INPUT_CTRL_IVRUN_EN_MASK);
	reg_wr(MEAS_AUTO_CTRL0_REG, REG_FIELDS_OFF);
	reg_wr(MEAS_AUTO_PHASE_CTRL_REG, MEAS_AUTO_PHASE_CTRL_AUTOSOD_STEP_NUM_MASK);
	reg_wr(MEAS_AUTO_HWIN_H_REG, MEAS_AUTO_HWIN_H_HB_END_MASK);
	reg_wr(MEAS_AUTO_HWIN_START_L_REG, LO8(CP_SEARCH_FROM));
	reg_wr(MEAS_AUTO_HWIN_END_L_REG, MEAS_AUTO_HWIN_END_L_HB_END_MASK);
	reg_wr(MEAS_AUTO_NOISE_G_REG, REG_FIELDS_OFF);
	reg_wr(MEAS_AUTO_NOISE_G_REG, MEAS_AUTO_NOISE_G_HB_END_MASK);
	reg_wr(MEAS_AUTO_VWIN_H_REG, MEAS_AUTO_VWIN_H_VB_END_MASK);
	reg_wr(MEAS_AUTO_VWIN_START_L_REG, REG_FIELDS_OFF);
	reg_wr(MEAS_AUTO_VWIN_END_L_REG, MEAS_AUTO_VWIN_END_L_VB_END_MASK);
	reg_upd(MEAS_AUTO_CTRL1_REG,
		MEAS_AUTO_CTRL1_M_VGEN_EN_MASK | MEAS_AUTO_CTRL1_AUTOPHASE_EN_MASK |
			MEAS_AUTO_CTRL1_DIFF_EN_MASK | MEAS_AUTO_CTRL1_NOW_AF_MASK,
		MEAS_AUTO_CTRL1_M_VGEN_EN_MASK | MEAS_AUTO_CTRL1_AUTOPHASE_EN_MASK |
			MEAS_AUTO_CTRL1_NOW_AF_MASK);
	reg_wr(SYS_STATUS1_REG, SYS_STATUS1_IVS_START_CLEAR | SYS_STATUS1_IENA_START_CLEAR |
					SYS_STATUS1_IENA_STOP_CLEAR);
	cp_count(CP_SEARCHES);
	cp_phase_to(CP_PH_SEARCH);
}

static void cp_put(uint8_t at, uint16_t v)
{
	cp_rec[at] = HI8(v);
	cp_rec[at + 1u] = LO8(v);
}

static uint16_t cp_get(uint8_t at)
{
	return U16(cp_rec[at], cp_rec[at + 1u]);
}

/* the area the search found into the record; true when the measure has the same size */
static bool cp_found(const uint8_t XDATA *size)
{
	uint16_t h = U16(reg_frd(MEAS_AUTO_H_RESULT_H_HX_STA), reg_rd(MEAS_AUTO_H_START_L_REG));
	uint16_t v = U16(reg_frd(MEAS_AUTO_V_RESULT_H_VX_STA), reg_rd(MEAS_AUTO_V_START_L_REG));
	uint8_t i;

	cp_put(CP_WINDOW, h + CP_H_AUTO_OFS);
	cp_put(CP_V_START, v);
	h = U16(reg_frd(MEAS_AUTO_H_RESULT_H_HX_END), reg_rd(MEAS_AUTO_H_END_L_REG)) - h + 1u;
	v = U16(reg_frd(MEAS_AUTO_V_RESULT_H_VX_END), reg_rd(MEAS_AUTO_V_END_L_REG)) - v + 1u;
	cp_put(CP_WIDTH, h);
	cp_put(CP_HEIGHT, v);
	for (i = 0u; i < FIRST_SIZE_N; i++)
		if (cp_rec[CP_WIDTH + i] != size[i])
			return false;
	return true;
}

/* the capture window on that area and the CRC behind it (seq/disp_capture.tsv) */
static void cp_window(void)
{
	uint16_t start = cp_get(CP_WINDOW);
	uint16_t delay = 0u;
	uint16_t size = cp_get(CP_WIDTH);

	if (start > CP_H_DELAY_MAX + CP_H_START_MIN) {
		delay = CP_H_DELAY_MAX;
		start -= CP_H_DELAY_MAX;
	} else if (start > CP_H_START_MIN) {
		delay = start - CP_H_START_MIN;
		start = CP_H_START_MIN;
	}
	start -= CP_H_START_OFS;
	reg_wr(SCALER_CAP_H_HI_REG, REG_VPUT(SCALER_CAP_H_HI_WIDTH_HI, size >> 8) |
					    REG_VPUT(SCALER_CAP_H_HI_START_HI, start >> 8));
	reg_wr(SCALER_CAP_H_WIDTH_TOP_REG, REG_VPUT(SCALER_CAP_H_WIDTH_TOP_WIDTH_TOP, size >> 12));
	reg_wr(SCALER_CAP_H_WIDTH_REG, LO8(size));
	size = cp_get(CP_HEIGHT);
	reg_wr(SCALER_CAP_V_HI_REG,
	       REG_VPUT(SCALER_CAP_V_HI_HEIGHT_HI, size >> 8) |
		       REG_VPUT(SCALER_CAP_V_HI_START_HI, cp_get(CP_V_START) >> 8));
	reg_wr(SCALER_CAP_V_HEIGHT_REG, LO8(size));
	reg_wr(SCALER_CAP_H_START_REG, LO8(start));
	reg_wr(SCALER_CAP_HS_DELAY_REG, LO8(delay));
	reg_wr(SCALER_CAP_V_START_REG, cp_rec[CP_V_START + 1u]);
	reg_wr(SCALER_CAP_HV_DELAY_REG,
	       REG_VPUT(SCALER_CAP_HV_DELAY_IHS_DLY_B9, delay >> 9) |
		       REG_VPUT(SCALER_CAP_HV_DELAY_IHS_DLY_B8, delay >> 8));
	reg_wr_byte(SCALER_ICRC_CTRL,
		    SCALER_ICRC_CTRL_POINT_AFTER_CAPTURE | SCALER_ICRC_CTRL_START_STOP);
	reg_wr_byte(SCALER_ICRC_CTRL,
		    SCALER_ICRC_CTRL_POINT_AFTER_CAPTURE | SCALER_ICRC_CTRL_START_RUN);
	cp_rec[CP_STATE] |= CP_RUNNING;
	cp_phase_to(CP_PH_SETTLE);
}

static void cp_input_crc(uint8_t XDATA *to)
{
	to[0] = reg_rd(SCALER_ICRC_0_REG);
	to[1] = reg_rd(SCALER_ICRC_1_REG);
	to[2] = reg_rd(SCALER_ICRC_2_REG);
	to[3] = reg_rd(SCALER_ICRC_3_REG);
	to[4] = reg_rd(SCALER_ICRC_4_REG);
	to[5] = reg_rd(SCALER_ICRC_5_REG);
}

/* the CRC of a still picture into the list: one more time, or a new last row */
static void cp_list_add(uint16_t clock)
{
	uint8_t i;

	for (i = 0u; i < CL_CRC_N && cp_list[CL_LAST + i] == cp_rec[CP_INPUT + i]; i++)
		;
	if (i == CL_CRC_N && cp_list[CL_LAST + CL_TIMES] != 0u &&
	    (uint16_t)(U16(cp_list[CL_LAST + CL_CLOCK], cp_list[CL_LAST + CL_CLOCK + 1u]) +
		       CL_CLK_N - clock) <= CL_CLK_N + CL_CLK_N) {
		if (cp_list[CL_LAST + CL_TIMES] != U8_MAX)
			cp_list[CL_LAST + CL_TIMES]++;
	} else {
		for (i = 0u; i < CL_LAST; i++)
			cp_list[i] = cp_list[i + CL_ROW_N];
		for (i = 0u; i < CL_CRC_N; i++)
			cp_list[CL_LAST + i] = cp_rec[CP_INPUT + i];
		cp_list[CL_LAST + CL_TIMES] = 1u;
		cp_list[CL_LAST + CL_CLOCK] = HI8(clock);
		cp_list[CL_LAST + CL_CLOCK + 1u] = LO8(clock);
	}
	for (i = 0u; i < CL_N; i++)
		first_core_log[cp_ls_at + i] = cp_list[i];
}

/*
 * the input CRC read again: the same as before the decoder's, then the picture stood still. A
 * window beside the picture stays so when nothing else tells of the change: after
 * some differences in a row one more search, and no other before the two have been the same
 */
static void cp_compare(uint16_t clock)
{
	uint8_t i;

	cp_input_crc(&cp_rec[CP_INPUT]);
	for (i = 0u; i < CP_CRC_N && cp_rec[CP_INPUT + i] == cp_first[i]; i++)
		;
	if (i != CP_CRC_N) {
		cp_count(CP_MOVED);
		return;
	}
	for (i = 0u; i < CP_CRC_N && cp_rec[CP_DECODER + i] == cp_first[i]; i++)
		;
	if (i != CP_CRC_N) {
		cp_rec[CP_STATE] &= CP_RUNNING | CP_EVER;
		cp_count(CP_OTHER);
		if (cp_astray != U8_MAX)
			cp_astray++;
		if (cp_astray == CP_ASTRAY)
			cp_stop();
		return;
	}
	cp_astray = 0u;
	cp_rec[CP_STATE] |= CP_EQUAL | CP_EVER;
	cp_put(CP_SAME, cp_get(CP_SAME) + 1u);
	cp_list_add(clock);
}

/* one look with a picture of a steady size */
static void cp_look(const uint8_t XDATA *size, uint16_t clock)
{
	uint8_t i;

	cp_rec[CP_FLAGS] = reg_rd(SYS_STATUS1_REG) & CP_FLAGS_ALL;
	reg_wr(SYS_STATUS1_REG, SYS_STATUS1_IVS_START_CLEAR | SYS_STATUS1_IENA_START_CLEAR |
					SYS_STATUS1_IENA_STOP_CLEAR);
	if ((cp_rec[CP_FLAGS] & SYS_STATUS1_IVS_START_MASK) != 0u)
		cp_looks++;
	if (++cp_waited == CP_GIVE_UP) {
		cp_count(CP_LATE);
		cp_stop();
	}
	switch (cp_phase) {
	case CP_PH_SEARCH:
		if (cp_looks != CP_V_LOOKS)
			break;
		if (cp_found(size)) {
			cp_row = 0u;
			cp_window();
		} else {
			cp_count(CP_MISFIT);
			cp_stop();
			cp_row++;
			first_rxmac_misfit(cp_row);
		}
		break;
	case CP_PH_SETTLE:
		if (cp_looks == CP_V_LOOKS)
			cp_phase_to(CP_PH_FIRST);
		break;
	case CP_PH_FIRST:
		cp_input_crc(cp_first);
		/* the start is the edge of its bit; the flags above it are cleared by a 1 only */
		reg_wr(HDMIRX_VIDEO_SEEN_REG, REG_FIELDS_OFF);
		reg_wr(HDMIRX_VIDEO_SEEN_REG, HDMIRX_VIDEO_SEEN_CRC_START_MASK);
		cp_phase_to(CP_PH_DECODE);
		break;
	case CP_PH_DECODE:
		if (reg_ftest(HDMIRX_CRC_DONE_CRC_DONE) == 0u)
			break;
		for (i = 0u; i < CP_CRC_N; i++) /* the next byte at every read */
			cp_rec[CP_DECODER + i] = reg_rd(HDMIRX_CRC_OUT_REG);
		cp_phase_to(CP_PH_SECOND);
		break;
	case CP_PH_SECOND:
		cp_phase_to(CP_PH_FIRST);
		cp_compare(clock); /* may stop the capture */
		break;
	default:
		break;
	}
}

void first_rxcap_start(void)
{
	uint8_t i;

	for (i = 0u; i < CP_N; i++)
		cp_rec[i] = 0u;
	for (i = 0u; i < CL_N; i++)
		cp_list[i] = 0u;
	cp_row = 0u;
	cp_astray = 0u;
	cp_phase_to(CP_PH_IDLE);
	cp_at = first_input_rec(CP_T_CAPTURE, cp_rec, CP_N);
	cp_ls_at = first_input_rec(CP_T_LIST, cp_list, CL_N);
}

const uint8_t XDATA *first_rxcap_start_at(void)
{
	return (cp_rec[CP_STATE] & CP_RUNNING) != 0u ? &cp_rec[CP_WINDOW] : 0;
}

void first_rxcap_pass(uint16_t clock)
{
	const uint8_t XDATA *size = first_rxmac_size();
	uint8_t i;

	if (size == 0) {
		if (cp_phase != CP_PH_IDLE)
			cp_stop();
	} else if (cp_phase == CP_PH_IDLE) {
		cp_search();
	} else {
		cp_look(size, clock);
	}
	for (i = 0u; i < CP_N; i++)
		first_core_log[cp_at + i] = cp_rec[i];
}
