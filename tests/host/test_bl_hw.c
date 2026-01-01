// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the backlight by a PWM of the chip (hal/bl_hw.c, compiled in; spec/backlight.md
 * "Hardware PWM") with the pins and the channel of a board, once for the RTD2556T board (PWM5) and
 * once for PCB800869 with BACKLIGHT=hw-pwm (PWM0 on pin 80): the light of every level and
 * every percentage, the register writes and their order (the pin last when the PWM comes, first
 * when it goes), the bits of the other channels kept, nothing written to the clock source (FF3A,
 * where a watchdog enable is) or the backlight's enable, nothing at all while the PWM is not on its
 * pin, the status bytes, a frequency away from the frame rates (BLD.DARK), and the duty registers
 * alone written while the PWM runs: one frequency for every light. Whether a write of an unchanged
 * high byte loads the duty is the emulator's case.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* as the Makefile's rule sets it; the static check of the tests passes no build flags */
#ifndef SILMA_BL_HW
#define SILMA_BL_PWM 1
#define SILMA_BL_HW  1
#endif
#include "port/compiler.h"
#include "tests/host/expect.h"

/* the target's keywords */
#define __bit   uint8_t
#define __at(a) /* placed by the linker on the target */
#define __critical
#define __naked
#define __interrupt(n)

/*
 * register fake: every access gets a slot holding the current value; the next access (or flush())
 * commits a changed slot as a write. The registers start with values no write leaves as they are.
 */
#define MEM_SIZE 0x10000u
#define LOG_MAX  64
static uint8_t chip[MEM_SIZE];
static uint8_t slot;
static uint16_t slot_a;
static int slot_live;
static uint16_t log_a[LOG_MAX];
static int log_n;

static void flush(void)
{
	if (slot_live && slot != chip[slot_a]) {
		if (log_n < LOG_MAX)
			log_a[log_n] = slot_a;
		log_n++;
		chip[slot_a] = slot;
	}
	slot_live = 0;
}

/* not static: the pin functions are plain inline ones (board_pins.h) */
uint8_t *fake_reg(uint16_t a);
uint8_t *fake_reg(uint16_t a)
{
	flush();
	slot_a = a;
	slot = chip[a];
	slot_live = 1;
	return &slot;
}

#define REG8(a) (*fake_reg((uint16_t)(a)))
#include "hal/bl_hw.c"

volatile uint8_t XDATA st_blk[ST_SIZE];

void st_put8(uint8_t off, uint8_t v)
{
	st_blk[off] = v;
}

void st_put16(uint8_t off, uint16_t v)
{
	st_blk[off] = (uint8_t)(v >> 8);
	st_blk[off + 1] = (uint8_t)v;
}

#define A_SRC 0xFF3Au

/* a register of the block: what it holds before, and once the PWM is ready; address 0 ends a list
 */
struct reg_case {
	uint16_t a;
	uint8_t before;
	uint8_t ready;
	const char *what;
};

/* every bit of the board's channel wrong, the bits of the other channels a pattern that has to stay
 */
#ifdef SILMA_BOARD_pcb800869
#define A_EN      0xFF48u
#define A_DUTYH   0xFF4Au
#define A_DUTYL   0xFF4Cu
#define DUTYL(v)  ((v) & 0x0Fu)
#define OTHERS(v) ((v) >> 4) /* PWM1 duty bits 3:0 */
#define EN_END    0x14u
#define A_ENABLE  0xFE23u /* the backlight's enable */
#define A_PINFN   0x1032u
#define PIN_PWM   0x04u /* open drain, never 0x03 (push-pull) */
#define FREQ_HZ   318u
#define DARKEST   98u   /* counts of light at 0 % */
#define DARKEST_P 2u    /* the same in per cent */
#define HALF_WAY  2097u /* counts of light at level 0x4000 */
static const struct reg_case cases[] = {
	{ 0xFF3Bu, 0xFFu, 0xFCu, "no first divider" },
	{ 0xFF3Du, 0xFAu, 0xF0u, "second divider, high" },
	{ 0xFF3Eu, 0x5Au, 0x0Au, "second divider, low" },
	{ 0xFF46u, 0x34u, 0x35u, "low for the duty" },
	{ 0xFF47u, 0x6Bu, 0x6Au, "no restart at a frame" },
	{ A_EN, 0xD4u, 0x15u, "on, the duty loads at its write" },
	{ 0xFF49u, 0x90u, 0x91u, "both dividers" },
	{ A_DUTYH, 0x01u, 0x00u, "full light: duty 0, high" },
	{ A_DUTYL, 0xC1u, 0xC0u, "full light: duty 0, low" },
	{ 0xFF53u, 0xEBu, 0xEAu, "12 bits" },
	{ 0xFF54u, 0x35u, 0x35u, "PWM5's count mode is not this channel's" },
	{ 0u, 0u, 0u, "" },
};
#else
#define A_EN      0xFF48u
#define A_DUTYH   0xFF51u
#define A_DUTYL   0xFF52u
#define DUTYL(v)  ((v) >> 4)
#define OTHERS(v) ((v) & 0x0Fu) /* PWM4 duty bits 3:0 */
#define EN_END    0x15u
#define A_ENABLE  0xFE14u /* the backlight's enable */
#define A_PINFN   0x1025u
#define PIN_PWM   0x03u
#define FREQ_HZ   3496u
#define DARKEST   165u  /* counts of light at 0 % */
#define DARKEST_P 4u    /* the same in per cent */
#define HALF_WAY  2131u /* counts of light at level 0x4000 */
static const struct reg_case cases[] = {
	{ 0xFF3Cu, 0xFFu, 0xF3u, "no first divider" },
	{ 0xFF43u, 0xAFu, 0xA0u, "second divider, high" },
	{ 0xFF45u, 0x5Au, 0x00u, "second divider, low" },
	{ 0xFF46u, 0x35u, 0x15u, "high for the duty" },
	{ 0xFF47u, 0x6Au, 0x4Au, "no restart at a frame" },
	{ A_EN, 0xD5u, 0x35u, "on, the duty loads at its write" },
	{ 0xFF49u, 0x91u, 0x31u, "both dividers, no gate" },
	{ A_DUTYH, 0x01u, 0x00u, "full light: duty 0, high" },
	{ A_DUTYL, 0x1Cu, 0x0Cu, "full light: duty 0, low" },
	{ 0xFF53u, 0xEAu, 0xCAu, "12 bits" },
	{ 0xFF54u, 0x35u, 0x15u, "a duty, not a count" },
	{ 0u, 0u, 0u, "" },
};
#endif

