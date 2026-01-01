// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the display PLL verbs of ip/dpll/dpll_nf.c (seq/display_freerun.tsv steps
 * 34-47, seq/dpll_plan.tsv) on a fake register space, with the real code math
 * (lib/disp_plan.c disp_dpll_nf), the real analog fit (ip/dpll/dpll_fit.c) and the real panel
 * profile (build/board/pcb800869/panel_profile.c).
 *
 * Absolute checks: the analog bytes the bench and the stock firmware read (and
 * D2 26 / D3 7B at the boot clock; D0 38 with icp 3 and ipi 1 at N30),
 * the N.F code of the emulator's N30 run (0x1C67D84 at 108837 kHz), every other code from the
 * formula of the spec in doubles (VCO = DCLK x 2^(post + 1) <= 600 MHz, code = round(VCO x 2^20 /
 * crystal) - 2^21), the PI current code on both sides of each VCO limit of
 * spec/chip/rl6492/dpll_fit.tsv, and the refusals: nothing written, the code kept.
 *
 * The way from each clock to each other one: no write on it may make a clock above the faster of
 * the two (test_way()).
 *
 * ip/dpll/dpll_nf.c is included here with REG8() redirected to reg_mem[], past way_look(); the busy
 * wait is a stub (5 us units) that records its length.
 */
#include <math.h>
#include <string.h>
#include "hal/reg.h"
#include "tests/host/expect.h"

static uint8_t reg_mem[0x10000];

#undef REG8
#define REG8(a) (*reg_at((uint16_t)(a)))

static void way_look(void);

/* each access looks first at what the one before it left in the registers */
static uint8_t *reg_at(uint16_t a)
{
	way_look();
	return &reg_mem[a];
}

#include "ip/dpll/dpll_nf.c"
#include "chip_dpll_fit.h"

static unsigned int delay_5us_total;
static void way_settled(void);

void hal_delay_5us(uint8_t n)
{
	delay_5us_total += n;
	way_look();
	if (n * 5u >= DPLL_SETTLE_US)
		way_settled();
}

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define R_CLK         DTG_DPLL_CLK_REG
#define R_NF1         DTG_DPLL_NF1_REG
#define R_NF2         DTG_DPLL_NF2_REG
#define R_NF3         DTG_DPLL_NF3_REG
#define R_NF4         DTG_DPLL_NF4_REG
#define R_SSC         DTG_DPLL_SSC_REG
#define R_DIV         DTG_DPLL_DIV_REG
#define R_PWR         DTG_DPLL_PWR_REG
#define R_BIAS        DTG_DPLL_BIAS_REG
#define R_CP          DTG_DPLL_CP_REG
#define XTAL_HZ       14318000.0

#define KHZ_BOOT 205344ul /* panel free-run clock (PANEL_DCLK_FREERUN_KHZ) */
#define KHZ_N30  108837ul /* the N30 plan clock of the emulator run (code 0x1C67D84) */

static uint8_t snap[sizeof(reg_mem)];

/* the post divider and the code of the spec formula, in doubles */
static void want_nf(uint32_t khz, unsigned int *post, uint32_t *code)
{
	double hz = (double)khz * 1000.0;
	unsigned int p = 0u;

	while (p < 3u && hz * pow(2.0, p + 2u) <= 600e6)
		p++;
	*post = p;
	*code = (uint32_t)(floor(hz * pow(2.0, p + 1u) * 1048576.0 / XTAL_HZ + 0.5) - 2097152.0);
}

static uint32_t reg_code(void)
{
	return ((uint32_t)(reg_mem[R_NF1] & 0x0Fu) << 24) | ((uint32_t)reg_mem[R_NF2] << 16) |
	       ((uint32_t)reg_mem[R_NF3] << 8) | reg_mem[R_NF4];
}

/*
 * The clock while test_way() sets one: the code counts from its apply on, and until a settle wait
 * the PLL may still run at the old one. The post divider counts at once or from the apply on: both
 * are tried (the register database of a sibling chip says the apply, no board run shows it)
 */
static struct {
	bool on;
	bool buffered;      /* the divider waits for the apply */
	uint8_t post;       /* the divider that counts */
	double vco, before; /* Hz: of the applied code, and of the one until the PLL has settled */
	double top;         /* the fastest clock seen */
} way;

