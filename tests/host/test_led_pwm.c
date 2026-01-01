// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the red LED's PWM0 driver (hal/led_pwm.c, compiled in; spec/led.md): the duty of
 * every level against the formula, the register writes of led_pwm_on() / led_pwm_off() and their
 * order (pin last on start; latch first, enable last on stop), the other channels' bits kept, and
 * no write to the registers the recipe leaves at reset (FF3A, FF3B, FF47, FF53, FFF2) or to pin 80.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "tests/host/expect.h"

/*
 * register fake: every access gets a slot holding the current value; the next access (or flush())
 * commits a changed slot as a write. Every value written here differs from the value before it,
 * so no write goes unseen.
 */
#define MEM_SIZE 0x10000u
#define LOG_MAX  32
static uint8_t chip[MEM_SIZE];
static uint8_t slot;
static uint16_t slot_a;
static int slot_live;
static uint16_t log_a[LOG_MAX];
static uint8_t log_v[LOG_MAX];
static int log_n;

static void flush(void)
{
	if (slot_live && slot != chip[slot_a]) {
		if (log_n < LOG_MAX) {
			log_a[log_n] = slot_a;
			log_v[log_n] = slot;
		}
		log_n++;
		chip[slot_a] = slot;
	}
	slot_live = 0;
}

static uint8_t *fake_reg(uint16_t a)
{
	flush();
	slot_a = a;
	slot = chip[a];
	slot_live = 1;
	return &slot;
}

#define REG8(a) (*fake_reg((uint16_t)(a)))
#include "hal/led_pwm.c"

#define A_SRC   0xFF3Au
#define A_DIV1  0xFF3Bu
#define A_DIVHI 0xFF3Du
#define A_DIVLO 0xFF3Eu
#define A_LEVEL 0xFF46u
#define A_FRAME 0xFF47u
#define A_EN    0xFF48u
#define A_STAGE 0xFF49u
#define A_DUTYH 0xFF4Au
#define A_DUTYL 0xFF4Cu
#define A_WIDTH 0xFF53u
#define A_STOP  0xFFF2u
#define A_LATCH 0xFE0Eu
#define A_PINFN 0x101Eu
#define A_PIN80 0x1032u

/* the reset state of the chip as the recipe assumes it, with the other channels' bits set */
static void reset(void)
{
	memset(chip, 0, sizeof(chip));
	chip[A_SRC] = 0x40u;   /* watchdog enable 2 */
	chip[A_DIVHI] = 0xA0u; /* PWM1 divider bits 11:8 */
	chip[A_DIVLO] = 0x1Fu;
	chip[A_LEVEL] = 0xF0u; /* other channels */
	chip[A_EN] = 0x3Eu;    /* other channels' enables */
	chip[A_STAGE] = 0x0Eu;
	chip[A_DUTYL] = 0x50u; /* PWM1 duty bits 3:0 */
	chip[A_DUTYH] = 0xEEu; /* no tested duty: its write shows */
	chip[A_LATCH] = 0x01u; /* LED off */
	chip[A_PINFN] = 0x01u; /* push-pull */
	chip[A_PIN80] = 0x01u;
	slot_live = 0;
	log_n = 0;
}

static int written(uint16_t a)
{
	int i;

	for (i = 0; i < log_n && i < LOG_MAX; i++)
		if (log_a[i] == a)
			return 1;
	return 0;
}

/* index of the last write of @a, -1 = none */
static int last_write(uint16_t a)
{
	int i;
	int at = -1;

	for (i = 0; i < log_n && i < LOG_MAX; i++)
		if (log_a[i] == a)
			at = i;
	return at;
}

static void untouched(const char *what)
{
	EXPECT(!written(A_SRC) && !written(A_DIV1) && !written(A_FRAME) && !written(A_WIDTH) &&
		       !written(A_STOP) && !written(A_PIN80),
	       "%s: FF3A, FF3B, FF47, FF53, FFF2 and pin 80 not written", what);
}

