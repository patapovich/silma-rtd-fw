// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Timing measure of the scaler input (seq/rx_measure.tsv). Runs of plain registers are
 * step tables (seq/tables.tsv meas_front, meas_stop, meas_go, meas_win_h, meas_win_v,
 * generated into chip/rl6492/seq_tables.c); the run-time source byte, the W1C V sync flag, the
 * two-write start of the boundary search and the result reads are here by field name. No verb
 * waits: the service keeps the time (MEASURE_RESET_MS, MEASURE_TIMEOUT_MS, the V sync timeouts).
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "chip_seq.h"
#include "hal/reg.h"
#include "ip/measure/measure.h"
#include "lib/hdmi2_image.h"
#include "lib/input_image.h"
#include "lib/long_div.h"
#include "lib/seq.h"

/* one-bit fields; MEAS_NONE = no bit of the byte set */
#define MEAS_OFF  0u
#define MEAS_ON   1u
#define MEAS_NONE 0u

/* no automatic V delay of the capture while the boundary search runs */
#define MEAS_AUTO_VS_DLY_NONE 0u

/* the result is read after two input V syncs */
#define MEAS_VSYNCS MEASURE_VSYNC_COUNT

/*
 * The error flags of the off-line measure (
 * seq/rx_measure.tsv) (V sync timeout, V / H overflow) must all read 0. The digital overflows
 * tell of a data enable cut short: H total and active height then stay wrong, the same in every
 * result, until the measure is stopped (seen on an RTD2556T;
 * belief: the RL6492 does the same).
 * The half timeout flag is no error: the frame is longer than half the measure timeout (computed:
 * 47.8 ms, 20.9 Hz) and the counts are valid. Taken as an error it kept a
 * 20 Hz input in an endless measure, with no picture and no card.
 */
#define MEAS_ERRORS                                                                        \
	(MEAS_OFFLINE_ERRORS_VS_TIME_OUT_MASK | MEAS_OFFLINE_ERRORS_V_OVER_FLOW_A_MASK |   \
	 MEAS_OFFLINE_ERRORS_H_OVER_FLOW_A_MASK | MEAS_OFFLINE_ERRORS_V_OVER_FLOW_D_MASK | \
	 MEAS_OFFLINE_ERRORS_H_OVER_FLOW_D_MASK)

/* unit conversion of the measure clock to clocks per 0.1 Hz of V rate */
#define MEAS_DHZ_PER_KHZ 10000UL /* unit 0.1 Hz, 1 kHz = 10000 of it */

/* phases of measure_poll (numbering) */
#define MEAS_PH_IDLE   0u
#define MEAS_PH_RESET  1u /* stopped, MEASURE_RESET_MS not yet over */
#define MEAS_PH_SYNC   2u /* started, counting input V syncs */
#define MEAS_PH_RESULT 3u /* waiting for the result bit */

static struct {
	struct seq_ctx seq;
	uint8_t phase;
	uint8_t vsyncs; /* input V syncs seen since the last arm */
	bool armed;     /* the V sync flag read 0 after its clear */
	bool online_go; /* measure_watch_start() ran, the on-line start step is due */
} XDATA meas;

/*
 * the latched input V sync flag. The main capture gives none for the analog input before its window
 * is set, and the window needs this measure: there the flag is the one of that input's own capture
 * stage, in front of the measure (spec/vga/README.md "From nothing to a picture", the
 * frame measure)
 */
#if SILMA_VGA_IN
static bool meas_v_flag(void)
{
	if (reg_frd(MEAS_OFFLINE_SOURCE_SOURCE) == MEASURE_SRC_VGA)
		return reg_ftest(VGA_CAP_FLAGS_VS) != 0u;
	return reg_frd(SYS_STATUS1_IVS_START) != MEAS_OFF;
}

static void meas_v_clear(void)
{
	if (reg_frd(MEAS_OFFLINE_SOURCE_SOURCE) == MEASURE_SRC_VGA)
		reg_clear(VGA_CAP_FLAGS_VS);
	else
		reg_clear(SYS_STATUS1_IVS_START);
}
#else
#define meas_v_flag()  (reg_frd(SYS_STATUS1_IVS_START) != MEAS_OFF)
#define meas_v_clear() reg_clear(SYS_STATUS1_IVS_START)
#endif

