// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the green LED's software PWM (hal/led_soft.c and board/pcb800869/gpio.c compiled
 * in; spec/led.md "Green LED"): the slot work of the Timer2 handler (LED_SOFT_SLOT(), the handler's
 * own text) for every level over 100 periods (lit slots, two pin writes per period, the frequency
 * floor), the driver's refusals and its order (every write with the interrupts masked, never Timer2
 * alone, the interrupts back as they were, a steady level stops the slots before its pin write),
 * the erase hook (the slots held and the pin dark, the period back after it) and the LED pin
 * writer, which leaves LED2 to the driver while the slots run. Built with SILMA_LED1_SOFT too
 * (BACKLIGHT=hw-pwm, spec/led.md "Red LED without PWM0"): the same slots for both LEDs. And with
 * the pins and the gpio.c of the RTD2556T board (TEST_RTD2556T_97), whose start-up has to leave
 * both LEDs dark and open drain.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

/* the SFR bits the code names (chip_sfr.h declares them for SDCC only) */
static unsigned char EA = 1;
static unsigned char P3_7 = 1;

/* kernel/kshared.h declares SDCC bit variables the host has no type for: the driver defines the
 * three bytes, which are all the code here uses of it
 */
#define SILMA_KERNEL_KSHARED_H

/*
 * register fake: every access gets a slot holding the current value; the next access (or flush())
 * commits a changed slot as a write, with the Timer2 mask and the period at the access
 */
#define MEM_SIZE 0x10000u
#define LOG_MAX  64
static uint8_t chip[MEM_SIZE];
static uint8_t slot;
static uint16_t slot_a;
static int slot_live;
static uint8_t slot_ea; /* EA and the period at the access (the write follows at once) */
static uint8_t slot_p;
static uint16_t log_a[LOG_MAX];
static uint8_t log_v[LOG_MAX];
static uint8_t log_ea[LOG_MAX];
static uint8_t log_p[LOG_MAX];
static int log_n;
static int pin_writes; /* writes of FE0F, all of them */

static void flush(void);

#define REG8(a) (*fake_reg((uint16_t)(a)))
uint8_t *fake_reg(uint16_t a);
#include "hal/led_soft.c"
#ifdef TEST_RTD2556T_97
#include "board/rtd2556t_97/gpio.c"
#else
#include "board/pcb800869/gpio.c"
#endif

static void flush(void)
{
	if (slot_live && slot != chip[slot_a]) {
		if (log_n < LOG_MAX) {
			log_a[log_n] = slot_a;
			log_v[log_n] = slot;
			log_ea[log_n] = slot_ea;
			log_p[log_n] = slot_p;
		}
		log_n++;
		if (slot_a == BOARD_PIN_LED2_REG)
			pin_writes++;
		chip[slot_a] = slot;
	}
	slot_live = 0;
}

uint8_t *fake_reg(uint16_t a)
{
	flush();
	slot_a = a;
	slot = chip[a];
	slot_ea = EA;
	slot_p = k_led_p;
	slot_live = 1;
	return &slot;
}

#define A_LED2 BOARD_PIN_LED2_REG
#define A_LED1 BOARD_PIN_LED1_REG

static void reset(void)
{
	memset(chip, 0, sizeof(chip));
	chip[A_LED2] = BOARD_PIN_LED2_OFF;
	chip[A_LED1] = 1u;
	k_led_p = 0u;
	k_led_n = 0u;
	k_led_s = 0u;
	EA = 1;
	slot_live = 0;
	log_n = 0;
	pin_writes = 0;
}

/* every logged write was made with the interrupts masked */
static int all_masked(void)
{
	int i;

	for (i = 0; i < log_n && i < LOG_MAX; i++)
		if (log_ea[i] != 0u)
			return 0;
	return 1;
}

/* one tick of the Timer2 handler's LED part (kernel/isr_timer2.c) */
static void tick(void)
{
	if (k_led_p != 0u)
		LED_SOFT_SLOT();
	flush();
}

static void test_level(uint8_t p, const char *name)
{
	unsigned int lit = 0u;
	unsigned int edges = 0u;
	unsigned int k;
	uint8_t was;

	reset();
	EXPECT(led_soft_set(LED_SOFT_N1, p) == E_OK, "%s: taken", name);
	flush();
	EXPECT(EA == 1u && all_masked() && log_n == 1 && log_a[0] == A_LED2 &&
		       log_v[0] == BOARD_PIN_LED2_ON,
	       "%s: one pin write (slot 0 lit) with the interrupts masked, then back", name);
	EXPECT(k_led_p == p && k_led_n == LED_SOFT_N1 && k_led_s == LED_SOFT_S1,
	       "%s: period %u, lit 1, next slot 1", name, p);
	/* the level of slot k is the pin after the tick that begins it; slot 0 = the driver's */
	pin_writes = 0;
	was = chip[A_LED2];
	if (was == BOARD_PIN_LED2_ON)
		lit++;
	for (k = 1u; k < 100u * p; k++) {
		tick();
		if (chip[A_LED2] == BOARD_PIN_LED2_ON) {
			lit++;
			if (was != BOARD_PIN_LED2_ON)
				edges++;
		}
		was = chip[A_LED2];
	}
	EXPECT(lit == 100u, "%s: 1 lit slot of %u in each of 100 periods: %u", name, p, lit);
	/* 100 periods: 99 changes to lit after the first (driver) one, 2 writes per period less 1
	 */
	EXPECT(edges == 99u && pin_writes == 199, "%s: 99 dark to lit, %d pin writes", name,
	       pin_writes);
	EXPECT(k_led_s == 0u, "%s: the slot counter wraps to 0 after a whole period", name);
}

