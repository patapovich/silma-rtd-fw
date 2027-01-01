// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The picture of the input look (spec/first.md "The picture"): the captured picture through the
 * line buffer and the scale-up onto the display timing of loader/first_display.c, in place of its
 * plain colours. No panel and no link: the display CRC and the flags of the line buffer tell what
 * would be shown. A picture that stands still has to give the same display CRC every time.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "loader/first_core.h"
#include "loader/first_dplan.h"
#include "loader/first_input.h"
#include "scaler_coef.h"

/* record numbers after that of loader/first_display.c */
#define SC_T_PICTURE 0x52u /* the picture and its flags: goes on changing in the log */
#define SC_T_LIST    0x53u /* the last still pictures, oldest first */

/* bytes of the record 52, high byte first; counters of one byte stop at 255 */
#define SC_STATE 0u  /* SC_* bits */
#define SC_FIFO  1u  /* SCALER_FAULT_STATUS of the last round */
#define SC_FIFO2 2u  /* SYS_STATUS1 of the last round, the line buffer's two bits */
#define SC_IN    3u  /* 3: CRC behind the capture window when the round began */
#define SC_OUT   6u  /* 3: display CRC at its end */
#define SC_SAME  9u  /* 2: still rounds with the display CRC of the round before, wraps */
#define SC_OTHER 11u /* still rounds with another one for the same input */
#define SC_MOVED 12u /* rounds in which the input's CRC changed */
#define SC_OVER  13u /* rounds with an overflow of the line buffer */
#define SC_UNDER 14u /* rounds with an underflow of it */
#define SC_SHOWN 15u /* times the background was taken away */
#define SC_N     16u

/* bits of SC_STATE */
#define SC_SET   0x01u /* scaler and line buffer are set for the picture */
#define SC_ON    0x02u /* the picture is on the display side, not the background */
#define SC_RIGHT 0x04u /* the last round was still, as the one before, and without a flag */
#define SC_EVER  0x08u /* one was */
#define SC_BENT  0x10u /* a still picture that is not scaled came out with another CRC; stays */
#define SC_KEEP  (SC_EVER | SC_BENT)

/* one row of the record 53, all 0 = none */
#define SL_IN    0u /* 3: input CRC */
#define SL_OUT   3u /* 3: display CRC */
#define SL_TIMES 6u /* how often in a row, stops at 255 */
#define SL_ROW_N 7u
#define SL_ROOM  6u /* rows; one record holds no more (CORE_TEST_SIZE) */
#define SL_N     (SL_ROOM * SL_ROW_N)
#define SL_LAST  (SL_N - SL_ROW_N)
#define SC_CRC_N 3u /* the other three bytes of a CRC are 0 with 8 bits a colour */

/*
 * a factor of 1 is 2 to the power of SC_ONE_BITS, all its bits set = no scaling; a
 * filter begins at SC_INIT_ONE and the same again for a whole ratio (seq/disp_scale.tsv steps 18 to
 * 25, seq/disp_bypass.tsv)
 */
#define SC_HALF     2u /* rounded to the nearest */
#define SC_ONE_BITS 20u
#define SC_NONE     0x000FFFFFUL
#define SC_INIT_ONE 128u
#define SC_X_LOW    2u /* the index of the low byte of a factor, from its first */

/* index of the line buffer's window port (seq/disp_bypass.tsv steps 31 and 32) */
#define SC_X_WIN_WIDTH  0x01u
#define SC_X_WIN_HEIGHT 0x02u

/* seq/disp_bypass.tsv step 47: shown is the capture */
#define SC_SOURCE_CAPTURE 2u

#define SC_FIFO2_FLAGS (SYS_STATUS1_BUFFER_OVF2_MASK | SYS_STATUS1_BUFFER_UDF2_MASK)

static uint8_t XDATA sc_rec[SC_N];
static uint8_t XDATA sc_list[SL_N];
static uint16_t XDATA sc_at;    /* place of the record 52's bytes in the log */
static uint16_t XDATA sc_ls_at; /* the same of the record 53 */

static void sc_count(uint8_t at)
{
	if (sc_rec[at] != U8_MAX)
		sc_rec[at]++;
}