/* clear the latched input V sync flag and count from 0 */
static void meas_vsync_arm(void)
{
	meas_v_clear();
	meas.vsyncs = 0u;
	meas.armed = false;
}

/*
 * (key P00.03.ivs_start): one look at the
 * latched input V sync flag. A flag counts only after it read 0 once since its clear (a flag still
 * 1 right after the clear is not a new V sync). True when MEAS_VSYNCS have been seen.
 */
static bool meas_vsync_seen(void)
{
	bool flag = meas_v_flag();

	if (!meas.armed) {
		if (flag)
			meas_v_clear();
		else
			meas.armed = true;
	} else if (flag) {
		meas_v_clear();
		meas.armed = false;
		meas.vsyncs++;
	}
	return meas.vsyncs >= MEAS_VSYNCS;
}

/* a result word: the high bits of the field in hi, bits 7:0 in lo */
static uint16_t meas_word(uint8_t hi, uint8_t lo)
{
	return (uint16_t)(((uint16_t)hi << 8) | lo);
}

/* a count of the off-line measure: the register value + 1 */
static uint16_t meas_count(uint8_t hi, uint8_t lo)
{
	return meas_word(hi, lo) + 1u;
}

/* does the receiver reach clocks that need the halved path */
#define MEAS_HAS_FAST (CHIP_TMDS_RATE_MAX_100KHZ > CHIP_MEAS_DIV2_100KHZ)

/*
 * a width in pixels: the halved path counts two pixels a clock, the line period stays
 */
static uint16_t meas_pixels(uint16_t n)
{
	if (MEAS_HAS_FAST && reg_frd(MEAS_OFFLINE_SOURCE_CLK_PATH_DIV2) != MEAS_OFF)
		n <<= 1;
	return n;
}

/*
 * The sync widths of @t are one phase as measured, H in measure clock counts. A negative sync
 * measures its long phase (keys P30.0A-P30.0D: H 1863 of 1892 counts, V
 * 1540 of 1545 lines): keep the pulse. H scaled to pixels by the long division (few quotient bits,
 * lib/long_div.h).
 */
static void meas_h_pulse(struct video_timing XDATA *t)
{
	uint16_t n = t->h_period;

	LDIV.d = n;
	n = video_sync_pulse(t->h_sync, n);
	LDIV.n = (uint32_t)n * t->h_total;
	long_div_far();
	n = (uint16_t)LDIV.q;
	t->h_sync = n;
}

static void meas_v_pulse(struct video_timing XDATA *t)
{
	uint16_t n = video_sync_pulse(t->v_sync, t->v_total);

	t->v_sync = n;
}

/*
 * a second HDMI connector (port D3 of the RL6432): the front's table chose the receiver of the
 * first one. Its width comes out one pixel short (1919 of 1920), so an odd one is
 * one too few; the first receiver counts right, and an odd width of it is the source's own
 */
#if HDMI2_IMAGE
#define MEAS_ODD         1u
#define MEAS_IS_SECOND() (reg_frd(MEAS_OFFLINE_SOURCE_SOURCE) == MEAS_OFFLINE_SOURCE_SOURCE_HDMI_D3)
static void meas_front_second(uint8_t source)
{
	if ((source & MEASURE_SRC_PORT) == MEASURE_SRC_HDMI2)
		reg_fwr_name(SCALER_FMTCONV_IN_SEL_PATH0_INPUT,
			     SCALER_FMTCONV_IN_SEL_PATH0_INPUT_HDMI_D3);
}

#define meas_width_lost(n) (MEAS_IS_SECOND() ? ((n) & MEAS_ODD) : 0u)
#else
#define meas_front_second(source) ((void)(source))
#define meas_width_lost(n)        ((n) & 0u)
#endif

#if SILMA_DP
void measure_input_dp(void) BANKED
{
	(void)seq_play(seq_meas_front, &meas.seq);
	/* the clock gate the front's table closes: open for this receiver, as after a reset */
	reg_fwr(SCALER_FMTCONV_FIFO_CTRL_CLK_GATING_DPTX, MEAS_ON);
}
#endif