static void way_look(void)
{
	double hz;

	if (!way.on)
		return;
	if (!way.buffered || (reg_mem[R_NF1] & DTG_DPLL_NF1_APPLY_MASK))
		way.post = (reg_mem[R_DIV] >> 5) & 3u;
	if (reg_mem[R_NF1] & DTG_DPLL_NF1_APPLY_MASK) { /* clears itself, as on the chip */
		reg_mem[R_NF1] &= (uint8_t)~DTG_DPLL_NF1_APPLY_MASK;
		way.before = fmax(way.before, way.vco);
		way.vco = (reg_code() + 2097152.0) * XTAL_HZ / 1048576.0;
	}
	hz = fmax(way.vco, way.before) / pow(2.0, way.post + 1u);
	way.top = fmax(way.top, hz);
}

static void way_settled(void)
{
	way.before = way.vco;
}

static void boot(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	reg_mem[R_NF1] = 0x60u; /* bits 6:5 the code write keeps */
	reg_mem[R_SSC] = 0x5Au;
	dpll_power(false);
	delay_5us_total = 0u;
	dpll_power(true);
}

static void test_power(void)
{
	memset(reg_mem, 0xFF, sizeof(reg_mem));
	dpll_power(false);
	EXPECT((reg_mem[R_CLK] & (DTG_DPLL_CLK_BYPASS2_MASK | DTG_DPLL_CLK_REF_MASK)) == 0x00u,
	       "power off: crystal reference, /2 bypass off");
	EXPECT((reg_mem[R_BIAS] & DTG_DPLL_BIAS_LDO_EN_MASK) == 0x00u, "power off: LDO off");
	EXPECT(!dpll_is_on(), "power off: powered down");
	EXPECT(dpll_set_khz_step(KHZ_BOOT) == STEP_FAIL, "set before power on: STEP_FAIL");

	boot();
	EXPECT((reg_mem[R_DIV] & 0x7Cu) == (panel.dpll_div & 0x7Cu), "power on: DIV of the panel");
	EXPECT(reg_mem[R_CP] == panel.dpll_cp && reg_mem[R_CP] == 0x7Bu,
	       "power on: CP = panel = bench 7B, got %02X", reg_mem[R_CP]);
	EXPECT(reg_mem[R_BIAS] == 0x26u, "power on: BIAS = bench 26 (LDO on), got %02X",
	       reg_mem[R_BIAS]);
	EXPECT(dpll_is_on(), "power on: running");
	EXPECT(delay_5us_total * 5u >= 150u, "power on: settle >= 150 us, got %u us",
	       delay_5us_total * 5u);
	EXPECT(dpll_code() == 0u, "power on: no code yet");
}

/* dpll_sleep() / dpll_wake(): the clock stops and comes back with the same bytes */
static void test_sleep(void)
{
	uint8_t before[sizeof(reg_mem)];

	boot();
	EXPECT(!dpll_wake(), "wake before a clock was set: false");
	EXPECT(dpll_set_khz_step(KHZ_N30) == STEP_DONE, "sleep: N30 set");
	memcpy(before, reg_mem, sizeof(before));
	dpll_sleep();
	EXPECT(!dpll_is_on(), "sleep: powered down");
	EXPECT((reg_mem[R_BIAS] & DTG_DPLL_BIAS_LDO_EN_MASK) == 0x00u, "sleep: LDO off");
	EXPECT(dpll_code() == 0x1C67D84ul, "sleep: the code is kept");
	delay_5us_total = 0u;
	EXPECT(dpll_wake(), "wake: true");
	EXPECT(dpll_is_on(), "wake: running");
	EXPECT(delay_5us_total * 5u >= 150u, "wake: settle >= 150 us, got %u us",
	       delay_5us_total * 5u);
	EXPECT(memcmp(before, reg_mem, sizeof(before)) == 0, "wake: every register as before");
	EXPECT(dpll_set_khz_step(KHZ_BOOT) == STEP_DONE, "wake: a new clock is taken");
}