static void test_floor(void)
{
	/* spec/led.md: one slot = one tick, 1.00012 ms at the RUN clock (t2_reload) */
	EXPECT(100000000000ULL / (LED_SOFT_P_MAX * 1000120ULL) == 19997ULL, "%s",
	       "5 slots: 199.97 Hz, the floor within the tick's 0.012 %");
	EXPECT(100000000000ULL / ((LED_SOFT_P_MAX + 1u) * 1000120ULL) < 19000ULL, "%s",
	       "6 slots: below the floor");
	EXPECT(100000000000ULL / (LED_SOFT_P10 * 1000120ULL) < 19000ULL, "%s",
	       "10 slots (the 10 % level): below the floor");
}

static void test_refused(uint8_t n, uint8_t p)
{
	reset();
	k_led_p = LED_SOFT_P25;
	k_led_n = LED_SOFT_N1;
	k_led_s = 3u;
	EXPECT(led_soft_set(n, p) == E_ARG, "n %u p %u: refused", n, p);
	flush();
	EXPECT(log_n == 0 && EA == 1u && k_led_p == LED_SOFT_P25 && k_led_s == 3u,
	       "n %u p %u: nothing written, interrupts untouched", n, p);
}

static void test_steady(uint8_t on)
{
	reset();
	(void)led_soft_set(LED_SOFT_N1, LED_SOFT_P20);
	tick();
	log_n = 0;
	EXPECT(led_soft_set(on, 0u) == E_OK, "steady %u: taken", on);
	flush();
	EXPECT(k_led_p == 0u && EA == 1u && all_masked(), "steady %u: slots stopped, masked", on);
	/* the pin write comes with the period already 0 (the slots stopped before it) */
	EXPECT(chip[A_LED2] == (on ? BOARD_PIN_LED2_ON : BOARD_PIN_LED2_OFF) &&
		       (log_n == 0 || (log_a[log_n - 1] == A_LED2 && log_p[log_n - 1] == 0u)),
	       "steady %u: pin %u after the stop", on, chip[A_LED2]);
	pin_writes = 0;
	tick();
	tick();
	EXPECT(pin_writes == 0, "steady %u: no slot writes", on);
}

static void test_erase(void)
{
	reset();
	(void)led_soft_set(LED_SOFT_N1, LED_SOFT_P50);
	flush();
	log_n = 0;
	led_soft_erase_begin();
	flush();
	EXPECT(EA == 1u && k_led_p == 0u && chip[A_LED2] == BOARD_PIN_LED2_OFF && log_n == 1 &&
		       log_p[0] == 0u && all_masked(),
	       "%s", "erase: the slots held, then the pin dark, masked; interrupts back");
	pin_writes = 0;
	tick();
	tick();
	EXPECT(pin_writes == 0, "%s", "erase: the held slots write no pin");
	led_soft_erase_end();
	EXPECT(EA == 1u && k_led_p == LED_SOFT_P50 && k_led_n == LED_SOFT_N1, "%s",
	       "erase end: the period back");
	/* interrupts masked before the erase stay masked after it */
	EA = 0;
	led_soft_erase_begin();
	led_soft_erase_end();
	EXPECT(EA == 0u && k_led_p == LED_SOFT_P50, "%s", "erase end: interrupts as they were");
	/* steady: no pin write, the period stays 0 */
	reset();
	chip[A_LED2] = BOARD_PIN_LED2_ON;
	led_soft_erase_begin();
	flush();
	EXPECT(log_n == 0 && EA == 1u && k_led_p == 0u, "%s", "erase, steady LED: pin untouched");
	led_soft_erase_end();
	EXPECT(k_led_p == 0u, "%s", "erase end, steady LED: still steady");
}

static void test_gpio(void)
{
	reset();
	(void)led_soft_set(LED_SOFT_N1, LED_SOFT_P25);
	flush();
	log_n = 0;
	gpio_leds(1u, 0u);
	flush();
	EXPECT(log_n == 1 && log_a[0] == A_LED1, "%s", "slots run: gpio_leds writes LED1 only");
	(void)led_soft_set(0u, 0u);
	log_n = 0;
	gpio_leds(0u, 1u);
	flush();
	EXPECT(chip[A_LED2] == 0u && chip[A_LED1] == 1u, "%s", "steady: gpio_leds writes both");
}