/**
 * measure_start() - set up the capture input front and stop the off-line measure
 * @source: MEASURE_SRC_HDMI, or'ed with MEASURE_SRC_FAST above CHIP_MEAS_DIV2_100KHZ
 *
 * See seq/rx_measure.tsv (the sync inversion is a MAC write: the service calls
 * hdmirx_mac_sync_invert() just before). The measure starts with the first measure_poll(),
 * which the service calls no sooner than MEASURE_RESET_MS later (the measure reset time).
 * Context: main.
 */
void measure_start(uint8_t source)
{
	(void)REG_CONST_CHECK(MEASURE_SRC_PORT != MEAS_OFFLINE_SOURCE_SOURCE_MASK);
	(void)seq_play(seq_meas_front, &meas.seq); /* capture input front */
	/* clock path halved for a fast input (key P30.00) */
	if (source & MEASURE_SRC_FAST)
		reg_fwr(MEAS_OFFLINE_SOURCE_CLK_PATH_DIV2, MEAS_ON);
	else
		reg_fwr(MEAS_OFFLINE_SOURCE_CLK_PATH_DIV2, MEAS_OFF);
	reg_fwr_rt(MEAS_OFFLINE_SOURCE_SOURCE, source & MEASURE_SRC_PORT);
	meas_front_second(source);
	(void)seq_play(seq_meas_stop, &meas.seq); /* stop the off-line measure */
	meas.phase = MEAS_PH_RESET;
}

#if SILMA_VGA_IN
void measure_input_vga(void) BANKED
{
	measure_start(MEASURE_SRC_VGA);
	/* the front's table chose the digital receivers */
	reg_wr(SCALER_FMTCONV_IN_SEL_REG, SCALER_FMTCONV_IN_SEL_PATH0_INPUT_VGA);
}
#endif

/**
 * measure_poll() - advance the off-line measure by one look
 *
 * See seq/rx_measure.tsv. The first call starts the continuous measure, then two input
 * V syncs are counted, then the result bit is awaited (it reads 0 when the result is ready); any of
 * the error flags (MEAS_ERRORS) gives MEASURE_ERROR. After MEASURE_DONE the next calls count two
 * new V syncs and give the next result of the running measure. The service gives up after
 * MEASURE_WAIT_MS (E_MEAS). Context: main, MEASURE_RESET_MS or more after measure_start().
 *
 * Return: MEASURE_DONE, MEASURE_BUSY (call again) or MEASURE_ERROR.
 */
uint8_t measure_poll(void)
{
	switch (meas.phase) {
	case MEAS_PH_RESET:
		(void)seq_play(seq_meas_go, &meas.seq); /* start the continuous measure */
		meas_vsync_arm();
		meas.phase = MEAS_PH_SYNC;
		return MEASURE_BUSY;
	case MEAS_PH_SYNC:
		if (!meas_vsync_seen())
			return MEASURE_BUSY;
		meas.phase = MEAS_PH_RESULT;
		return MEASURE_BUSY;
	case MEAS_PH_RESULT:
		/* 0 = result ready (key P30.02.done) */
		if (reg_frd(MEAS_OFFLINE_CTRL1_DONE) != MEAS_OFF)
			return MEASURE_BUSY;
		if (reg_rd(MEAS_OFFLINE_ERRORS_REG) & MEAS_ERRORS) { /* error flags */
			meas.phase = MEAS_PH_IDLE;
			return MEASURE_ERROR;
		}
		/*
		 * The measure runs on (continuous): the next call waits for two new V syncs
		 * and gives the next result (phase IDLE after the first
		 * result made the second poll an error, E_MEAS in every cycle).
		 */
		meas_vsync_arm();
		meas.phase = MEAS_PH_SYNC;
		return MEASURE_DONE;
	default:
		return MEASURE_ERROR; /* no measure_start() before */
	}
}

/**
 * measure_read() - take the result of the off-line measure
 * @t: the timing; pixel_khz is left 0 (the service knows the rate)
 *
 * See seq/rx_measure.tsv (keys P30.04-P30.13,
 *): the result is popped into the read registers, each count is register
 * value + 1. Polarity 0 = negative, 1 = positive (belief); with the
 * DE-only sync generation on it is that of the syncs the HDMI MAC makes from DE, both positive
 *, and the source's signs come from hdmirx_mac_sync_signs. The sync
 * widths become pulse widths, H in pixels (video_sync_pulse()). Active width and height come from
 * the digital path (2048 x 1536 and 800 x 600 read as the source's).
 * Context: main, after measure_poll() gave MEASURE_DONE.
 */
