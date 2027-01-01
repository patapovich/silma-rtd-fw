// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the active-region count verbs of ip/measure/measure.c (seq/meas_region.tsv)
 * on a fake register space: the start writes, the pop writes, the 24-bit counts, and which status
 * flag refuses a count. The bench case (both timeout flags set, overflow
 * clear, valid counts at 30 Hz) must give the counts; an overflow flag must refuse them.
 * Also which error flags of the off-line measure (seq/rx_measure.tsv) refuse a result.
 *
 * ip/measure/measure.c is included here with REG8() redirected to reg_mem[]; the table player and
 * the receiver verbs it also calls are stubs (no region verb uses them).
 */
#include <string.h>
#include "hal/reg.h"
#include "tests/host/expect.h"

static uint8_t reg_mem[0x10000];

#undef REG8
#define REG8(a) (reg_mem[(uint16_t)(a)])

#include "ip/measure/measure.c"

/* the table played last */
static const uint8_t *last_table;

uint8_t seq_run(const uint8_t SEQ_CODE *table, const uint8_t XDATA *params,
		struct seq_ctx XDATA *ctx)
{
	(void)params;
	(void)ctx;
	last_table = table;
	return SEQ_DONE;
}

void hdmirx_mac_de_only(uint8_t on)
{
	(void)on;
}

void hdmirx_mac_sync_invert(bool h, bool v)
{
	(void)h;
	(void)v;
}

#define IN_CTRL      0x3040u
#define IN_FLAGS     0x3041u
#define DISP_CTRL    0x3045u
#define DISP_FLAGS   0x3046u
#define TIMEOUT      0x80u
#define OVERFLOW     0x40u
#define UNTOUCHED    0xA5A5A5A5ul
#define OFF_FLAGS    0x3003u
#define OFF_HALF     0x40u
#define OFF_V_OVER   0x20u
#define OFF_H_OVER   0x10u
#define OFF_V_OVER_D 0x02u
#define OFF_H_OVER_D 0x01u

static uint32_t count_in;
static uint32_t count_disp;

/* the bench bytes counters running, the given status, the two counts */
static void bench_bytes(uint8_t in_status, uint8_t disp_status)
{
	static const uint8_t in[3] = { 0x2C, 0x58, 0x84 };
	static const uint8_t disp[3] = { 0x2C, 0x53, 0xA1 };

	memset(reg_mem, 0, sizeof(reg_mem));
	reg_mem[IN_CTRL] = 0x01;
	reg_mem[IN_FLAGS] = in_status;
	memcpy(&reg_mem[IN_FLAGS + 1u], in, sizeof(in));
	reg_mem[DISP_CTRL] = 0x01;
	reg_mem[DISP_FLAGS] = disp_status;
	memcpy(&reg_mem[DISP_FLAGS + 1u], disp, sizeof(disp));
	count_in = UNTOUCHED;
	count_disp = UNTOUCHED;
}

static void test_start(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	measure_region_start();
	EXPECT(reg_mem[IN_CTRL] == 0x01 && reg_mem[DISP_CTRL] == 0x01,
	       "start: both counters started");
}

static void test_read_ok(void)
{
	bench_bytes(0x00, 0x00);
	EXPECT(measure_region_read(&count_in, &count_disp) == E_OK, "no flag: E_OK");
	EXPECT(count_in == 0x2C5884ul && count_disp == 0x2C53A1ul, "no flag: counts %lx / %lx",
	       (unsigned long)count_in, (unsigned long)count_disp);
	EXPECT(reg_mem[IN_CTRL] == 0x03 && reg_mem[DISP_CTRL] == 0x03, "pop up + start written");
}

