// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the LED service (svc/svc_led.c, compiled in; spec/led_menu.md): every state with a
 * setting (picture; searching and power saving) x colour x level gives the pins of the design: the
 * red LED by PWM0 (dark, steady lit or the duty of the level), the green LED by the tick slots; an
 * LED the colour does not name is dark at every level; svc_led_look() shows the look of the menu's
 * row in any of these states and ends without a trace; the fixed looks (BOOT, HOLDOFF, SAFE) and
 * the reset blink are not changed by a setting or a look; a value change shows at once without a
 * posted event; only SAFE and the blink start a timer; the store's ranges and defaults
 * (spec/settings/values.tsv) match the encoding. Built with SILMA_LED1_SOFT too (BACKLIGHT=hw-pwm,
 * spec/led.md "Red LED without PWM0"): the red LED then has the slots of the green one.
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
	svc_led_values(sv_default[SV_LED_PICTURE], sv_default[SV_LED_NOSIGNAL]);
}

static const uint8_t dens[LED_V_LEVELS] = { 1u, 2u, 4u, 5u }; /* 100, 50, 25, 20 % */
static const uint16_t duties[LED_V_LEVELS] = { RED_LIT, 2048u, 1024u, 819u };
static const uint8_t levels[] = { LED_LV_100, LED_LV_50, LED_LV_25, LED_LV_20 };
static const uint8_t colours[] = { LED_COL_GREEN, LED_COL_RED, LED_COL_OFF };

/* both pins show the look @v (LED_V()) */
static int pins_are(uint8_t v)
{
	uint8_t c = v / 4u % 4u;
	uint8_t lv = v % 4u;
	int r_lit = c == LED_COL_RED || c == LED_COL_BOTH;
	int g_lit = c == LED_COL_GREEN || c == LED_COL_BOTH;
	uint16_t wr = r_lit ? duties[lv] : 0u;
	uint8_t wn = g_lit ? 1u : 0u;
	uint8_t wp = g_lit && lv != LED_LV_100 ? dens[lv] : 0u;

	if (LED_SOFT_RED && r_lit)
		wr = red_slots(1u, lv == LED_LV_100 ? 0u : dens[lv]);
	return red == wr && grn_n == wn && grn_p == wp;
}

#define BOTH_LIT LED_V(LED_LV_100, LED_COL_BOTH)
#define RED_FULL LED_V(LED_LV_100, LED_COL_RED)
#define DARK     LED_V(LED_LV_100, LED_COL_OFF)

static const uint8_t ev_of[] = { EV_LED_ACTIVE, EV_RUN, EV_LED_SAVE };
static const uint8_t st_of[] = { LED_ST_ACTIVE, LED_ST_RUN, LED_ST_SAVE };

static void test_defaults(void)
{
	EXPECT(sv_default[SV_LED_PICTURE] == LED_V_FACTORY_PICTURE &&
		       sv_default[SV_LED_NOSIGNAL] == LED_V_FACTORY_NOSIGNAL,
	       "%s", "values.tsv defaults = the factory looks");
	EXPECT(sv_min[SV_LED_PICTURE] == 0u && sv_max[SV_LED_PICTURE] == 47u &&
		       sv_max[SV_LED_NOSIGNAL] == 47u,
	       "%s", "values.tsv ranges: the values of older firmware load too");
	EXPECT(SV_RETIRED_LED_ACTIVE == SV_VOLUME && SV_RETIRED_LED_SAVE == SV_AUDIO_MUTE &&
		       sv_max[SV_VOLUME] < 0xFFu && sv_max[SV_AUDIO_MUTE] < 0xFFu,
	       "%s", "retired rows: their bytes are Volume and Audio mute, 0xFF is out of range");
	EXPECT(LED_V_LEVEL(LED_V(3u, 2u)) == 3u && LED_V_COLOUR(LED_V(3u, 2u)) == 2u, "%s",
	       "encode / decode");
	EXPECT(duties[LED_LV_50] == LED_PWM_DUTY(LED_PWM_DIM50) &&
		       duties[LED_LV_25] == LED_PWM_DUTY(LED_PWM_DIM25),
	       "%s", "the duties of spec/led.md");
	clear();
	boot();
	EXPECT(pins_are(DARK) && posts == 0u && tmr_starts == 0u && st_blk[ST_LED] == LED_ST_BOOT,
	       "%s", "boot: both dark, no post, no timer");
}