void measure_read(struct video_timing XDATA *t)
{
	uint16_t n;

	reg_fwr(MEAS_OFFLINE_CTRL1_POP, MEAS_ON); /* pop the result into the read registers */
	/*
	 * each value is complete in a variable before its store into @t: a store straight from the
	 * call keeps the target's address in internal RAM meanwhile (2 bytes a line, for good)
	 */
	n = MEAS_NONE;
	if (reg_frd(MEAS_OFFLINE_POLARITY_HS_POLARITY_A) != MEAS_OFF) /* H sync polarity */
		n |= VIDEO_HSYNC_POSITIVE;
	if (reg_frd(MEAS_OFFLINE_POLARITY_VS_POLARITY_A) != MEAS_OFF)
		n |= VIDEO_VSYNC_POSITIVE;
	t->polarity = (uint8_t)n;
	n = meas_count(reg_frd(MEAS_OFFLINE_HPERIOD_M_HS_PERIOD_A), /* H period */
		       reg_rd(MEAS_OFFLINE_HPERIOD_L_REG));
	t->h_period = n;
	n = meas_count(reg_frd(MEAS_OFFLINE_VPERIOD_M_VS_PERIOD_A), /* V period */
		       reg_rd(MEAS_OFFLINE_VPERIOD_L_REG));
	t->v_total = n;
	t->v_period = n;
	/* widths of one sync phase, H in measure clock counts; pulses below */
	n = meas_count(reg_frd(MEAS_OFFLINE_HSWIDTH_M_HS_PULSE_A),
		       reg_rd(MEAS_OFFLINE_HSWIDTH_L_REG));
	t->h_sync = n;
	n = meas_count(reg_frd(MEAS_OFFLINE_VSWIDTH_M_VS_PULSE_A),
		       reg_rd(MEAS_OFFLINE_VSWIDTH_L_REG));
	t->v_sync = n;
	/* H total, digital path */
	n = meas_count(reg_frd(MEAS_OFFLINE_HTOTAL_D_M_HS_PERIOD_D),
		       reg_rd(MEAS_OFFLINE_HTOTAL_D_L_REG));
	n = meas_pixels(n);
	t->h_total = n;
	/* V active, digital path */
	n = meas_count(reg_frd(MEAS_OFFLINE_VACTIVE_D_M_VS_PERIOD_D),
		       reg_rd(MEAS_OFFLINE_VACTIVE_D_L_REG));
	t->v_active = n;
	/* H active, digital path */
	n = meas_count(reg_frd(MEAS_OFFLINE_HACTIVE_D_M_HS_PULSE_D),
		       reg_rd(MEAS_OFFLINE_HACTIVE_D_L_REG));
	n += meas_width_lost(n);
	n = meas_pixels(n);
	t->h_active = n;
	t->pixel_khz = 0u;
	meas_h_pulse(t);
	meas_v_pulse(t); /* reporting only: not in the window */
}

/**
 * measure_active_start() - start the boundary search of the active area over the full window
 *
 * See seq/rx_measure.tsv. Auto function stopped, no automatic V delay of the capture,
 * progressive, H and V search windows over the full frame, the search started; the latched V sync
 * flag is cleared for measure_active_read(). Context: main.
 */
void measure_active_start(void)
{
	reg_fwr(MEAS_AUTO_CTRL1_NOW_AF, MEAS_OFF); /* auto function stopped */
	/*
	 * no automatic V delay (key P00.1E): the other bits keep
	 * their value
	 */
	reg_fwr(SCALER_CAP_HV_DELAY_AUTO_IVS_DLY, MEAS_AUTO_VS_DLY_NONE);
	(void)seq_play(seq_meas_win_h, &meas.seq); /* H search window */
	/*
	 * search start (key P00.77): written 0, then 1: the search starts with the second
	 * write
	 */
	reg_wr_byte(MEAS_AUTO_NOISE_G, MEAS_NONE);
	reg_wr_byte(MEAS_AUTO_NOISE_G, reg_fval(MEAS_AUTO_NOISE_G_HB_END, MEAS_ON));
	(void)seq_play(seq_meas_win_v, &meas.seq); /* V search window */
	meas_vsync_arm();                          /* count V syncs from 0 */
}

