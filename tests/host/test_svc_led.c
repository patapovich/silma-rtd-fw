// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the LED service (svc/svc_led.c, compiled in; spec/led_menu.md): every user state
 * (Picture = picture active, Searching = RUN, No signal = power saving) x colour x style x level
 * with Swap Off and On gives the pins of the design: the red LED by PWM0 (dark, steady lit or the
 * duty of level x (k / 16)^2 rounded to the nearest count), the green LED by the tick slots (the
 * largest slot fraction n / p, p 2..5, not above the light); Blink 0.5 s lit / 1.5 s dark,
 * Breathing 32 steps of 125 ms from the top of the breath; the fixed looks (BOOT, HOLDOFF, SAFE)
 * keep their colours and Swap; a value change shows at once without a posted event; a steady look
 * starts no timer and ignores a timer left by the look before; the store's ranges and defaults
 * (spec/settings/values.tsv) match the encoding. Built with SILMA_LED1_SOFT too (BACKLIGHT=hw-pwm,
 * spec/led.md "Red LED without PWM0"): the red LED then has the slot fraction of the green one.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

/*
 * kernel/kshared.h declares SDCC bit variables the host compiler has no type for: the test stands
 * in for the one thing the service uses of it, the status block (lib/records.h ST_* offsets)
 */
#define SILMA_KERNEL_KSHARED_H
extern volatile uint8_t XDATA st_blk[ST_SIZE];
volatile uint8_t XDATA st_blk[ST_SIZE];
/* the pins of the slots, used where the red LED takes them too (hal/led_soft.h) */
volatile uint8_t XDATA k_led_pins;
/* the panel cannot be used: no clock, or bad data of it in the image */
static bool k_pnl_eclk;

#include "svc/svc_led.c"
#include "lib/settings_values.c" /* the store's ranges and defaults (generated) */

#define RED_LIT 0xFFFFu /* red: led_pwm_off(1); 0 = led_pwm_off(0); else the PWM0 duty */
static uint16_t red = 0x1234u;
static uint8_t grn_n = 0xFFu; /* green: the last led_soft_set() */
static uint8_t grn_p = 0xFFu;
static unsigned int pin_calls; /* driver calls since cleared */
static uint16_t tmr_ms;        /* last k_timer_start(TMR_LED) time */
static unsigned int tmr_starts;
static unsigned int posts; /* k_post() calls: a value change acts at once, never by an event */
static int bad_soft;       /* a led_soft_set() the driver would refuse */

void k_post(uint8_t svc, uint8_t ev)
{
	(void)svc;
	(void)ev;
	posts++;
}

void k_timer_start(uint8_t id, uint16_t ms)
{
	if (id != TMR_LED)
		return;
	tmr_ms = ms;
	tmr_starts++;
}

#if !LED_SOFT_RED
void led_pwm_on(uint16_t duty)
{
	if (duty == 0u || duty >= LED_PWM_PERIOD)
		bad_soft++;
	red = duty;
	pin_calls++;
}

void led_pwm_off(uint8_t lit)
{
	red = lit ? RED_LIT : 0u;
	pin_calls++;
}
#endif

/* the red pin of a slot fraction as the PWM0 duty of the same light */
static uint16_t red_slots(uint8_t n, uint8_t p)
{
	if (p == 0u)
		return n != 0u ? RED_LIT : 0u;
	return (uint16_t)((unsigned int)LED_PWM_PERIOD * n / p);
}

uint8_t led_soft_set(uint8_t n, uint8_t p)
{
	/* the driver's own refusals (hal/led_soft.c) */
	if (p > LED_SOFT_P_MAX || (p != 0u && (p < LED_SOFT_P_MIN || n == 0u || n >= p))) {
		bad_soft++;
		return E_ARG;
	}
	grn_n = n;
	grn_p = p;
#if LED_SOFT_RED
	red = (k_led_pins & LED_SOFT_PIN_RED) ? red_slots(n, p) : 0u;
	if (!(k_led_pins & LED_SOFT_PIN_GREEN)) {
		grn_n = 0u;
		grn_p = 0u;
	}
#endif
	pin_calls++;
	return E_OK;
}

static void clear(void)
{
	tmr_starts = 0u;
	tmr_ms = 0u;
	posts = 0u;
	pin_calls = 0u;
}