static void sc_up(uint8_t index, uint8_t v)
{
	reg_wr(SCALER_SU_IDX_REG, index);
	reg_wr(SCALER_SU_DATA_REG, v);
}

/* one axis: how far to go in the picture for one pixel of the panel, and where the filter begins */
static void sc_axis(uint8_t factor, uint8_t init, uint16_t in, uint16_t out)
{
	uint32_t f = SC_NONE;
	uint8_t first = U8_MAX;

	if (in != out) {
		f = (((uint32_t)in << SC_ONE_BITS) + out / SC_HALF) / out;
		first = (uint8_t)(SC_INIT_ONE + (uint32_t)in * SC_INIT_ONE / out);
	}
	sc_up(factor, HI8_24(f));
	sc_up(factor + 1u, HI8((uint16_t)f));
	sc_up(factor + SC_X_LOW, LO8((uint16_t)f));
	sc_up(init, first);
}

static void sc_table(uint8_t select)
{
	uint8_t i;

	reg_wr(SCALER_SU_COEF_CTRL_REG, SCALER_SU_COEF_CTRL_WR_EN_ON | select);
	for (i = 0u; i < SCALER_COEF_TABLE_BYTES; i++)
		reg_wr(SCALER_SU_COEF_DATA_REG, scaler_coef_table[i]);
}

/* the scale-up (seq/disp_scale.tsv steps 17 to 32) */
static void sc_scale(uint16_t w, uint16_t h)
{
	uint8_t fixed = 0u;
	uint8_t i;

	/* no fields either: bits 7:6 come up in any state */
	reg_wr(SCALER_SU_CTRL_REG, REG_FIELDS_OFF);
	/* the entries without a use here come up with any value */
	for (i = 0u; i <= SCALER_SU_IDX_IDX_MASK; i++)
		sc_up(i, 0u);
	sc_axis(SCALER_SU_V_FACTOR_H_INDEX, SCALER_SU_V_COEF_INIT_INDEX, h, DPLAN_HEIGHT);
	sc_axis(SCALER_SU_H_FACTOR_H_INDEX, SCALER_SU_H_COEF_INIT_INDEX, w, DPLAN_WIDTH);
	if (w == DPLAN_WIDTH)
		fixed = SCALER_SU_FIXED_COEF_H_FIXED_MASK;
	if (h == DPLAN_HEIGHT)
		fixed |= SCALER_SU_FIXED_COEF_V_FIXED_MASK;
	reg_upd(SCALER_SU_FIXED_COEF_REG,
		SCALER_SU_FIXED_COEF_H_FIXED_MASK | SCALER_SU_FIXED_COEF_V_FIXED_MASK, fixed);
	sc_table(SCALER_SU_COEF_CTRL_WR_TABLE2_TABLE1);
	sc_table(SCALER_SU_COEF_CTRL_WR_TABLE2_TABLE2);
	reg_wr(SCALER_SU_COEF_CTRL_REG, SCALER_SU_COEF_CTRL_V_TABLE2_TABLE2);
	/* H always, V only when the height scales */
	reg_upd(SCALER_SU_CTRL_REG, SCALER_SU_CTRL_V_EN_MASK | SCALER_SU_CTRL_H_EN_MASK,
		h == DPLAN_HEIGHT ? SCALER_SU_CTRL_H_EN_MASK :
				    SCALER_SU_CTRL_H_EN_MASK | SCALER_SU_CTRL_V_EN_MASK);
}

static void sc_window(uint8_t index, uint8_t v)
{
	reg_wr(MEM_FIFO_WIN_IDX_REG, index);
	reg_wr(MEM_FIFO_WIN_DATA_REG, v);
}