/**
 * measure_active_read() - the active window found by the boundary search
 * @w: start and end of the active area, H in pixels, V in lines
 *
 * See seq/rx_measure.tsv (key P00.7E):
 * after two latched input V syncs the 12-bit results are read, H start and end + 1, bit 12 of H
 * from the blue noise register. With the sync generated from DE (key P02.A7.de_only,
 * hdmirx_mac_de_only()) the result is turned into capture coordinates by fixed offsets alone
 * (P00.7E auto H 70 / V 7 -> capture 10 + 61 / 6 + 1 = the reference
 * frame CRC): H + CHIP_CAP_H_AUTO_OFS, V - CHIP_CAP_V_AUTO_LEAD. The sync widths of measure_read()
 * are not added (the old origin with the bit clear, needed them and
 * carried their 1-count jitter). The service gives up after two frame periods +
 * MEASURE_VSYNC_SLACK_MS per V sync. Context: main, after measure_read() and
 * measure_active_start().
 *
 * Return: true when @w holds the result, false while the V syncs are still awaited.
 */
bool measure_active_read(struct video_window XDATA *w)
{
	if (!meas_vsync_seen())
		return false;
	w->v_start =
		meas_word(reg_frd(MEAS_AUTO_V_RESULT_H_VX_STA), reg_rd(MEAS_AUTO_V_START_L_REG));
	w->v_end = meas_word(reg_frd(MEAS_AUTO_V_RESULT_H_VX_END), reg_rd(MEAS_AUTO_V_END_L_REG));
	/* a start on the first line stays 0 (the plan's V delay line then covers it) */
	if (w->v_start >= CHIP_CAP_V_AUTO_LEAD) {
		w->v_start -= CHIP_CAP_V_AUTO_LEAD;
		w->v_end -= CHIP_CAP_V_AUTO_LEAD;
	}
	w->h_start = meas_word((uint8_t)(reg_frd(MEAS_AUTO_NOISE_B_HX_STA) << 4) |
				       reg_frd(MEAS_AUTO_H_RESULT_H_HX_STA),
			       reg_rd(MEAS_AUTO_H_START_L_REG)) +
		     CHIP_CAP_H_AUTO_OFS;
	w->h_end = meas_word((uint8_t)(reg_frd(MEAS_AUTO_NOISE_B_HX_END) << 4) |
				     reg_frd(MEAS_AUTO_H_RESULT_H_HX_END),
			     reg_rd(MEAS_AUTO_H_END_L_REG)) +
		   CHIP_CAP_H_AUTO_OFS;
	return true;
}

#define MEAS_ONLINE_BASES 4u /* the count of the TIME_CLK named values of the byte */

/* the on-line time bases, fastest first: each one covers half the V rate */
static const uint8_t meas_online_base[MEAS_ONLINE_BASES] = {
	MEAS_ONLINE_CLK_TIME_CLK_FROM_104HZ,
	MEAS_ONLINE_CLK_TIME_CLK_BELOW_104HZ,
	MEAS_ONLINE_CLK_TIME_CLK_BELOW_52HZ,
	MEAS_ONLINE_CLK_TIME_CLK_BELOW_26HZ,
};

/*
 * See seq/meas_watch.tsv (key P16.01, 2 at mode
 * N30, 1 at N60): the on-line time base by the input V rate, compared as measure clocks per frame
 * (H period x V period) against the clocks of one frame at each edge. The edges use the full
 * measure clock, as inputs below CHIP_MEAS_DIV2_100KHZ get (87.7 MHz at
 * 44-164 MHz TMDS clocks; that edge is not on the bench). The other fields of the byte are 0: no
 * sync inversion, no test clock (no read-only bit in the byte).
 */
static uint8_t meas_online_time_clk(const struct video_timing XDATA *t)
{
	uint32_t frame = (uint32_t)t->h_period * t->v_period;
	uint32_t edge = CHIP_MEAS_CLK_KHZ * MEAS_DHZ_PER_KHZ / CHIP_MEAS_ONLINE_TOP_V_RATE_DHZ;
	uint8_t i;

	/* half the V rate = twice the clocks per frame: the edge doubles per slower base */
	for (i = 0u; i < MEAS_ONLINE_BASES - 1u; i++) {
		if (frame < edge)
			return meas_online_base[i];
		edge <<= 1;
	}
	return meas_online_base[i];
}

