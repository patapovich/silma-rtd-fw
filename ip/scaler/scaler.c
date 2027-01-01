// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Scaler display path (seq/display_freerun.tsv): free run, background, display CRC,
 * display state reads; capture window, sync delay, display timing, frame sync, watchdog and faults
 * (seq/disp_capture.tsv, seq/disp_sync_delay.tsv,
 * seq/disp_timing.tsv, seq/disp_fsync.tsv). The display format port is
 * written index first, then data, for every byte (no auto-increment). Module state: the one
 * static struct below.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "chip/chip.h"
#include "hal/clk.h"
#include "hal/reg.h"
#include "ip/scaler/dport_idx.h"
#include "ip/scaler/scaler.h"
#if SILMA_FRAMEMEM
#include "hal/delay.h"
#include "ip/mem/frame_mem.h"
#endif
#include "kernel/k.h"
#include "kernel/kirq.h"
#if SILMA_FRAMEMEM
#include "kernel/kshared.h" /* X_STORE_PIC_LEN */
#endif
#include "lib/disp_plan.h" /* disp_sync_bob */
#include "lib/long_div.h"
#include "lib/policy_limits.h" /* POLICY_BOB */
#include "lib/records.h"
#include "lib/panel.h"
#include "scaler_coef.h"

#if SILMA_FRAMEMEM
/*
 * the frame memory's side of the path (spec/board/rtd2556t_97.md "Frame memory"): one frame in
 * words of 64 bits, 24 bits a pixel
 */
#define STORE_WORD_BITS  64u
#define STORE_PIXEL_BITS 24u
#define STORE_WORDS_MAX  0x100000ul /* 8 MiB */
#define STORE_SOURCE     0u         /* the display side reads the memory */
#define STORE_FIFO_CLK   0u         /* the clock of the memory */
#define STORE_STOP_US    1000u
/*
 * the display side fills its FIFO at its V sync, so many pixels ahead of the first one shown: the
 * capture has to be past them, else the top lines are of the frame before
 */
#define STORE_AHEAD_PIXELS 5120u
#define STORE_AHEAD_LINES  4u /* on top of that, whole input lines */
/* and with fields, one more than the least without old pixels at 1080i */
#define STORE_AHEAD_FIELDS 2u
/*
 * what the display side holds before its first line, 13 lines of 640 pixels, and
 * a quarter more
 */
#define STORE_FIFO_PIXELS 10240u
/* display lines before the picture's first one the reading starts at */
#define STORE_READ_BEFORE 4u
/* scaler_store_lead of a display that does not follow the input */
#define STORE_OWN 0xFFu
/*
 * the two fields of an interlaced picture (spec/board/rtd2556t_97.md "Two fields in the memory"):
 * where a line may start, where the second field lies, and the last burst of a line
 */
#define FIELD_WORD_BYTES  8u /* a word of STORE_WORD_BITS */
#define FIELD_PITCH       256u
#define STORE_PITCHES_MAX 0x8000u /* 8 MiB */
#define FIELD_ROW_BITS    9u      /* bytes of a row of the memory, as bits */
#define FIELD_LAST_WORDS  4u
/* scaler_store_lead of a turned picture, whose way back needs the sync delay set anew */
#define STORE_TURNED 0xFEu
/* scaler_store_lead of a picture whose sync delay was right for the memory before it */
#define STORE_PLACED 0xFDu
/* lines of the one field format whose other field has the top line (480i) */
#define FIELD_OTHER_FIRST 240u
#endif

#ifndef SILMA_LAB
#define SILMA_LAB 0
#endif
#if SILMA_LAB
#include "ip/lab/lab_hw.h"
/*
 * LAB test L15 (C5 3A, ip/lab/lab_hw.c): bits the ride-through takes out of the arm value and out
 * of the range faults; outside LAB constant 0, so the release code reads no XDATA
 */
#define RANGE_ARM_OFF   lab_hw_arm_off
#define RANGE_FAULT_OFF lab_hw_fault_off
#else
#define RANGE_ARM_OFF   0u
#define RANGE_FAULT_OFF 0u
#endif

/*
 * capture registers: every low byte is 8 bits wide; the high bits follow it
 * (seq/disp_capture.tsv steps 4-14)
 */
#define CAP_LO_BITS SCALER_CAP_H_WIDTH_WIDTH_WIDTH
#define CAP_TOP_POS (CAP_LO_BITS + SCALER_CAP_H_HI_WIDTH_HI_WIDTH)
#define IHS_B9_POS  (CAP_LO_BITS + SCALER_CAP_HV_DELAY_IHS_DLY_B8_WIDTH)
/*
 * sync delay: lines low byte 8 bits; the 16-clock count low byte 8 bits
 * (seq/disp_sync_delay.tsv steps 13-18)
 */
#define SYNC_LINE_LO_BITS DTG_SYNC_DELAY_LINE_LINES_WIDTH
/* field widths: the largest line count of the delay registers */
#define SYNC_LINES_MAX \
	((1u << (DTG_SYNC_DELAY_LINE_LINES_WIDTH + DTG_SYNC_DELAY_LINE_HI_LINES_HI_WIDTH)) - 1u)
#define SYNC_N16_LO_BITS DTG_SYNC_DELAY_16CLK_CLK16_1_WIDTH
/* the single-clock remainder field holds 0-15, so one coarse step = 16 input clocks */
#define SYNC_CLK_STEP (REG_FMAX(DTG_SYNC_DELAY_FINE_CLK1) + 1u)
/*
 * display timing port: every high byte follows an 8-bit low byte (seq/disp_timing.tsv
 * steps 3-31)
 */
#define DTG_LO_BITS DTG_DH_TOTAL_TOTAL_WIDTH
/* faults: latched scaler fault bits (seq/disp_fsync.tsv step 19) */
#define FAULT_FIFO_BITS \
	(SCALER_FAULT_STATUS_FIFO_OVERFLOW_MASK | SCALER_FAULT_STATUS_FIFO_UNDERFLOW_MASK)
#define FAULT_SYNC_BITS \
	(SCALER_FAULT_STATUS_INPUT_VS_ERR_MASK | SCALER_FAULT_STATUS_INPUT_HS_ERR_MASK)

static struct {
	/*
	 * P00.1E sync delay high bits: written whole from here, never RMW
	 * (seq/disp_capture.tsv step 14)
	 */
	uint8_t hv_delay;
	/* input H total of the capture: the line length scaler_sync_delay() splits by */
	uint16_t ih_total;
	/* display watchdog armed: a latched fault then means the hardware forced the background */
	bool wd_armed;
	/* the factor being written, a static so no 32-bit local spills (lib/disp_plan.c) */
	uint32_t factor;
	/* SCALER_FIELD_* of the last scaler_field(): the sync delay then serves two fields */
	uint8_t field;
	/* the two delays of a bob field (disp_sync_bob()) */
	struct sync_bob bob;
} XDATA scaler;

#if SVC_DEEP_IMAGE
bool XDATA scaler_deep;
#endif

#if CHIP_RX_LOST_LINE
uint8_t XDATA scaler_loose;
#endif

/* the format values of the panel from @i up to @end, each to its index */
static void dport(uint8_t i, uint8_t end)
{
	do {
		reg_wr(DTG_FMT_IDX_REG, dport_idx[i]);
		reg_wr(DTG_FMT_DATA_REG, panel.dport[i]);
	} while (++i != end);
}

/* the display free run, see seq/display_freerun.tsv steps 2-32 */
void scaler_display_init(void) BANKED
{
	/* display format double buffer off */
	reg_wr_byte(DTG_FMT_DB, DTG_FMT_DB_DB_OFF);
	/* D-domain dither off: a steady D CRC; a shown picture turns it on (design:dither) */
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_OFF);
	/* sync ends, background and active windows (panel profile) */
	dport(0u, PANEL_DPORT_A_LEN);
	/* the last-line registers show the DV total */
	reg_upd(DTG_LAST_LINE_H_REG, DTG_LAST_LINE_H_SEL_MASK, DTG_LAST_LINE_H_SEL_DV_TOTAL);
	/* free run, background forced, output and timing run */
	reg_wr_byte(DTG_CTRL, DTG_CTRL_FORCE_EN_ON | DTG_CTRL_FORCE_BG_EN_ON | DTG_CTRL_DOUT_EN_ON |
				      DTG_CTRL_DTIME_EN_ON);
	/* M:N off, H total, last line, watchdog, free-run V totals (panel profile) */
	dport(PANEL_DPORT_A_LEN, PANEL_DPORT_LEN);
}

#if CHIP_REGS_ANY_STATE
/*
 * every stage between the line buffer and the display CRC off, as loader/first_stages.c does: one
 * that comes up on bends the picture. What a shown picture uses is written later
 * (svc/svc_disp_pic.c)
 */
void scaler_stages_off(void) BANKED
{
	reg_wr_byte(COLOR_YCC_CTRL, COLOR_YCC_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_DLTI_CTRL, COLOR_DLTI_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_RINGING_CTRL, COLOR_RINGING_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_SHP_CTRL0, COLOR_SHP_CTRL0_BYTE_OFF);
	reg_wr_byte(COLOR_CSC_CTRL, COLOR_CSC_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_LSR_CTRL, COLOR_LSR_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_DCC_CTRL, COLOR_DCC_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_SCM_CTRL, COLOR_SCM_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_ICM_CTRL, COLOR_ICM_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_IAPS_CTRL, COLOR_IAPS_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_IG_CTRL, COLOR_IG_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_G3D_CTRL, COLOR_G3D_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_RGBG_CTRL, COLOR_RGBG_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_PROC_CTRL, COLOR_PROC_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_GAMMA_CTRL, COLOR_GAMMA_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_UNIFORM_CTRL, COLOR_UNIFORM_CTRL_BYTE_OFF);
	reg_wr_byte(COLOR_DPG_R_CTRL, COLOR_DPG_R_CTRL_BYTE_OFF);
	reg_wr(COLOR_WINDOW_IDX_REG, COLOR_WINDOW_IDX_IDX_SWITCH);
	reg_wr(COLOR_WINDOW_DATA_REG, COLOR_WINDOW_DATA_DATA_OFF);
}
#endif

/* the background colour, see seq/display_freerun.tsv steps 48-54 */
void scaler_background_colour(uint8_t r, uint8_t g, uint8_t b) BANKED
{
	/* reset the background port pointer */
	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK,
		COLOR_OVERLAY_CTRL_BGACC_OFF);
	/* background port access on */
	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK, COLOR_OVERLAY_CTRL_BGACC_ON);
	/* background R bits 9:2 */
	reg_wr(COLOR_BG_DATA_REG, r);
	/* background G bits 9:2 */
	reg_wr(COLOR_BG_DATA_REG, g);
	/* background B bits 9:2 */
	reg_wr(COLOR_BG_DATA_REG, b);
	/* low bits of R, G and B = 0 */
	reg_wr_byte(COLOR_BG_DATA, COLOR_BG_DATA_DATA_LOW_ZERO);
	/* background port access off */
	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK,
		COLOR_OVERLAY_CTRL_BGACC_OFF);
}

/* crc_len: the six result bytes of a CRC point (48 bits, address order, high byte first) */
#define SCALER_CRC_LEN (SCALER_DCRC_5_REG - SCALER_DCRC_0_REG + 1u)

uint8_t scaler_crc_start(uint8_t which) BANKED
{
	if (which == SCALER_CRC_INPUT) {
		/*
		 * P36.00 (same name and address): stop, then run at the point right
		 * after the capture window; start is double-buffered (RW4, apply unknown)
		 */
		reg_wr_byte(SCALER_ICRC_CTRL,
			    SCALER_ICRC_CTRL_POINT_AFTER_CAPTURE | SCALER_ICRC_CTRL_START_STOP);
		reg_wr_byte(SCALER_ICRC_CTRL,
			    SCALER_ICRC_CTRL_POINT_AFTER_CAPTURE | SCALER_ICRC_CTRL_START_RUN);
		return E_OK;
	}
	if (which == SCALER_CRC_MEMORY) {
		/* P36.40 (same name and address): stop, then run; double-buffered start */
		reg_wr_byte(SCALER_MCRC_CTRL, SCALER_MCRC_CTRL_START_STOP);
		reg_wr_byte(SCALER_MCRC_CTRL, SCALER_MCRC_CTRL_START_RUN);
		return E_OK;
	}
	if (which != SCALER_CRC_DISPLAY)
		return E_ARG;
	/* display CRC stop (seq/display_freerun.tsv steps 55-56) */
	reg_wr_byte(SCALER_DCRC_CTRL,
		    SCALER_DCRC_CTRL_POINT_AFTER_DDITHER | SCALER_DCRC_CTRL_START_STOP);
	/* display CRC start, after the D-dither */
	reg_wr_byte(SCALER_DCRC_CTRL,
		    SCALER_DCRC_CTRL_POINT_AFTER_DDITHER | SCALER_DCRC_CTRL_START_RUN);
	return E_OK;
}