/* the slots with the red LED: 100 periods of @p slots on the pins @pins */
static void test_pins(uint8_t p, uint8_t pins)
{
	unsigned int red = 0u;
	unsigned int green = 0u;
	unsigned int k;

	reset();
	led_soft_pins(pins);
	EXPECT(led_soft_set(LED_SOFT_N1, p) == E_OK, "pins %u period %u: taken", pins, p);
	flush();
	for (k = 0u; k < 100u * p; k++) {
		red += chip[A_LED1] == BOARD_PIN_LED1_ON;
		green += chip[A_LED2] == BOARD_PIN_LED2_ON;
		tick();
	}
	EXPECT(red == ((pins & LED_SOFT_PIN_RED) ? 100u : 0u) &&
		       green == ((pins & LED_SOFT_PIN_GREEN) ? 100u : 0u),
	       "pins %u period %u: red %u, green %u lit slots of 100 periods", pins, p, red, green);
	log_n = 0;
	gpio_leds(1u, 1u);
	gpio_leds(0u, 0u);
	flush();
	EXPECT(log_n == 0, "pins %u period %u: gpio_leds leaves both to the slots", pins, p);
	led_soft_erase_begin();
	flush();
	EXPECT(chip[A_LED1] == 1u && chip[A_LED2] == 1u && k_led_p == 0u && EA == 1u,
	       "pins %u period %u: both dark for an erase", pins, p);
	led_soft_erase_end();
	EXPECT(k_led_p == p, "pins %u period %u: the period back", pins, p);
	/* steady on the same pins, then dark */
	log_n = 0;
	EXPECT(led_soft_set(LED_SOFT_N1, 0u) == E_OK, "pins %u: steady taken", pins);
	flush();
	EXPECT(chip[A_LED1] == ((pins & LED_SOFT_PIN_RED) ? 0u : 1u) &&
		       chip[A_LED2] == ((pins & LED_SOFT_PIN_GREEN) ? 0u : 1u) && all_masked(),
	       "pins %u: steady lit %u %u, masked", pins, chip[A_LED1], chip[A_LED2]);
	(void)led_soft_set(0u, 0u);
	flush();
	EXPECT(chip[A_LED1] == 1u && chip[A_LED2] == 1u, "pins %u: both dark", pins);
	gpio_leds(0u, 0u);
	flush();
	EXPECT(chip[A_LED1] == 0u && chip[A_LED2] == 0u, "steady: gpio_leds writes both");
}

static void test_red(void)
{
	uint8_t pins;

	for (pins = 0u; pins <= (LED_SOFT_PIN_RED | LED_SOFT_PIN_GREEN); pins++) {
		test_pins(LED_SOFT_P50, pins);
		test_pins(LED_SOFT_P25, pins);
		test_pins(LED_SOFT_P20, pins);
	}
}

/* the place of the last write to @a in the log, -1 = none */
static int written(uint16_t a)
{
	int i;

	for (i = log_n - 1; i >= 0; i--)
		if (log_a[i] == a)
			return i;
	return -1;
}

/* the start-up from the registers of a reset: each LED dark before its pin becomes an output */
static void test_start(void)
{
	reset();
	chip[A_LED1] = BOARD_PIN_LED1_ON;
	chip[A_LED2] = BOARD_PIN_LED2_ON;
	gpio_safe_init();
	flush();
	EXPECT(log_n <= LOG_MAX, "start: %d writes, the log is too short", log_n);
	EXPECT(chip[A_LED1] == BOARD_PIN_LED1_OFF && chip[A_LED2] == BOARD_PIN_LED2_OFF, "%s",
	       "start: both LEDs dark");
	EXPECT(chip[BOARD_PIN_LED1_FN_REG] == BOARD_PIN_LED1_FN &&
		       chip[BOARD_PIN_LED2_FN_REG] == BOARD_PIN_LED2_FN,
	       "start: pin functions %u %u", chip[BOARD_PIN_LED1_FN_REG],
	       chip[BOARD_PIN_LED2_FN_REG]);
	EXPECT(written(A_LED1) >= 0 && written(A_LED1) < written(BOARD_PIN_LED1_FN_REG) &&
		       written(A_LED2) >= 0 && written(A_LED2) < written(BOARD_PIN_LED2_FN_REG),
	       "%s", "start: the level before the function");
}

int main(void)
{
	(void)P3_7;
	test_start();
	if (LED_SOFT_RED) {
		test_red();
		return expect_summary("test_led_soft (red too)");
	}
	test_floor();
	test_level(LED_SOFT_P50, "50 %");
	test_level(LED_SOFT_P25, "25 %");
	test_level(LED_SOFT_P20, "20 %");
	test_refused(LED_SOFT_N1, LED_SOFT_P10);
	test_refused(LED_SOFT_N1, 1u);
	test_refused(LED_SOFT_N1, LED_SOFT_P_MAX + 1u);
	test_refused(0u, LED_SOFT_P25);
	test_refused(LED_SOFT_P25, LED_SOFT_P25);
	test_steady(0u);
	test_steady(1u);
	test_erase();
	test_gpio();
	return expect_summary("test_led_soft");
}