/* a clock whose analog bytes and code the bench or the emulator read */
static void test_set_known(void)
{
	boot();
	EXPECT(dpll_set_khz_step(KHZ_BOOT) == STEP_DONE, "boot clock: STEP_DONE");
	EXPECT(reg_mem[R_DIV] == panel.dpll_div && reg_mem[R_CP] == 0x7Bu &&
		       reg_mem[R_BIAS] == 0x26u,
	       "boot clock: no analog change, D0 %02X D2 %02X D3 %02X", reg_mem[R_DIV],
	       reg_mem[R_BIAS], reg_mem[R_CP]);
	EXPECT(reg_code() == 0x1AAEEF1ul && dpll_code() == 0x1AAEEF1ul,
	       "boot clock: code 0x1AAEEF1, regs %07lX", (unsigned long)reg_code());
	EXPECT((reg_mem[R_NF1] & 0xE0u) == 0xE0u,
	       "boot clock: bit 7 apply set, bits 6:5 kept, NF1 %02X", reg_mem[R_NF1]);
	EXPECT(reg_mem[R_SSC] == 0x00u, "boot clock: spread off");

	EXPECT(dpll_set_khz_step(KHZ_N30) == STEP_DONE, "N30: STEP_DONE");
	EXPECT(reg_mem[R_DIV] == 0x38u && reg_mem[R_BIAS] == 0x26u && reg_mem[R_CP] == 0x7Bu,
	       "N30: D0 38 (post 1), D2 26, D3 7B; got %02X %02X %02X", reg_mem[R_DIV],
	       reg_mem[R_BIAS], reg_mem[R_CP]);
	EXPECT(reg_code() == 0x1C67D84ul && dpll_code() == 0x1C67D84ul,
	       "N30: emulator code 0x1C67D84, regs %07lX", (unsigned long)reg_code());
}

/* only the analog fields that differ are written: a field the state holds is never rewritten */
static void test_analog_diff(void)
{
	boot();
	EXPECT(dpll_set_khz_step(KHZ_BOOT) == STEP_DONE, "diff: boot clock");
	/*
	 * charge pump field changed behind the module's back to 0xE0 (icp 7, not 3): icp 3 stays
	 * for N30, so the field must not be written
	 */
	reg_mem[R_CP] = (uint8_t)((reg_mem[R_CP] & 0x1Fu) | 0xE0u);
	EXPECT(dpll_set_khz_step(KHZ_N30) == STEP_DONE, "diff: N30");
	EXPECT((reg_mem[R_CP] & 0xE0u) == 0xE0u, "diff: icp equal -> CP field not written");
	EXPECT((reg_mem[R_DIV] & 0x60u) == 0x20u, "diff: post 0 -> 1 written");
	/* 222000 kHz: post 0 again, VCO 444 MHz = N 31 -> icp 4, ipi 1 */
	EXPECT(dpll_set_khz_step(222000ul) == STEP_DONE, "diff: 222000 kHz");
	EXPECT((reg_mem[R_DIV] & 0x60u) == 0x00u, "diff: post 1 -> 0 written");
	EXPECT(reg_mem[R_CP] == 0x9Bu, "diff: icp 4, loop filter bits kept, CP %02X",
	       reg_mem[R_CP]);
	EXPECT(reg_mem[R_BIAS] == 0x26u, "diff: ipi 1 kept, BIAS %02X", reg_mem[R_BIAS]);
}

/* the PI current code on both sides of each VCO limit (post 0: VCO = 2 x DCLK) */
static void test_ipi_edges(void)
{
	static const struct {
		uint32_t khz;
		uint8_t ipi;
	} v[] = {
		{ 159999ul, 3u }, { 160000ul, 2u }, { 189999ul, 2u },
		{ 190000ul, 1u }, { 262499ul, 1u }, { 262500ul, 0u },
	};
	unsigned int i;
	unsigned int post;
	uint32_t code;

	boot();
	for (i = 0u; i < ARRAY_SIZE(v); i++) {
		want_nf(v[i].khz, &post, &code);
		EXPECT(dpll_set_khz_step(v[i].khz) == STEP_DONE, "%lu kHz: STEP_DONE",
		       (unsigned long)v[i].khz);
		EXPECT(((reg_mem[R_BIAS] >> 5) & 3u) == v[i].ipi, "%lu kHz: ipi %u, got %u",
		       (unsigned long)v[i].khz, v[i].ipi, (reg_mem[R_BIAS] >> 5) & 3u);
		EXPECT(post == 0u && ((reg_mem[R_DIV] >> 5) & 3u) == 0u, "%lu kHz: post 0",
		       (unsigned long)v[i].khz);
		EXPECT(reg_code() == code && dpll_code() == code, "%lu kHz: code %07lX, got %07lX",
		       (unsigned long)v[i].khz, (unsigned long)code, (unsigned long)reg_code());
	}
}