/* the boot as kernel/init.c posts it: the LED EV_START, then the store's EV_START hands over the
 * defaults of spec/settings/values.tsv (svc_set on_start)
 */
static void boot(void)
{
	svc_led_run(EV_START);
	svc_led_values(sv_default[SV_LED_PICTURE], sv_default[SV_LED_SEARCH],
		       sv_default[SV_LED_NOSIGNAL], sv_default[SV_LED_SWAP]);
}

static const uint8_t dens[LED_V_LEVELS] = { 1u, 2u, 4u, 5u }; /* 100, 50, 25, 20 % */

/* the expected red: dark, steady lit or the rounded duty of 4096 x k^2 / (256 x den) */
static uint16_t red_want(int lit, uint8_t den, uint8_t k)
{
	unsigned long d = (4096ul * k * k * 2ul / (256ul * den) + 1ul) / 2ul;

	if (!lit || d == 0ul)
		return 0u;
	return d >= 4096ul ? RED_LIT : (uint16_t)d;
}

/* the expected green as n / p (p 0 = steady): the largest fraction of p 2..5 not above the light */
static void grn_want(int lit, uint8_t den, uint8_t k, uint8_t *wn, uint8_t *wp)
{
	unsigned int n, p, bn = 0u, bp = 1u;

	*wn = 0u;
	*wp = 0u;
	if (!lit)
		return;
	if ((unsigned int)k * k >= 256u * den) {
		*wn = 1u;
		return;
	}
	for (p = 2u; p <= 5u; p++)
		for (n = 1u; n < p; n++)
			if (n * 256u * den <= (unsigned int)k * k * p && n * bp > bn * p) {
				bn = n;
				bp = p;
			}
	if (bn != 0u) {
		*wn = (uint8_t)bn;
		*wp = (uint8_t)bp;
	}
}

/* both pins as the colour @c (after Swap @swap) at level @lv and breath step @k */
static int pins_are(uint8_t c, uint8_t swap, uint8_t lv, uint8_t k)
{
	int r_lit, g_lit;
	uint8_t wn, wp;
	uint16_t wr;

	if (swap && c < LED_COL_BOTH)
		c = (uint8_t)(c ^ 1u);
	r_lit = c == LED_COL_RED || c == LED_COL_BOTH;
	g_lit = c == LED_COL_GREEN || c == LED_COL_BOTH;
	wr = red_want(r_lit, dens[lv], k);
	if (LED_SOFT_RED) {
		grn_want(r_lit, dens[lv], k, &wn, &wp);
		wr = red_slots(wn, wp);
	}
	grn_want(g_lit, dens[lv], k, &wn, &wp);
	return red == wr && grn_n == wn && grn_p == wp;
}

static const uint8_t ev_of[LED_U_COUNT] = { EV_LED_ACTIVE, EV_RUN, EV_LED_SAVE };
static const uint8_t st_of[LED_U_COUNT] = { LED_ST_ACTIVE, LED_ST_RUN, LED_ST_SAVE };

/* the values with @v in user state @u and something else in the others */
static void put(uint8_t u, uint8_t v, uint8_t swap)
{
	uint8_t o = LED_V(LED_LV_25, LED_COL_BOTH, LED_STY_BLINK);

	svc_led_values(u == LED_U_PICTURE ? v : o, u == LED_U_SEARCH ? v : o,
		       u == LED_U_NOSIGNAL ? v : o, swap);
}