/* the bench case: both timeout flags set on valid 30 Hz counts are information, not a refusal */
static void test_read_timeout(void)
{
	bench_bytes(TIMEOUT, TIMEOUT);
	EXPECT(measure_region_read(&count_in, &count_disp) == E_OK, "timeout flags: E_OK");
	EXPECT(count_in == 0x2C5884ul && count_disp == 0x2C53A1ul,
	       "timeout flags: counts %lx / %lx", (unsigned long)count_in,
	       (unsigned long)count_disp);
}

static void test_read_overflow(void)
{
	bench_bytes(OVERFLOW, 0x00);
	EXPECT(measure_region_read(&count_in, &count_disp) == E_MEAS, "input overflow: E_MEAS");
	EXPECT(count_in == UNTOUCHED && count_disp == UNTOUCHED, "input overflow: counts kept");
	bench_bytes(TIMEOUT | OVERFLOW, TIMEOUT);
	EXPECT(measure_region_read(&count_in, &count_disp) == E_MEAS, "both input flags: E_MEAS");
	EXPECT(count_in == UNTOUCHED && count_disp == UNTOUCHED, "both input flags: counts kept");
	bench_bytes(TIMEOUT, TIMEOUT | OVERFLOW);
	EXPECT(measure_region_read(&count_in, &count_disp) == E_MEAS, "display overflow: E_MEAS");
	EXPECT(count_in == UNTOUCHED && count_disp == UNTOUCHED, "display overflow: counts kept");
}

/* one look at a finished off-line measure with the given error flags */
static uint8_t offline_result(uint8_t flags)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	reg_mem[OFF_FLAGS] = flags;
	meas.phase = MEAS_PH_RESULT;
	return measure_poll();
}

/* a frame over half the measure timeout (20 Hz input) is a result; timeout and overflow are not */
static void test_offline_flags(void)
{
	EXPECT(offline_result(0x00) == MEASURE_DONE, "off-line: no flag");
	EXPECT(offline_result(OFF_HALF) == MEASURE_DONE, "off-line: half timeout is a result");
	EXPECT(meas.phase == MEAS_PH_SYNC, "off-line: the measure runs on after it");
	EXPECT(offline_result(TIMEOUT) == MEASURE_ERROR, "off-line: timeout refused");
	EXPECT(offline_result(TIMEOUT | OFF_HALF) == MEASURE_ERROR, "off-line: both refused");
	EXPECT(offline_result(OFF_V_OVER) == MEASURE_ERROR, "off-line: V overflow refused");
	EXPECT(offline_result(OFF_H_OVER) == MEASURE_ERROR, "off-line: H overflow refused");
	EXPECT(offline_result(OFF_V_OVER_D) == MEASURE_ERROR, "off-line: digital V overflow");
	EXPECT(offline_result(OFF_H_OVER_D) == MEASURE_ERROR, "off-line: digital H overflow");
}

/*
 * The watch of a shown picture: a good result keeps the measure running; one with an error flag
 * stops it and the next look starts it again (a digital overflow stays until the stop)
 */
static void test_watch_restart(void)
{
	struct video_timing t;

	memset(reg_mem, 0, sizeof(reg_mem));
	meas.online_go = false;
	meas.phase = MEAS_PH_RESULT;
	last_table = NULL;
	EXPECT(measure_watch_poll(&t) == MEASURE_WATCH_POP, "watch: a good result is a pop");
	EXPECT(!last_table && meas.phase == MEAS_PH_SYNC, "watch: the measure runs on");
	reg_mem[OFF_FLAGS] = OFF_H_OVER_D;
	meas.phase = MEAS_PH_RESULT;
	EXPECT(measure_watch_poll(&t) == MEASURE_WATCH_ERROR, "watch: overflow is a bad pop");
	EXPECT(last_table == seq_meas_stop, "watch: the measure stopped with it");
	EXPECT(measure_watch_poll(&t) == MEASURE_WATCH_NONE, "watch: no result at the restart");
	EXPECT(last_table == seq_meas_go && meas.phase == MEAS_PH_SYNC, "watch: started again");
}

