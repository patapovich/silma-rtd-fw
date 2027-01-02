// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Fake block drivers: every verb records its call and returns a scripted value (fake_ip.h). */
#include <stddef.h>
#include <string.h>
#include "ip/ddc/ddc.h"
#include "lib/settings_values.h" /* SV_POWER_SAVING */
#include "panel_policy.h"
#include "svc/svc_calib.h"
#include "tests/host/fake_ip/fake_ip.h"

#define FAKE_SCRIPTS    32u /* verbs with a script at one time */
#define FAKE_SCRIPT_LEN 16u /* values per script; the last one repeats */

struct fake_script_row {
	const char *verb;
	uint16_t val[FAKE_SCRIPT_LEN];
	uint8_t n;
	uint8_t next;
};

static struct {
	struct fake_call log[FAKE_LOG_MAX];
	uint16_t calls;
	struct fake_script_row script[FAKE_SCRIPTS];
} fake;

void (*fake_measure_read_fill)(struct video_timing XDATA *t);
void (*fake_measure_active_fill)(struct video_window XDATA *w);
void (*fake_measure_watch_fill)(struct video_timing XDATA *t);
uint32_t fake_region_count[2];
uint8_t XDATA scaler_loose; /* ip/scaler/scaler.c */
void (*fake_avi_fill)(uint8_t XDATA *pb5);
uint16_t (*fake_lane_count_fill)(uint8_t lane);
uint16_t fake_now;
uint8_t fake_step_ms;
uint32_t fake_den_per_us;
uint32_t fake_den_t0_us;
uint8_t fake_st[ST_SIZE];

/**
 * fake_reset() - forget every recorded call, script and fill hook
 */
unsigned int fake_hdcp_loads, fake_hdcp_lost, fake_hdcp_polls;

/*
 * the row the fake player shows selected: osd_page_select / _prep taken (E_OK) set it;
 * FAKE_SEL_NONE = OSD_PG_SELECT_NONE of the stream headers (not included here: one fake for the
 * one-input and the DP streams)
 */
#define FAKE_SEL_NONE 0xFFu
static uint8_t fake_osd_sel;

void fake_reset(void)
{
	memset(&fake, 0, sizeof(fake));
	fake_osd_sel = FAKE_SEL_NONE;
	fake_power_saving = 1u;
	fake_menu_draws = 0u;
	fake_measure_read_fill = NULL;
	fake_measure_active_fill = NULL;
	fake_measure_watch_fill = NULL;
	fake_region_count[0] = 0;
	fake_region_count[1] = 0;
	fake_avi_fill = NULL;
	fake_hdcp_loads = 0u;
	fake_hdcp_lost = 0u;
	fake_hdcp_polls = 0u;
	fake_lane_count_fill = NULL;
	memset(&fake_panel_facts, 0, sizeof(fake_panel_facts));
	fake_now = 0;
	fake_step_ms = FAKE_STEP_LONG_MS;
	fake_den_per_us = 0u;
	fake_den_t0_us = 0u;
	memset(fake_st, 0, sizeof(fake_st));
}

/**
 * fake_calls() - number of calls since the last fake_reset()
 *
 * Return: calls counted, also those beyond FAKE_LOG_MAX that were not kept.
 */
/**
 * fake_forget() - forget the kept calls only (scripts and hooks stay): long scripted runs
 */
void fake_forget(void)
{
	fake.calls = 0u;
}

uint16_t fake_calls(void)
{
	return fake.calls;
}

/**
 * fake_call_at() - one kept call
 * @i: index in call order
 *
 * Return: the call, or NULL when @i was not kept.
 */
const struct fake_call *fake_call_at(uint16_t i)
{
	return (i < fake.calls && i < FAKE_LOG_MAX) ? &fake.log[i] : NULL;
}

/**
 * fake_find() - first kept call of a verb at or after an index
 * @verb: verb name
 * @from: first index to look at
 *
 * Return: index of the call, -1 when there is none.
 */
int fake_find(const char *verb, uint16_t from)
{
	uint16_t i;

	for (i = from; i < fake.calls && i < FAKE_LOG_MAX; i++)
		if (strcmp(fake.log[i].verb, verb) == 0)
			return (int)i;
	return -1;
}

/**
 * fake_count() - kept calls of one verb
 * @verb: verb name
 *
 * Return: how many times @verb was called (within the kept log).
 */