static void test_defaults(void)
{
	EXPECT(sv_default[SV_LED_PICTURE] == LED_V_FACTORY_PICTURE &&
		       sv_default[SV_LED_SEARCH] == LED_V_FACTORY_SEARCH &&
		       sv_default[SV_LED_NOSIGNAL] == LED_V_FACTORY_NOSIGNAL &&
		       sv_default[SV_LED_SWAP] == 0u,
	       "%s", "values.tsv defaults = the factory looks, Swap Off");
	EXPECT(sv_min[SV_LED_PICTURE] == 0u && sv_max[SV_LED_PICTURE] == LED_V_MAX &&
		       sv_max[SV_LED_SEARCH] == LED_V_MAX && sv_max[SV_LED_NOSIGNAL] == LED_V_MAX &&
		       sv_max[SV_LED_SWAP] == 1u && LED_V_MAX == 47u,
	       "%s", "values.tsv ranges = the encoding (0..47, Swap 0..1)");
	EXPECT(SV_RETIRED_LED_ACTIVE == SV_VOLUME && SV_RETIRED_LED_SAVE == SV_AUDIO_MUTE &&
		       sv_max[SV_VOLUME] < 0xFFu && sv_max[SV_AUDIO_MUTE] < 0xFFu,
	       "%s", "retired rows: their bytes are Volume and Audio mute, 0xFF is out of range");
	EXPECT(LED_V_LEVEL(LED_V(3u, 2u, 1u)) == 3u && LED_V_COLOUR(LED_V(3u, 2u, 1u)) == 2u &&
		       LED_V_STYLE(LED_V(3u, 2u, 1u)) == 1u,
	       "%s", "encode / decode");
	EXPECT(dens[LED_LV_50] == LED_SOFT_P50 && dens[LED_LV_25] == LED_SOFT_P25 &&
		       dens[LED_LV_20] == LED_SOFT_P20 &&
		       red_want(1, dens[LED_LV_50], LED_BREATH_TOP) ==
			       LED_PWM_DUTY(LED_PWM_DIM50) &&
		       red_want(1, dens[LED_LV_25], LED_BREATH_TOP) ==
			       LED_PWM_DUTY(LED_PWM_DIM25) &&
		       red_want(1, dens[LED_LV_20], LED_BREATH_TOP) == 819u,
	       "%s", "levels: green periods 2 / 4 / 5, red duties 2048 / 1024 / 819 (spec/led.md)");
	clear();
	boot();
	EXPECT(red == 0u && grn_n == 0u && grn_p == 0u && posts == 0u && tmr_starts == 0u &&
		       st_blk[ST_LED] == LED_ST_BOOT,
	       "%s", "boot: both dark, no post, no timer");
}

/* every state x colour x level x Swap with the style Steady: the level, no timer */
static void test_steady(void)
{
	uint8_t u, c, lv, sw, v;

	boot();
	for (u = 0u; u < LED_U_COUNT; u++)
		for (sw = 0u; sw <= 1u; sw++)
			for (c = 0u; c < LED_V_COLOURS; c++)
				for (lv = 0u; lv < LED_V_LEVELS; lv++) {
					v = LED_V(lv, c, LED_STY_STEADY);
					put(u, v, sw);
					svc_led_run(ev_of[u]);
					clear();
					/* the same state again: the same look */
					svc_led_run(ev_of[u]);
					EXPECT(pins_are(c, sw, lv, LED_BREATH_TOP) &&
						       tmr_starts == 0u &&
						       st_blk[ST_LED] == st_of[u],
					       "steady u %u c %u lv %u swap %u: red %u green %u/%u",
					       u, c, lv, sw, red, grn_n, grn_p);
					/* a timer left by a look before changes nothing */
					clear();
					svc_led_run(EV_TIMER);
					EXPECT(pin_calls == 0u && tmr_starts == 0u,
					       "steady u %u c %u lv %u: a stale timer ignored", u,
					       c, lv);
				}
	EXPECT(bad_soft == 0, "%s", "steady: no call the drivers would refuse");
}

/* Blink: 0.5 s at the level, 1.5 s dark, again */
static void test_blink(void)
{
	uint8_t u, c, lv, sw, i;

	boot();
	for (u = 0u; u < LED_U_COUNT; u++)
		for (sw = 0u; sw <= 1u; sw++)
			for (c = 0u; c < LED_V_COLOURS; c++)
				for (lv = 0u; lv < LED_V_LEVELS; lv++) {
					put(u, LED_V(lv, c, LED_STY_BLINK), sw);
					clear();
					svc_led_run(ev_of[u]);
					EXPECT(pins_are(c, sw, lv, LED_BREATH_TOP) &&
						       tmr_starts == 1u &&
						       tmr_ms == LED_BLINK_ON_MS,
					       "blink u %u c %u lv %u swap %u: lit first, 500 ms",
					       u, c, lv, sw);
					for (i = 0u; i < 4u; i++) {
						svc_led_run(EV_TIMER);
						EXPECT(pins_are(c, sw, lv,
								(i & 1u) ? LED_BREATH_TOP : 0u) &&
							       tmr_ms == ((i & 1u) ?
										  LED_BLINK_ON_MS :
										  LED_BLINK_OFF_MS),
						       "blink u %u c %u lv %u: phase %u", u, c, lv,
						       i);
					}
				}
	EXPECT(bad_soft == 0, "%s", "blink: no call the drivers would refuse");
}