/* the line buffer holds the picture as it is captured (seq/disp_bypass.tsv steps 30 to 52) */
static void sc_buffer(uint16_t w, uint16_t h)
{
	reg_fwr_name(CLK_SYS_SEL_FIFO, CLK_SYS_SEL_FIFO_MASK); /* 3: M2PLL */
	/* its self-test comes up in any state and can hold the picture black */
	reg_wr(MEM_IN_TEST_REG, MEM_IN_TEST_BIST_RESET_ON);
	sc_window(MEM_FIFO_WIN_HI_INDEX, REG_VPUT(MEM_FIFO_WIN_HI_READ_WIDTH_HI, w >> 8) |
						 REG_VPUT(MEM_FIFO_WIN_HI_WRITE_LEN_HI, h >> 8));
	sc_window(SC_X_WIN_WIDTH, LO8(w));
	sc_window(SC_X_WIN_HEIGHT, LO8(h));
	sc_window(MEM_FIFO_WIN_TOP_INDEX, 0u);   /* no picture here has 4096 pixels or lines */
	reg_wr(MEM_IN_TEST_REG, REG_FIELDS_OFF); /* it comes up on: no picture */
	reg_wr(MEM_MAIN_READ_VSTART_HI_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_READ_VSTART_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_PIXELS_HI_REG, REG_VPUT(MEM_MAIN_PIXELS_HI_PIXELS_HI, w >> 8));
	reg_wr(MEM_MAIN_PIXELS_REG, LO8(w));
	reg_wr(MEM_IN_LINES_HI_REG, MEM_IN_LINES_HI_BANK_START_SEL_ON |
					    MEM_IN_LINES_HI_FRAME_MODE_FRAME |
					    REG_VPUT(MEM_IN_LINES_HI_LINES_HI, h >> 8));
	reg_wr(MEM_IN_LINES_REG, LO8(h));
	reg_wr(MEM_MAIN_LINES_HI_REG,
	       MEM_MAIN_LINES_HI_FRAME_MODE_FRAME | REG_VPUT(MEM_MAIN_LINES_HI_LINES_HI, h >> 8));
	reg_wr(MEM_MAIN_LINES_REG, LO8(h));
	reg_wr(MEM_IN_CTRL_REG, MEM_IN_CTRL_CAPTURE_ON | MEM_IN_CTRL_VS_RESET_ON);
	reg_wr(MEM_MAIN_CTRL_REG,
	       reg_fval(MEM_MAIN_CTRL_SOURCE, SC_SOURCE_CAPTURE) | MEM_MAIN_CTRL_DISPLAY_ON);
	reg_wr(MEM_MAIN_STATUS_REG, MEM_MAIN_STATUS_DBUF_COMMIT_COMMIT);
}

void first_scale_set(void)
{
	first_stages_off();
	sc_scale(first_dplan_in.width, first_dplan_in.height);
	sc_buffer(first_dplan_in.width, first_dplan_in.height);
	sc_rec[SC_STATE] = (sc_rec[SC_STATE] & SC_KEEP) | SC_SET;
}

void first_scale_off(void)
{
	sc_rec[SC_STATE] &= SC_KEEP;
}

bool first_scale_on(void)
{
	return (sc_rec[SC_STATE] & SC_ON) != 0u;
}

void first_scale_show(void)
{
	reg_wr(DTG_CTRL_REG,
	       DTG_CTRL_FRAME_SYNC_EN_ON | DTG_CTRL_DOUT_EN_ON | DTG_CTRL_DTIME_EN_ON);
	sc_rec[SC_STATE] |= SC_ON;
	sc_count(SC_SHOWN);
}

static void sc_input_crc(uint8_t XDATA *to)
{
	to[0] = reg_rd(SCALER_ICRC_0_REG);
	to[1] = reg_rd(SCALER_ICRC_1_REG);
	to[2] = reg_rd(SCALER_ICRC_2_REG);
}

void first_scale_round(void)
{
	sc_input_crc(&sc_rec[SC_IN]);
	reg_wr(SCALER_FAULT_STATUS_REG,
	       SCALER_FAULT_STATUS_FIFO_OVERFLOW_CLEAR | SCALER_FAULT_STATUS_FIFO_UNDERFLOW_CLEAR);
	reg_wr(SYS_STATUS1_REG, SYS_STATUS1_BUFFER_OVF2_CLEAR | SYS_STATUS1_BUFFER_UDF2_CLEAR);
}