/*
 * the Icp code of every N that keeps the factor product in 32 bits (spec/chip/rl6492/dpll_fit.tsv):
 * the firmware's one division by the product of the divisors equals the spec's two divisions
 */
static void test_icp_all(void)
{
	uint32_t n;
	uint32_t khz;
	uint32_t s;
	uint32_t step2;
	uint8_t icp;
	uint8_t ipi;
	uint8_t want;

	for (n = 1u; n < 245u; n++) {
		khz = (n * CHIP_XTAL_KHZ + 1u) / 2u; /* post 0: VCO = 2 x DCLK, N = VCO / crystal */
		dpll_fit_codes(khz, 0u, &icp, &ipi);
		s = n * CHIP_DPLL_ICP_MUL_A * CHIP_DPLL_ICP_MUL_B * CHIP_DPLL_ICP_MUL_C;
		s = s / CHIP_DPLL_ICP_DIV_A / CHIP_DPLL_ICP_DIV_B; /* the spec's two divisions */
		step2 = CHIP_DPLL_ICP_STEP + CHIP_DPLL_ICP_STEP;
		want = (uint8_t)((s + s + CHIP_DPLL_ICP_STEP) / step2 - CHIP_DPLL_ICP_OFFSET);
		EXPECT(icp == want, "N %lu: icp %u, got %u", (unsigned long)n, want, icp);
	}
}

/* a refused clock writes nothing and keeps the code */
static void test_refuse(void)
{
	static const uint32_t bad[] = {
		0ul,      /* no clock */
		1ul,      /* below the VCO range: the code wraps far above the top */
		300001ul, /* above VCO max / 2 */
		600001ul, /* above the kHz guard */
		/* kHz x 1000 wraps to 5032704 Hz, a valid clock: only the kHz guard refuses it */
		4300000ul,
	};
	unsigned int i;

	boot();
	EXPECT(dpll_set_khz_step(KHZ_N30) == STEP_DONE, "refuse: N30 first");
	for (i = 0u; i < ARRAY_SIZE(bad); i++) {
		memcpy(snap, reg_mem, sizeof(snap));
		EXPECT(dpll_set_khz_step(bad[i]) == STEP_FAIL, "%lu kHz: STEP_FAIL",
		       (unsigned long)bad[i]);
		EXPECT(memcmp(snap, reg_mem, sizeof(snap)) == 0, "%lu kHz: nothing written",
		       (unsigned long)bad[i]);
		EXPECT(dpll_code() == 0x1C67D84ul, "%lu kHz: code kept", (unsigned long)bad[i]);
	}
}

/* every post divider: the largest with VCO <= 600 MHz, the code of the formula */
static void test_post_range(void)
{
	static const uint32_t khz[] = { 300000ul, 150001ul, 150000ul, 75001ul,
					75000ul,  37501ul,  37500ul,  1790ul };
	unsigned int i;
	unsigned int post;
	uint32_t code;

	boot();
	for (i = 0u; i < ARRAY_SIZE(khz); i++) {
		want_nf(khz[i], &post, &code);
		EXPECT(dpll_set_khz_step(khz[i]) == STEP_DONE, "%lu kHz: STEP_DONE",
		       (unsigned long)khz[i]);
		EXPECT(((reg_mem[R_DIV] >> 5) & 3u) == post, "%lu kHz: post %u, got %u",
		       (unsigned long)khz[i], post, (reg_mem[R_DIV] >> 5) & 3u);
		EXPECT(reg_code() == code, "%lu kHz: code %07lX, got %07lX", (unsigned long)khz[i],
		       (unsigned long)code, (unsigned long)reg_code());
	}
}

/*
 * From every clock to every other one, the divider step up and down in it: never a clock above the
 * faster of the two on the way (the display side runs on, nothing gates it there)
 */
