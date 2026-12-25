// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the backlight by a PWM of the chip (hal/bl_hw.c, compiled in; spec/backlight.md
 * "Hardware PWM") with the pins and the channel of the RTD2556T board: the light of every level and
 * every percentage, the register writes and their order (the pin last when the PWM comes, first
 * when it goes), the bits of the other channels kept, nothing written to the clock source (FF3A,
 * where a watchdog enable is) or the backlight's enable, nothing at all while the PWM is not on its
 * pin, and the status bytes. Whether a write of an unchanged high byte loads the duty is the
 * emulator's case.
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

#define A_SRC    0xFF3Au
#define A_DIV1   0xFF3Cu
#define A_DIVHI  0xFF43u
#define A_DIVLO  0xFF45u
#define A_LEVEL  0xFF46u
#define A_FRAME  0xFF47u
#define A_EN     0xFF48u
#define A_STAGE  0xFF49u
#define A_DUTYH  0xFF51u
#define A_DUTYL  0xFF52u
#define A_WIDTH  0xFF53u
#define A_COUNT  0xFF54u
#define A_ENABLE 0xFE14u /* the backlight's enable */
#define A_PINFN  0x1025u

/* every bit of PWM5 wrong, the bits of the other channels a pattern that has to stay */
static void reset(void)
{
	memset(chip, 0x5A, sizeof(chip));
	chip[A_SRC] = 0x40u; /* watchdog enable 2 */
	chip[A_DIV1] = 0xFFu;
	chip[A_DIVHI] = 0xAFu;
	chip[A_LEVEL] = 0x35u;
	chip[A_FRAME] = 0x6Au;
	chip[A_EN] = 0xD5u;
	chip[A_STAGE] = 0x91u;
	chip[A_DUTYH] = 0x01u;
	chip[A_DUTYL] = 0x1Cu; /* PWM4 duty bits 3:0 */
	chip[A_WIDTH] = 0xEAu;
	chip[A_COUNT] = 0x35u;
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

/* counts of light in a period, as the pin shows them: high, so dark, for the duty */
static unsigned int light(void)
{
	flush();
	return PWM_PERIOD - ((unsigned int)chip[A_DUTYH] << 4 | chip[A_DUTYL] >> 4);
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
	EXPECT(chip[A_DIV1] == 0xF3u, "no first divider, the others kept: %02X", chip[A_DIV1]);
	EXPECT(chip[A_DIVHI] == 0xA0u && chip[A_DIVLO] == 14u, "second divider 14: %02X %02X",
	       chip[A_DIVHI], chip[A_DIVLO]);
	EXPECT(chip[A_LEVEL] == 0x15u, "high for the duty, the others kept: %02X", chip[A_LEVEL]);
	EXPECT(chip[A_FRAME] == 0x4Au, "no restart at a frame: %02X", chip[A_FRAME]);
	EXPECT(chip[A_EN] == 0x35u, "on, the duty loads at its write: %02X", chip[A_EN]);
	EXPECT(chip[A_STAGE] == 0x31u, "both dividers, no gate: %02X", chip[A_STAGE]);
	EXPECT(chip[A_WIDTH] == 0xCAu, "12 bits: %02X", chip[A_WIDTH]);
	EXPECT(chip[A_COUNT] == 0x15u, "a duty, not a count: %02X", chip[A_COUNT]);
	EXPECT(light() == PWM_PERIOD, "no brightness set yet: full light, not %u", light());
	EXPECT(chip[A_DUTYL] == 0x0Cu, "PWM4's duty bits kept: %02X", chip[A_DUTYL]);
	EXPECT(chip[A_PINFN] == 0x03u && last_write(A_PINFN) == log_n - 1, "the pin last: %02X",
	       chip[A_PINFN]);
	EXPECT(last_write(A_DUTYL) < last_write(A_DUTYH) && last_write(A_DUTYH) < last_write(A_EN),
	       "duty low, duty high, then the enable");
	for (i = 0; i < log_n && i < LOG_MAX; i++)
		EXPECT(log_a[i] == A_PINFN || (log_a[i] >= A_DIV1 && log_a[i] <= A_COUNT),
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

	reset();
	bl_pwm_ready();
	for (l = 0; l <= BL_PWM_LEVEL_FULL; l++) {
		double want = 98.0 + (4096.0 - 98.0) * l / BL_PWM_LEVEL_FULL;

		bl_pwm_level((uint16_t)l, true);
		got = light();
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
	EXPECT(light() == 98u, "the darkest: %u counts", light());
	EXPECT((chip[A_DUTYL] & 0x0Fu) == 0x0Cu, "PWM4's duty bits kept");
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
		if (want < 98u)
			want = 98u;
		EXPECT(light() == want, "%u %%: %u counts, not %u", p, light(), want);
		EXPECT(st_blk[ST_BL_DUTY] == (p < 2u ? 2u : p), "%u %%: status %u", p,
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
	EXPECT(light() == 2097u, "the level set before: %u", light());
	EXPECT(st_blk[ST_BL_STATE] == BL_STATE_OFF, "the enable is not on yet");
	log_n = 0;
	bl_pwm_start();
	flush();
	EXPECT(log_n == 0 && st_blk[ST_BL_STATE] == BL_STATE_PWM, "start: the state alone");
	EXPECT(st16(ST_BL_FREQ) == 233u && st16(ST_BL_ON) == 2097u, "status: %u Hz, %u counts",
	       st16(ST_BL_FREQ), st16(ST_BL_ON));
	bl_pwm_stop();
	flush();
	EXPECT(log_n == 0 && st_blk[ST_BL_STATE] == BL_STATE_OFF, "stop: the state alone");
	bl_pwm_end();
	flush();
	EXPECT(log_n == 2 && log_a[0] == A_PINFN && log_a[1] == A_EN,
	       "end: the pin, then the PWM: %d writes", log_n);
	EXPECT(chip[A_PINFN] == 0x00u && chip[A_EN] == 0x15u, "an input, PWM5 alone off: %02X %02X",
	       chip[A_PINFN], chip[A_EN]);
	log_n = 0;
	bl_pwm_set(25u, false);
	flush();
	EXPECT(log_n == 0, "nothing written after the end: %d", log_n);
	bl_pwm_ready();
	EXPECT(light() == 1024u && chip[A_PINFN] == 0x03u,
	       "on again with the light set meanwhile: %u", light());
}

/* BLD.DARK: away from the multiples of the frame rates */
static void test_freq(void)
{
	static const unsigned int rate[] = { BL_RATE_A_HZ, BL_RATE_B_HZ, BL_RATE_C_HZ };
	unsigned int hz = PWM_FREQ_HZ(BOARD_BL_PWM_DIV2);
	unsigned int i;

	EXPECT(hz == 233u, "%u Hz", hz);
	for (i = 0; i < 3u; i++) {
		unsigned int r = hz % rate[i];

		EXPECT(r >= BL_BEAT_HZ && rate[i] - r >= BL_BEAT_HZ,
		       "%u Hz is near a multiple of %u", hz, rate[i]);
	}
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