uint16_t fake_count(const char *verb)
{
	uint16_t i, n = 0;

	for (i = 0; i < fake.calls && i < FAKE_LOG_MAX; i++)
		if (strcmp(fake.log[i].verb, verb) == 0)
			n++;
	return n;
}

/**
 * fake_script() - return values of the next calls of a verb
 * @verb: verb name (a string literal; kept by pointer)
 * @vals: values, one per call; the last one repeats after the list ends
 * @n:    number of values, 1..FAKE_SCRIPT_LEN (more are ignored)
 */
void fake_script(const char *verb, const uint16_t *vals, uint8_t n)
{
	uint8_t i;

	for (i = 0; i < FAKE_SCRIPTS; i++) {
		struct fake_script_row *s = &fake.script[i];

		if (!s->verb || strcmp(s->verb, verb) == 0) {
			s->verb = verb;
			s->n = n > FAKE_SCRIPT_LEN ? (uint8_t)FAKE_SCRIPT_LEN : n;
			memcpy(s->val, vals, s->n * sizeof(vals[0]));
			s->next = 0;
			return;
		}
	}
}

/* record one call and give the verb's next scripted value (0 without a script) */
static uint16_t rec(const char *verb, uint16_t a0, uint16_t a1)
{
	uint8_t i;

	if (fake.calls < FAKE_LOG_MAX) {
		fake.log[fake.calls].verb = verb;
		fake.log[fake.calls].arg[0] = a0;
		fake.log[fake.calls].arg[1] = a1;
	}
	fake.calls++;
	for (i = 0; i < FAKE_SCRIPTS && fake.script[i].verb; i++) {
		struct fake_script_row *s = &fake.script[i];

		if (strcmp(s->verb, verb) != 0 || s->n == 0)
			continue;
		if (s->next < s->n - 1u)
			return s->val[s->next++];
		return s->val[s->n - 1u];
	}
	return 0;
}

uint8_t chip_pwr_up_step(uint8_t group)
{
	return (uint8_t)rec(__func__, group, 0);
}

void chip_pwr_down(uint8_t group)
{
	rec(__func__, group, 0);
}

#if HDMI2_IMAGE
void chip_pwr_again(void)
{
	rec(__func__, 0, 0);
}
#endif

bool chip_pwr_is_up(uint8_t group)
{
	return rec(__func__, group, 0) != 0;
}