/**
 * measure_watch_start() - restart the on-line measure for the shown timing
 * @t: the timing the picture shows (measure_read())
 *
 * See seq/meas_watch.tsv (design:glitch trigger d, reference build M-domain set-up step): stop,
 * time base by the input V rate, change tolerances. The service waits MEASURE_RESET_MS; the next
 * measure_watch_poll() plays the start step. Context: main, at RX_ACTIVE entry.
 */
void measure_watch_start(const struct video_timing XDATA *t)
{
	(void)seq_play(seq_meas_watch_off, &meas.seq);        /* stop */
	reg_wr(MEAS_ONLINE_CLK_REG, meas_online_time_clk(t)); /* time base by the V rate */
	(void)seq_play(seq_meas_watch_delta, &meas.seq);      /* change tolerances */
	meas.online_go = true;
}

/**
 * measure_watch_follow() - the on-line watch leaves the V total alone (design:vrr)
 *
 * See seq/meas_watch.tsv: V change tolerance 0 = not checked, the H checks as before. Context:
 * main, after measure_watch_start() in the same pass (before the start step).
 */
void measure_watch_follow(void)
{
	(void)seq_play(seq_meas_watch_follow, &meas.seq);
}

#if SILMA_DP || SILMA_VGA_IN
void measure_watch_dp(const struct video_timing XDATA *t, uint8_t vary) BANKED
{
	measure_watch_start(t);
	if (vary == 0u)
		return;
	measure_watch_follow();
	/*
	 * the receiver's V sync of a changing blank is too short for the capture's own sampling:
	 * past it, or no display V sync comes. Off again at every
	 * start: seq/rx_measure.tsv step 10, measure_input_dp()
	 */
	reg_fwr(SCALER_CAP_SYNC_INV_VSYNC_EN, MEAS_ON);
}

void measure_watch_dp_go(void) BANKED
{
	(void)seq_play(seq_meas_watch_go, &meas.seq);
	meas.online_go = false;
}

#if SILMA_DP && SILMA_DEBUG
void measure_window_dbg(void) BANKED
{
	measure_active_start();
}
#endif
#endif

/**
 * measure_watch_poll() - look for the next result of the running off-line measure
 * @t: the timing, filled only on MEASURE_WATCH_POP
 *
 * design:measure, reference build run-time monitor step (timing-change check): the continuous
 * off-line measure of measure_start() keeps giving results while the picture is shown; each result
 * is a pop. A pop with an error flag is a bad pop. The measure is stopped with it and the next call
 * starts it again: a digital overflow stays in every result until then (MEAS_ERRORS), and without
 * the restart the picture is black until the service gives up the glitch (GLITCH_ESCALATE_MS). So
 * the next call comes MEASURE_RESET_MS or more after a bad pop. The service judges the pops
 * (video_timing_counting(), POP_AGREE). Context: main, after measure_start().
 *
 * Return: MEASURE_WATCH_POP, MEASURE_WATCH_NONE (no new result), MEASURE_WATCH_ERROR (a bad pop)
 * or MEASURE_WATCH_IDLE (no off-line measure running: measure_start() missing).
 */
uint8_t measure_watch_poll(struct video_timing XDATA *t) BANKED
{
	uint8_t result;

	/*
	 * The reference build M-domain set-up step: the on-line start is due once the service
	 * waited MEASURE_RESET_MS after measure_watch_start(); it belongs to the on-line block, not
	 * to the off-line phase, so it plays before the idle check. Sharing meas.seq with the
	 * off-line steps is safe: seq_play() restarts the context and runs a table without WAIT
	 * steps to its end in the one call, so no step of measure_start() / measure_poll() is
	 * pending in it here.
	 */
	if (meas.online_go) {
		(void)seq_play(seq_meas_watch_go, &meas.seq); /* on-line start */
		meas.online_go = false;
	}
	if (meas.phase == MEAS_PH_IDLE)
		return MEASURE_WATCH_IDLE;
	result = measure_poll();
	if (result == MEASURE_BUSY)
		return MEASURE_WATCH_NONE;
	if (result == MEASURE_DONE) {
		measure_read(t);
		return MEASURE_WATCH_POP;
	}
	(void)seq_play(seq_meas_stop, &meas.seq); /* the next call starts it again */
	meas.phase = MEAS_PH_RESET;
	return MEASURE_WATCH_ERROR;
}