/* Breathing: from the top down to dark and up again, 32 steps of 125 ms, then the same again */
static void test_breath(void)
{
	uint8_t u, c, lv, sw, i, k;
	unsigned int levels;
	uint8_t last_n, last_p;

	boot();
	for (u = 0u; u < LED_U_COUNT; u++)
		for (sw = 0u; sw <= 1u; sw++)
			for (c = 0u; c < LED_V_COLOURS; c++)
				for (lv = 0u; lv < LED_V_LEVELS; lv++) {
					put(u, LED_V(lv, c, LED_STY_BREATH), sw);
					clear();
					svc_led_run(ev_of[u]);
					EXPECT(pins_are(c, sw, lv, LED_BREATH_TOP) &&
						       tmr_starts == 1u &&
						       tmr_ms == LED_BREATH_STEP_MS,
					       "breath u %u c %u lv %u swap %u: the top first", u,
					       c, lv, sw);
					for (i = 1u; i <= 2u * LED_BREATH_STEPS; i++) {
						svc_led_run(EV_TIMER);
						k = (uint8_t)((LED_BREATH_TOP + i) %
							      LED_BREATH_STEPS);
						k = k <= LED_BREATH_TOP ?
							    k :
							    (uint8_t)(LED_BREATH_STEPS - k);
						EXPECT(pins_are(c, sw, lv, k) &&
							       tmr_ms == LED_BREATH_STEP_MS &&
							       tmr_starts == 1u + i,
						       "breath u %u c %u lv %u swap %u: step %u k %u",
						       u, c, lv, sw, i, k);
					}
				}
	EXPECT(bad_soft == 0, "%s", "breath: no call the drivers would refuse");
	/*
	 * spec/led_menu.md: the green breath has 9 levels at 100 % (the squares of k / 16 skip 1/5
	 * and 2/3), 2 at 20 % (dark, 1/5)
	 */
	for (lv = 0u; lv < LED_V_LEVELS; lv += 3u) {
		put(LED_U_PICTURE, LED_V(lv, LED_COL_GREEN, LED_STY_BREATH), 0u);
		svc_led_run(EV_LED_ACTIVE);
		levels = 1u;
		last_n = grn_n;
		last_p = grn_p;
		for (i = 0u; i < LED_BREATH_TOP; i++) {
			svc_led_run(EV_TIMER);
			if (grn_n != last_n || grn_p != last_p)
				levels++;
			last_n = grn_n;
			last_p = grn_p;
		}
		EXPECT(levels == (lv == LED_LV_100 ? 9u : 2u), "green breath lv %u: %u levels", lv,
		       levels);
	}
}

/* the fixed looks: BOOT dark, HOLDOFF both lit, SAFE red every 500 ms; Swap applies to them */
static void test_fixed(void)
{
	uint8_t sw, i;

	for (sw = 0u; sw <= 1u; sw++) {
		boot();
		svc_led_values(LED_V_MAX, LED_V_MAX, LED_V_MAX, sw);
		svc_led_run(EV_HOLDOFF);
		EXPECT(red == RED_LIT && grn_n == 1u && grn_p == 0u &&
			       st_blk[ST_LED] == LED_ST_HOLDOFF,
		       "HOLDOFF swap %u: both lit", sw);
		clear();
		svc_led_run(EV_SAFE);
		EXPECT(pins_are(LED_COL_RED, sw, LED_LV_100, LED_BREATH_TOP) && tmr_starts == 1u &&
			       tmr_ms == LED_SAFE_HALF_PERIOD_MS && st_blk[ST_LED] == LED_ST_SAFE,
		       "SAFE swap %u: red lit, 500 ms", sw);
		for (i = 0u; i < 4u; i++) {
			svc_led_run(EV_TIMER);
			EXPECT(pins_are((i & 1u) ? LED_COL_RED : LED_COL_OFF, sw, LED_LV_100,
					LED_BREATH_TOP) &&
				       tmr_ms == LED_SAFE_HALF_PERIOD_MS,
			       "SAFE swap %u: phase %u", sw, i);
		}
		/* a value change keeps SAFE's phase (dark after 4 + 1 turns) */
		svc_led_run(EV_TIMER);
		svc_led_values(0u, 0u, 0u, sw);
		EXPECT(pins_are(LED_COL_OFF, sw, LED_LV_100, LED_BREATH_TOP) &&
			       st_blk[ST_LED] == LED_ST_SAFE,
		       "SAFE swap %u: a value change keeps the phase", sw);
	}
}

