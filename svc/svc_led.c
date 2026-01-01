// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LED service: M0 and M2 LED states (spec/board/pcb800869.md, "M0 states", "M2 states"), M3: the
 * LED settings of the settings store (spec/settings/values.tsv led_active / led_save).
 */
#include "hal/gpio.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "board.h"
#include "svc/svc.h"

/*
 * the LED settings in the order of the choices of spec/osd/menu.tsv page "led" (the firmware menu's
 * MENU_VAL_LED_*) = the values of spec/settings/values.tsv led_active / led_save
 * (tests/host/test_svc_led.c checks the ranges and defaults); EV_START sets the build default
 * (ON, STEADY), svc_led_values() a menu change or the store's load
 */
enum led_act {
	LED_ACT_ON,
	LED_ACT_OFF,
	/*
	 * Dim = On. A dim LED needs a PWM source; Timer1 is the backlight soft PWM of the
	 * debug image (hal/bl_pwm.h, SILMA_BL_PWM) and the backlight is on while the picture is
	 * active, so there is no free PWM source in this state
	 */
	LED_ACT_DIM,
};

enum led_ps {
	LED_PS_OFF,
	LED_PS_BREATH,
	LED_PS_STEADY,
};

/* L12: the one state of the service */
static struct {
	uint8_t state; /* LED_ST_* shown */
	uint8_t blink; /* SAFE / breathing: LED1 phase */
	uint8_t act;   /* setting "Active" (enum led_act; store value led_active) */
	uint8_t ps;    /* setting "Power save" (enum led_ps; store value led_save) */
} XDATA led_svc;

static void led_show(uint8_t s)
{
	uint8_t on; /* a byte, not a bool: the image's bit space is full */

	led_svc.state = s;
	st_blk[ST_LED] = s;
	switch (s) {
	case LED_ST_HOLDOFF:
		gpio_leds(0u, 0u);
		break;
	case LED_ST_RUN:
		gpio_leds(1u, 0u);
		break;
	case LED_ST_SAFE:
		gpio_leds(1u, led_svc.blink);
		break;
	case LED_ST_SAVE:
		/*
		 * Breathing: a slow on / off pulse of LED1 by TMR_LED; a fade needs Timer1, which
		 * is free here only while the backlight is off (hal/bl_pwm.h): open item
		 */
		on = led_svc.ps == LED_PS_STEADY ||
		     (led_svc.ps == LED_PS_BREATH && led_svc.blink == 0u);
		gpio_leds(1u, on ? 0u : 1u); /* pin values: 0 = on */
		break;
	case LED_ST_ACTIVE:
		gpio_leds(led_svc.act == LED_ACT_OFF ? 1u : 0u, 1u);
		break;
	default: /* LED_ST_BOOT */
		gpio_leds(1u, 1u);
		break;
	}
}

/* power save: LED1 by the setting, the pulse timer for Breathing (from its first phase) */
static void led_save_enter(void)
{
	led_svc.blink = 0u;
	led_show(LED_ST_SAVE);
	if (led_svc.ps == LED_PS_BREATH)
		k_timer_start(TMR_LED, LED_BREATH_HALF_MS);
}

void svc_led_run(uint8_t ev)
{
	switch (ev) {
	case EV_START:
		/*
		 * power save shows LED1 steady as the factory firmware does
		 * (reference read: steady red from 0.35 s, no blink). The
		 * store's EV_START (posted after this one) hands over the saved values with
		 * svc_led_values() before any EV_LED_SAVE / EV_LED_ACTIVE (those wait for a
		 * signal result); safe mode starts no store and keeps these
		 */
		led_svc.act = LED_ACT_ON;
		led_svc.ps = LED_PS_STEADY;
		led_show(LED_ST_BOOT);
		break;
	case EV_HOLDOFF:
		led_show(LED_ST_HOLDOFF);
		break;
	case EV_RUN:
		led_show(LED_ST_RUN);
		break;
	case EV_LED_SAVE: /* SVC_HDMI runs only in MODE_RUN: never over SAFE or HOLDOFF */
		led_save_enter();
		break;
	case EV_LED_ACTIVE:
		led_show(LED_ST_ACTIVE);
		break;
	case EV_SAFE:
		led_svc.blink = 0u;
		led_show(LED_ST_SAFE);
		k_timer_start(TMR_LED, LED_SAFE_HALF_PERIOD_MS);
		break;
	case EV_TIMER:
		if (led_svc.state == LED_ST_SAFE) {
			led_svc.blink = (uint8_t)(led_svc.blink ^ 1u);
			led_show(LED_ST_SAFE);
			k_timer_start(TMR_LED, LED_SAFE_HALF_PERIOD_MS);
		} else if (led_svc.state == LED_ST_SAVE && led_svc.ps == LED_PS_BREATH) {
			led_svc.blink = (uint8_t)(led_svc.blink ^ 1u);
			led_show(LED_ST_SAVE);
			k_timer_start(TMR_LED, LED_BREATH_HALF_MS);
		}
		break;
	default:
		break;
	}
}

void svc_led_values(uint8_t act, uint8_t ps)
{
	led_svc.act = act;
	led_svc.ps = ps;
	/*
	 * the shown state takes the new value now, not by a posted event (an EV_LED_ACTIVE already
	 * queued would run first and be undone); power save starts its pulse again (or not)
	 */
	if (led_svc.state == LED_ST_SAVE)
		led_save_enter();
	else if (led_svc.state == LED_ST_ACTIVE)
		led_show(LED_ST_ACTIVE);
}
