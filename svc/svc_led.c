// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LED service: M0 and M2 LED states (spec/board/pcb800869.md, "M0 states", "M2 states"), M3: the
 * LED settings of the settings store, a colour, style and level per user state and Swap
 * (spec/led_menu.md, spec/settings/values.tsv led_picture / led_search / led_nosignal / led_swap).
 * The red LED dims by PWM0 (hal/led_pwm.h), the green one by the tick slots (hal/led_soft.h); with
 * the backlight on PWM0 (LED_SOFT_RED) both take the slots.
 */
#include "hal/led_pwm.h"
#include "hal/led_soft.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "board.h"
#include "svc/led_states.h"
#include "svc/svc.h"

/*
 * spec/led_menu.md "Style timing": Blink = 0.5 s at the level, 1.5 s dark (slower and
 * uneven against SAFE's even 1 Hz); Breathing = 16 steps up and 16 down of 125 ms (4 s), step k
 * gives the level x (k / 16)^2
 */
#define LED_BLINK_ON_MS    500u
#define LED_BLINK_OFF_MS   1500u
#define LED_BREATH_STEP_MS 125u
#define LED_BREATH_TOP     16u
/*
 * spec/led_menu.md "Reset blink": after a settings reset (EV_LED_WINK) both LEDs dark
 * 250 ms, then both lit at 100 % for 500 ms, then the shown state again from its first phase
 */
#define LED_WINK_DARK_MS 250u
#define LED_WINK_LIT_MS  500u
/* led_svc.wink: none, the dark part, the lit part */
#define LED_WINK_NONE 0u
#define LED_WINK_DARK 1u
#define LED_WINK_LIT  2u
/* the steps of one breath, up and down */
#define LED_BREATH_STEPS (LED_BREATH_TOP + LED_BREATH_TOP)
/* the PWM0 counts of one unit of k^2 at 100 % (k = LED_BREATH_TOP: the whole period) */
#define LED_DUTY_UNIT (LED_PWM_PERIOD / (LED_BREATH_TOP * LED_BREATH_TOP))
/* the breath's k^2 range */
#define LED_K2_TOP (LED_BREATH_TOP * LED_BREATH_TOP)
/* LED_K2_TOP as a shift (asserted below), no multiplication */
#define LED_K2_SHIFT 8u
/* the largest dividend of led_div: the whole period + the rounding */
#define LED_DIV_X_MAX (LED_PWM_PERIOD + LED_SOFT_P_MAX / LED_ROUND_DIV)
/* the highest quotient bit of led_div (asserted below: LED_DIV_X_MAX fits) */
#define LED_DIV_TOP 12u
/* the red duty rounds to the nearest count: + den / 2 before the division by den */
#define LED_ROUND_DIV 2u

/* the user states (spec/led_menu.md "States the user sets"), index of led_svc.v */
#define LED_U_PICTURE  0u
#define LED_U_SEARCH   1u
#define LED_U_NOSIGNAL 2u
#define LED_U_COUNT    3u
#define LED_U_NONE     0xFFu /* a fixed look: BOOT, HOLDOFF, SAFE */

STATIC_ASSERT(LED_COL_RED == (LED_COL_GREEN ^ 1u), "Swap turns the lowest bit");
STATIC_ASSERT(LED_V(LED_LV_20, LED_COL_OFF, LED_STY_BLINK) == LED_V_MAX, "the largest value");
STATIC_ASSERT(LED_PWM_PERIOD % LED_K2_TOP == 0u, "k^2 steps fill the period");
STATIC_ASSERT(LED_K2_TOP == 1u << LED_K2_SHIFT, "the k^2 range is a shift");
STATIC_ASSERT(LED_DIV_X_MAX < 1u << (LED_DIV_TOP + 1u), "the quotient fits led_div()'s bits");
STATIC_ASSERT(((uint32_t)LED_SOFT_P_MAX << LED_DIV_TOP) <= U16_MAX, "the divisor shift fits");

/* L12: the one state of the service */
static struct {
	uint8_t state;          /* LED_ST_* shown */
	uint8_t phase;          /* SAFE / Blink: 0 lit, 1 dark; Breathing: 0 .. 31 */
	uint8_t wink;           /* LED_WINK_*: the reset blink over the shown state */
	uint8_t v[LED_U_COUNT]; /* the looks of the user states (LED_V()) */
	uint8_t swap;           /* setting Swap colours: 1 = red and green exchanged */
	uint8_t gn;             /* led_light(): the green LED's lit slots n */
	uint8_t gp;             /* and its period p (0 = steady) */
	uint16_t k2;            /* led_light(): the breath position squared */
	uint16_t kp;            /* and k2 x p of the period tried */
	uint16_t lim;           /* and 256 x the level's denominator */
} XDATA led_svc;

/*
 * led_den() - the denominator of a level: 1 / den of the full light
 * @level: enum led_level
 *
 * The levels are the ones both LEDs make exactly (spec/led.md "Slots, levels and frequency"): the
 * green LED's periods of one lit slot, the red duties 4096 / den.
 */