/* a value change shows at once in the shown state, starts its style again, posts nothing */
static void test_values_now(void)
{
	boot();
	svc_led_run(EV_LED_SAVE);
	clear();
	svc_led_values(LED_V_FACTORY_PICTURE, LED_V_FACTORY_SEARCH,
		       LED_V(LED_LV_50, LED_COL_GREEN, LED_STY_BREATH), 0u);
	EXPECT(posts == 0u && pins_are(LED_COL_GREEN, 0u, LED_LV_50, LED_BREATH_TOP) &&
		       tmr_ms == LED_BREATH_STEP_MS,
	       "%s", "no signal: the new look at once, the breath from its top");
	svc_led_run(EV_TIMER);
	svc_led_run(EV_TIMER);
	clear();
	svc_led_values(LED_V_FACTORY_PICTURE, LED_V_FACTORY_SEARCH,
		       LED_V(LED_LV_50, LED_COL_GREEN, LED_STY_BREATH), 1u);
	EXPECT(posts == 0u && pins_are(LED_COL_GREEN, 1u, LED_LV_50, LED_BREATH_TOP) &&
		       red == 2048u && grn_n == 0u && grn_p == 0u,
	       "%s", "Swap: green on the red pin at 50 % (PWM0 2048), the breath again");
	clear();
	svc_led_values(LED_V(LED_LV_100, LED_COL_OFF, LED_STY_BREATH), LED_V_FACTORY_SEARCH,
		       LED_V_FACTORY_NOSIGNAL, 0u);
	EXPECT(posts == 0u && red == RED_LIT && grn_n == 0u && grn_p == 0u, "%s",
	       "back to the factory look");
	/* the other user states keep their own values */
	svc_led_run(EV_LED_ACTIVE);
	EXPECT(red == 0u && grn_n == 0u && grn_p == 0u, "%s", "picture Off: both dark");
	svc_led_run(EV_RUN);
	EXPECT(red == RED_LIT && grn_n == 0u, "%s", "searching: red");
}

/*
 * the reset blink (EV_LED_WINK): both dark 250 ms, both lit 500 ms (the same with Swap), then the
 * shown state from its first phase; a state change ends it; never over SAFE or the hold-off
 */