/* a still picture into the list; true when it is the one of the round before, display and all */
static bool sc_list_add(void)
{
	uint8_t i;
	bool same_in;

	for (i = 0u; i < SC_CRC_N && sc_list[SL_LAST + SL_IN + i] == sc_rec[SC_IN + i]; i++)
		;
	same_in = i == SC_CRC_N && sc_list[SL_LAST + SL_TIMES] != 0u;
	for (i = 0u; i < SC_CRC_N && sc_list[SL_LAST + SL_OUT + i] == sc_rec[SC_OUT + i]; i++)
		;
	if (same_in && i == SC_CRC_N) {
		if (sc_list[SL_LAST + SL_TIMES] != U8_MAX)
			sc_list[SL_LAST + SL_TIMES]++;
		return true;
	}
	if (same_in)
		sc_count(SC_OTHER);
	for (i = 0u; i < SL_LAST; i++)
		sc_list[i] = sc_list[i + SL_ROW_N];
	for (i = 0u; i < SC_CRC_N; i++) {
		sc_list[SL_LAST + SL_IN + i] = sc_rec[SC_IN + i];
		sc_list[SL_LAST + SL_OUT + i] = sc_rec[SC_OUT + i];
	}
	sc_list[SL_LAST + SL_TIMES] = 1u;
	return false;
}

/* a picture of the panel's own size goes through as it is: both CRCs have to be the same */
static bool sc_bent(void)
{
	uint8_t i;

	if (first_dplan_in.width != DPLAN_WIDTH || first_dplan_in.height != DPLAN_HEIGHT)
		return false;
	for (i = 0u; i < SC_CRC_N; i++) {
		if (sc_rec[SC_OUT + i] != sc_rec[SC_IN + i])
			return true;
	}
	return false;
}

void first_scale_judge(const uint8_t XDATA *crc)
{
	uint8_t XDATA now[SC_CRC_N];
	uint8_t i;
	bool same;

	sc_rec[SC_FIFO] = reg_rd(SCALER_FAULT_STATUS_REG);
	sc_rec[SC_FIFO2] = reg_rd(SYS_STATUS1_REG) & SC_FIFO2_FLAGS;
	if (((sc_rec[SC_FIFO] & SCALER_FAULT_STATUS_FIFO_OVERFLOW_MASK) |
	     (sc_rec[SC_FIFO2] & SYS_STATUS1_BUFFER_OVF2_MASK)) != 0u)
		sc_count(SC_OVER);
	if (((sc_rec[SC_FIFO] & SCALER_FAULT_STATUS_FIFO_UNDERFLOW_MASK) |
	     (sc_rec[SC_FIFO2] & SYS_STATUS1_BUFFER_UDF2_MASK)) != 0u)
		sc_count(SC_UNDER);
	for (i = 0u; i < SC_CRC_N; i++)
		sc_rec[SC_OUT + i] = crc[i];
	sc_rec[SC_STATE] &= (uint8_t)~SC_RIGHT;
	sc_input_crc(now);
	for (i = 0u; i < SC_CRC_N && now[i] == sc_rec[SC_IN + i]; i++)
		;
	if (i != SC_CRC_N) {
		sc_count(SC_MOVED);
		return;
	}
	same = sc_list_add();
	if (!same)
		return;
	i = sc_rec[SC_SAME + 1u] + 1u;
	sc_rec[SC_SAME + 1u] = i;
	if (i == 0u)
		sc_rec[SC_SAME]++;
	if (sc_bent())
		sc_rec[SC_STATE] |= SC_BENT;
	else if ((sc_rec[SC_FIFO] & (SCALER_FAULT_STATUS_FIFO_OVERFLOW_MASK |
				     SCALER_FAULT_STATUS_FIFO_UNDERFLOW_MASK)) == 0u &&
		 sc_rec[SC_FIFO2] == 0u)
		sc_rec[SC_STATE] |= SC_RIGHT | SC_EVER;
}

void first_scale_start(void)
{
	uint8_t i;

	for (i = 0u; i < SC_N; i++)
		sc_rec[i] = 0u;
	for (i = 0u; i < SL_N; i++)
		sc_list[i] = 0u;
	sc_at = first_input_rec(SC_T_PICTURE, sc_rec, SC_N);
	sc_ls_at = first_input_rec(SC_T_LIST, sc_list, SL_N);
	first_stages_start();
}

void first_scale_log(void)
{
	uint8_t i;

	for (i = 0u; i < SC_N; i++)
		first_core_log[sc_at + i] = sc_rec[i];
	for (i = 0u; i < SL_N; i++)
		first_core_log[sc_ls_at + i] = sc_list[i];
}
