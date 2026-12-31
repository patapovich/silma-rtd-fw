/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Fake block drivers for the host build of the core (docs/architecture.md, "Checks").
 *
 * Every verb of the alpha blocks (docs/architecture.md, "Verbs of the alpha blocks") exists here as
 * a function that records its call (verb name and up to two arguments) and returns a scripted value
 * (0 = E_OK / false / none when nothing is scripted). lib/ and svc/ modules link against this file
 * on the host; a test drives the service, then reads the call log to check the order of the verbs.
 *
 * The prototypes are the firmware's own: this header includes the blocks' verb headers,
 * chip/chip.h, the board header and kernel/k.h, so that the fake and the firmware share one
 * prototype.
 */
#ifndef SILMA_TESTS_HOST_FAKE_IP_H
#define SILMA_TESTS_HOST_FAKE_IP_H

#include <stdbool.h>
#include <stdint.h>
#include "port/compiler.h"
/* the fakes share the firmware's prototypes: the verb headers of the blocks and the kernel API */
#include "board.h"
#include "chip/chip.h"
#include "ip/colour/contrast.h"
#include "ip/colour/csc.h"
#include "ip/colour/dither.h"
#include "ip/colour/sathue.h"
#include "ip/colour/sharp.h"
#include "ip/colour/srgb.h"
#include "ip/hdcp/hdcp_rx.h"
#include "ip/hdmi_rx/clkdet.h"
#include "ip/hdmi_rx/mac.h"
#include "ip/hdmi_rx/mac_deep.h"
#include "ip/hdmi_rx/mac_vary.h"
#include "ip/hdmi_rx/phy.h"
#include "ip/hdmi_rx/port3.h"
#include "ip/measure/measure.h"
#include "ip/osd/osd.h"
#include "ip/osd/osd_line.h"
#include "ip/dpll/dpll.h"
#include "ip/scaler/scaler.h"
#include "lib/panel.h"
#include "svc/svc_disp_int.h"
#include "lib/panel_facts.h"
#include "svc/svc.h"
#include "kernel/k.h"

#define FAKE_LOG_MAX 1024u /* calls kept per test; later calls are counted, not kept */

/**
 * struct fake_call - one recorded call of a fake verb
 * @verb: name of the verb (a string literal)
 * @arg:  first two integer arguments, 0 where the verb has fewer
 */
struct fake_call {
	const char *verb;
	uint16_t arg[2];
};

void fake_reset(void);

/* svc_set_get(SV_POWER_SAVING); fake_reset() puts it back to 1 = On */
extern uint8_t fake_power_saving;
void fake_forget(void);
uint16_t fake_calls(void);
const struct fake_call *fake_call_at(uint16_t i);
int fake_find(const char *verb, uint16_t from);
uint16_t fake_count(const char *verb);
void fake_script(const char *verb, const uint16_t *vals, uint8_t n);

/* hooks that fill the caller's struct in the read verbs (NULL = left untouched) */
extern void (*fake_measure_read_fill)(struct video_timing XDATA *t);
extern void (*fake_measure_active_fill)(struct video_window XDATA *w);
extern void (*fake_measure_watch_fill)(struct video_timing XDATA *t); /* on MEASURE_WATCH_POP */
extern uint32_t fake_region_count[2]; /* measure_region_read(): input, display count */
extern bool fake_plan_due; /* k_post(SVC_DISP, EV_DISP_PLAN) since it was cleared (not logged) */
extern void (*fake_avi_fill)(uint8_t XDATA *pb5);
/* hdmirx_mac_lane_count() value instead of the script (NULL = the script): long lane patterns */
extern uint16_t (*fake_lane_count_fill)(uint8_t lane);
/* what svc_panel_facts() returns (the panel service is not linked): set by the tests */
extern struct panel_facts XDATA fake_panel_facts;

/*
 * fake kernel for a service under test: k_timer_start / k_timer_stop / k_post / k_int0_arm record
 * their call; k_get_mode, k_display_up and k_tmds_take return scripted values; k_now16 returns
 * fake_now, which the test advances (not recorded: services read it often)
 */
extern uint16_t fake_now;
/*
 * ms an osd_page_step() that does not end its program moves fake_now; fake_reset(): so long that a
 * handler call makes one step
 */
#define FAKE_STEP_LONG_MS 100u
extern uint8_t fake_step_ms;
/*
 * the row the fake OSD player shows selected (osd_page_selected): a page program or a state change
 * list of the real player draws the built row; osd_page_select / _prep set it when taken
 */
void fake_osd_shows(uint8_t row);

/* what the menu still has to draw on the shown page (svc_menu_draws()) */
extern uint8_t fake_menu_draws;

/* ms a seen scaler_den_stop_wait() moves fake_now: the edge comes this long into the wait */
#define FAKE_DEN_WAIT_MS 2u

/*
 * display frames for scaler_den_stop_wait(): with fake_den_per_us != 0 a display enable stop
 * comes at fake_den_t0_us + k x fake_den_per_us (us on the fake_now clock x 1000); a wait sees it
 * only when one falls inside the wait, and fake_now moves to it (its ms, as k_now16), else by
 * the whole wait; the script is not read then (the call is still logged). fake_reset() clears it.
 */
extern uint32_t fake_den_per_us;
extern uint32_t fake_den_t0_us;

/* the status block of st_put8() (release state trail, ST_* of lib/records.h), not in the log */
extern uint8_t fake_st[ST_SIZE];

/*
 * HDCP verbs (ip/hdcp/hdcp_rx.h): not in the call log (the receiver tests count positions), only
 * counted here: loads, losses, polls since fake_reset()
 */
extern unsigned int fake_hdcp_loads, fake_hdcp_lost, fake_hdcp_polls;

/* svc_disp_shown() of the test of the OSD service, by the linker's --wrap (Makefile OSD_WRAP) */
bool __wrap_svc_disp_shown(void);
uint8_t __wrap_svc_hdmi_varies(void);

#endif /* SILMA_TESTS_HOST_FAKE_IP_H */