static void reset(void)
{
	unsigned int i;

	memset(chip, 0x5A, sizeof(chip));
	chip[A_SRC] = 0x40u; /* watchdog enable 2 */
	for (i = 0; cases[i].a != 0u; i++)
		chip[cases[i].a] = cases[i].before;
	chip[A_PINFN] = 0x00u;
	chip[A_ENABLE] = 0x01u;
	st_put8(ST_BL_STATE, 0xEEu);
	slot_live = 0;
	log_n = 0;
	on = 0u;
	runs = 0u;
}

/* index of the last write of @a, -1 = none */
static int last_write(uint16_t a)
{
	int at = -1;
	int i;

	for (i = 0; i < log_n && i < LOG_MAX; i++)
		if (log_a[i] == a)
			at = i;
	return at;
}

/* counts of light in a period, as the pin shows them: dark for the duty */
static unsigned int light(void)
{
	flush();
	return PWM_PERIOD - ((unsigned int)chip[A_DUTYH] << 4 | DUTYL(chip[A_DUTYL]));
}

static unsigned int st16(uint8_t off)
{
	return (unsigned int)st_blk[off] << 8 | st_blk[off + 1];
}

static void test_ready(void)
{
	int i;

	reset();
	bl_pwm_ready();
	flush();
	EXPECT(log_n <= LOG_MAX, "the log holds every write: %d", log_n);
	for (i = 0; cases[i].a != 0u; i++)
		EXPECT(chip[cases[i].a] == cases[i].ready, "%04X %s, the others kept: %02X",
		       cases[i].a, cases[i].what, chip[cases[i].a]);
	EXPECT(light() == PWM_PERIOD, "no brightness set yet: full light, not %u", light());
	EXPECT(chip[A_PINFN] == PIN_PWM && last_write(A_PINFN) == log_n - 1, "the pin last: %02X",
	       chip[A_PINFN]);
	EXPECT(last_write(A_DUTYL) < last_write(A_DUTYH) && last_write(A_DUTYH) < last_write(A_EN),
	       "duty low, duty high, then the enable");
	for (i = 0; i < log_n && i < LOG_MAX; i++)
		EXPECT(log_a[i] == A_PINFN || (log_a[i] > A_SRC && log_a[i] <= 0xFF54u),
		       "write %d: %04X is no register of the block or the pin", i, log_a[i]);
	EXPECT(chip[A_SRC] == 0x40u, "the clock source as it was");
	log_n = 0;
	bl_pwm_ready();
	flush();
	EXPECT(log_n == 0, "a second call writes nothing: %d", log_n);
}