/**
 * measure_range_flags() - over-range and overflow flags of the on-line measure
 *
 * design:glitch trigger (d), reference build run-time monitor step (keys P16.16 6:4, P16.03 5:4 /
 *1:0;
 *): read only; the write-1 clears stay in the arm block of
 * the display side. Context: main.
 *
 * Return: MEASURE_RANGE_* bits, 0 = no flag set.
 */
uint8_t measure_range_flags(void) BANKED
{
	uint8_t range = reg_rd(MEAS_ONLINE_IRQ_RANGE_REG);
	uint8_t status = reg_rd(MEAS_ONLINE_STATUS_REG);
	uint8_t flags = 0u;

	if (range & MEAS_ONLINE_IRQ_RANGE_HS_OVER_RANGE_MASK)
		flags |= MEASURE_RANGE_H;
	if (range & MEAS_ONLINE_IRQ_RANGE_VS_OVER_RANGE_MASK)
		flags |= MEASURE_RANGE_V;
	if (range & MEAS_ONLINE_IRQ_RANGE_HS_PULSE_OVR_MASK)
		flags |= MEASURE_RANGE_H_PULSE;
	if (status & (MEAS_ONLINE_STATUS_H_OVERFLOW_A_MASK | MEAS_ONLINE_STATUS_V_OVERFLOW_A_MASK |
		      MEAS_ONLINE_STATUS_H_OVERFLOW_D_MASK | MEAS_ONLINE_STATUS_V_OVERFLOW_D_MASK))
		flags |= MEASURE_RANGE_OVERFLOW;
	return flags;
}

/**
 * measure_field_clear() - clear the capture's field latch
 *
 * Write 1 to the field toggle latch (key P00.1A.field_toggle, write-1-clear,
 * is reference build's clear in its field check; spec/video/interlace.md D1). The other
 * bits of the byte are read-only. Context: main.
 */
void measure_field_clear(void)
{
	reg_wr(SCALER_CAP_V_STATUS_REG, SCALER_CAP_V_STATUS_FIELD_TOGGLE_CLEAR);
}

/**
 * measure_field_toggled() - did the capture see the field toggle since the clear
 *
 * The field check of a stream without HS / VS (DE only; spec/video/interlace.md D3,
 *).
 * Read without a clear the latch says nothing: it read 1 on a progressive 30 Hz input
 * (D1). Context: main, two input V syncs or more after measure_field_clear.
 *
 * Return: true when the latch is set.
 */
bool measure_field_toggled(void)
{
	if (reg_frd(SCALER_CAP_V_STATUS_FIELD_TOGGLE) == MEAS_OFF)
		return false;
	return true;
}

#if POLICY_BOB
/**
 * measure_active_again() - the running boundary search once more, for the next field
 *
 * The search runs on after measure_active_start() and its result is that of the field before the
 * last V sync: measure_active_read() gives the next one after one V sync more. Context: main,
 * after a measure_active_read() that gave a result.
 */
void measure_active_again(void) BANKED
{
	meas_vsync_arm();
	meas.vsyncs = MEAS_VSYNCS - 1u;
}

/**
 * measure_field_delay() - one field's V sync a line later, for the search and the capture
 * @late: MEASURE_LATE_*
 *
 * See seq/rx_measure.tsv steps 53-54 (spec/video/interlace.md D5): with syncs made
 * from DE the two fields of a CTA format start one line apart, as their blanks differ by a line,
 * and the capture window has one start for both. Context: main; the next results of the search are
 * valid two V syncs later (measure_active_start()).
 */
void measure_field_delay(uint8_t late) BANKED
{
	uint8_t v = 0u;

	if (late & MEASURE_LATE_INSIDE)
		v = SCALER_CAP_ODD_CTRL_ODD_DETECT_MASK;
	late &= (uint8_t)~MEASURE_LATE_INSIDE;
	if (late != MEASURE_LATE_OFF)
		v |= SCALER_CAP_ODD_CTRL_ODD_DELAY_EN_MASK;
	if (late == MEASURE_LATE_OTHER)
		v |= SCALER_CAP_ODD_CTRL_ODD_DELAY_INV_MASK;
	reg_upd(SCALER_CAP_ODD_CTRL_REG,
		SCALER_CAP_ODD_CTRL_ODD_DELAY_INV_MASK | SCALER_CAP_ODD_CTRL_ODD_DELAY_EN_MASK |
			SCALER_CAP_ODD_CTRL_ODD_DETECT_MASK,
		v);
}
#endif