uint8_t scaler_crc_read(uint8_t which, uint8_t XDATA *out6) BANKED
{
	uint16_t first;
	uint8_t i;

	if (which == SCALER_CRC_DISPLAY)
		first = SCALER_DCRC_0_REG;
	else if (which == SCALER_CRC_INPUT)
		first = SCALER_ICRC_0_REG;
	else if (which == SCALER_CRC_MEMORY)
		first = SCALER_MCRC_0_REG;
	else
		return E_ARG;
	/* in address order, high byte first */
	for (i = 0; i < SCALER_CRC_LEN; i++)
		out6[i] = reg_rd(first + i);
	return E_OK;
}

bool scaler_running(void) BANKED
{
	return reg_ftest(DTG_CTRL_DTIME_EN) != 0u;
}

void scaler_dvs_clear(void) BANKED
{
	/* write 1 to clear bit 3; the other status bits written 0 */
	reg_wr_byte(SYS_STATUS1, SYS_STATUS1_DVS_CLEAR);
}

bool scaler_dvs_seen(void) BANKED
{
	return (reg_rd(SYS_STATUS1_REG) & SYS_STATUS1_DVS_MASK) != 0u;
}

bool scaler_frame_seen(void) BANKED
{
	if (reg_ftest(SYS_IRQ_CTRL2_DVS_IRQ) == 0u)
		return false;
	reg_clear(SYS_IRQ_CTRL2_DVS_IRQ); /* the interrupt enables of the register stay 0 */
	return reg_ftest(SYS_IRQ_CTRL2_DVS_IRQ) == 0u;
}

/* pass_ms() - the age of this pass (kernel/sched.c; a pass is far shorter than 256 ms) */
static uint8_t pass_ms(void)
{
	return (uint8_t)((uint8_t)k_now16() - (uint8_t)k_pass_tick);
}

bool scaler_den_stop_wait(uint8_t ms) BANKED
{
	/*
	 * the end of the active region opens the vertical blank (for example 9 lines at N30: the
	 * display total 1545 less 1536 active, about 190 us [spec/video/disp_plan.tsv]),
	 * plus the lines above the OSD box; polled, not an interrupt (INT0 belongs to the
	 * receiver). The time counts from the start of the pass, not from the call: the pass stays
	 * in its bound when other services ran before (design:events)
	 *
	 * write 1 to clear the stop flag only; the interrupt enables of the register keep the value
	 * the receiver's interrupt routing leaves them at (0), the start flag is written 0 (no
	 * effect)
	 */
	reg_clear(SYS_IRQ_CTRL1_TOTAL_STOP_IRQ);
	do {
		if (reg_ftest(SYS_IRQ_CTRL1_TOTAL_STOP_IRQ) != 0u)
			return true;
	} while (pass_ms() < ms);
	return false;
}

/*
 * A clock of one byte for scaler_blank_enter(): Timer2, the counter of the tick (hal/clk.h). From
 * the reload value to the overflow it only grows, so over a reload a difference of two reads is
 * too large by BLANK_CLK_RELOAD (27 steps). It cannot tell a gap of a whole tick (1.00 to 1.05 ms)
 * from a short one: the longest handler takes about 0.6 ms in emu2.
 */
/* steps of 32 counts (4.4 us), so that a whole tick fits the byte */
#define BLANK_CLK_SHIFT 5u
/* as BLANK_CLK_SHIFT: bits 12:5 of the count, the high byte moved by what is left of 8 */
#define BLANK_CLK(hi, lo) \
	((uint8_t)((uint8_t)((hi) << (8u - BLANK_CLK_SHIFT)) | ((lo) >> BLANK_CLK_SHIFT)))
#define BLANK_CLK_RELOAD BLANK_CLK(HI8(T2_RELOAD_RUN), LO8(T2_RELOAD_RUN))
/*
 * the oldest stop scaler_blank_enter takes, in steps (26 us): shorter than a run of the
 * PWM handler (33 us in emu2), so a stop under one is left for the next frame. The shortest blank
 * is 9 lines at 60 Hz = 97 us [spec/video/disp_plan.tsv] and starts 27 us after the input
 * stop; the writes take up to 28 us in emu2, a run of the tick handler may come between
 */
#define BLANK_FRESH 6u
/*
 * longest time from the input stop to the display stop, in steps (0.26 ms; at least 0.14 ms
 * over a reload): the two are the line buffer apart, a few lines (2.5 at N30 = 53 us [
 * spec/video/disp_plan.tsv sync_dt_bypass]). INT1 is masked for so long
 */
#define BLANK_SHOW_MAX 60u
STATIC_ASSERT((T2_PERIOD(T2_RELOAD_RUN) >> BLANK_CLK_SHIFT) < UINT8_MAX, "a tick fits the byte");
STATIC_ASSERT(BLANK_CLK_RELOAD > BLANK_FRESH, "a short gap over a reload is not fresh");

#if SILMA_EXTRAS
struct scaler_blank_seen XDATA scaler_blank_seen;
static uint8_t XDATA blank_from; /* the clock before the stop that was taken */
#define BLANK_LATE()                                     \
	do {                                             \
		if (scaler_blank_seen.late != UINT8_MAX) \
			scaler_blank_seen.late++;        \
	} while (0)
#define BLANK_TAKEN(from, age)                             \
	do {                                               \
		blank_from = (from);                       \
		scaler_blank_seen.taken++;                 \
		if ((age) > scaler_blank_seen.age_max)     \
			scaler_blank_seen.age_max = (age); \
	} while (0)
/* not after a search that found no stop */
#define BLANK_LEFT()                                        \
	do {                                                \
		uint8_t t_ = blank_clock();                 \
		if (t_ < blank_from)                        \
			t_ -= BLANK_CLK_RELOAD;             \
		t_ -= blank_from;                           \
		if (!EX1 && t_ > scaler_blank_seen.end_max) \
			scaler_blank_seen.end_max = t_;     \
	} while (0)
#else
#define BLANK_LEFT()           ((void)0)
#define BLANK_LATE()           ((void)0)
#define BLANK_TAKEN(from, age) ((void)(from), (void)(age))
#endif

/* scratch of the functions below: DEBUG DP images have no XDATA left */
static struct {
	uint8_t lo;
	uint8_t before; /* a time before the newest look that saw no stop */
	uint8_t t;      /* overwritten by blank_clock() */
} IDATA blank;

static uint8_t blank_clock(void)
{
	/* a carry between the reads, also one in an interrupt: again; blank.t: no byte of its own
	 */
	do {
		blank.t = TH2;
		blank.lo = TL2;
	} while (blank.t != TH2);
	return BLANK_CLK(blank.t, blank.lo);
}

static void blank_irqs_on(void)
{
	/* Timer1 runs only with the PWM edges (seq/bl_pwm.tsv) */
	if (TR1)
		ET1 = 1;
	k_int1_on();
}

bool scaler_blank_enter(uint8_t ms) BANKED
{
	bool shown; /* the display stop flag is set */

	blank.t = blank_clock();
	reg_clear(SYS_IRQ_CTRL1_TOTAL_STOP_IRQ);
	reg_clear(SYS_STATUS1_IENA_STOP);
	do {
		blank.before = blank.t;
		blank.t = blank_clock();
		/*
		 * The display stop comes 27 us after the input stop at 60 Hz, less than a run of
		 * the PWM handler, so one gap between two polls can hold both. The display flag is
		 * read first: set without the input flag, it is from the frame before
		 */
		shown = reg_ftest(SYS_IRQ_CTRL1_TOTAL_STOP_IRQ) != 0u;
		if (reg_ftest(SYS_STATUS1_IENA_STOP) != 0u) {
			k_int1_off(); /* first: a handler that ran up to here counts */
			ET1 = 0;      /* a run of the PWM handler takes longer than the writes */
			blank.t = blank_clock() - blank.before;
			if (blank.t <= BLANK_FRESH) {
				BLANK_TAKEN(blank.before, blank.t);
				return true;
			}
			blank_irqs_on();
			BLANK_LATE();
			break; /* the next stop comes a frame later */
		}
		if (shown)
			reg_clear(SYS_IRQ_CTRL1_TOTAL_STOP_IRQ);
	} while (pass_ms() < ms);
	return false;
}

void scaler_blank_show(void) BANKED
{
	while (reg_ftest(SYS_IRQ_CTRL1_TOTAL_STOP_IRQ) == 0u &&
	       (uint8_t)(blank_clock() - blank.before) < BLANK_SHOW_MAX)
		;
}

void scaler_blank_leave(void) BANKED
{
	BLANK_LEFT();
	blank_irqs_on();
}

/* the capture window, see seq/disp_capture.tsv steps 4-15 */
void scaler_capture_window(const struct scaler_capture XDATA *c) BANKED
{
	uint16_t h_start_reg;

	if (CHIP_REGS_ANY_STATE) { /* as in loader/first_rxcap.c */
		reg_wr(SCALER_CAP_SYNC_INV_REG, REG_FIELDS_OFF);
		reg_wr(SCALER_CAP_DELAY_CTRL_REG, REG_FIELDS_OFF);
		if (POLICY_BOB) /* the bits of measure_field_delay() stay: they are of this input */
			reg_wr(SCALER_CAP_ODD_CTRL_REG,
			       reg_rd(SCALER_CAP_ODD_CTRL_REG) &
				       (SCALER_CAP_ODD_CTRL_ODD_DELAY_INV_MASK |
					SCALER_CAP_ODD_CTRL_ODD_DELAY_EN_MASK |
					SCALER_CAP_ODD_CTRL_ODD_DETECT_MASK));
		else
			reg_wr(SCALER_CAP_ODD_CTRL_REG, REG_FIELDS_OFF);
	}
	h_start_reg = c->h_start - CHIP_CAP_H_START_REG_OFS;
	/* H width and H start, high bits */
	reg_wr(SCALER_CAP_H_HI_REG,
	       REG_VPUT(SCALER_CAP_H_HI_WIDTH_HI, c->width >> CAP_LO_BITS) |
		       REG_VPUT(SCALER_CAP_H_HI_START_HI, h_start_reg >> CAP_LO_BITS));
	/* H width top bit, single clock */
	reg_wr(SCALER_CAP_H_WIDTH_TOP_REG,
	       REG_VPUT(SCALER_CAP_H_WIDTH_TOP_WIDTH_TOP, c->width >> CAP_TOP_POS));
	/* H width low byte */
	reg_fwr_rt(SCALER_CAP_H_WIDTH_WIDTH, (uint8_t)c->width);
	/* V height and V start, high bits */
	reg_wr(SCALER_CAP_V_HI_REG,
	       REG_VPUT(SCALER_CAP_V_HI_HEIGHT_HI, c->height >> CAP_LO_BITS) |
		       REG_VPUT(SCALER_CAP_V_HI_START_HI, c->v_start >> CAP_LO_BITS));
	/* V height low byte */
	reg_fwr_rt(SCALER_CAP_V_HEIGHT_HEIGHT, (uint8_t)c->height);
	/* H start low byte */
	reg_fwr_rt(SCALER_CAP_H_START_START, (uint8_t)h_start_reg);
	/* H sync delay low byte */
	reg_fwr_rt(SCALER_CAP_HS_DELAY_IHS_DLY, (uint8_t)c->h_delay);
	/* V start low byte */
	reg_fwr_rt(SCALER_CAP_V_START_START, (uint8_t)c->v_start);
	/* V sync delay low byte */
	reg_fwr_rt(SCALER_CAP_VS_DELAY_IVS_DLY, (uint8_t)c->v_delay);
	/* delay high bits, auto delays 0, whole byte from the shadow */
	scaler.hv_delay = REG_VPUT(SCALER_CAP_HV_DELAY_IHS_DLY_B9, c->h_delay >> IHS_B9_POS) |
			  REG_VPUT(SCALER_CAP_HV_DELAY_IVS_DLY, c->v_delay >> CAP_LO_BITS) |
			  REG_VPUT(SCALER_CAP_HV_DELAY_IHS_DLY_B8, c->h_delay >> CAP_LO_BITS);
	reg_wr(SCALER_CAP_HV_DELAY_REG, scaler.hv_delay);
	scaler.ih_total = c->h_total;
	/* capture running */
	reg_upd(SCALER_CAP_INPUT_CTRL_REG, SCALER_CAP_INPUT_CTRL_IVRUN_EN_MASK, REG_FIELDS_ON);
}