/* every state x colour x level: the look, no timer; a timer left from before changes nothing */
static void test_looks(void)
{
	uint8_t u, c, lv, v, o;

	boot();
	for (u = 0u; u < ARRAY_LEN(ev_of); u++)
		for (c = 0u; c < ARRAY_LEN(colours); c++)
			for (lv = 0u; lv < ARRAY_LEN(levels); lv++) {
				v = LED_V(levels[lv], colours[c]);
				/* something else in the other look: red for green and so on */
				o = LED_V(levels[lv],
					  colours[c] == LED_COL_RED ? LED_COL_GREEN : LED_COL_RED);
				svc_led_values(u == 0u ? v : o, u == 0u ? o : v);
				clear();
				svc_led_run(ev_of[u]);
				EXPECT(pins_are(v) && tmr_starts == 0u &&
					       st_blk[ST_LED] == st_of[u],
				       "state %u look %02X: red %u green %u/%u", st_of[u], v, red,
				       grn_n, grn_p);
				clear();
				svc_led_run(EV_TIMER);
				EXPECT(pin_calls == 0u && tmr_starts == 0u,
				       "state %u look %02X: a stale timer ignored", st_of[u], v);
			}
	EXPECT(bad_soft == 0, "%s", "no call the drivers would refuse");
}

/*
 * the USER's path of BL-659: no signal, red, less and less light: the green LED stays dark and the
 * red one gets darker with every step
 */
static void test_dimming(void)
{
	uint8_t lv;
	unsigned int light, before = 0xFFFFFu;

	boot();
	svc_led_run(EV_LED_SAVE);
	for (lv = 0u; lv < ARRAY_LEN(levels); lv++) {
		svc_led_values(LED_V(levels[lv], LED_COL_GREEN), LED_V(levels[lv], LED_COL_RED));
		light = red;
		EXPECT(grn_n == 0u && grn_p == 0u, "level %u: green dark", levels[lv]);
		EXPECT(light != 0u && light < before, "level %u: red %u after %u", levels[lv],
		       light, before);
		before = light;
	}
}

/* svc_led_look(): the look of the menu's row in every state, then the state's own one again */
static void test_menu_look(void)
{
	const uint8_t pic = LED_V(LED_LV_50, LED_COL_GREEN), no = LED_V(LED_LV_50, LED_COL_RED);
	uint8_t u;

	boot();
	svc_led_values(pic, no);
	for (u = 0u; u < ARRAY_LEN(ev_of); u++) {
		svc_led_run(ev_of[u]);
		clear();
		svc_led_look(SVC_LED_PICTURE);
		EXPECT(pins_are(pic) && st_blk[ST_LED] == st_of[u],
		       "state %u: the row With picture", st_of[u]);
		svc_led_look(SVC_LED_NO_PICTURE);
		EXPECT(pins_are(no), "state %u: the row No picture", st_of[u]);
		/* a change on the row, and a state change below it, keep the row's look */
		svc_led_values(pic, LED_V(LED_LV_50, LED_COL_OFF));
		EXPECT(pins_are(DARK), "state %u: No picture Off is dark", st_of[u]);
		svc_led_values(pic, no);
		svc_led_run(ev_of[(u + 1u) % ARRAY_LEN(ev_of)]);
		EXPECT(pins_are(no), "state %u: another state, the row's look stays", st_of[u]);
		svc_led_run(ev_of[u]);
		clear();
		svc_led_look(SVC_LED_NO_PICTURE);
		EXPECT(pin_calls == 0u, "%s", "the same row again: nothing");
		svc_led_look(SVC_LED_OWN);
		EXPECT(pins_are(u == 0u ? pic : no) && tmr_starts == 0u && posts == 0u,
		       "state %u: its own look again", st_of[u]);
	}
	/* the fixed looks stay */
	svc_led_run(EV_HOLDOFF);
	clear();
	svc_led_look(SVC_LED_PICTURE);
	EXPECT(pin_calls == 0u && pins_are(BOTH_LIT), "%s", "HOLDOFF under a row");
	svc_led_run(EV_SAFE);
	EXPECT(pins_are(RED_FULL), "%s", "SAFE under a row");
	/* a start forgets the row */
	svc_led_run(EV_START);
	svc_led_run(EV_LED_ACTIVE);
	EXPECT(pins_are(LED_V_FACTORY_PICTURE), "%s", "after a start: no row");
}