static void test_duty(void)
{
	/* spec/led.md: 50 % = 2048, 25 % = 1024, 10 % = 410 counts */
	EXPECT(LED_PWM_DUTY(LED_PWM_DIM50) == 2048u, "50 %% = %u", LED_PWM_DUTY(LED_PWM_DIM50));
	EXPECT(LED_PWM_DUTY(LED_PWM_DIM25) == 1024u, "25 %% = %u", LED_PWM_DUTY(LED_PWM_DIM25));
	EXPECT(LED_PWM_DUTY(LED_PWM_DIM10) == 410u, "10 %% = %u", LED_PWM_DUTY(LED_PWM_DIM10));
	/* the frequency of the recipe: f_src / ((N + 1) x 4096) */
	EXPECT(14318180UL / ((LED_PWM_DIV2 + 1u) * LED_PWM_PERIOD) == 1165UL,
	       "crystal source: %lu Hz", 14318180UL / ((LED_PWM_DIV2 + 1u) * LED_PWM_PERIOD));
}

static void test_on(uint16_t duty)
{
	reset();
	led_pwm_on(duty);
	flush();
	EXPECT(chip[A_DIVHI] == 0xA0u, "duty %u: divider bits 11:8 = 0, PWM1's kept: %02X", duty,
	       chip[A_DIVHI]);
	EXPECT(chip[A_DIVLO] == LED_PWM_DIV2, "duty %u: divider bits 7:0 = %02X", duty,
	       chip[A_DIVLO]);
	EXPECT(chip[A_STAGE] == 0x0Fu, "duty %u: both dividers, others kept: %02X", duty,
	       chip[A_STAGE]);
	EXPECT(chip[A_LEVEL] == 0xF1u, "duty %u: LOW level, others kept: %02X", duty,
	       chip[A_LEVEL]);
	EXPECT(chip[A_DUTYL] == (uint8_t)(0x50u | (duty & 0x0Fu)),
	       "duty %u: bits 3:0, PWM1's kept: %02X", duty, chip[A_DUTYL]);
	EXPECT(chip[A_DUTYH] == (uint8_t)(duty >> 4), "duty %u: bits 11:4 = %02X", duty,
	       chip[A_DUTYH]);
	EXPECT(chip[A_EN] == 0x3Fu, "duty %u: enable on, others kept: %02X", duty, chip[A_EN]);
	EXPECT(chip[A_PINFN] == 0x05u, "duty %u: pin 45 PWM0: %02X", duty, chip[A_PINFN]);
	EXPECT(log_n <= LOG_MAX && last_write(A_PINFN) == log_n - 1,
	       "duty %u: the pin is the last write", duty);
	EXPECT(last_write(A_DUTYL) < last_write(A_DUTYH) && last_write(A_DUTYH) < last_write(A_EN),
	       "duty %u: duty low, duty high (loads it), then the enable", duty);
	EXPECT(last_write(A_DIVLO) < last_write(A_DUTYH) &&
		       last_write(A_STAGE) < last_write(A_EN) &&
		       last_write(A_LEVEL) < last_write(A_EN),
	       "duty %u: the clock and the level before the duty and the enable", duty);
	EXPECT(!written(A_LATCH), "duty %u: the latch not written", duty);
	untouched("led_pwm_on");
}

static void test_off(uint8_t lit)
{
	reset();
	led_pwm_on(LED_PWM_DUTY(LED_PWM_DIM25));
	flush();
	log_n = 0;
	led_pwm_off(lit);
	flush();
	EXPECT(chip[A_LATCH] == (lit != 0u ? 0x00u : 0x01u), "off(%u): latch %02X", lit,
	       chip[A_LATCH]);
	EXPECT(chip[A_PINFN] == 0x01u, "off(%u): pin 45 push-pull: %02X", lit, chip[A_PINFN]);
	EXPECT(chip[A_EN] == 0x3Eu, "off(%u): enable off, others kept: %02X", lit, chip[A_EN]);
	/* off(0): the latch is already 1, so its write shows no change */
	EXPECT(lit == 0u || last_write(A_LATCH) == 0, "off(%u): the latch first", lit);
	EXPECT(last_write(A_PINFN) < last_write(A_EN) && last_write(A_EN) == log_n - 1,
	       "off(%u): the pin before the enable, the enable last", lit);
	untouched("led_pwm_off");
}

int main(void)
{
	test_duty();
	test_on(LED_PWM_DUTY(LED_PWM_DIM10));
	test_on(LED_PWM_DUTY(LED_PWM_DIM25));
	test_on(LED_PWM_DUTY(LED_PWM_DIM50));
	test_on(LED_PWM_PERIOD - 1u);
	test_on(1u);
	test_off(1u);
	test_off(0u);
	return expect_summary("test_led_pwm");
}