/* a count into its register pair (high bits, low byte): the registers hold the count - 1 */
static void put_count(uint16_t hi_at, uint16_t lo_at, uint16_t count)
{
	count--;
	reg_mem[hi_at] = (uint8_t)(count >> 8);
	reg_mem[lo_at] = (uint8_t)count;
}

/*
 * measure_read on the 30 Hz numbers (2048 x 1536): both syncs
 * negative, so the measured widths are the long phases (H 1863 of 1892 counts, V 1540 of 1545
 * lines); the result has the pulses, H in pixels
 */
static void test_offline_read(void)
{
	struct video_timing t;

	memset(reg_mem, 0, sizeof(reg_mem));
	memset(&t, 0xA5, sizeof(t));
	put_count(MEAS_OFFLINE_HPERIOD_M_REG, MEAS_OFFLINE_HPERIOD_L_REG, 1892u);
	put_count(MEAS_OFFLINE_VPERIOD_M_REG, MEAS_OFFLINE_VPERIOD_L_REG, 1545u);
	put_count(MEAS_OFFLINE_HSWIDTH_M_REG, MEAS_OFFLINE_HSWIDTH_L_REG, 1863u);
	put_count(MEAS_OFFLINE_VSWIDTH_M_REG, MEAS_OFFLINE_VSWIDTH_L_REG, 1540u);
	put_count(MEAS_OFFLINE_HTOTAL_D_M_REG, MEAS_OFFLINE_HTOTAL_D_L_REG, 2128u);
	put_count(MEAS_OFFLINE_VACTIVE_D_M_REG, MEAS_OFFLINE_VACTIVE_D_L_REG, 1536u);
	put_count(MEAS_OFFLINE_HACTIVE_D_M_REG, MEAS_OFFLINE_HACTIVE_D_L_REG, 2048u);
	measure_read(&t);
	EXPECT(t.h_total == 2128u && t.v_total == 1545u && t.h_active == 2048u &&
		       t.v_active == 1536u,
	       "off-line read: %u x %u of %u x %u", t.h_active, t.v_active, t.h_total, t.v_total);
	EXPECT(t.h_period == 1892u && t.v_period == 1545u, "off-line read: periods %u, %u",
	       t.h_period, t.v_period);
	EXPECT(t.h_sync == 32u && t.v_sync == 5u, "off-line read: pulses %u px, %u lines", t.h_sync,
	       t.v_sync);
	EXPECT(t.polarity == 0u && t.pixel_khz == 0u, "off-line read: polarity %u, %lu kHz",
	       t.polarity, (unsigned long)t.pixel_khz);

	/* the halved path above 330 MHz: pairs of pixels, the line period as it is */
	reg_mem[MEAS_OFFLINE_SOURCE_REG] = MEAS_OFFLINE_SOURCE_CLK_PATH_DIV2_MASK;
	put_count(MEAS_OFFLINE_HPERIOD_M_REG, MEAS_OFFLINE_HPERIOD_L_REG, 549u);
	put_count(MEAS_OFFLINE_HSWIDTH_M_REG, MEAS_OFFLINE_HSWIDTH_L_REG, 541u);
	put_count(MEAS_OFFLINE_HTOTAL_D_M_REG, MEAS_OFFLINE_HTOTAL_D_L_REG, 1064u);
	put_count(MEAS_OFFLINE_HACTIVE_D_M_REG, MEAS_OFFLINE_HACTIVE_D_L_REG, 1024u);
	measure_read(&t);
	EXPECT(t.h_total == 2128u && t.h_active == 2048u && t.h_period == 549u && t.h_sync == 31u,
	       "halved path: %u of %u px, period %u, pulse %u", t.h_active, t.h_total, t.h_period,
	       t.h_sync);
}

int main(void)
{
	test_offline_flags();
	test_watch_restart();
	test_offline_read();
	test_start();
	test_read_ok();
	test_read_timeout();
	test_read_overflow();
	return expect_summary("test_measure_region");
}