/* the fixed looks: BOOT dark, HOLDOFF both lit, SAFE red every 500 ms, whatever the settings */
static void test_fixed(void)
{
	uint8_t i;

	boot();
	svc_led_values(LED_V(LED_LV_20, LED_COL_OFF), LED_V(LED_LV_20, LED_COL_GREEN));
	svc_led_run(EV_HOLDOFF);
	EXPECT(pins_are(BOTH_LIT) && st_blk[ST_LED] == LED_ST_HOLDOFF, "%s", "HOLDOFF: both lit");
	clear();
	svc_led_run(EV_SAFE);
	EXPECT(pins_are(RED_FULL) && tmr_starts == 1u && tmr_ms == LED_SAFE_HALF_PERIOD_MS &&
		       st_blk[ST_LED] == LED_ST_SAFE,
	       "%s", "SAFE: red lit, 500 ms");
	for (i = 0u; i < 5u; i++) {
		svc_led_run(EV_TIMER);
		EXPECT(pins_are((i & 1u) ? RED_FULL : DARK) && tmr_ms == LED_SAFE_HALF_PERIOD_MS,
		       "SAFE: phase %u", i);
	}
	clear();
	svc_led_values(0u, 0u);
	EXPECT(pins_are(DARK) && tmr_starts == 0u && st_blk[ST_LED] == LED_ST_SAFE, "%s",
	       "SAFE: a value change keeps the phase");
}

/* a value change shows at once in the shown state and posts nothing */
static void test_values_now(void)
{
	boot();
	svc_led_run(EV_LED_SAVE);
	clear();
	svc_led_values(LED_V_FACTORY_PICTURE, LED_V(LED_LV_50, LED_COL_GREEN));
	EXPECT(posts == 0u && tmr_starts == 0u && pins_are(LED_V(LED_LV_50, LED_COL_GREEN)), "%s",
	       "no signal: the new look at once");
	svc_led_values(DARK, LED_V_FACTORY_NOSIGNAL);
	EXPECT(posts == 0u && pins_are(RED_FULL), "%s", "back to the factory look");
	svc_led_run(EV_LED_ACTIVE);
	EXPECT(pins_are(DARK), "%s", "picture Off: both dark");
	svc_led_run(EV_RUN);
	EXPECT(pins_are(RED_FULL), "%s", "searching: as no signal");
}

/*
 * the reset blink (EV_LED_WINK): both dark 250 ms, both lit 500 ms, then the shown state; a state
 * change or a value change ends it; never over SAFE or the hold-off
 */
static void test_wink(void)
{
	boot();
	svc_led_values(LED_V_FACTORY_PICTURE, LED_V(LED_LV_50, LED_COL_GREEN));
	svc_led_run(EV_RUN);
	clear();
	svc_led_run(EV_LED_WINK);
	EXPECT(pins_are(DARK) && tmr_starts == 1u && tmr_ms == LED_WINK_DARK_MS &&
		       st_blk[ST_LED] == LED_ST_RUN,
	       "%s", "wink: both dark 250 ms, the state kept");
	svc_led_run(EV_TIMER);
	EXPECT(pins_are(BOTH_LIT) && tmr_ms == LED_WINK_LIT_MS, "%s",
	       "wink: both lit at 100 %, 500 ms");
	svc_led_run(EV_TIMER);
	EXPECT(pins_are(LED_V(LED_LV_50, LED_COL_GREEN)) && tmr_starts == 2u && posts == 0u, "%s",
	       "wink: the look again, no timer");
	clear();
	svc_led_run(EV_TIMER);
	EXPECT(pin_calls == 0u, "%s", "a late timer changes nothing");

	/* a state change in the dark part ends the blink at once; its timer then changes nothing */
	boot();
	svc_led_run(EV_LED_ACTIVE);
	svc_led_run(EV_LED_WINK);
	svc_led_run(EV_LED_SAVE);
	EXPECT(pins_are(RED_FULL), "%s", "a state change ends the blink: no signal red");
	svc_led_run(EV_TIMER);
	svc_led_run(EV_TIMER);
	EXPECT(pins_are(RED_FULL), "%s", "the blink's timers do not come back");

	/* a value change in the lit part: the new look at once */
	svc_led_run(EV_LED_WINK);
	svc_led_run(EV_TIMER);
	svc_led_values(LED_V_FACTORY_PICTURE, LED_V(LED_LV_20, LED_COL_GREEN));
	EXPECT(pins_are(LED_V(LED_LV_20, LED_COL_GREEN)), "%s",
	       "a value change in the lit part: the new look");

	/* BOOT (both dark): the blink shows, then dark again */
	boot();
	svc_led_run(EV_LED_WINK);
	svc_led_run(EV_TIMER);
	EXPECT(pins_are(BOTH_LIT), "%s", "BOOT: the lit part shows");
	svc_led_run(EV_TIMER);
	EXPECT(pins_are(DARK) && st_blk[ST_LED] == LED_ST_BOOT, "%s", "BOOT: dark again");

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
	EXPECT(pins_are(DARK) && tmr_ms == LED_SAFE_HALF_PERIOD_MS, "%s",
	       "SAFE turns on as before");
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
	test_looks();
	test_dimming();
	test_menu_look();
	test_fixed();
	test_values_now();
	test_wink();
	return expect_summary("test_svc_led");
}