static void test_way(bool buffered)
{
	static const uint32_t khz[] = { 300000ul, 218700ul, KHZ_BOOT, 176640ul, 150001ul,
					150000ul, 142500ul, KHZ_N30,  83700ul,  75001ul,
					75000ul,  37501ul,  37500ul,  20000ul };
	unsigned int from;
	unsigned int to;
	unsigned int ups = 0u;
	unsigned int downs = 0u;
	unsigned int post;

	for (from = 0u; from < ARRAY_SIZE(khz); from++) {
		for (to = 0u; to < ARRAY_SIZE(khz); to++) {
			boot();
			EXPECT(dpll_set_khz_step(khz[from]) == STEP_DONE, "way: the first clock");
			post = (reg_mem[R_DIV] >> 5) & 3u;
			delay_5us_total = 0u;
			way.vco = (reg_code() + 2097152.0) * XTAL_HZ / 1048576.0;
			way_settled();
			way.top = 0.0;
			way.post = (uint8_t)post;
			way.buffered = buffered;
			way.on = true;
			EXPECT(dpll_set_khz_step(khz[to]) == STEP_DONE, "way: the second clock");
			way_look();
			way.on = false;
			EXPECT(way.top < fmax(khz[from], khz[to]) * 1000.0 + 50.0,
			       "way: %lu to %lu kHz runs at %.0f Hz on it",
			       (unsigned long)khz[from], (unsigned long)khz[to], way.top);
			EXPECT(fabs(way.vco / pow(2.0, way.post + 1u) - khz[to] * 1000.0) < 50.0,
			       "way: %lu to %lu kHz ends elsewhere", (unsigned long)khz[from],
			       (unsigned long)khz[to]);
			ups += way.post > post;
			downs += way.post < post;
			/* only a smaller divider waits for the PLL */
			EXPECT((delay_5us_total != 0u) == (way.post < post),
			       "way: %lu to %lu kHz waits %u us", (unsigned long)khz[from],
			       (unsigned long)khz[to], delay_5us_total * 5u);
		}
	}
	EXPECT(ups > 0u && downs > 0u, "way: the divider steps both ways, %u up %u down", ups,
	       downs);
}

static void test_trim(void)
{
	uint32_t code;
	unsigned int post;

	boot();
	memcpy(snap, reg_mem, sizeof(snap));
	dpll_trim(5);
	EXPECT(memcmp(snap, reg_mem, sizeof(snap)) == 0 && dpll_code() == 0u,
	       "trim before a clock: nothing");

	EXPECT(dpll_set_khz_step(KHZ_N30) == STEP_DONE, "trim: N30");
	dpll_trim(100);
	EXPECT(reg_code() == 0x1C67D84ul + 100u && dpll_code() == reg_code(), "trim +100");
	dpll_trim(-4383);
	EXPECT(reg_code() == 0x1C67D84ul + 100u - 4383u && dpll_code() == reg_code(),
	       "trim -4383 (bench fine tune)");

	/* the lowest code a real clock gives: 1790 kHz, post 3, code 293 */
	want_nf(1790ul, &post, &code);
	EXPECT(code == 293u && post == 3u, "formula: 1790 kHz = post 3 code 293, got %u %lu", post,
	       (unsigned long)code);
	EXPECT(dpll_set_khz_step(1790ul) == STEP_DONE && dpll_code() == code, "trim: 1790 kHz");
	memcpy(snap, reg_mem, sizeof(snap));
	dpll_trim((int16_t)-(int16_t)(code + 1u));
	EXPECT(memcmp(snap, reg_mem, sizeof(snap)) == 0 && dpll_code() == code,
	       "trim below 0: refused, nothing written");
	dpll_trim((int16_t)-(int16_t)code);
	EXPECT(reg_code() == 0u && dpll_code() == 0u, "trim to 0: written");
	dpll_trim(-1);
	EXPECT(dpll_code() == 0u, "trim 0 - 1: refused");

	EXPECT(dpll_set_khz_step(KHZ_N30) == STEP_DONE && dpll_code() == 0x1C67D84ul,
	       "trim: N30 before power off");
	dpll_power(false);
	EXPECT(dpll_code() == 0u, "power off clears a set code");
	memcpy(snap, reg_mem, sizeof(snap));
	dpll_trim(1);
	EXPECT(memcmp(snap, reg_mem, sizeof(snap)) == 0 && dpll_code() == 0u,
	       "trim after power off: nothing");
}

int main(void)
{
	test_power();
	test_sleep();
	test_set_known();
	test_analog_diff();
	test_ipi_edges();
	test_icp_all();
	test_refuse();
	test_post_range();
	test_way(false);
	test_way(true);
	test_trim();
	return expect_summary("test_dpll_nf");
}
