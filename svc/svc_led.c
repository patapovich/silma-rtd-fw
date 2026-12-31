// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LED service: M0 and M2 LED states (spec/board/pcb800869.md, "M0 states", "M2 states"), M3: the
 * LED settings of the settings store, a colour for the picture, one for no picture and a brightness
 * (spec/led_menu.md, spec/settings/values.tsv led_picture / led_nosignal). The red LED dims by PWM0
 * (hal/led_pwm.h), the green one by the tick slots (hal/led_soft.h); with the backlight on PWM0
 * (LED_SOFT_RED) both take the slots.
 */
#include "hal/led_pwm.h"
#include "hal/led_soft.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "board.h"
#include "svc/led_states.h"
#include "svc/svc.h"

/*
 * spec/led_menu.md "Reset blink": after a settings reset (EV_LED_WINK) both LEDs dark
 * 250 ms, then both lit at 100 % for 500 ms, then the shown state again
 */
#define LED_WINK_DARK_MS 250u
#define LED_WINK_LIT_MS  500u
/* led_svc.wink: none, the dark part, the lit part */
#define LED_WINK_NONE 0u
#define LED_WINK_DARK 1u
#define LED_WINK_LIT  2u
/* led_menu.states: the looks a setting has: SVC_LED_PICTURE, SVC_LED_NO_PICTURE */
#define LED_LOOKS (SVC_LED_NO_PICTURE + 1u)
/* led.levels: a level in counts of the PWM period, to the nearest count */
#define LED_DUTY(period) ((uint16_t)((LED_PWM_PERIOD + (period) / 2u) / (period)))

/* L12: the one state of the service */
static struct {
	uint8_t state;        /* LED_ST_* shown */
	uint8_t dark;         /* SAFE: the dark half of its blink */
	uint8_t wink;         /* LED_WINK_*: the reset blink over the shown state */
	uint8_t v[LED_LOOKS]; /* the looks of the settings (LED_V()) */
	uint8_t look;         /* svc_led_look(): the look the menu shows, or SVC_LED_OWN */
} XDATA led_svc;

/*
 * the light of each level (enum led_level) as both LEDs make it exactly (spec/led.md "Slots, levels
 * and frequency"): the period of the green LED's one lit slot, 0 = steady; the red LED's duty
 */
static const uint8_t
	CODE led_period[LED_V_LEVELS] = { 0u, LED_SOFT_P50, LED_SOFT_P25, LED_SOFT_P20 };
#if !LED_SOFT_RED
static const uint16_t
	CODE led_duty[LED_V_LEVELS] = { LED_PWM_PERIOD, LED_DUTY(LED_SOFT_P50),
					LED_DUTY(LED_SOFT_P25), LED_DUTY(LED_SOFT_P20) };

/* the red LED by PWM0, or its steady pin */
static void led_red(uint8_t lit, uint8_t lv)
{
	if (lit != 0u && lv != LED_LV_100)
		led_pwm_on(led_duty[lv]);
	else
		led_pwm_off(lit);
}
#else
#define led_red(lit, lv) ((void)(lit), (void)(lv))
#endif

/* both pins for a look (LED_V()); an LED the colour does not name is dark */
static void led_light(uint8_t v)
{
	uint8_t c = LED_V_COLOUR(v);
	uint8_t lit = BOARD_LED1_FOR(c) ? 1u : 0u;
	uint8_t slots = BOARD_LED2_FOR(c) ? 1u : 0u; /* the slots light an LED */

	v = LED_V_LEVEL(v);
	led_red(lit, v);
	led_soft_pins((lit != 0u ? LED_SOFT_PIN_RED : 0u) |
		      (slots != 0u ? LED_SOFT_PIN_GREEN : 0u));
	if (LED_SOFT_RED)
		slots |= lit;
	(void)led_soft_set(slots, slots != 0u ? led_period[v] : 0u);
}

/* the look the settings give a shown state, SVC_LED_OWN for a fixed one: BOOT, HOLDOFF, SAFE */
static uint8_t led_user(uint8_t s)
{
	if (s == LED_ST_ACTIVE)
		return SVC_LED_PICTURE;
	if (s == LED_ST_RUN || s == LED_ST_SAVE)
		return SVC_LED_NO_PICTURE;
	return SVC_LED_OWN;
}