uint8_t chip_pwr_error(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

void chip_hdmi_irq_route(void)
{
	rec(__func__, 0, 0);
}

void chip_hdmi_irq_watch(bool on)
{
	rec(__func__, on, 0);
}

void board_hdmi_hpd(bool asserted)
{
	rec(__func__, asserted, 0);
}

void hdmirx_phy_init(void)
{
	rec(__func__, 0, 0);
}

void hdmirx_phy_term(bool on)
{
	rec(__func__, on, 0);
}

void hdmirx_phy_lock_begin(uint8_t band, uint16_t tmds_count)
{
	rec(__func__, band, tmds_count);
}

uint8_t hdmirx_phy_lock_step(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

uint8_t hdmirx_phy_readapt_step(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

/* CDR learning (svc/svc_hdmi_learn.c): the grid cell re-trigger and its step */
uint8_t hdmirx_phy_retrig_cell(uint8_t cell, uint8_t flags) BANKED
{
	return (uint8_t)rec(__func__, cell, flags);
}

uint8_t hdmirx_phy_retrig_step(void) BANKED
{
	return (uint8_t)rec(__func__, 0, 0);
}

uint8_t hdmirx_phy_error(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

/* the HR read-out of the CDR path: the CMU path, not recorded (no decision depends on it) */
uint8_t hdmirx_phy_cdr_path(void)
{
	return 0u;
}

/* analog-CDR path of the last lock (design:cdr-learning); host tests: CMU path unless set */
bool hdmirx_phy_on_analog(void)
{
	return rec(__func__, 0, 0) != 0;
}

void hdmirx_clkdet_init(void) BANKED
{
	rec(__func__, 0, 0);
}

void hdmirx_clkdet_window(uint16_t lo, uint16_t hi) BANKED
{
	rec(__func__, lo, hi);
}

void hdmirx_clkdet_watch(uint8_t what) BANKED
{
	rec(__func__, what, 0);
}

uint16_t hdmirx_clkdet_count(void) BANKED
{
	return rec(__func__, 0, 0);
}

void hdmirx_mac_init(uint8_t port)
{
	rec(__func__, port, 0);
}

uint16_t hdmirx_mac_lane_count(uint8_t lane, uint16_t rate_100khz)
{
	uint16_t v = rec(__func__, lane, rate_100khz);

	return fake_lane_count_fill ? fake_lane_count_fill(lane) : v;
}

void hdmirx_mac_detect_restart(void)
{
	rec(__func__, 0, 0);
}

void hdmirx_mac_irq_ack(void)
{
	rec(__func__, 0, 0);
}

/* a script gives the HDMI flag answer; NONE on the final call is DVI, as in the real verb */
uint8_t hdmirx_mac_signal(bool final)
{
	uint8_t v = (uint8_t)rec(__func__, final ? 1u : 0u, 0);

	return (v == HDMIRX_SIGNAL_NONE && final) ? HDMIRX_SIGNAL_DVI : v;
}

/* a script gives the HDMI flag of a DVI look (0 = still DVI) */
bool hdmirx_mac_hdmi_flag(void)
{
	return rec(__func__, 0, 0) != 0u;
}

void hdmirx_mac_field_clear(void)
{
	rec(__func__, 0, 0);
}

bool hdmirx_mac_field_toggled(void)
{
	return rec(__func__, 0, 0) != 0;
}

uint8_t hdmirx_mac_sync_seen(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

/* a script gives the HDMIRX_PKT_* bits that differ from a clean HDMI window (0 = clean) */
uint8_t hdmirx_mac_packet_watch(void)
{
	return (uint8_t)(rec(__func__, 0, 0) ^ (HDMIRX_PKT_HDMI | HDMIRX_PKT_AVI | HDMIRX_PKT_GCP));
}

/* a script gives a result + 1; without one no DRM InfoFrame ever comes */
uint8_t hdmirx_mac_hdr(void)
{
	int32_t r = rec(__func__, 0, 0);

	return r == 0 ? HDMIRX_HDR_NO_PACKET : (uint8_t)(r - 1);
}

/* a read AVI is all zero but for what the test sets: no bytes of an earlier test */
bool hdmirx_mac_avi(uint8_t XDATA *pb5)
{
	bool r = rec(__func__, 0, 0) != 0;

	if (r) {
		memset(pb5, 0, HDMIRX_AVI_BYTES);
		if (fake_avi_fill)
			fake_avi_fill(pb5);
	}
	return r;
}

/* the byte of the AVI a test sets (fake_avi_fill); without one there is no AVI */
uint8_t hdmirx_mac_avi_repeat(void)
{
	uint8_t pb5[HDMIRX_AVI_BYTES] = { 0 };

	(void)rec(__func__, 0, 0);
	if (!fake_avi_fill)
		return HDMIRX_AVI_NO_BYTE;
	fake_avi_fill(pb5);
	return pb5[HDMIRX_AVI_BYTES - 1u];
}

void hdmirx_mac_avi_none(uint8_t XDATA *pb5)
{
	(void)rec(__func__, 0, 0);
	memset(pb5, 0, HDMIRX_AVI_BYTES);
}

uint8_t hdmirx_mac_colour_depth(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

/* images with HDMIRX_DEEP_IMAGE; hdmirx_deep_step() without a script: at once */
uint8_t hdmirx_deep_step(uint16_t rate_100khz, uint8_t bpc) BANKED
{
	int32_t r = rec(__func__, rate_100khz, bpc);

	return r == 0 ? HDMIRX_DEEP_OK : (uint8_t)(r - 1);
}

void hdmirx_deep_on(void) BANKED
{
	rec(__func__, 0, 0);
}

void hdmirx_deep_off(void) BANKED
{
	rec(__func__, 0, 0);
}

/* images with HDMIRX_VARY_IMAGE */
uint8_t hdmirx_vary_look(uint8_t was) BANKED
{
	return (uint8_t)rec(__func__, was, 0);
}

void hdmirx_mac_video_out(bool on)
{
	rec(__func__, on, 0);
}

void hdmirx_mac_porch_ycc(void)
{
	rec(__func__, 0, 0);
}

void hdmirx_mac_de_only(uint8_t on)
{
	rec(__func__, on, 0);
}

void hdmirx_mac_sync_invert(bool h, bool v)
{
	rec(__func__, h, v);
}

uint8_t hdmirx_mac_sync_signs(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

void hdmirx_mac_input_restart(void)
{
	rec(__func__, 0, 0);
}

void hdmirx_mac_ced_start(uint16_t rate_mhz)
{
	rec(__func__, rate_mhz, 0);
}

void hdmirx_mac_ced_rearm(void)
{
	rec(__func__, 0, 0);
}

void hdmirx_mac_ced_stop(void)
{
	rec(__func__, 0, 0);
}

uint8_t hdmirx_mac_ced_flags(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

void hdmirx_mac_bed_start(void)
{
	rec(__func__, 0, 0);
}

uint8_t hdmirx_mac_bed_errors(uint8_t XDATA *lines)
{
	*lines = 0u;
	return (uint8_t)rec(__func__, 0, 0);
}

void hdmirx_phy_errors_on(bool on)
{
	rec(__func__, on, 0);
}

void hdmirx_phy_errors(uint16_t XDATA *lane)
{
	uint8_t i;

	for (i = 0u; i < HDMIRX_PHY_ERR_WORDS; i++)
		lane[i] = 0u;
	rec(__func__, 0, 0);
}

void measure_start(uint8_t source)
{
	rec(__func__, source, 0);
}

uint8_t measure_poll(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

void measure_read(struct video_timing XDATA *t)
{
	rec(__func__, 0, 0);
	if (fake_measure_read_fill)
		fake_measure_read_fill(t);
}

void measure_active_start(void)
{
	rec(__func__, 0, 0);
}

bool measure_active_read(struct video_window XDATA *w)
{
	bool r = rec(__func__, 0, 0) != 0;

	if (r && fake_measure_active_fill)
		fake_measure_active_fill(w);
	return r;
}

void measure_watch_start(const struct video_timing XDATA *t)
{
	rec(__func__, t->h_total, t->v_total);
}

void measure_watch_follow(void)
{
	rec(__func__, 0, 0);
}

uint8_t measure_watch_poll(struct video_timing XDATA *t)
{
	uint8_t r = (uint8_t)rec(__func__, 0, 0);

	if (r == MEASURE_WATCH_POP && fake_measure_watch_fill)
		fake_measure_watch_fill(t);
	return r;
}

uint8_t measure_range_flags(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

void measure_field_clear(void)
{
	rec(__func__, 0, 0);
}

bool measure_field_toggled(void)
{
	return rec(__func__, 0, 0) != 0;
}

#if POLICY_BOB
void measure_active_again(void)
{
	rec(__func__, 0, 0);
}

void measure_field_delay(uint8_t late)
{
	rec(__func__, late, 0);
}
#endif

/* OSD block verbs (ip/osd/osd.h): svc_osd drives them; osd_page_step's script = "program done" */
void osd_setup(void)
{
	rec(__func__, 0, 0);
}

uint8_t osd_sram_rd[OSD_SRAM_RD_SEQ + 1u];

void osd_sram_read(uint16_t word)
{
	rec(__func__, (uint8_t)(word >> 8), (uint8_t)word);
	osd_sram_rd[OSD_SRAM_RD_SEQ]++;
}

void osd_dbg_poke(uint8_t op, uint8_t a, uint8_t b)
{
	rec(__func__, op, (uint8_t)(a ^ b));
	osd_sram_rd[OSD_SRAM_RD_SEQ]++;
}

void osd_blend(uint8_t level, uint8_t what)
{
	rec(__func__, level, what);
}

void osd_shift(uint8_t lines)
{
	rec(__func__, lines, 0);
}

void osd_engine(bool on)
{
	rec(__func__, on, 0);
}

void osd_visible(bool on)
{
	rec(__func__, on, 0);
}

/* the engine of the fakes stands at every question unless scripted: a build sets it up */
uint8_t osd_engine_runs(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

static uint8_t osd_shut;

void osd_page_shut(void)
{
	rec(__func__, 0, 0);
	osd_shut = 1u;
}

uint8_t osd_page_is_shut(void)
{
	return osd_shut;
}

void osd_page_unhide(void)
{
	osd_shut = 0u;
}

uint8_t osd_page_ready(uint8_t page)
{
	if (osd_shut != 1u)
		return 0u;
	rec(__func__, page, 0);
	osd_shut = 2u; /* ready, as OSD_SHUT_READY */
	return 1u;
}

void osd_page_unshut(void)
{
	rec(__func__, 0, 0);
	osd_shut = 0u;
}

void osd_page_press(uint8_t on)
{
	rec(__func__, on, 0);
}

void osd_font_turn(uint8_t back)
{
	rec(back ? "osd_font_back" : __func__, back, 0);
}

/* svc_panel.c is not in these tests: lit, unless a test has its own (test_svc_osd.c) */
__attribute__((weak)) uint8_t svc_panel_none(void)
{
	return 0u;
}

__attribute__((weak)) bool svc_panel_bl_lit(void)
{
	return true;
}

/* svc_disp_sleep.c has its own test (test_disp_sleep.c) */
bool svc_disp_sleep(void)
{
	return rec(__func__, 0, 0) != 0;
}

/* svc_clk_sleep.c has its own test (test_clk_sleep.c); a script holds what the start returns */
void svc_clk_sleep(void)
{
	rec(__func__, 0, 0);
}

bool svc_clk_wake(void)
{
	return rec(__func__, 0, 0) == 0; /* a scripted 1 = the PLL is abnormal */
}

void svc_disp_wake(void)
{
	rec(__func__, 0, 0);
}

uint8_t osd_font_turn_busy(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

void osd_orientation(uint8_t orient)
{
	rec(__func__, orient, 0);
}

uint8_t osd_page_open(uint8_t page, uint8_t orient)
{
	return (uint8_t)rec(__func__, page, orient);
}

bool osd_page_step(void)
{
	if (rec(__func__, 0, 0) != 0)
		return true;
	fake_now = (uint16_t)(fake_now + fake_step_ms);
	return false;
}

void osd_page_place(void)
{
	rec(__func__, 0, 0);
}

uint8_t osd_page_move(uint8_t preset)
{
	return (uint8_t)rec(__func__, preset, 0);
}

uint8_t osd_page_value(uint8_t row, uint8_t value)
{
	return (uint8_t)rec(__func__, row, value);
}

uint8_t osd_page_choice(uint8_t choice)
{
	return (uint8_t)rec(__func__, choice, 0);
}

/* the bottom line (ip/osd/osd_line.h): no text for any row unless scripted (OSD_LINE_*) */
uint8_t osd_page_line(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

uint8_t osd_line_step(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

void osd_line_put(uint8_t on)
{
	rec(__func__, on != 0u ? 1u : 0u, 0);
}

uint8_t osd_page_bars(uint8_t n)
{
	return (uint8_t)rec(__func__, n, 0);
}

uint8_t osd_page_digits(uint8_t row, const uint8_t XDATA *codes)
{
	return (uint8_t)rec(__func__, row, codes[0]);
}

uint8_t osd_page_edit(uint8_t row, bool on)
{
	return (uint8_t)rec(__func__, row, on);
}

uint8_t osd_page_edit_ask(uint8_t row, bool on)
{
	return (uint8_t)rec(__func__, row, on);
}

uint8_t osd_page_select(uint8_t row)
{
	uint8_t err = (uint8_t)rec(__func__, row, 0);

	if (err == E_OK)
		fake_osd_sel = row;
	return err;
}

uint8_t osd_page_select_prep(uint8_t row)
{
	uint8_t err = (uint8_t)rec(__func__, row, 0);

	if (err == E_OK)
		fake_osd_sel = row;
	return err;
}

uint8_t osd_page_select_lists(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

void osd_page_select_put(void)
{
	(void)rec(__func__, 0, 0);
}

void fake_osd_shows(uint8_t row)
{
	fake_osd_sel = row;
}

/* the row of the last osd_page_select / _prep taken; FAKE_SEL_NONE after fake_reset() */
uint8_t osd_page_selected(void)
{
	(void)rec(__func__, 0, 0);
	return fake_osd_sel;
}

uint8_t osd_page_err(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

/*
 * fake settings store (svc/svc_set.c): the OSD hands its key changes to it, reads it back; the
 * setting Power saving is On (its default) until a test changes it
 */
uint8_t fake_power_saving = 1u;

uint8_t svc_set_get(uint8_t id) BANKED
{
	if (id == SV_POWER_SAVING)
		return fake_power_saving;
	return (uint8_t)rec(__func__, id, 0);
}

uint8_t ddc_edid_features(uint8_t feat) BANKED
{
	return (uint8_t)rec(__func__, feat, 0);
}

#if HDMI2_IMAGE
void ddc_second_edid(void) BANKED
{
	(void)rec(__func__, 0, 0);
}

/* the second connector (ip/hdmi_rx/port3.h): the verbs of the drivers are the same on both */
__bit hdmirx_on_port3;

void hdmirx_port_select(uint8_t second)
{
	hdmirx_on_port3 = second != 0u;
	(void)rec(__func__, second, 0);
}

uint8_t hdmirx3_clkdet_flags(void) BANKED
{
	return (uint8_t)rec(__func__, 0, 0);
}
#endif

uint8_t svc_set_put(uint8_t id, uint8_t v, uint8_t src) BANKED
{
	(void)src;
	return (uint8_t)rec(__func__, id, v);
}

uint8_t fake_menu_draws;

uint8_t svc_menu_draws(void) BANKED
{
	return fake_menu_draws;
}

void svc_menu_values(void)
{
	(void)rec(__func__, 0, 0);
}

void measure_region_start(void)
{
	(void)rec(__func__, 0, 0);
}

/* scripted result (E_OK = 0 by default); on E_OK the counts of fake_region_count[] */
uint8_t measure_region_read(uint32_t XDATA *count_in, uint32_t XDATA *count_disp)
{
	uint8_t r = (uint8_t)rec(__func__, 0, 0);

	if (r == 0) {
		*count_in = fake_region_count[0];
		*count_disp = fake_region_count[1];
	}
	return r;
}

/* fake kernel (fake_ip.h) */
void k_timer_start(uint8_t id, uint16_t ms)
{
	rec(__func__, id, ms);
}

void k_timer_stop(uint8_t id)
{
	rec(__func__, id, 0);
}

/*
 * the display service's posts to itself for its decision steps are not logged: fake_plan_due says
 * one is pending (a test runs them, tests/host/test_svc_disp.c disp_run())
 */
bool fake_plan_due;

void k_post(uint8_t svc, uint8_t ev)
{
	if (svc == SVC_DISP && ev == EV_DISP_PLAN) {
		fake_plan_due = true;
		return;
	}
	rec(__func__, svc, ev);
}

/* status block export (release state trail): not a verb, not in the call log; kept in fake_st */
void st_put8(uint8_t off, uint8_t v)
{
	if (off < ST_SIZE)
		fake_st[off] = v;
}

uint8_t k_get_mode(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

bool k_display_up(void)
{
	return rec(__func__, 0, 0) != 0;
}

uint8_t k_tmds_take(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

void k_int0_arm(void)
{
	rec(__func__, 0, 0);
}

/* the start of the main loop pass: 0 unless a test sets it */
uint16_t k_pass_tick;

uint16_t k_now16(void)
{
	return fake_now;
}

/* as kernel/sched.c (tests/host/test_sched.c) */
uint8_t k_pass_from(uint8_t late)
{
	uint8_t took = (uint8_t)(k_now16() - k_pass_tick);

	return (uint8_t)(k_pass_tick + (took > late ? late : took));
}

/* fake display path verbs (ip/scaler, ip/dpll) and the M1a boot part of svc_disp */
bool XDATA scaler_deep; /* ip/scaler/scaler.h: the line buffer keeps ten bits */

void scaler_capture_window(const struct scaler_capture XDATA *c)
{
	rec(__func__, c->v_start, c->v_delay);
}

void scaler_scaling(const struct scale_pass XDATA *down, const struct scale_pass XDATA *up)
{
	rec(__func__, up->size[SCALE_H], up->size[SCALE_V]);
	/* which axes scale: 0 / 0 = the 1:1 bypass */
	rec("scaler_pass_on", (uint16_t)(down->on[SCALE_H] | down->on[SCALE_V]),
	    (uint16_t)(up->on[SCALE_H] | up->on[SCALE_V]));
}

void scaler_field(uint8_t field)
{
	rec(__func__, field, 0);
}

uint8_t scaler_sync_delay(uint32_t input_clocks)
{
	return (uint8_t)rec(__func__, (uint16_t)input_clocks, (uint16_t)(input_clocks >> 16));
}

void scaler_display_timing(const struct scaler_timing XDATA *t)
{
	rec(__func__, t->dh_total, t->fr_dv_total);
	/* the picture window (design:aspect): size, then start from the display syncs */
	rec("scaler_display_act", t->act.width, t->act.height);
	rec("scaler_display_act_at", t->act.h_start, t->act.v_start);
	rec("scaler_display_wd", t->wd_dv_total, 0);
	rec("scaler_display_bg_at", t->bg.h_start, t->bg.v_start); /* the whole panel */
}

void scaler_free_run_total(uint16_t dv_total)
{
	rec(__func__, dv_total, 0);
}

void scaler_frame_sync(bool on)
{
	rec(__func__, on, 0);
}

void scaler_background(bool forced)
{
	rec(__func__, forced, 0);
}

void scaler_double_buffer(bool on)
{
	rec(__func__, on, 0);
}

void scaler_double_buffer_ready(bool ready) BANKED
{
	rec(__func__, ready, 0);
}

void colour_csc_prepare(uint8_t form) BANKED
{
	rec(__func__, form, 0);
}

void colour_csc_first(uint8_t form) BANKED
{
	rec(__func__, form, 0);
}

void colour_csc_set(uint8_t form) BANKED
{
	rec(__func__, form, 0);
}

void colour_sharp(uint8_t step) BANKED
{
	rec(__func__, step, 0);
}

uint8_t colour_user[COLOUR_USER_VALUES];

void colour_contrast_prepare(uint8_t setting, uint8_t preset, uint8_t form) BANKED
{
	rec(__func__, setting, U16(form, preset));
}

void colour_contrast(void) BANKED
{
	rec(__func__, 0, 0);
}

uint8_t colour_srgb_load(uint8_t form, bool again) BANKED
{
	return (uint8_t)rec(__func__, form, again);
}

#if SILMA_CALIB
uint8_t colour_srgb_points(const uint8_t XDATA *p) BANKED
{
	return (uint8_t)rec(__func__, p[0], p[1]);
}

/* the store of the calibration table (svc/svc_calib.c is not linked): a part = its number twice */
uint8_t svc_calib_table(void) BANKED
{
	return (uint8_t)rec(__func__, 0, 0);
}

const uint8_t XDATA *svc_calib_points(uint8_t part) BANKED
{
	static uint8_t pts[COLOUR_CAL_PART_POINTS * sizeof(uint16_t)];

	(void)rec(__func__, part, 0);
	pts[0] = part;
	pts[1] = part;
	return pts;
}

const uint8_t XDATA *svc_calib_row(uint8_t row) BANKED
{
	static uint8_t vals[COLOUR_PRESET_CHANNELS * sizeof(uint16_t)];

	(void)rec(__func__, row, 0);
	vals[0] = row;
	return vals;
}

void colour_sathue_row(uint8_t row, const uint8_t XDATA *p) BANKED
{
	rec(__func__, row, p[0]);
}
#endif

void colour_srgb_set(uint8_t form) BANKED
{
	rec(__func__, form, 0);
}

bool colour_sathue_plan(uint8_t form, bool shown) BANKED
{
	return rec(__func__, form, shown) != 0u;
}

void colour_sathue_skip(void) BANKED
{
	rec(__func__, 0, 0);
}

uint8_t colour_sathue_prepare(void) BANKED
{
	return (uint8_t)rec(__func__, 0, 0);
}

void colour_sathue_load(void) BANKED
{
	rec(__func__, 0, 0);
}

void colour_sathue_set(void) BANKED
{
	rec(__func__, 0, 0);
}

void colour_sathue_forget(void) BANKED
{
	rec(__func__, 0, 0);
}

void colour_dither(bool on) BANKED
{
	rec(__func__, on, 0);
}

void scaler_watchdog_arm(void)
{
	rec(__func__, 0, 0);
}

void scaler_watchdog_loosen(void)
{
	rec(__func__, 0, 0);
	scaler_loose = 1u;
}

void scaler_watchdog_disarm(void)
{
	rec(__func__, 0, 0);
}

uint8_t scaler_faults(void)
{
	return (uint8_t)rec(__func__, 0, 0);
}

void scaler_faults_clear(void)
{
	rec(__func__, 0, 0);
}

bool scaler_watchdog_tripped(void)
{
	return rec(__func__, 0, 0) != 0;
}

void scaler_dvs_clear(void)
{
	rec(__func__, 0, 0);
}

bool scaler_dvs_seen(void)
{
	return rec(__func__, 0, 0) != 0;
}

bool scaler_frame_seen(void)
{
	return rec(__func__, 0, 0) != 0;
}

/*
 * scripted 1 = no display enable stop in the wait (fake_now moves by @ms); the default 0 = seen
 * after FAKE_DEN_WAIT_MS (the guard of a well-timed wait)
 */
bool scaler_den_stop_wait(uint8_t ms)
{
	uint32_t now = (uint32_t)fake_now * 1000u;
	uint32_t e = fake_den_t0_us;

	if (fake_den_per_us != 0u) {
		(void)rec(__func__, ms, 0);
		if (now > e)
			e += (now - e + fake_den_per_us - 1u) / fake_den_per_us * fake_den_per_us;
		if (e > now + (uint32_t)ms * 1000u) {
			fake_now = (uint16_t)(fake_now + ms);
			return false;
		}
		fake_now = (uint16_t)(e / 1000u);
		return true;
	}
	if (rec(__func__, ms, 0) != 0) {
		fake_now = (uint16_t)(fake_now + ms);
		return false;
	}
	fake_now = (uint16_t)(fake_now + FAKE_DEN_WAIT_MS);
	return true;
}

/* scripted 1 = no fresh stop in the wait, as scaler_den_stop_wait() */
bool scaler_blank_enter(uint8_t ms)
{
	if (rec(__func__, ms, 0) != 0) {
		fake_now = (uint16_t)(fake_now + ms);
		return false;
	}
	fake_now = (uint16_t)(fake_now + FAKE_DEN_WAIT_MS);
	return true;
}

void scaler_blank_show(void)
{
	rec(__func__, 0, 0);
}

void scaler_blank_leave(void)
{
	rec(__func__, 0, 0);
}

uint8_t dpll_set_khz_step(uint32_t khz)
{
	return (uint8_t)rec(__func__, (uint16_t)khz, (uint16_t)(khz >> 16));
}

/* arg 0 = the steps as a 16-bit pattern */
void dpll_trim(int16_t steps)
{
	(void)rec(__func__, (uint16_t)steps, 0);
}

uint32_t dpll_code(void)
{
	return rec(__func__, 0, 0);
}

void scaler_display_init(void)
{
	rec(__func__, 0, 0);
}

void scaler_background_colour(uint8_t r, uint8_t g, uint8_t b)
{
	rec(__func__, r, (uint16_t)((uint16_t)g << 8 | b));
}

uint8_t scaler_crc_start(uint8_t which)
{
	return (uint8_t)rec(__func__, which, 0);
}

void disp_boot_clock(void)
{
	rec(__func__, 0, 0);
}

/* the panel of the bench (LP097QX1): only the fields svc_disp reads */
const struct panel_profile CODE panel = {
	.h_active = 2048u,
	.v_active = 1536u,
	.h_start = 48u,
	.v_start = 6u,
	.h_sync = 32u,
	.v_sync = 2u,
	.link_rate = 0x0Au, /* 2.7 Gb/s */
	.lanes = 4u,
	.bpc = 8u,
	.tu_size_symbols = 32u,
	/* the limits of the board's own panel (spec/video/panel_limits.tsv) */
	.tier = {
		{
			.dclk_min_khz = PANEL_POLICY_VERIFIED_DCLK_MIN_KHZ,
			.dclk_max_khz = PANEL_POLICY_VERIFIED_DCLK_MAX_KHZ,
			.lr_cap_hz = PANEL_POLICY_VERIFIED_LR_CAP_HZ,
			.f_min_mhz = PANEL_POLICY_VERIFIED_F_MIN_MHZ,
			.vblank_us = PANEL_POLICY_VERIFIED_VBLANK_MAX_US,
			.dh_max = PANEL_POLICY_VERIFIED_DH_MAX,
		},
		{
			.dclk_min_khz = PANEL_POLICY_NOMINAL_DCLK_MIN_KHZ,
			.dclk_max_khz = PANEL_POLICY_NOMINAL_DCLK_MAX_KHZ,
			.f_min_mhz = PANEL_POLICY_NOMINAL_F_MIN_MHZ,
			.vblank_us = PANEL_POLICY_NOMINAL_VBLANK_MAX_US,
			.dh_max = PANEL_POLICY_NOMINAL_DH_MAX,
		},
	},
	.dclk_typ_khz = PANEL_POLICY_DCLK_TYP_KHZ,
	.follow_vblank_us = PANEL_POLICY_FOLLOW_VBLANK_MAX_US,
	.dh_min = PANEL_POLICY_DH_MIN,
	.dv_min_full = PANEL_POLICY_DV_MIN_FULL,
	.dv_min_win = PANEL_POLICY_DV_MIN_WIN,
	.dh_mult = PANEL_POLICY_DH_MULT,
	.fp_min = PANEL_POLICY_FP_MIN,
};

struct panel_facts XDATA fake_panel_facts;

/* the panel service's reader (not recorded: the info page reads it every refresh) */
const struct panel_facts XDATA *svc_panel_facts(void) BANKED
{
	return &fake_panel_facts;
}

/* ---- HDCP verbs: counted, not logged (fake_ip.h) */
struct hdcp_status XDATA hdcp_st;

bool hdcp_rx_load(void)
{
	fake_hdcp_loads++;
	return true;
}

void hdcp_rx_lost(void)
{
	fake_hdcp_lost++;
}

void hdcp_rx_poll(void)
{
	fake_hdcp_polls++;
}

void hdcp_rx_aksv(void)
{
}