static uint8_t led_den(uint8_t level)
{
	if (level == LED_LV_50)
		return LED_SOFT_P50;
	if (level == LED_LV_25)
		return LED_SOFT_P25;
	if (level == LED_LV_20)
		return LED_SOFT_P20;
	return 1u;
}

/*
 * led_div() - @x / @d by shift and subtract, no library division (a ___divuint call costs more
 * than the rest of led_light(): the boot handlers that set the LED ran over the kernel pass time)
 * @x: at most LED_DIV_X_MAX
 * @d: 1 .. LED_SOFT_P_MAX
 */
static uint16_t led_div(uint16_t x, uint8_t d)
{
	uint16_t dd = (uint16_t)d << LED_DIV_TOP;
	uint16_t q = 0u;
	uint8_t i;

	for (i = 0u; i <= LED_DIV_TOP; i++) {
		q <<= 1;
		if (x >= dd) {
			x -= dd;
			q |= 1u;
		}
		dd >>= 1;
	}
	return q;
}

/*
 * led_light() - both pins for a colour at a light
 * @c: enum led_colour, before Swap
 * @den: the level's denominator (led_den())
 * @k: breath position, 0 (dark) .. LED_BREATH_TOP (the level)
 *
 * The light is the level x (k / 16)^2 (spec/led_menu.md "Style timing"). Red (PWM0, 4096 counts):
 * the duty rounded to the nearest count; 0 = the steady dark pin, the whole period = the steady
 * lit pin. Green (tick slots, periods 2 .. 5 for the 200 Hz floor): the largest slot fraction
 * n / p not above the light; 0 = steady dark, p / p = steady lit. Without a PWM for red
 * (LED_SOFT_RED) that fraction is the light of both pins.
 */
static void led_light(uint8_t c, uint8_t den, uint8_t k)
{
	uint16_t duty;
	uint16_t rem;
	uint8_t p;
	uint8_t n;

	if (led_svc.swap != 0u && c < LED_COL_BOTH)
		c = (uint8_t)(c ^ 1u);
	led_svc.k2 = (uint16_t)k * k;
	if (!LED_SOFT_RED) {
		duty = led_div(led_svc.k2 * LED_DUTY_UNIT + den / LED_ROUND_DIV, den);
		if (!BOARD_LED1_FOR(c))
			duty = 0u;
		if (duty == 0u)
			led_pwm_off(0u);
		else if (duty >= LED_PWM_PERIOD)
			led_pwm_off(1u);
		else
			led_pwm_on(duty);
	}
	/*
	 * green: the best fraction so far, k2, k2 x p and the limit in XDATA, byte products (n, p
	 * <= 5): no DATA spill, the IRAM of the DEBUG and LAB images is nearly full. n = k2 x p /
	 * lim (n / p <= k2 / lim, lim = 256 x den) by counting, n <= p: no division
	 */
	led_svc.gn = 0u;
	led_svc.gp = 1u;
	if (!BOARD_LED2_FOR(c) && !(LED_SOFT_RED && BOARD_LED1_FOR(c)))
		led_svc.k2 = 0u;
	led_svc.lim = (uint16_t)den << LED_K2_SHIFT;
	led_svc.kp = led_svc.k2 * LED_SOFT_P_MIN;
	for (p = LED_SOFT_P_MIN; p <= LED_SOFT_P_MAX; p++) {
		n = 0u;
		rem = led_svc.kp;
		while (n < p && rem >= led_svc.lim) {
			rem -= led_svc.lim;
			n++;
		}
		if (n == p) {
			led_svc.gn = 1u; /* the whole light: steady lit */
			led_svc.gp = 0u;
			break;
		}
		if ((uint8_t)(n * led_svc.gp) > (uint8_t)(led_svc.gn * p)) {
			led_svc.gn = n;
			led_svc.gp = p;
		}
		led_svc.kp += led_svc.k2;
	}
	if (led_svc.gn == 0u)
		led_svc.gp = 0u; /* steady dark */
	led_soft_pins((BOARD_LED1_FOR(c) ? LED_SOFT_PIN_RED : 0u) |
		      (BOARD_LED2_FOR(c) ? LED_SOFT_PIN_GREEN : 0u));
	(void)led_soft_set(led_svc.gn, led_svc.gp);
}

/* the user state of a shown state, LED_U_NONE for a fixed look */
static uint8_t led_user(uint8_t s)
{
	if (s == LED_ST_ACTIVE)
		return LED_U_PICTURE;
	if (s == LED_ST_RUN)
		return LED_U_SEARCH;
	if (s == LED_ST_SAVE)
		return LED_U_NOSIGNAL;
	return LED_U_NONE;
}