/* the shown state; only the reset blink and SAFE start a timer */
static void led_show(void)
{
	uint8_t u = led_user(led_svc.state);
	uint8_t v = LED_V(LED_LV_100, LED_COL_OFF); /* LED_ST_BOOT, a dark half */

	st_blk[ST_LED] = led_svc.state;
	if (led_svc.wink == LED_WINK_DARK) {
		k_timer_start(TMR_LED, LED_WINK_DARK_MS);
	} else if (led_svc.wink == LED_WINK_LIT) {
		v = LED_V(LED_LV_100, LED_COL_BOTH);
		k_timer_start(TMR_LED, LED_WINK_LIT_MS);
	} else if (led_svc.state == LED_ST_HOLDOFF) {
		v = LED_V(LED_LV_100, LED_COL_BOTH);
	} else if (led_svc.state == LED_ST_SAFE) {
		if (led_svc.dark == 0u)
			v = LED_V(LED_LV_100, LED_COL_RED);
		k_timer_start(TMR_LED, LED_SAFE_HALF_PERIOD_MS);
	} else if (u != SVC_LED_OWN) {
		if (led_svc.look != SVC_LED_OWN)
			u = led_svc.look;
		v = led_svc.v[u];
	}
	led_light(v);
}

/* show a state from its start: SAFE lit; a reset blink ends here, the new state shows at once */
static void led_enter(uint8_t s)
{
	/* the panel cannot be used (E_PANEL_DATA, E_CLK): the fault look stays */
	if (k_pnl_eclk && led_user(s) != SVC_LED_OWN)
		s = LED_ST_SAFE;
	led_svc.state = s;
	led_svc.dark = 0u;
	led_svc.wink = LED_WINK_NONE;
	led_show();
}

/* the shown state takes a change of its look now, not by a posted event (an EV_LED_ACTIVE already
 * queued would run first and be undone); a fixed look has nothing to take
 */
static void led_again(void)
{
	if (led_user(led_svc.state) != SVC_LED_OWN)
		led_enter(led_svc.state);
}

void svc_led_run(uint8_t ev)
{
	switch (ev) {
	case EV_START:
		/*
		 * the factory looks (power save steady as the factory firmware,
		 * reference read). The store's EV_START (posted after this one)
		 * hands over the saved values with svc_led_values() before any user state (those
		 * wait for a signal result); safe mode starts no store and keeps these
		 */
		led_svc.v[SVC_LED_PICTURE] = LED_V_FACTORY_PICTURE;
		led_svc.v[SVC_LED_NO_PICTURE] = LED_V_FACTORY_NOSIGNAL;
		led_svc.look = SVC_LED_OWN;
		led_enter(LED_ST_BOOT);
		break;
	case EV_HOLDOFF:
		led_enter(LED_ST_HOLDOFF);
		break;
	case EV_RUN:
		led_enter(LED_ST_RUN);
		break;
	case EV_LED_SAVE: /* SVC_HDMI runs only in MODE_RUN: never over SAFE or HOLDOFF */
		led_enter(LED_ST_SAVE);
		break;
	case EV_LED_ACTIVE:
		led_enter(LED_ST_ACTIVE);
		break;
	case EV_SAFE:
		led_enter(LED_ST_SAFE);
		break;
	case EV_LED_WINK:
		/* never over SAFE or the hold-off: their looks tell a fault or a boot phase */
		if (led_svc.state != LED_ST_SAFE && led_svc.state != LED_ST_HOLDOFF) {
			led_svc.wink = LED_WINK_DARK;
			led_show();
		}
		break;
	case EV_TIMER:
		if (led_svc.wink == LED_WINK_DARK) {
			led_svc.wink = LED_WINK_LIT;
			led_show();
		} else if (led_svc.wink == LED_WINK_LIT) {
			led_enter(led_svc.state); /* the blink is over */
		} else if (led_svc.state == LED_ST_SAFE) {
			led_svc.dark = (uint8_t)(led_svc.dark ^ 1u);
			led_show();
		}
		break; /* a timer left by the state before: nothing */
	default:
		break;
	}
}

void svc_led_values(uint8_t pic, uint8_t nosig)
{
	led_svc.v[SVC_LED_PICTURE] = pic;
	led_svc.v[SVC_LED_NO_PICTURE] = nosig;
	led_again();
}

void svc_led_look(uint8_t look)
{
	if (led_svc.look == look)
		return;
	led_svc.look = look;
	led_again();
}