/*
 * INDEX_WR() - one byte through an index / data port: index first, then data (PORT rows of
 * seq/disp_bypass.tsv and seq/display_freerun.tsv,
 *). INDEX_RD - the read half: index first, then the data byte read. The two
 * macros keep the port order in one place for every port. (size): a macro inside one
 * forwarder per port, so a call site passes the index byte only; a shared function taking the two
 * register addresses was larger (docs/proofs/b-budget-size.md).
 */
#define INDEX_WR(idx_port, val_port, reg_idx, v) \
	(reg_wr((idx_port), (reg_idx)), reg_wr((val_port), (v)))
#define INDEX_RD(idx_port, val_port, reg_idx) (reg_wr((idx_port), (reg_idx)), reg_rd(val_port))

/*
 * dtg_wr() - display format port register @reg_idx takes @v (PORT rows DTG_* of
 * seq/display_freerun.tsv and seq/disp_bypass.tsv)
 */
static void dtg_wr(uint8_t reg_idx, uint8_t v)
{
	INDEX_WR(DTG_FMT_IDX_REG, DTG_FMT_DATA_REG, reg_idx, v);
}

/*
 * sd_wr() - scale-down port register @reg_idx takes @v (PORT rows SCALER_SD_* of
 * seq/disp_bypass.tsv)
 */
static void sd_wr(uint8_t reg_idx, uint8_t v)
{
	INDEX_WR(SCALER_SD_IDX_REG, SCALER_SD_DATA_REG, reg_idx, v);
}

/*
 * su_wr() - scale-up port register @reg_idx takes @v (PORT rows SCALER_SU_* of
 * seq/disp_bypass.tsv)
 */
static void su_wr(uint8_t reg_idx, uint8_t v)
{
	INDEX_WR(SCALER_SU_IDX_REG, SCALER_SU_DATA_REG, reg_idx, v);
}

/*
 * fifo_wr() - FIFO window port register @reg_idx takes @v (PORT rows MEM_FIFO_* of
 * seq/disp_bypass.tsv)
 */
static void fifo_wr(uint8_t reg_idx, uint8_t v)
{
	INDEX_WR(MEM_FIFO_WIN_IDX_REG, MEM_FIFO_WIN_DATA_REG, reg_idx, v);
}

/*
 * dtg_upd() - read-modify-write of display port register @reg_idx: the bits of @mask take @v, the
 * others are kept (index, read data, index, write data: the reference sequence order,
 *)
 */
static void dtg_upd(uint8_t reg_idx, uint8_t mask, uint8_t v)
{
	uint8_t old;

	old = INDEX_RD(DTG_FMT_IDX_REG, DTG_FMT_DATA_REG, reg_idx);
	dtg_wr(reg_idx, (uint8_t)((old & (uint8_t)~mask) | v));
}

/*
 * Index / data ports of the scale-down, scale-up and FIFO window blocks: index first, then data,
 * every byte. A register of another port does not compile.
 */