/* the shown state at its phase; the next timer of its style, none for a steady look */
static void led_show(void)
{
	uint8_t u = led_user(led_svc.state);
	uint8_t v;
	uint8_t k = LED_BREATH_TOP;

	st_blk[ST_LED] = led_svc.state;
	if (led_svc.wink != LED_WINK_NONE) {
		/* the reset blink: Both is the two pins, the same with Swap */
		led_light(led_svc.wink == LED_WINK_DARK ? LED_COL_OFF : LED_COL_BOTH, 1u, k);
		k_timer_start(TMR_LED,
			      led_svc.wink == LED_WINK_DARK ? LED_WINK_DARK_MS : LED_WINK_LIT_MS);
	} else if (led_svc.state == LED_ST_HOLDOFF) {
		led_light(LED_COL_BOTH, 1u, k);
	} else if (led_svc.state == LED_ST_SAFE) {
		/* SAFE and the fixed looks keep their colours: they tell a fault or a boot phase */
		led_light(led_svc.phase == 0u ? LED_COL_RED : LED_COL_OFF, 1u, k);
		k_timer_start(TMR_LED, LED_SAFE_HALF_PERIOD_MS);
	} else if (u == LED_U_NONE) {
		led_light(LED_COL_OFF, 1u, k); /* LED_ST_BOOT */
	} else {
		v = led_svc.v[u];
		if (LED_V_STYLE(v) == LED_STY_BLINK) {
			if (led_svc.phase != 0u)
				k = 0u;
			k_timer_start(TMR_LED,
				      led_svc.phase != 0u ? LED_BLINK_OFF_MS : LED_BLINK_ON_MS);
		} else if (LED_V_STYLE(v) == LED_STY_BREATH) {
			k = led_svc.phase <= LED_BREATH_TOP ?
				    led_svc.phase :
				    (uint8_t)(LED_BREATH_STEPS - led_svc.phase);
			k_timer_start(TMR_LED, LED_BREATH_STEP_MS);
		}
		led_light(LED_V_COLOUR(v), led_den(LED_V_LEVEL(v)), k);
	}
}

/*
 * led_enter() - show a state from its first phase: lit (SAFE, Blink) or, for Breathing, the top of
 * the breath (a state change shows its level at once, then the breath goes down); a
 * reset blink ends here, the new state shows at once
 */
static void led_enter(uint8_t s)
{
	uint8_t u;

	led_svc.state = s;
	/* the panel cannot be used (E_PANEL_DATA, E_CLK): the fault look stays */
	if (k_pnl_eclk && led_user(s) != LED_U_NONE)
		led_svc.state = LED_ST_SAFE;
	u = led_user(led_svc.state);
	led_svc.phase = 0u;
	led_svc.wink = LED_WINK_NONE;
	if (u != LED_U_NONE && LED_V_STYLE(led_svc.v[u]) == LED_STY_BREATH)
		led_svc.phase = LED_BREATH_TOP;
	led_show();
}

void svc_led_run(uint8_t ev)
{
	uint8_t u;
	uint8_t sty;

	switch (ev) {
	case EV_START:
		/*
		 * the factory looks (power save steady as the factory firmware,
		 * reference read). The store's EV_START (posted after this one)
		 * hands over the saved values with svc_led_values() before any user state (those
		 * wait for a signal result); safe mode starts no store and keeps these
		 */
		led_svc.v[LED_U_PICTURE] = LED_V_FACTORY_PICTURE;
		led_svc.v[LED_U_SEARCH] = LED_V_FACTORY_SEARCH;
		led_svc.v[LED_U_NOSIGNAL] = LED_V_FACTORY_NOSIGNAL;
		led_svc.swap = 0u;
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
			break;
		}
		if (led_svc.wink == LED_WINK_LIT) {
			led_enter(led_svc.state); /* the blink is over: the state from its start */
			break;
		}
		/* the next phase of SAFE or of the shown style; a steady look started no timer */
		u = led_user(led_svc.state);
		sty = LED_STY_STEADY;
		if (u != LED_U_NONE)
			sty = LED_V_STYLE(led_svc.v[u]);
		if (led_svc.state == LED_ST_SAFE)
			sty = LED_STY_BLINK; /* SAFE turns like Blink */
		if (sty == LED_STY_BLINK) {
			led_svc.phase = (uint8_t)(led_svc.phase ^ 1u);
			led_show();
		} else if (sty == LED_STY_BREATH) {
			led_svc.phase++;
			if (led_svc.phase >= LED_BREATH_STEPS)
				led_svc.phase = 0u;
			led_show();
		}
		break;
	default:
		break;
	}
}

void svc_led_values(uint8_t pic, uint8_t search, uint8_t nosig, uint8_t swap)
{
	led_svc.v[LED_U_PICTURE] = pic;
	led_svc.v[LED_U_SEARCH] = search;
	led_svc.v[LED_U_NOSIGNAL] = nosig;
	led_svc.swap = swap;
	/*
	 * the shown state takes the new values now, not by a posted event (an EV_LED_ACTIVE already
	 * queued would run first and be undone); a user state starts its style again, a fixed look
	 * keeps its phase (Swap may change its pins)
	 */
	if (led_user(led_svc.state) != LED_U_NONE)
		led_enter(led_svc.state);
	else
		led_show();
}