/* bits of one result byte of a 24-bit region count (high, middle, low byte) */
#define MEAS_REGION_BYTE_BITS 8u

/* a 24-bit region count from its result bytes, high byte first */
static uint32_t meas_count24(uint8_t hi, uint8_t mid, uint8_t lo)
{
	return ((((uint32_t)hi << MEAS_REGION_BYTE_BITS) | mid) << MEAS_REGION_BYTE_BITS) | lo;
}

/**
 * measure_region_start() - start the active-region counts of the input and the display
 *
 * See seq/meas_region.tsv (the display clock fine tune of the factory
 * firmware; source and mode 0): each counter is stopped and started again, a
 * count starts on the edge of its start bit. Context: main, frame sync on; the service waits
 * two input frames + slack before measure_region_read().
 */
void measure_region_start(void) BANKED
{
	reg_wr_byte(MEAS_REGION_IN_CTRL, MEAS_REGION_IN_CTRL_START_STOP);
	reg_wr_byte(MEAS_REGION_IN_CTRL,
		    reg_fval(MEAS_REGION_IN_CTRL_START, MEAS_REGION_IN_CTRL_START_START));
	reg_wr_byte(MEAS_REGION_DISP_CTRL, MEAS_REGION_DISP_CTRL_START_STOP);
	reg_wr_byte(MEAS_REGION_DISP_CTRL,
		    reg_fval(MEAS_REGION_DISP_CTRL_START, MEAS_REGION_DISP_CTRL_START_START));
}

/**
 * measure_region_read() - pop up and read both active-region counts
 * @count_in: out, input count in measure clocks (24 bits)
 * @count_disp: out, display count of the same frames in measure clocks (24 bits)
 *
 * See seq/meas_region.tsv: both counts popped up into their result bytes (the counters keep
 * running), the overflow flags checked, the three bytes of each count read. The timeout flag is
 * information only (set on a valid 30 Hz count). A count of 0 (no whole frame since the start) is
 * returned as read: the tune math refuses it. Context: main, two input frames + slack after
 * measure_region_start().
 *
 * Return: E_OK; E_MEAS when an overflow flag is set (the counts are then not written).
 */
uint8_t measure_region_read(uint32_t XDATA *count_in, uint32_t XDATA *count_disp) BANKED
{
	reg_wr_byte(MEAS_REGION_IN_CTRL,
		    reg_fval(MEAS_REGION_IN_CTRL_POP_UP, MEAS_ON) |
			    reg_fval(MEAS_REGION_IN_CTRL_START, MEAS_REGION_IN_CTRL_START_START));
	reg_wr_byte(MEAS_REGION_DISP_CTRL, reg_fval(MEAS_REGION_DISP_CTRL_POP_UP, MEAS_ON) |
						   reg_fval(MEAS_REGION_DISP_CTRL_START,
							    MEAS_REGION_DISP_CTRL_START_START));
	/*
	 * Only the overflow flags refuse: the timeout flag reads 1 on every 30 Hz count with a
	 * valid count.
	 */
	if (reg_frd(MEAS_REGION_IN_STATUS_OVERFLOW) != MEAS_OFF ||
	    reg_frd(MEAS_REGION_DISP_STATUS_OVERFLOW) != MEAS_OFF)
		return E_MEAS;
	*count_in = meas_count24(reg_frd(MEAS_REGION_IN_COUNT_H_COUNT),
				 reg_frd(MEAS_REGION_IN_COUNT_M_COUNT),
				 reg_frd(MEAS_REGION_IN_COUNT_L_COUNT));
	*count_disp = meas_count24(reg_frd(MEAS_REGION_DISP_COUNT_H_COUNT),
				   reg_frd(MEAS_REGION_DISP_COUNT_M_COUNT),
				   reg_frd(MEAS_REGION_DISP_COUNT_L_COUNT));
	return E_OK;
}