static void test_wink(void)
{
	uint8_t sw;

	for (sw = 0u; sw <= 1u; sw++) {
		boot();
		svc_led_values(LED_V_FACTORY_PICTURE,
			       LED_V(LED_LV_50, LED_COL_GREEN, LED_STY_BREATH),
			       LED_V_FACTORY_NOSIGNAL, sw);
		svc_led_run(EV_RUN);
		svc_led_run(EV_TIMER);
		svc_led_run(EV_TIMER); /* the breath two steps down */
		clear();
		svc_led_run(EV_LED_WINK);
		EXPECT(pins_are(LED_COL_OFF, sw, LED_LV_100, LED_BREATH_TOP) && tmr_starts == 1u &&
			       tmr_ms == LED_WINK_DARK_MS && st_blk[ST_LED] == LED_ST_RUN,
		       "wink swap %u: both dark 250 ms, the state kept", sw);
		svc_led_run(EV_TIMER);
		EXPECT(red == RED_LIT && grn_n == 1u && grn_p == 0u && tmr_ms == LED_WINK_LIT_MS,
		       "wink swap %u: both lit at 100 %%, 500 ms", sw);
		svc_led_run(EV_TIMER);
		EXPECT(pins_are(LED_COL_GREEN, sw, LED_LV_50, LED_BREATH_TOP) &&
			       tmr_ms == LED_BREATH_STEP_MS && tmr_starts == 3u && posts == 0u,
		       "wink swap %u: the breath again from its top", sw);
		svc_led_run(EV_TIMER);
		EXPECT(pins_are(LED_COL_GREEN, sw, LED_LV_50, LED_BREATH_TOP - 1u),
		       "wink swap %u: %s", sw, "the breath goes on");
	}

	/* a steady look: the blink, then steady with no timer of its own */
	boot();
	svc_led_run(EV_LED_ACTIVE);
	svc_led_run(EV_LED_WINK);
	svc_led_run(EV_TIMER);
	clear();
	svc_led_run(EV_TIMER);
	EXPECT(pins_are(LED_COL_GREEN, 0u, LED_LV_100, LED_BREATH_TOP) && tmr_starts == 0u, "%s",
	       "wink over steady green: steady again, no timer");
	svc_led_run(EV_TIMER);
	EXPECT(pins_are(LED_COL_GREEN, 0u, LED_LV_100, LED_BREATH_TOP), "%s",
	       "a late timer changes nothing");

	/* a state change in the dark part ends the blink at once; its timer then changes nothing */
	svc_led_run(EV_LED_WINK);
	svc_led_run(EV_LED_SAVE);
	EXPECT(pins_are(LED_COL_RED, 0u, LED_LV_100, LED_BREATH_TOP), "%s",
	       "a state change ends the blink: no signal red");
	svc_led_run(EV_TIMER);
	svc_led_run(EV_TIMER);
	EXPECT(pins_are(LED_COL_RED, 0u, LED_LV_100, LED_BREATH_TOP), "%s",
	       "the blink's timers do not come back");

	/* a user value change in the lit part: the new look at once */
	svc_led_run(EV_LED_WINK);
	svc_led_run(EV_TIMER);
	svc_led_values(LED_V_FACTORY_PICTURE, LED_V_FACTORY_SEARCH,
		       LED_V(LED_LV_25, LED_COL_GREEN, LED_STY_STEADY), 0u);
	EXPECT(pins_are(LED_COL_GREEN, 0u, LED_LV_25, LED_BREATH_TOP), "%s",
	       "a value change in the lit part: the new look");

	/* BOOT (both dark): the blink shows, then dark again */
	boot();
	svc_led_run(EV_LED_WINK);
	svc_led_run(EV_TIMER);
	EXPECT(red == RED_LIT && grn_n == 1u && grn_p == 0u, "%s", "BOOT: the lit part shows");
	svc_led_run(EV_TIMER);
	EXPECT(red == 0u && grn_n == 0u && grn_p == 0u && st_blk[ST_LED] == LED_ST_BOOT, "%s",
	       "BOOT: dark again");

	/* never over SAFE or the hold-off */
	svc_led_run(EV_HOLDOFF);
	clear();
	svc_led_run(EV_LED_WINK);
	EXPECT(pin_calls == 0u && tmr_starts == 0u, "%s", "HOLDOFF: no blink");
	svc_led_run(EV_SAFE);
	clear();
	svc_led_run(EV_LED_WINK);
	EXPECT(pin_calls == 0u && tmr_starts == 0u, "%s", "SAFE: no blink");
	svc_led_run(EV_TIMER);
	EXPECT(pins_are(LED_COL_OFF, 0u, LED_LV_100, LED_BREATH_TOP) &&
		       tmr_ms == LED_SAFE_HALF_PERIOD_MS,
	       "%s", "SAFE turns on as before");
	EXPECT(bad_soft == 0, "%s", "wink: no call the drivers would refuse");
}

/* bad data of the panel, or no clock: the fault look, whatever the inputs say */
static void test_no_panel(void)
{
	svc_led_run(EV_START);
	k_pnl_eclk = true;
	svc_led_run(EV_RUN);
	EXPECT(led_svc.state == LED_ST_SAFE && red == RED_LIT, "searching: state %u, red %04X",
	       led_svc.state, red);
	svc_led_run(EV_LED_ACTIVE);
	EXPECT(led_svc.state == LED_ST_SAFE, "picture: state %u", led_svc.state);
	svc_led_run(EV_LED_SAVE);
	EXPECT(led_svc.state == LED_ST_SAFE, "saving: state %u", led_svc.state);
	svc_led_run(EV_HOLDOFF);
	EXPECT(led_svc.state == LED_ST_HOLDOFF, "the hold-off keeps its look");
	k_pnl_eclk = false;
	svc_led_run(EV_RUN);
	EXPECT(led_svc.state == LED_ST_RUN, "a good panel again: state %u", led_svc.state);
}

int main(void)
{
	test_no_panel();
	test_defaults();
	test_steady();
	test_blink();
	test_breath();
	test_fixed();
	test_values_now();
	test_wink();
	return expect_summary("test_svc_led");
}