static void test_levels(void)
{
	unsigned int before = 0;
	unsigned int got;
	uint32_t l;
	int i;

	reset();
	bl_pwm_ready();
	flush();
	for (l = 0; l <= BL_PWM_LEVEL_FULL; l++) {
		double want = DARKEST + (4096.0 - DARKEST) * l / BL_PWM_LEVEL_FULL;

		log_n = 0;
		bl_pwm_level((uint16_t)l, true);
		got = light();
		for (i = 0; i < log_n && i < LOG_MAX; i++)
			if (log_a[i] != A_DUTYH && log_a[i] != A_DUTYL)
				EXPECT(0, "level %u: %04X written", (unsigned int)l, log_a[i]);
		EXPECT(got + 0.5 >= want && got <= want + 0.5, "level %u: %u counts, not %.1f",
		       (unsigned int)l, got, want);
		EXPECT(got >= before, "level %u is darker than the one before", (unsigned int)l);
		before = got;
		if (st16(ST_BL_ON) != got ||
		    st_blk[ST_BL_STATE] != (got == PWM_PERIOD ? BL_STATE_STEADY : BL_STATE_PWM))
			EXPECT(0, "level %u: status %u, state %u", (unsigned int)l, st16(ST_BL_ON),
			       st_blk[ST_BL_STATE]);
	}
	EXPECT(before == PWM_PERIOD, "full light is a duty of 0");
	bl_pwm_level(0u, true);
	EXPECT(light() == DARKEST, "the darkest: %u counts", light());
	EXPECT(OTHERS(chip[A_DUTYL]) == 0x0Cu, "the neighbour's duty bits kept");
	EXPECT(chip[A_SRC] == 0x40u && chip[A_ENABLE] == 0x01u,
	       "clock source and enable untouched");
}

static void test_percent(void)
{
	unsigned int p;

	reset();
	bl_pwm_ready();
	for (p = 1u; p <= 100u; p++) {
		unsigned int want = (p * PWM_PERIOD + 50u) / 100u;

		bl_pwm_set((uint8_t)p, true);
		if (want < DARKEST)
			want = DARKEST;
		EXPECT(light() == want, "%u %%: %u counts, not %u", p, light(), want);
		EXPECT(st_blk[ST_BL_DUTY] == (p < DARKEST_P ? DARKEST_P : p), "%u %%: status %u", p,
		       st_blk[ST_BL_DUTY]);
	}
}

/* set before the panel is on, off with it, on again with the same light */
static void test_order(void)
{
	reset();
	bl_pwm_level(0x4000u, false);
	flush();
	EXPECT(log_n == 0, "nothing written before the PWM has its pin: %d", log_n);
	EXPECT(st_blk[ST_BL_STATE] == BL_STATE_OFF, "state off: %u", st_blk[ST_BL_STATE]);
	bl_pwm_ready();
	EXPECT(light() == HALF_WAY, "the level set before: %u", light());
	EXPECT(st_blk[ST_BL_STATE] == BL_STATE_OFF, "the enable is not on yet");
	log_n = 0;
	bl_pwm_start();
	flush();
	EXPECT(log_n == 0 && st_blk[ST_BL_STATE] == BL_STATE_PWM, "start: the state alone");
	EXPECT(st16(ST_BL_FREQ) == FREQ_HZ && st16(ST_BL_ON) == HALF_WAY,
	       "status: %u Hz, %u counts", st16(ST_BL_FREQ), st16(ST_BL_ON));
	bl_pwm_stop();
	flush();
	EXPECT(log_n == 0 && st_blk[ST_BL_STATE] == BL_STATE_OFF, "stop: the state alone");
	bl_pwm_end();
	flush();
	EXPECT(log_n == 2 && log_a[0] == A_PINFN && log_a[1] == A_EN,
	       "end: the pin, then the PWM: %d writes", log_n);
	EXPECT(chip[A_PINFN] == 0x00u && chip[A_EN] == EN_END,
	       "an input, this channel alone off: %02X %02X", chip[A_PINFN], chip[A_EN]);
	log_n = 0;
	bl_pwm_set(25u, false);
	flush();
	EXPECT(log_n == 0, "nothing written after the end: %d", log_n);
	bl_pwm_ready();
	EXPECT(light() == 1024u && chip[A_PINFN] == PIN_PWM,
	       "on again with the light set meanwhile: %u", light());
}

/* BLD.DARK: away from the multiples of the frame rates */
static void clear_of_frames(unsigned int hz)
{
	static const unsigned int rate[] = { BL_RATE_A_HZ, BL_RATE_B_HZ, BL_RATE_C_HZ };
	unsigned int i;

	for (i = 0; i < 3u; i++) {
		unsigned int r = hz % rate[i];

		EXPECT(r >= BL_BEAT_HZ && rate[i] - r >= BL_BEAT_HZ,
		       "%u Hz is near a multiple of %u", hz, rate[i]);
	}
}

static void test_freq(void)
{
	unsigned int hz = PWM_FREQ_HZ(BOARD_BL_PWM_DIV2);

	EXPECT(hz == FREQ_HZ, "%u Hz", hz);
	clear_of_frames(hz);
}

int main(void)
{
	test_freq();
	test_ready();
	test_levels();
	test_percent();
	test_order();
	return expect_summary("test_bl_hw");
}