#define PORT_IDX(D, R) ((uint8_t)(R##_INDEX + REG_CONST_CHECK(R##_PORT_ADDR != (D))))
#define SD_WR(R, v)    sd_wr(PORT_IDX(SCALER_SD_DATA_REG, R), (v))
#define SU_WR(R, v)    su_wr(PORT_IDX(SCALER_SU_DATA_REG, R), (v))
#define FIFO_WR(R, v)  fifo_wr(PORT_IDX(MEM_FIFO_WIN_DATA_REG, R), (v))
/* a named value of a display port field; a field of another port does not compile */
#define DTG_FWR_NAME(F, n)                                                                 \
	dtg_upd((uint8_t)(F##_INDEX + REG_CONST_CHECK(F##_PORT_ADDR != DTG_FMT_DATA_REG)), \
		F##_MASK, (n))
/*
 * scale-down V factor: 5 + 8 + 8 + 3 bits, the extension bits lowest
 * (seq/disp_bypass.tsv steps 9-12)
 */
#define SDV_L_POS SCALER_SD_V_FACTOR_EXT_FACTOR_EXT_WIDTH
#define SDV_M_POS (SDV_L_POS + SCALER_SD_V_FACTOR_L_FACTOR_WIDTH)
#define SDV_H_POS (SDV_M_POS + SCALER_SD_V_FACTOR_M_FACTOR_WIDTH)
/*
 * scale-down H factor: 8 + 8 + 8 bits; output size: 8 low bits (seq/disp_bypass.tsv
 * steps 5-7, 13-16)
 */
#define SDH_M_POS  SCALER_SD_H_FACTOR_L_FACTOR_WIDTH
#define SDH_H_POS  (SDH_M_POS + SCALER_SD_H_FACTOR_M_FACTOR_WIDTH)
#define SD_LO_BITS SCALER_SD_OUT_WIDTH_L_WIDTH_WIDTH
/*
 * FIFO window: 8 low bits, 4 high bits, then the top bit
 * (seq/disp_bypass.tsv steps 30-33)
 */
#define FIFO_LO_BITS MEM_FIFO_WIN_DATA_DATA_WIDTH
#define FIFO_TOP_POS (FIFO_LO_BITS + MEM_FIFO_WIN_HI_WRITE_LEN_HI_WIDTH)
#define MEM_LO_BITS  MEM_MAIN_PIXELS_PIXELS_WIDTH

/*
 * scale-up factor: 4 + 8 + 8 bits (seq/disp_scale.tsv
 * steps 18-24); the V fields have the H widths
 */
#define SUF_M_POS SCALER_SU_H_FACTOR_L_FACTOR_WIDTH
#define SUF_H_POS (SUF_M_POS + SCALER_SU_H_FACTOR_M_FACTOR_WIDTH)
STATIC_ASSERT(SCALER_SU_V_FACTOR_H_FACTOR_WIDTH == SCALER_SU_H_FACTOR_H_FACTOR_WIDTH,
	      "scale-up V factor has the H layout");
/*
 * scale-up factor of a bypassed axis = every factor bit set
 * (seq/disp_bypass.tsv steps 19-26)
 */
#define SU_FACTOR_NONE                                                    \
	(((uint32_t)REG_FMAX(SCALER_SU_H_FACTOR_H_FACTOR) << SUF_H_POS) | \
	 ((uint32_t)REG_FMAX(SCALER_SU_H_FACTOR_M_FACTOR) << SUF_M_POS) | \
	 REG_FMAX(SCALER_SU_H_FACTOR_L_FACTOR))

/* pass_factor() - scaler.factor = factor of axis @a of pass @p, @none when the axis bypasses */
static void pass_factor(const struct scale_pass XDATA *p, uint8_t a, uint32_t none)
{
	scaler.factor = p->on[a] ? p->factor[a] : none;
}

/* pass_init() - initial phase of axis @a of pass @p, @none when the axis bypasses */
static uint8_t pass_init(const struct scale_pass XDATA *p, uint8_t a, uint8_t none)
{
	return p->on[a] ? p->init[a] : none;
}

/*
 * sd_load() - scale-down pass @p (seq/disp_bypass.tsv steps 3-17 at 1:1,
 * seq/disp_scale.tsv steps 2-16 scaled): enables off first,
 * factors, initial phases and output size through the port, enables last (
 * read back the 1:1 bytes). A bypassed axis takes factor 1:1 and
 * phase 0. The first write clears V_COMP too (the control mask of the first step) in both forms.
 */
static void sd_load(const struct scale_pass XDATA *p)
{
	reg_upd(SCALER_SD_CTRL_REG,
		SCALER_SD_CTRL_H_NONLINEAR_MASK | SCALER_SD_CTRL_V_COMP_MASK |
			SCALER_SD_CTRL_H_EN_MASK | SCALER_SD_CTRL_V_EN_MASK,
		REG_FIELDS_OFF);
	SD_WR(SCALER_SD_H_INIT, pass_init(p, SCALE_H, REG_FIELDS_OFF));
	pass_factor(p, SCALE_H, CHIP_SD_FACTOR_ONE);
	SD_WR(SCALER_SD_H_FACTOR_H, (uint8_t)(scaler.factor >> SDH_H_POS));
	SD_WR(SCALER_SD_H_FACTOR_M, (uint8_t)(scaler.factor >> SDH_M_POS));
	SD_WR(SCALER_SD_H_FACTOR_L, (uint8_t)scaler.factor);
	SD_WR(SCALER_SD_V_INIT,
	      REG_VPUT(SCALER_SD_V_INIT_INIT, pass_init(p, SCALE_V, REG_FIELDS_OFF)));
	pass_factor(p, SCALE_V, CHIP_SD_FACTOR_ONE);
	SD_WR(SCALER_SD_V_FACTOR_H, (uint8_t)(scaler.factor >> SDV_H_POS));
	SD_WR(SCALER_SD_V_FACTOR_M, (uint8_t)(scaler.factor >> SDV_M_POS));
	SD_WR(SCALER_SD_V_FACTOR_L, (uint8_t)(scaler.factor >> SDV_L_POS));
	SD_WR(SCALER_SD_V_FACTOR_EXT, REG_VPUT(SCALER_SD_V_FACTOR_EXT_FACTOR_EXT, scaler.factor));
	SD_WR(SCALER_SD_OUT_WIDTH_H,
	      REG_VPUT(SCALER_SD_OUT_WIDTH_H_WIDTH, p->size[SCALE_H] >> SD_LO_BITS));
	SD_WR(SCALER_SD_OUT_WIDTH_L, (uint8_t)p->size[SCALE_H]);
	SD_WR(SCALER_SD_OUT_HEIGHT_H,
	      REG_VPUT(SCALER_SD_OUT_HEIGHT_H_HEIGHT, p->size[SCALE_V] >> SD_LO_BITS));
	SD_WR(SCALER_SD_OUT_HEIGHT_L, (uint8_t)p->size[SCALE_V]);
	reg_upd(SCALER_SD_CTRL_REG,
		SCALER_SD_CTRL_H_NONLINEAR_MASK | SCALER_SD_CTRL_H_EN_MASK |
			SCALER_SD_CTRL_V_EN_MASK,
		(p->on[SCALE_H] ? SCALER_SD_CTRL_H_EN_ON : SCALER_SD_CTRL_H_EN_OFF) |
			(p->on[SCALE_V] ? SCALER_SD_CTRL_V_EN_ON : SCALER_SD_CTRL_V_EN_OFF));
}

/*
 * coef_copy() - one coefficient table: Silma's own filter, tap-major
 * (seq/disp_scale.tsv steps 28, 30)
 */
static void coef_copy(void)
{
	uint8_t i;

	for (i = 0u; i < SCALER_COEF_TABLE_BYTES; i++)
		reg_wr(SCALER_SU_COEF_DATA_REG, scaler_coef_table[i]);
}

/*
 * coef_load() - both coefficient tables (seq/disp_scale.tsv steps 27-31; the load as
 * the reference does it): port open for table 1,
 * the table, port to table 2, the table, then the port closed with H reading table 1 and V table 2.
 * The second bank at port index 0x20 is never used (design:scaler-coef).
 */
static void coef_load(void)
{
	reg_wr(SCALER_SU_COEF_CTRL_REG,
	       SCALER_SU_COEF_CTRL_WR_EN_ON | SCALER_SU_COEF_CTRL_WR_TABLE2_TABLE1 |
		       SCALER_SU_COEF_CTRL_H_TABLE2_TABLE1 | SCALER_SU_COEF_CTRL_V_TABLE2_TABLE1 |
		       SCALER_SU_COEF_CTRL_SPARE_FIXED);
	coef_copy();
	reg_wr(SCALER_SU_COEF_CTRL_REG,
	       SCALER_SU_COEF_CTRL_WR_EN_ON | SCALER_SU_COEF_CTRL_WR_TABLE2_TABLE2 |
		       SCALER_SU_COEF_CTRL_H_TABLE2_TABLE1 | SCALER_SU_COEF_CTRL_V_TABLE2_TABLE1 |
		       SCALER_SU_COEF_CTRL_SPARE_FIXED);
	coef_copy();
	reg_wr(SCALER_SU_COEF_CTRL_REG,
	       SCALER_SU_COEF_CTRL_WR_EN_OFF | SCALER_SU_COEF_CTRL_WR_TABLE2_TABLE1 |
		       SCALER_SU_COEF_CTRL_H_TABLE2_TABLE1 | SCALER_SU_COEF_CTRL_V_TABLE2_TABLE2 |
		       SCALER_SU_COEF_CTRL_SPARE_FIXED);
}

/*
 * su_load() - scale-up pass @p (seq/disp_bypass.tsv steps 18-28 at 1:1,
 * seq/disp_scale.tsv steps 17-32 scaled): enables off first,
 * factors and coefficient start per axis (a bypassed axis: all ones), fixed coefficients on a
 * bypassed axis (P00.37 h_fixed / v_fixed, seq/disp_bypass.tsv step 27;
 *), the own tables when an axis scales, then H on and V on only when the
 * height scales.
 */
static void su_load(const struct scale_pass XDATA *p)
{
	reg_upd(SCALER_SU_CTRL_REG, SCALER_SU_CTRL_V_EN_MASK | SCALER_SU_CTRL_H_EN_MASK,
		REG_FIELDS_OFF);
	pass_factor(p, SCALE_V, SU_FACTOR_NONE);
	SU_WR(SCALER_SU_V_FACTOR_H,
	      REG_VPUT(SCALER_SU_V_FACTOR_H_FACTOR, scaler.factor >> SUF_H_POS));
	SU_WR(SCALER_SU_V_FACTOR_M, (uint8_t)(scaler.factor >> SUF_M_POS));
	SU_WR(SCALER_SU_V_FACTOR_L, (uint8_t)scaler.factor);
	SU_WR(SCALER_SU_V_COEF_INIT, pass_init(p, SCALE_V, REG_FMAX(SCALER_SU_V_COEF_INIT_INIT)));
	pass_factor(p, SCALE_H, SU_FACTOR_NONE);
	SU_WR(SCALER_SU_H_FACTOR_H,
	      REG_VPUT(SCALER_SU_H_FACTOR_H_FACTOR, scaler.factor >> SUF_H_POS));
	SU_WR(SCALER_SU_H_FACTOR_M, (uint8_t)(scaler.factor >> SUF_M_POS));
	SU_WR(SCALER_SU_H_FACTOR_L, (uint8_t)scaler.factor);
	SU_WR(SCALER_SU_H_COEF_INIT, pass_init(p, SCALE_H, REG_FMAX(SCALER_SU_H_COEF_INIT_INIT)));
	reg_upd(SCALER_SU_FIXED_COEF_REG,
		SCALER_SU_FIXED_COEF_H_FIXED_MASK | SCALER_SU_FIXED_COEF_V_FIXED_MASK,
		(p->on[SCALE_H] ? SCALER_SU_FIXED_COEF_H_FIXED_OFF :
				  SCALER_SU_FIXED_COEF_H_FIXED_ON) |
			(p->on[SCALE_V] ? SCALER_SU_FIXED_COEF_V_FIXED_OFF :
					  SCALER_SU_FIXED_COEF_V_FIXED_ON));
	if (p->on[SCALE_H] || p->on[SCALE_V])
		coef_load();
	reg_upd(SCALER_SU_CTRL_REG, SCALER_SU_CTRL_V_EN_MASK | SCALER_SU_CTRL_H_EN_MASK,
		(p->on[SCALE_V] ? SCALER_SU_CTRL_V_EN_ON : SCALER_SU_CTRL_V_EN_OFF) |
			SCALER_SU_CTRL_H_EN_ON);
}

/* FIFO window = w x h (read width, write length), seq/disp_bypass.tsv steps 30-33 */
static void fifo_window(uint16_t w, uint16_t h)
{
	FIFO_WR(MEM_FIFO_WIN_HI, REG_VPUT(MEM_FIFO_WIN_HI_READ_WIDTH_HI, w >> FIFO_LO_BITS) |
					 REG_VPUT(MEM_FIFO_WIN_HI_WRITE_LEN_HI, h >> FIFO_LO_BITS));
	FIFO_WR(MEM_FIFO_READ_WIDTH, (uint8_t)w);
	FIFO_WR(MEM_FIFO_WRITE_LEN, (uint8_t)h);
	FIFO_WR(MEM_FIFO_WIN_TOP,
		REG_VPUT(MEM_FIFO_WIN_TOP_READ_WIDTH_TOP, w >> FIFO_TOP_POS) |
			REG_VPUT(MEM_FIFO_WIN_TOP_WRITE_LEN_TOP, h >> FIFO_TOP_POS) |
			MEM_FIFO_WIN_TOP_FIXED);
}

/*
 * seq/disp_bypass.tsv steps 34-50: memory line buffer = w x h, capture and display on,
 * settings committed. One write per sequence row (W rows whole bytes, RMW rows one field), the
 * reference sequence order.
 */
static void mem_geometry(uint16_t w, uint16_t h)
{
	/* pre-read V start = line 0 (value fields, reserved bits 0) */
	reg_wr(MEM_MAIN_READ_VSTART_HI_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_READ_VSTART_REG, REG_FIELDS_OFF);
	reg_fwr_rt(MEM_MAIN_PIXELS_HI_PIXELS_HI, (uint8_t)(w >> MEM_LO_BITS));
	reg_fwr_rt(MEM_MAIN_PIXELS_PIXELS, (uint8_t)w);
	reg_fwr_rt(MEM_IN_LINES_HI_LINES_HI, (uint8_t)(h >> MEM_LO_BITS));
	reg_fwr_rt(MEM_IN_LINES_LINES, (uint8_t)h);
	reg_fwr_rt(MEM_MAIN_LINES_HI_LINES_HI, (uint8_t)(h >> MEM_LO_BITS));
	reg_fwr_rt(MEM_MAIN_LINES_LINES, (uint8_t)h);
	reg_fwr_name(MEM_MAIN_CTRL_FMT_24_16, MEM_MAIN_CTRL_FMT_24_16_OFF);
	reg_upd(MEM_MAIN_STATUS_REG, MEM_MAIN_STATUS_FMT_30_MASK | MEM_MAIN_STATUS_FMT_18_MASK,
		REG_FIELDS_OFF);
	/* 30 bits a pixel (ten bits reach the dither) */
	if (SCALER_DEEP)
		reg_upd(MEM_MAIN_STATUS_REG, MEM_MAIN_STATUS_FMT_30_MASK, REG_FIELDS_ON);
	reg_fwr_name(MEM_MAIN_STATUS_DBUF_COMMIT, MEM_MAIN_STATUS_DBUF_COMMIT_COMMIT);
	/*
	 *, (same value as the reference build),
	 * (input CRC = memory CRC): bank start select on; the bit meaning is
	 * not isolated. Keys P05.B7 / P05.CD frame_mode stay FRAME (reset),
	 * with the reference start-up value LINE every return tune
	 * after a loss (frame sync again without a new memory set-up) latched SCALER_FAULT_FIFO
	 * (b1b5 off/on 10 of 10, b1b9 short 13 of 13 in DS_HOLD E_FIFO); FRAME passed the same
	 * returns in beta-1
	 */
	reg_fwr_name(MEM_IN_LINES_HI_BANK_START_SEL, MEM_IN_LINES_HI_BANK_START_SEL_ON);
	/*
	 *, (input CRC = memory CRC): capture on, IVS
	 * reset on, the other modes off; each mode bit alone is not isolated
	 */
	reg_wr(MEM_IN_CTRL_REG, MEM_IN_CTRL_CAPTURE_ON | MEM_IN_CTRL_MERGE_OFF |
					MEM_IN_CTRL_DBUF_OFF | MEM_IN_CTRL_BLOCK_FREE_OFF |
					MEM_IN_CTRL_SINGLE_BUF_OFF | MEM_IN_CTRL_FREEZE_OFF |
					MEM_IN_CTRL_VS_RESET_ON | MEM_IN_CTRL_ROTATE180_OFF);
	/* display from the capture side, display on */
	reg_wr(MEM_MAIN_CTRL_REG,
	       MEM_MAIN_CTRL_FMT_24_16_OFF | MEM_MAIN_CTRL_DBUF_OFF | MEM_MAIN_CTRL_MERGE_OFF |
		       MEM_MAIN_CTRL_BLOCK_FREE_OFF | MEM_MAIN_CTRL_FRC_STYLE_OFF |
		       reg_fval(MEM_MAIN_CTRL_SOURCE, CHIP_MEM_MAIN_SOURCE_CAPTURE) |
		       MEM_MAIN_CTRL_DISPLAY_ON);
	/* : one-frame modes off, DHF length 0 */
	reg_wr(MEM_IN_ONE_FRAME_REG,
	       MEM_IN_ONE_FRAME_ONE_FRAME_OFF | MEM_IN_ONE_FRAME_ONE_FRAME_MODE_OFF);
	reg_fwr_name(MEM_MAIN_STATUS_DBUF_COMMIT, MEM_MAIN_STATUS_DBUF_COMMIT_COMMIT);
	/* : test modes off */
	reg_wr(MEM_IN_TEST_REG, MEM_IN_TEST_BIST_RESET_OFF | MEM_IN_TEST_BIST_CLK_OFF |
					MEM_IN_TEST_ROTATE_DBUF_OFF | MEM_IN_TEST_BUS_DEBUG_OFF);
}

#if SILMA_FRAMEMEM
struct scaler_pic XDATA store_pic;
struct scaler_fields XDATA scaler_fields;
uint8_t XDATA scaler_store;
uint8_t XDATA scaler_store_lead;

/* one side of store_pic.words: LDIV.q whole bursts and LDIV.n words behind them, never none */
static void store_bursts(uint8_t burst)
{
	LDIV.n = store_pic.words;
	LDIV.d = burst;
	long_div_far();
	if (LDIV.n == 0u) {
		LDIV.q--;
		LDIV.n = burst;
	}
}

/*
 * both sides of the buffers stand still: the only state in which their clock may change. On the run
 * the capture never fills its FIFO again, or the arbiter of the memory hangs
 */
static void store_stop(void)
{
	reg_wr(MEM_IN_CTRL_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_CTRL_REG, REG_FIELDS_OFF);
	reg_fwr_name(MEM_MAIN_STATUS_DBUF_COMMIT, MEM_MAIN_STATUS_DBUF_COMMIT_COMMIT);
	reg_fwr(MEM_MAIN_CTRL_SOURCE, CHIP_MEM_MAIN_SOURCE_CAPTURE);
	reg_fwr_name(MEM_MAIN_STATUS_DBUF_COMMIT, MEM_MAIN_STATUS_DBUF_COMMIT_COMMIT);
	hal_delay_us(STORE_STOP_US);
}

/* the display frame starts so many whole input lines after the input's */
static void store_delay(uint16_t more)
{
	more += (uint16_t)reg_frd(DTG_SYNC_DELAY_LINE_HI_LINES_HI) << SYNC_LINE_LO_BITS |
		reg_frd(DTG_SYNC_DELAY_LINE_LINES);
	reg_fwr_rt(DTG_SYNC_DELAY_LINE_HI_LINES_HI, (uint8_t)(more >> SYNC_LINE_LO_BITS));
	reg_fwr_rt(DTG_SYNC_DELAY_LINE_LINES, (uint8_t)more);
}

/* store_pic.words from address 0 on, written and read as one row of words */
static void store_geometry(void)
{
	store_bursts(MEM_IN_BURST_WORDS_FRAME);
	reg_wr(MEM_IN_LEVEL_REG, MEM_IN_LEVEL_LEVEL_FRAME);
	reg_wr(MEM_IN_BURSTS_HI_REG, (uint8_t)((uint16_t)LDIV.q >> MEM_LO_BITS));
	reg_wr(MEM_IN_BURSTS_REG, (uint8_t)LDIV.q);
	reg_wr(MEM_IN_BURST_REG, MEM_IN_BURST_WORDS_FRAME);
	reg_wr(MEM_IN_LAST_REG, (uint8_t)LDIV.n);
	reg_wr(MEM_IN_ADDR_SEL_REG, MEM_IN_ADDR_SEL_READY_ON | MEM_IN_ADDR_SEL_MN_ON);
	reg_wr(MEM_IN_START_H_REG, REG_FIELDS_OFF);
	reg_wr(MEM_IN_START_M_REG, REG_FIELDS_OFF);
	reg_wr(MEM_IN_START_L_REG, REG_FIELDS_OFF);
	reg_wr(MEM_IN_LINE_STEP_HI_REG, REG_FIELDS_OFF);
	reg_wr(MEM_IN_LINE_STEP_REG, REG_FIELDS_OFF);
	store_bursts(MEM_MAIN_BURST_WORDS_FRAME);
	reg_wr(MEM_MAIN_LEVEL_REG, MEM_MAIN_LEVEL_LEVEL_FRAME);
	reg_wr(MEM_MAIN_ADDR_SEL_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_BURSTS_HI_REG, (uint8_t)((uint16_t)LDIV.q >> MEM_LO_BITS));
	reg_wr(MEM_MAIN_BURSTS_REG, (uint8_t)LDIV.q);
	reg_wr(MEM_MAIN_BURST_REG, MEM_MAIN_BURST_WORDS_FRAME);
	reg_wr(MEM_MAIN_LAST_REG, (uint8_t)LDIV.n);
	reg_wr(MEM_MAIN_START_H_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_START_M_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_START_L_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_LINE_STEP_HI_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_LINE_STEP_REG, REG_FIELDS_OFF);
}

/* both sides run again, as they ran before store_stop(), the display side from another source */
static void store_start(uint8_t in, uint8_t out, uint8_t source)
{
	reg_wr(MEM_IN_CTRL_REG, in);
	reg_wr(MEM_MAIN_CTRL_REG, out);
	reg_fwr_rt(MEM_MAIN_CTRL_SOURCE, source);
	reg_fwr_name(MEM_MAIN_STATUS_DBUF_COMMIT, MEM_MAIN_STATUS_DBUF_COMMIT_COMMIT);
}

/* whole words of STORE_WORD_BITS for @lines lines of STORE_PIXEL_BITS a pixel */
static void store_words(uint16_t lines)
{
	LDIV.n = (uint32_t)store_pic.w * lines * STORE_PIXEL_BITS + (STORE_WORD_BITS - 1u);
	LDIV.d = STORE_WORD_BITS;
	long_div_far();
	store_pic.words = LDIV.q;
}

/* the write guard, see scaler_store_own(); @rate 0: off */
static void store_guard(uint32_t len, uint8_t rate)
{
	reg_wr(MEM_IN_GUARD_LEN_M_REG, (uint8_t)((uint16_t)len >> MEM_LO_BITS));
	reg_wr(MEM_IN_GUARD_LEN_L_REG, (uint8_t)len);
	reg_wr(MEM_IN_GUARD_RATE_REG, rate);
	reg_fwr_name(MEM_IN_GUARD_LINES_LINES, MEM_IN_GUARD_LINES_LINES_MARGIN);
	reg_wr(MEM_IN_GUARD_HI_REG, REG_FIELDS_OFF);
	reg_wr(MEM_IN_GUARD_AHEAD_REG,
	       (uint8_t)(STORE_FIFO_PIXELS / store_pic.w) + MEM_IN_GUARD_LINES_LINES_MARGIN);
	if (rate == 0u)
		reg_wr(MEM_IN_ONE_FRAME_REG, REG_FIELDS_OFF);
	else
		reg_wr(MEM_IN_ONE_FRAME_REG,
		       MEM_IN_ONE_FRAME_ONE_FRAME_ON | MEM_IN_ONE_FRAME_ONE_FRAME_MODE_ON |
			       reg_fval_rt(MEM_IN_ONE_FRAME_DHF_LEN,
					   (uint8_t)((uint16_t)(len >> MEM_LO_BITS) >>
						     MEM_LO_BITS)));
}

/* the chip merges the fields as they come in; it knows by itself which one it writes */
#define FIELDS_IN (MEM_IN_CTRL_CAPTURE_ON | MEM_IN_CTRL_MERGE_ON | MEM_IN_CTRL_VS_RESET_ON)
/*
 * the display side: the field before the one that comes in; with BLOCK_FREE the one that comes in,
 * but only out of the first (from both together it is the one or the other)
 */
#define FIELDS_OUT_LAST                                     \
	(MEM_MAIN_CTRL_DBUF_ON | MEM_MAIN_CTRL_DISPLAY_ON | \
	 reg_fval(MEM_MAIN_CTRL_SOURCE, STORE_SOURCE))
#define FIELDS_OUT_ONE  (FIELDS_OUT_LAST | MEM_MAIN_CTRL_BLOCK_FREE_ON)
#define FIELDS_OUT_BOTH (FIELDS_OUT_LAST | MEM_MAIN_CTRL_MERGE_ON)

/* the height of the scale-up and of its window: @up of struct scaler_fields, @lines read */
static void fields_height(const uint8_t XDATA *up, uint16_t lines)
{
	SU_WR(SCALER_SU_V_FACTOR_H, up[0]);
	SU_WR(SCALER_SU_V_FACTOR_M, up[1]);
	SU_WR(SCALER_SU_V_FACTOR_L, up[2]);
	SU_WR(SCALER_SU_V_COEF_INIT, up[3]);
	fifo_window(store_pic.w, lines);
	reg_wr(MEM_MAIN_LINES_HI_REG,
	       MEM_MAIN_LINES_HI_FRAME_MODE_LINE |
		       REG_VPUT(MEM_MAIN_LINES_HI_LINES_HI, lines >> MEM_LO_BITS));
	reg_wr(MEM_MAIN_LINES_REG, (uint8_t)lines);
}

/*
 * the half line of a bob out of the memory. The display side goes by the chip's field flag as
 * FIELD_INV turns it: with that on, the field that comes in takes the other sense than in the line
 * buffer, without it the same one; the field before always the opposite
 */
static uint8_t fields_sense(uint8_t show)
{
	uint8_t su = scaler_fields.su_ctrl;

	if (show != SCALER_SHOW_FIELD)
		su ^= SCALER_SU_CTRL_ODD_V_INV_MASK;
	if (store_pic.h != FIELD_OTHER_FIRST)
		su ^= SCALER_SU_CTRL_ODD_V_INV_MASK;
	return su;
}

/* bytes of a line, up to the next FIELD_PITCH; behind store_words() of one line */
#define LINE_BYTES() ((uint16_t)store_pic.words * FIELD_WORD_BYTES + (FIELD_PITCH - 1u))

/*
 * behind store_geometry() of one line: the end of a line and the way to the next one, on both
 * sides. Returns the bytes from line to line
 */
static uint16_t lines_geometry(void)
{
	uint16_t step = LINE_BYTES();
	uint8_t v;

	/* a last burst that is no multiple of these runs into the next line */
	v = reg_rd(MEM_IN_LAST_REG) + (FIELD_LAST_WORDS - 1u);
	v &= (uint8_t)~(FIELD_LAST_WORDS - 1u);
	reg_wr(MEM_IN_LAST_REG, v);
	/* a column address, no byte count: the rows from bit 9 on, the 16-bit words below */
	step &= (uint16_t)~(FIELD_PITCH - 1u);
	v = (uint8_t)(step >> FIELD_ROW_BITS) << 1;
	reg_wr(MEM_IN_LINE_STEP_HI_REG, v);
	reg_wr(MEM_MAIN_LINE_STEP_HI_REG, v);
	v = (uint8_t)(step >> 1);
	reg_wr(MEM_IN_LINE_STEP_REG, v);
	reg_wr(MEM_MAIN_LINE_STEP_REG, v);
	return step;
}

/* both sides run in lines, each with its own start for a picture from the last line up */
static void turn_geometry(void)
{
	uint32_t last = (uint32_t)lines_geometry() * (store_pic.h - 1u);
	uint8_t v = REG_VPUT(MEM_IN_LINES_HI_LINES_HI, store_pic.h >> MEM_LO_BITS);

	reg_wr(MEM_IN_LINES_HI_REG,
	       MEM_IN_LINES_HI_BANK_START_SEL_ON | MEM_IN_LINES_HI_FRAME_MODE_LINE | v);
	reg_wr(MEM_MAIN_LINES_HI_REG, MEM_MAIN_LINES_HI_FRAME_MODE_LINE | v);
	reg_wr(MEM_IN_ADDR_SEL_REG,
	       MEM_IN_ADDR_SEL_READY_ON | MEM_IN_ADDR_SEL_MN_ON | MEM_IN_ADDR_SEL_SEL_LAST);
	/* a column address as in lines_geometry() */
	reg_wr(MEM_IN_START_H_REG, (uint8_t)((uint16_t)(last >> MEM_LO_BITS) >> MEM_LO_BITS));
	v = (uint8_t)((uint16_t)last >> FIELD_ROW_BITS) << 1;
	reg_wr(MEM_IN_START_M_REG, v);
	last >>= 1;
	reg_wr(MEM_IN_START_L_REG, (uint8_t)last);
	/* the display side counts 16-bit words */
	reg_wr(MEM_MAIN_ADDR_SEL_REG, MEM_MAIN_ADDR_SEL_SEL_LAST);
	reg_wr(MEM_MAIN_START_H_REG, (uint8_t)((uint16_t)(last >> MEM_LO_BITS) >> MEM_LO_BITS));
	reg_wr(MEM_MAIN_START_M_REG, (uint8_t)((uint16_t)last >> MEM_LO_BITS));
	reg_wr(MEM_MAIN_START_L_REG, (uint8_t)last);
	/* the lines are turned round one by one on their way in */
	reg_wr(MEM_TURN_WIDTH_HI_REG, (uint8_t)(store_pic.w >> MEM_LO_BITS));
	reg_wr(MEM_TURN_WIDTH_REG, (uint8_t)store_pic.w);
	reg_wr(MEM_TURN_CTRL_REG, MEM_TURN_CTRL_TURN_ON | MEM_TURN_CTRL_CLK_ON);
}

/*
 * both sides run: the turning goes on last. Every frame is written and read the other way round
 * than the one before. A display frame that starts behind the input's V sync reads its first one
 * from the end, with @early one that starts before it from the start; the other way both meet in
 * the middle of the picture.
 * A field turned round takes the place of the other one of its frame, so the half line of its bob
 * has the other sense than in the line buffer
 */
static void store_turn_on(uint8_t early)
{
	uint8_t first = MEM_MAIN_TEST_TURN_FIRST_BACKWARD;

	if (early != 0u)
		first = MEM_MAIN_TEST_TURN_FIRST_FORWARD;
	reg_wr(MEM_MAIN_TEST_REG, first);
	reg_wr(MEM_IN_TEST_REG, MEM_IN_TEST_ROTATE_DBUF_ON);
	reg_wr(MEM_IN_CTRL_REG, reg_rd(MEM_IN_CTRL_REG) | MEM_IN_CTRL_ROTATE180_ON);
	scaler_fields.su_ctrl = reg_rd(SCALER_SU_CTRL_REG);
	if (scaler.field != SCALER_FIELD_OFF)
		reg_wr(SCALER_SU_CTRL_REG, scaler_fields.su_ctrl ^ SCALER_SU_CTRL_ODD_V_INV_MASK);
}

/* the line buffer's own values again, both sides stopped */
static void turn_leave(void)
{
	reg_wr(SCALER_SU_CTRL_REG, scaler_fields.su_ctrl);
	reg_wr(MEM_IN_TEST_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_TEST_REG, REG_FIELDS_OFF);
	reg_wr(MEM_TURN_CTRL_REG, MEM_TURN_CTRL_CLK_ON);
	reg_fwr_name(MEM_IN_LINES_HI_FRAME_MODE, MEM_IN_LINES_HI_FRAME_MODE_FRAME);
	reg_fwr_name(MEM_MAIN_LINES_HI_FRAME_MODE, MEM_MAIN_LINES_HI_FRAME_MODE_FRAME);
}

/* behind store_geometry() of one line: a block for each field, the bob of one field */
static void fields_geometry(void)
{
	uint8_t v = MEM_IN_LINES_HI_BANK_START_SEL_ON | MEM_IN_LINES_HI_FRAME_MODE_LINE |
		    REG_VPUT(MEM_IN_LINES_HI_LINES_HI, store_pic.h >> MEM_LO_BITS);

	if (store_pic.h != FIELD_OTHER_FIRST)
		v |= MEM_IN_LINES_HI_FIELD_INV_ON;
	reg_wr(MEM_IN_LINES_HI_REG, v);
	(void)lines_geometry();
	/*
	 * 4 MiB from one block to the other, the steps count 2048 bytes. The display side goes
	 * through four blocks: at this distance two and two of them are the same
	 */
	reg_wr(MEM_IN_BLOCK_STEP_HI_REG, MEM_IN_BLOCK_STEP_HI_STEP_FIELD);
	reg_wr(MEM_IN_BLOCK_STEP_REG, REG_FIELDS_OFF);
	reg_wr(MEM_IN_BLOCK2_H_REG, MEM_IN_BLOCK2_H_ADDR_FIELD);
	reg_wr(MEM_IN_BLOCK2_M_REG, REG_FIELDS_OFF);
	reg_wr(MEM_IN_BLOCK2_L_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_BLOCK_STEP_HI_REG, MEM_MAIN_BLOCK_STEP_HI_STEP_FIELD);
	reg_wr(MEM_MAIN_BLOCK_STEP_REG, REG_FIELDS_OFF);
	scaler_fields.su_ctrl = reg_rd(SCALER_SU_CTRL_REG);
	reg_wr(SCALER_SU_CTRL_REG, fields_sense(SCALER_SHOW_LAST));
	fields_height(scaler_fields.up[SCALER_SHOW_FIELD], store_pic.h);
}

/* the line buffer's own values again, both sides stopped */
static void fields_leave(void)
{
	fields_height(scaler_fields.up[SCALER_SHOW_FIELD], store_pic.h);
	reg_wr(SCALER_SU_CTRL_REG, scaler_fields.su_ctrl);
	reg_wr(SCALER_DBUF_CTRL_REG, REG_FIELDS_OFF);
	reg_wr(MEM_IN_BLOCK_STEP_HI_REG, REG_FIELDS_OFF);
	reg_wr(MEM_IN_BLOCK2_H_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_BLOCK_STEP_HI_REG, REG_FIELDS_OFF);
	reg_fwr_name(MEM_IN_LINES_HI_FIELD_INV, MEM_IN_LINES_HI_FIELD_INV_OFF);
	reg_fwr_name(MEM_IN_LINES_HI_FRAME_MODE, MEM_IN_LINES_HI_FRAME_MODE_FRAME);
	reg_fwr_name(MEM_MAIN_LINES_HI_FRAME_MODE, MEM_MAIN_LINES_HI_FRAME_MODE_FRAME);
	scaler_fields.on = 0u;
}

void scaler_fields_plan(uint8_t show, const struct scale_pass XDATA *up) BANKED
{
	uint8_t XDATA *v = scaler_fields.up[show];

	if (show == SCALER_SHOW_FIELD)
		scaler_fields.ready = 1u;
	if (!up->on[SCALE_V])
		scaler_fields.ready = 0u;
	v[0] = REG_VPUT(SCALER_SU_V_FACTOR_H_FACTOR, up->factor[SCALE_V] >> SUF_H_POS);
	v[1] = (uint8_t)(up->factor[SCALE_V] >> SUF_M_POS);
	v[2] = (uint8_t)up->factor[SCALE_V];
	v[3] = up->init[SCALE_V];
}

void scaler_fields_show(uint8_t show) BANKED
{
	uint16_t lines = store_pic.h;
	uint8_t su = fields_sense(show);
	uint8_t out = FIELDS_OUT_ONE;
	uint8_t height = SCALER_SHOW_FIELD;

	if (show == SCALER_SHOW_LAST) {
		out = FIELDS_OUT_LAST;
	} else if (show == SCALER_SHOW_BOTH) {
		lines <<= 1;
		su &= (uint8_t)~(SCALER_SU_CTRL_ODD_V_EN_MASK | SCALER_SU_CTRL_ODD_V_INV_MASK);
		out = FIELDS_OUT_BOTH;
		height = SCALER_SHOW_BOTH;
	}
	reg_wr(SCALER_DBUF_CTRL_REG, SCALER_DBUF_CTRL_IMD_DB_EN_ON);
	fields_height(scaler_fields.up[height], lines);
	reg_wr(SCALER_SU_CTRL_REG, su);
	reg_wr(MEM_MAIN_CTRL_REG, out);
	/* scaler and memory in one display frame: nothing may come between the two */
	__critical {
		reg_fwr_name(MEM_MAIN_STATUS_DBUF_COMMIT, MEM_MAIN_STATUS_DBUF_COMMIT_COMMIT);
		reg_wr(SCALER_DBUF_CTRL_REG,
		       SCALER_DBUF_CTRL_IMD_DB_EN_ON | SCALER_DBUF_CTRL_IMD_DB_READY_SET);
	}
}

uint8_t scaler_fields_shown(void) BANKED
{
	return reg_ftest(MEM_MAIN_STATUS_DBUF_COMMIT) == 0u ? 1u : 0u;
}

void scaler_fields_capture(uint8_t on) BANKED
{
	uint8_t in = on != 0u ? FIELDS_IN : REG_FIELDS_OFF;

	reg_wr(MEM_IN_CTRL_REG, in);
	reg_fwr_name(MEM_MAIN_STATUS_DBUF_COMMIT, MEM_MAIN_STATUS_DBUF_COMMIT_COMMIT);
}

uint8_t scaler_fields_block(void) BANKED
{
	return reg_frd(MEM_IN_STATUS_BLOCK);
}

uint8_t scaler_input_same(const uint8_t XDATA *six) BANKED
{
	uint8_t i;

	for (i = 0u; i < SCALER_CRC_LEN; i++) {
		if (reg_rd(SCALER_ICRC_0_REG + i) != six[i])
			return 0u;
	}
	return 1u;
}

/*
 * see spec/board/rtd2556t_97.md "Frame memory". Only with the display in step with the input: what
 * the display side has read ahead at the entry stays with it, right or wrong, and no later change
 * of the delay mends it. Delay, stop, clock, reset of the controller, sizes, start: in this order
 */
uint8_t scaler_store_in(uint8_t early) BANKED
{
	uint8_t fields = 0u;
	uint8_t turn = 0u;
	uint8_t in;
	uint8_t out;

	if (scaler_store_lead != 0u)
		return SCALER_STORE_THERE;
	if (SCALER_DEEP)
		return 0u;
	if (scaler_store == SCALER_STORE_TURN && early < SCALER_STORE_MUST)
		turn = 1u;
	/* turned, a field is a picture of its own: nothing puts two of them together then */
	if (scaler.field != SCALER_FIELD_OFF && turn == 0u) {
		if (scaler_fields.ready == 0u)
			return 0u;
		fields = 1u;
		store_words(1u);
	} else {
		if (scaler_store == 0u && early < SCALER_STORE_MUST)
			return 0u;
		store_words(store_pic.h);
	}
	/* a frame larger than the memory stays with the line buffer */
	if (store_pic.words > STORE_WORDS_MAX)
		return 0u;
	if (turn != 0u) {
		store_words(1u);
		/* its lines take whole pitches */
		if ((uint16_t)((LINE_BYTES() / FIELD_PITCH) * store_pic.h) > STORE_PITCHES_MAX)
			return 0u;
	}
	scaler_fields.on = fields;
	if (turn != 0u) {
		scaler_store_lead = STORE_TURNED;
	} else if (early == SCALER_STORE_PLACED) {
		scaler_store_lead = STORE_PLACED;
	} else {
		scaler_store_lead = (uint8_t)(STORE_AHEAD_PIXELS / store_pic.w) + STORE_AHEAD_LINES;
		if (fields != 0u)
			scaler_store_lead += STORE_AHEAD_FIELDS;
		store_delay(scaler_store_lead);
	}
	in = reg_rd(MEM_IN_CTRL_REG);
	out = reg_rd(MEM_MAIN_CTRL_REG);
	store_stop();
	reg_fwr(CLK_SYS_SEL_FIFO, STORE_FIFO_CLK);
	frame_mem_restart();
	store_geometry();
	if (fields != 0u) {
		fields_geometry();
		in = FIELDS_IN;
		out = FIELDS_OUT_LAST;
	}
	if (turn != 0u)
		turn_geometry();
	store_start(in, out, STORE_SOURCE);
	if (turn != 0u)
		store_turn_on(early);
	return 1u;
}

/* the same steps without a delay: nothing ties the display frame to the input's */
void scaler_store_own(uint32_t len, uint8_t rate, uint16_t top) BANKED
{
	uint8_t in = reg_rd(MEM_IN_CTRL_REG);
	uint8_t out = reg_rd(MEM_MAIN_CTRL_REG);

	scaler_store_lead = STORE_OWN;
	store_stop();
	reg_fwr(CLK_SYS_SEL_FIFO, STORE_FIFO_CLK);
	frame_mem_restart();
	store_words(store_pic.h);
	store_geometry();
	top -= STORE_READ_BEFORE;
	reg_wr(MEM_MAIN_READ_VSTART_HI_REG, (uint8_t)(top >> MEM_LO_BITS));
	reg_wr(MEM_MAIN_READ_VSTART_REG, (uint8_t)top);
	store_guard(len, rate);
	store_start(in, out | MEM_MAIN_CTRL_FRC_STYLE_ON, STORE_SOURCE);
}

/* see scaler_store_in(): the same way back */
uint8_t scaler_store_out(void) BANKED
{
	uint8_t was = 1u;
	uint8_t in;
	uint8_t out;

	if (scaler_store_lead == 0u)
		return 0u;
	in = reg_rd(MEM_IN_CTRL_REG);
	out = reg_rd(MEM_MAIN_CTRL_REG);
	store_stop();
	reg_fwr(CLK_SYS_SEL_FIFO, CHIP_FIFO_CLK_SEL_M2PLL);
	if (scaler_store_lead == STORE_OWN) {
		store_guard(0u, 0u);
		reg_wr(MEM_MAIN_READ_VSTART_HI_REG, REG_FIELDS_OFF);
		reg_wr(MEM_MAIN_READ_VSTART_REG, REG_FIELDS_OFF);
		out &= (uint8_t)~MEM_MAIN_CTRL_FRC_STYLE_MASK;
	} else if (scaler_store_lead == STORE_TURNED) {
		turn_leave();
		was = SCALER_STORE_TURN;
		in &= (uint8_t)~MEM_IN_CTRL_ROTATE180_MASK;
	} else if (scaler_store_lead != STORE_PLACED) {
		store_delay((uint16_t)0u - scaler_store_lead);
	}
	if (scaler_fields.on != 0u) {
		fields_leave();
		in = MEM_IN_CTRL_CAPTURE_ON | MEM_IN_CTRL_VS_RESET_ON;
		out = MEM_MAIN_CTRL_DISPLAY_ON;
	}
	store_start(in, out, CHIP_MEM_MAIN_SOURCE_CAPTURE);
	scaler_store_lead = 0u;
	return was;
}

void scaler_turn_stop(void) BANKED
{
	if (scaler_store_lead == STORE_TURNED)
		reg_wr(MEM_TURN_CTRL_REG, MEM_TURN_CTRL_CLK_ON);
}

/* the flags of both FIFOs of the frame memory start again at 0 */
void scaler_store_flags_clear(void) BANKED
{
	reg_wr(MEM_IN_FIFO_REG, MEM_IN_FIFO_CLEAR_MASK);
	reg_wr(MEM_MAIN_FIFO_REG, MEM_MAIN_FIFO_CLEAR_MASK);
	reg_wr(MEM_IN_FIFO_REG, REG_FIELDS_OFF);
	reg_wr(MEM_MAIN_FIFO_REG, REG_FIELDS_OFF);
}
#endif

#if CHIP_REGS_ANY_STATE
/* unit / phase_den (spec/video/scaler_coef.tsv): weight a V phase moves to the next line */
#define SD_V_STEP (SCALER_COEF_UNIT / SCALER_COEF_PHASE_DEN)

/* sd_coef_put() - one word into the port of the scale-down filter, low byte first */
static void sd_coef_put(uint16_t w)
{
	reg_wr(SCALER_SD_COEF_DATA_REG, LO8(w));
	reg_wr(SCALER_SD_COEF_DATA_REG, HI8(w));
}

/*
 * sd_coef_load() - both filter tables of the scale-down, which came up with two wrong rows in one
 * start: H = Silma's own 4-tap filter of the scale-up, V = linear between two
 * lines, phase p = p / SCALER_COEF_PHASE_DEN of a line; the chip mirrors the other half
 */
static void sd_coef_load(void)
{
	uint8_t i;

	reg_wr(SCALER_SD_COEF_CTRL_REG,
	       SCALER_SD_COEF_CTRL_WR_EN_ON | SCALER_SD_COEF_CTRL_WR_TABLE2_TABLE1);
	for (i = 0u; i < SCALER_COEF_TABLE_BYTES; i++)
		reg_wr(SCALER_SD_COEF_DATA_REG, scaler_coef_table[i]);
	reg_wr(SCALER_SD_COEF_CTRL_REG,
	       SCALER_SD_COEF_CTRL_WR_EN_ON | SCALER_SD_COEF_CTRL_WR_TABLE2_TABLE2);
	for (i = 0u; i < SCALER_COEF_PHASES; i++)
		sd_coef_put((uint16_t)i * SD_V_STEP);
	for (i = 0u; i < SCALER_COEF_PHASES; i++)
		sd_coef_put(SCALER_COEF_UNIT - (uint16_t)i * SD_V_STEP);
	reg_wr(SCALER_SD_COEF_CTRL_REG, REG_FIELDS_OFF);
}

/*
 * what the writes below leave as they find it, as loader/first_scale.c has it: the entries of the
 * scale-up port without a use here hold any value and an old one of them breaks the picture; the
 * line buffer's self-test can hold it black until its reset bit was 1 once, mem_geometry() takes
 * the bit away again. The low bits of the scale-down's start phases move a line
 * to the next row of the filter and come up in another state too
 */
static void scaling_known(void)
{
	uint8_t i;

	reg_wr(SCALER_SD_CTRL_REG, REG_FIELDS_OFF);
	sd_coef_load();
	SD_WR(SCALER_SD_V_INIT_M, REG_FIELDS_OFF);
	SD_WR(SCALER_SD_V_INIT_L, REG_FIELDS_OFF);
	SD_WR(SCALER_SD_H_INIT_M, REG_FIELDS_OFF);
	SD_WR(SCALER_SD_H_INIT_L, REG_FIELDS_OFF);
	SD_WR(SCALER_SD_H_INIT_H, REG_FIELDS_OFF);
	reg_wr(SCALER_SU_CTRL_REG, REG_FIELDS_OFF);
	for (i = 0u; i <= SCALER_SU_IDX_IDX_MASK; i++)
		su_wr(i, REG_FIELDS_OFF);
	reg_wr(MEM_IN_TEST_REG, MEM_IN_TEST_BIST_RESET_ON);
	reg_wr(MEM_MAIN_PIXELS_HI_REG, REG_FIELDS_OFF);
	reg_wr(MEM_IN_LINES_HI_REG, MEM_IN_LINES_HI_FRAME_MODE_FRAME);
	reg_wr(MEM_MAIN_LINES_HI_REG, MEM_MAIN_LINES_HI_FRAME_MODE_FRAME);
	reg_wr(MEM_MAIN_STATUS_REG, REG_FIELDS_OFF);
}
#else
#define scaling_known() ((void)0)
#endif

/*
 * the scaling passes, see seq/disp_bypass.tsv steps 3-52 (scaled:
 * seq/disp_scale.tsv)
 */
void scaler_scaling(const struct scale_pass XDATA *down, const struct scale_pass XDATA *up) BANKED
{
#if SILMA_FRAMEMEM
	(void)scaler_store_out();
	store_pic.w = down->size[SCALE_H];
	store_pic.h = down->size[SCALE_V];
#endif
	/* the self-test of the line buffer takes its reset only with the buffer's clock on */
	if (CHIP_REGS_ANY_STATE)
		reg_fwr(CLK_SYS_SEL_FIFO, CHIP_FIFO_CLK_SEL_M2PLL);
	scaling_known();
	sd_load(down);
	su_load(up);
	fifo_window(down->size[SCALE_H], down->size[SCALE_V]);
	mem_geometry(down->size[SCALE_H], down->size[SCALE_V]);
	/* : frame-rate sync off, the other bits kept */
	DTG_FWR_NAME(DTG_FRAME_RATE_CTRL_RATE_SYNC, DTG_FRAME_RATE_CTRL_RATE_SYNC_OFF);
	/* FIFO clock from M2PLL, bit 2 kept (M1A.SYSCLK) */
	reg_fwr(CLK_SYS_SEL_FIFO, CHIP_FIFO_CLK_SEL_M2PLL);
}

/*
 * the sync delay of a bob field (seq/disp_sync_delay.tsv steps 19-21): two
 * delays half an input line apart, split by disp_sync_bob(); the progressive path below stays
 * as it was (the second delay 0)
 */
static uint8_t sync_delay_bob(uint16_t lines, uint16_t rest)
{
	uint16_t n16;

	if (disp_sync_bob(lines, rest, scaler.ih_total, &scaler.bob) != E_OK)
		return E_ARG;
	reg_fwr_name(DTG_SYNC_CTRL_LINE_SKIP, DTG_SYNC_CTRL_LINE_SKIP_ON);
	reg_fwr_rt(DTG_SYNC_DELAY_LINE_HI_LINES_HI,
		   (uint8_t)(scaler.bob.lines >> SYNC_LINE_LO_BITS));
	reg_fwr_rt(DTG_SYNC_DELAY_LINE_LINES, (uint8_t)scaler.bob.lines);
	/*
	 * first field: steps (count - 1, floor 0) and single clocks; the remainder is below 1.5
	 * lines, so the count fits 10 bits for any capture H total (its field is narrower)
	 */
	n16 = scaler.bob.rest[SYNC_FIELD_1] / SYNC_CLK_STEP;
	if (n16 != 0u)
		n16--;
	reg_fwr_rt(DTG_SYNC_DELAY_16CLK_HI_CLK16_1_HI, (uint8_t)(n16 >> SYNC_N16_LO_BITS));
	reg_fwr_rt(DTG_SYNC_DELAY_16CLK_CLK16_1, (uint8_t)n16);
	reg_fwr_rt(DTG_SYNC_DELAY_FINE_CLK1,
		   (uint8_t)(scaler.bob.rest[SYNC_FIELD_1] % SYNC_CLK_STEP));
	/* the other field, half an input line earlier */
	n16 = scaler.bob.rest[SYNC_FIELD_2] / SYNC_CLK_STEP;
	if (n16 != 0u)
		n16--;
	reg_wr(DTG_SYNC_DELAY_16CLK_2_REG, (uint8_t)n16);
	reg_fwr_rt(DTG_SYNC_DELAY_16CLK_HI_CLK16_2_HI, (uint8_t)(n16 >> SYNC_N16_LO_BITS));
	reg_fwr_rt(DTG_SYNC_DELAY_FINE_CLK2,
		   (uint8_t)(scaler.bob.rest[SYNC_FIELD_2] % SYNC_CLK_STEP));
	return E_OK;
}

/* the sync delay, see seq/disp_sync_delay.tsv */
uint8_t scaler_sync_delay(uint32_t input_clocks) BANKED
{
	uint16_t lines;
	uint16_t rest;
	uint16_t n16;

	if (scaler.ih_total == 0u)
		return E_ORDER; /* no capture window yet: no line length */
	/* whole lines and the clocks left over, one long division (lib/long_div.h) */
	LDIV.n = input_clocks;
	LDIV.d = scaler.ih_total;
	long_div_far();
	if (LDIV.q > SYNC_LINES_MAX)
		return E_ARG;
	lines = (uint16_t)LDIV.q;
	rest = (uint16_t)LDIV.n;
	if (POLICY_BOB && scaler.field != SCALER_FIELD_OFF)
		return sync_delay_bob(lines, rest);
	n16 = rest / SYNC_CLK_STEP;
	rest -= n16 * SYNC_CLK_STEP;
	/*
	 * P00.41: the register holds the 16-clock count - 1, floor 0 (
	 * N30 5284 clocks -> 64 steps, register
	 * 0x3F)
	 */
	if (n16 != 0u)
		n16--;
	/* line skip on */
	reg_fwr_name(DTG_SYNC_CTRL_LINE_SKIP, DTG_SYNC_CTRL_LINE_SKIP_ON);
	/* lines */
	reg_fwr_rt(DTG_SYNC_DELAY_LINE_HI_LINES_HI, (uint8_t)(lines >> SYNC_LINE_LO_BITS));
	reg_fwr_rt(DTG_SYNC_DELAY_LINE_LINES, (uint8_t)lines);
	/* 16-clock steps; the even-field count stays 0 (progressive) */
	reg_fwr_rt(DTG_SYNC_DELAY_16CLK_HI_CLK16_1_HI, (uint8_t)(n16 >> SYNC_N16_LO_BITS));
	reg_fwr_rt(DTG_SYNC_DELAY_16CLK_CLK16_1, (uint8_t)n16);
	reg_wr(DTG_SYNC_DELAY_16CLK_2_REG, REG_FIELDS_OFF);
	/* single clocks */
	reg_fwr_rt(DTG_SYNC_DELAY_FINE_CLK1, (uint8_t)rest);
	return E_OK;
}

/* bob of an interlaced field, see seq/disp_scale.tsv steps 33-38 */
void scaler_field(uint8_t field) BANKED
{
	/* plain bytes, no bool temporaries (SDCC bit area) */
	uint8_t su = 0u;
	uint8_t tune = 0u;
	uint8_t detect = 0u;

	scaler.field = field;
	if (POLICY_BOB)
		field &= (uint8_t)~SCALER_FIELD_FLIP;
	if (field != SCALER_FIELD_OFF) {
		su = SCALER_SU_CTRL_ODD_V_EN_MASK;
		tune = DTG_SYNC_CTRL_ODD_TUNE_EN_MASK;
	}
	/* the compensation sense follows the latch that saw the field */
	if (field == SCALER_FIELD_MAC) {
		su |= SCALER_SU_CTRL_ODD_V_INV_MASK;
		tune |= DTG_SYNC_CTRL_ODD_TUNE_INV_MASK;
	}
	if (field == SCALER_FIELD_CAPTURE)
		detect = SCALER_CAP_ODD_CTRL_ODD_DETECT_MASK;
	if (POLICY_BOB && (scaler.field & SCALER_FIELD_FLIP) != 0u) {
		su ^= SCALER_SU_CTRL_ODD_V_INV_MASK;
		tune ^= DTG_SYNC_CTRL_ODD_TUNE_INV_MASK;
	}
	/* the delay of measure_field_delay() goes with the field */
	if (POLICY_BOB && field == SCALER_FIELD_OFF) {
		reg_fwr(SCALER_CAP_ODD_CTRL_ODD_DELAY_EN, REG_FIELDS_OFF);
		reg_fwr(SCALER_CAP_ODD_CTRL_ODD_DELAY_INV, REG_FIELDS_OFF);
	}
	reg_upd(SCALER_SU_CTRL_REG, SCALER_SU_CTRL_ODD_V_EN_MASK | SCALER_SU_CTRL_ODD_V_INV_MASK,
		su);
	reg_upd(SCALER_CAP_ODD_CTRL_REG, SCALER_CAP_ODD_CTRL_ODD_DETECT_MASK, detect);
	reg_upd(DTG_SYNC_CTRL_REG, DTG_SYNC_CTRL_ODD_TUNE_EN_MASK | DTG_SYNC_CTRL_ODD_TUNE_INV_MASK,
		tune);
	if (field == SCALER_FIELD_OFF) { /* no second delay left from an interlaced input (37-38) */
		reg_fwr(DTG_SYNC_DELAY_16CLK_HI_CLK16_2_HI, REG_FIELDS_OFF);
		reg_fwr(DTG_SYNC_DELAY_FINE_CLK2, REG_FIELDS_OFF);
	}
}

static void dtg_wr16(uint8_t hi_index, uint8_t lo_index, uint16_t v)
{
	dtg_wr(hi_index, (uint8_t)(v >> DTG_LO_BITS));
	dtg_wr(lo_index, (uint8_t)v);
}

/* scaler_free_run_total() body, called directly in this file (no bank trampoline round trip) */
static void free_run_total(uint16_t dv_total)
{
	/* free-run DV total, see seq/disp_timing.tsv steps 27-28, 30-31 */
	dtg_wr16(DTG_FREE_RUN_DV_TOTAL_HI_INDEX, DTG_FREE_RUN_DV_TOTAL_INDEX, dv_total);
}

/* the display timing, see seq/disp_timing.tsv steps 3-28 */
void scaler_display_timing(const struct scaler_timing XDATA *t) BANKED
{
	uint16_t dh_total_reg;

	/* the caller's plan keeps dh_total >= the panel width (kernel-doc): no underflow */
	dh_total_reg = t->dh_total - CHIP_DTG_DH_TOTAL_REG_OFS;
	/* H sync, background and active window */
	dtg_wr(DTG_DH_SYNC_END_INDEX, t->h_sync);
	dtg_wr16(DTG_DH_BG_START_HI_INDEX, DTG_DH_BG_START_INDEX, t->bg.h_start);
	dtg_wr16(DTG_DH_BG_END_HI_INDEX, DTG_DH_BG_END_INDEX, t->bg.h_start + t->bg.width);
	dtg_wr16(DTG_DH_ACT_START_HI_INDEX, DTG_DH_ACT_START_INDEX, t->act.h_start);
	dtg_wr16(DTG_DH_ACT_END_HI_INDEX, DTG_DH_ACT_END_INDEX, t->act.h_start + t->act.width);
	/* V sync, background and active window */
	dtg_wr(DTG_DV_SYNC_END_INDEX, t->v_sync);
	dtg_wr16(DTG_DV_BG_START_HI_INDEX, DTG_DV_BG_START_INDEX, t->bg.v_start);
	dtg_wr16(DTG_DV_BG_END_HI_INDEX, DTG_DV_BG_END_INDEX, t->bg.v_start + t->bg.height);
	dtg_wr16(DTG_DV_ACT_START_HI_INDEX, DTG_DV_ACT_START_INDEX, t->act.v_start);
	dtg_wr16(DTG_DV_ACT_END_HI_INDEX, DTG_DV_ACT_END_INDEX, t->act.v_start + t->act.height);
	/* DH total and the fixed last line, both DH - 4 */
	dtg_wr16(DTG_DH_TOTAL_HI_INDEX, DTG_DH_TOTAL_INDEX, dh_total_reg);
	dtg_wr16(DTG_FIXED_LAST_LINE_HI_INDEX, DTG_FIXED_LAST_LINE_INDEX, dh_total_reg);
	/* watchdog DV total, free-run DV total */
	dtg_wr16(DTG_DV_TOTAL_HI_INDEX, DTG_DV_TOTAL_INDEX, t->wd_dv_total);
	free_run_total(t->fr_dv_total);
}

void scaler_free_run_total(uint16_t dv_total) BANKED
{
	free_run_total(dv_total);
}

/* frame sync, see seq/disp_fsync.tsv steps 21-22 */
void scaler_frame_sync(bool on) BANKED
{
	if (on) {
		/* follow the input frame, output and timing on, force off */
		reg_upd(DTG_CTRL_REG,
			DTG_CTRL_FORCE_EN_MASK | DTG_CTRL_FRAME_SYNC_EN_MASK |
				DTG_CTRL_DOUT_EN_MASK | DTG_CTRL_DTIME_EN_MASK,
			DTG_CTRL_FORCE_EN_OFF | DTG_CTRL_FRAME_SYNC_EN_ON | DTG_CTRL_DOUT_EN_ON |
				DTG_CTRL_DTIME_EN_ON);
	} else {
		/* free run at the present clock and background forced, one write */
		reg_upd(DTG_CTRL_REG,
			DTG_CTRL_FORCE_EN_MASK | DTG_CTRL_FORCE_BG_EN_MASK |
				DTG_CTRL_FRAME_SYNC_EN_MASK,
			DTG_CTRL_FORCE_EN_ON | DTG_CTRL_FORCE_BG_EN_ON |
				DTG_CTRL_FRAME_SYNC_EN_OFF);
	}
}

void scaler_background(bool forced) BANKED
{
	/* off: seq/disp_fsync.tsv step 36; on is the input-event write of svc_disp */
	if (forced)
		reg_fwr_name(DTG_CTRL_FORCE_BG_EN, DTG_CTRL_FORCE_BG_EN_ON);
	else
		reg_fwr_name(DTG_CTRL_FORCE_BG_EN, DTG_CTRL_FORCE_BG_EN_OFF);
}

void scaler_double_buffer(bool on) BANKED
{
	/*
	 * see seq/disp_fsync.tsv steps 8-10: off = both bytes 0; on = immediate double
	 * buffer enable
	 */
	reg_wr(SCALER_DBUF_CTRL_REG, REG_FIELDS_OFF);
	reg_wr(SCALER_DBUF_SEL_REG, REG_FIELDS_OFF);
	if (on)
		reg_wr(SCALER_DBUF_CTRL_REG, SCALER_DBUF_CTRL_IMD_DB_EN_ON);
}

void scaler_double_buffer_ready(bool ready) BANKED
{
	uint8_t v = SCALER_DBUF_CTRL_IMD_DB_EN_ON;

	if (ready)
		v |= SCALER_DBUF_CTRL_IMD_DB_READY_SET;
	reg_wr(SCALER_DBUF_CTRL_REG, v);
}

void scaler_faults_clear(void) BANKED
{
	/*
	 * see seq/disp_fsync.tsv steps 17-18: every latched fault, then the DVS timeout
	 * flag. P00.0C is written whole (one byte write): its watchdog
	 * enables go to 0, so the clear also disarms the display watchdog; scaler_watchdog_arm()
	 * arms it again.
	 */
	reg_wr(SCALER_FAULT_STATUS_REG, SCALER_FAULT_STATUS_W1C_MASK);
	/*
	 * the on-line range flags too (key P16.16, the clear in seq/disp_fsync.tsv step
	 * 29): scaler_faults() reports them, so a tune after a glitch must start without them.
	 * (N60 quiet): without this clear every hold retry failed on the latched range flag (fault
	 * byte 0x04) for 25-90 s; only a receiver lock (seq/rx_irq_route.tsv step 6)
	 * cleared it.
	 */
	reg_wr(MEAS_ONLINE_IRQ_RANGE_REG, MEAS_ONLINE_IRQ_RANGE_W1C_MASK);
	reg_wr(DTG_WDOG_CTRL_REG, DTG_WDOG_CTRL_DVS_TIMEOUT_FLAG_CLEAR);
	scaler.wd_armed = false;
}

/* the body of scaler_faults(), called directly inside this file (no bank trampoline round trip) */
static uint8_t faults_read(void)
{
	uint8_t status;
	uint8_t faults;

	/*
	 * see seq/disp_fsync.tsv step 19: FIFO under / overflow and input sync errors;
	 * on-line measure range
	 */
	status = reg_rd(SCALER_FAULT_STATUS_REG);
	faults = SCALER_FAULT_NONE;
	if (status & FAULT_FIFO_BITS)
		faults |= SCALER_FAULT_FIFO;
	if (status & FAULT_SYNC_BITS)
		faults |= SCALER_FAULT_INPUT_SYNC;
	if (reg_rd(MEAS_ONLINE_IRQ_RANGE_REG) & (MEAS_ONLINE_IRQ_RANGE_W1C_MASK ^ RANGE_FAULT_OFF))
		faults |= SCALER_FAULT_RANGE;
	return faults;
}

uint8_t scaler_faults(void) BANKED
{
	return faults_read();
}

static void input_watch_off(void)
{
	/*
	 * see seq/disp_fsync.tsv steps 25-27: on-line measure range / overflow / V sync
	 * timeout -> watchdog, off
	 */
	reg_wr(MEAS_ONLINE_WDOG_RANGE_REG, REG_FIELDS_OFF);
	reg_wr(MEAS_ONLINE_WDOG_OVF_REG, REG_FIELDS_OFF);
	reg_wr(MEAS_VS_TIMEOUT_CTRL_REG, REG_FIELDS_OFF);
}

void scaler_watchdog_disarm(void) BANKED
{
	/*
	 * see seq/disp_fsync.tsv step 5: whole byte, before the background is forced
	 * (rule M1B.WDOG)
	 */
	reg_wr(DTG_WDOG_CTRL_REG, REG_FIELDS_OFF);
	input_watch_off();
	scaler.wd_armed = false;
}

void scaler_watchdog_arm(void) BANKED
{
	/* see seq/disp_fsync.tsv steps 24-34: disarmed, every latched flag cleared */
	reg_wr(DTG_WDOG_CTRL_REG, DTG_WDOG_CTRL_DVS_TIMEOUT_FLAG_CLEAR);
	input_watch_off();
	reg_wr(SCALER_FAULT_STATUS_REG, SCALER_FAULT_STATUS_W1C_MASK);
	reg_wr(MEAS_ONLINE_IRQ_RANGE_REG, MEAS_ONLINE_IRQ_RANGE_W1C_MASK);
	reg_wr(MEAS_ONLINE_STATUS_REG, MEAS_ONLINE_STATUS_W1C_MASK);
#if CHIP_RX_LOST_LINE
	if (scaler_loose != 0u) {
		scaler.wd_armed = true; /* a trip of before is still told */
		return;
	}
#endif
	/* a fault forces free run + background in hardware */
	reg_wr(DTG_WDOG_CTRL_REG, DTG_WDOG_CTRL_INPUT_SYNC_ERR_ON | DTG_WDOG_CTRL_DVS_TIMEOUT_ON |
					  DTG_WDOG_CTRL_FIFO_ERR_ON | DTG_WDOG_CTRL_FREE_RUN_ON |
					  DTG_WDOG_CTRL_BACKGROUND_ON);
	/* input watch on */
	reg_wr(MEAS_ONLINE_WDOG_RANGE_REG,
	       (MEAS_ONLINE_WDOG_RANGE_HS_RANGE_ON | MEAS_ONLINE_WDOG_RANGE_VS_RANGE_ON |
		MEAS_ONLINE_WDOG_RANGE_HS_PULSE_RANGE_ON) ^
		       RANGE_ARM_OFF);
	reg_wr(MEAS_ONLINE_WDOG_OVF_REG,
	       MEAS_ONLINE_WDOG_OVF_VS_OVF_A_ON | MEAS_ONLINE_WDOG_OVF_HS_OVF_A_ON);
	reg_wr(MEAS_VS_TIMEOUT_CTRL_REG, MEAS_VS_TIMEOUT_CTRL_VS_TIME_OUT_WD_EN_ON);
	scaler.wd_armed = true;
}

#if CHIP_RX_LOST_LINE
void scaler_watchdog_loosen(void) BANKED
{
	if (scaler.wd_armed) { /* stays true: scaler_watchdog_tripped() */
		reg_wr(DTG_WDOG_CTRL_REG, DTG_WDOG_CTRL_DVS_TIMEOUT_FLAG_CLEAR);
		input_watch_off();
	}
	scaler_loose = 1u;
}
#endif

bool scaler_watchdog_tripped(void) BANKED
{
	/*
	 * an armed watchdog takes the frame sync off and forces the background, and a fault flag is
	 * up at once or within 3 ms (seq/disp_fsync.tsv step 31)
	 */
#if SILMA_FRAMEMEM
	/*
	 * the chip took the frame sync off and forced the background, for good, and no fault flag
	 * tells it. A free run of our own has the force bit on
	 */
	if (scaler.wd_armed &&
	    (reg_rd(DTG_CTRL_REG) & (DTG_CTRL_FRAME_SYNC_EN_MASK | DTG_CTRL_FORCE_EN_MASK)) == 0u)
		return true;
#endif
#if CHIP_RX_LOST_LINE
	if (scaler_loose != 0u) /* the flags alone take nothing away */
		return false;
#endif
	return scaler.wd_armed && faults_read() != SCALER_FAULT_NONE;
}
