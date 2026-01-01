// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the status codes (svc/svc_mon.c, spec/ddcci/README.md "Status codes") with stubs for
 * the blocks it reads: each code of an input shown, refused and missing, of an interlaced and an
 * HDR stream, of every state of the link, and that nothing is asked to change.
 */
#define SILMA_DP 1

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "tests/host/expect.h"

#include "svc/svc_mon.c"

struct svc_mon_dp XDATA svc_mon_dp;
struct svc_in_timing XDATA svc_in;
struct svc_in_timing XDATA svc_in_dp;

static uint8_t input_state; /* svc_hdmi_ddcci_state(): 0 = a known timing */
static bool refused;
static struct mode_decision refusal;
static uint8_t edid_flag;
static uint8_t tc_st;
static uint8_t pd_dp;
static uint8_t lanes_now;
static uint8_t rate_now;

uint8_t svc_hdmi_ddcci_state(void)
{
	return input_state;
}

bool svc_disp_refused(void)
{
	return refused;
}

const struct mode_decision XDATA *svc_disp_refusal(void)
{
	return &refusal;
}

uint8_t ddc_dp_edid_seen(void)
{
	return edid_flag;
}

uint8_t typec_state(void)
{
	return tc_st;
}

uint8_t pd_sink_dp(uint8_t XDATA *pin)
{
	if (pin)
		*pin = 0u;
	return pd_dp;
}

uint8_t dp_sink_lanes(void)
{
	return lanes_now;
}

uint8_t dp_sink_rate(void)
{
	return rate_now;
}

static void code_is(uint8_t code, uint16_t want, const char *what)
{
	uint16_t v = svc_mon_get(code);

	EXPECT(v == want, "%s: %02X is %04X, not %04X", what, code, v, want);
}

/* 2048x1536 at 59.95 Hz over USB-C, and the same with the input gone */
static void shown(void)
{
	code_is(0xE0u, 1u, "the version");
	svc_in.known = true;
	svc_in.field = SVC_FIELD_NONE;
	svc_in.t.h_active = 2048u;
	svc_in.t.v_active = 1536u;
	svc_in.t.h_total = 2208u;
	svc_in.t.v_total = 1580u;
	svc_in.t.pixel_khz = 209150u;
	code_is(0xE1u, 0x0001u, "shown");
	code_is(0xE2u, 2048u, "width");
	code_is(0xE3u, 1536u, "height");
	code_is(0xE4u, 5995u, "refresh");
	input_state = MCCS_TIMING_UNSTABLE;
	svc_in.known = false;
	code_is(0xE1u, 0x0000u, "no signal");
	code_is(0xE2u, 0u, "no width");
	code_is(0xE3u, 0u, "no height");
	code_is(0xE4u, 0u, "no refresh");
}

static void not_taken(void)
{
	input_state = MCCS_TIMING_OUT_OF_RANGE;
	refused = true;
	refusal.reason = POLICY_REASON_LINK_BW;
	svc_in.known = true;
	code_is(0xE1u, 0x0C02u, "refused by the policy");
	code_is(0xE2u, 2048u, "its size is told");
	refused = false;
	code_is(0xE1u, 0x0002u, "refused by the receiver: no reason");
	input_state = 0u;
}

static void fields(void)
{
	svc_in.t.v_active = 540u;
	svc_in.field = SVC_FIELD_NONE + 1u;
	code_is(0xE3u, 1080u, "interlaced: the lines of the picture");
	svc_in.field = SVC_FIELD_NONE;
}

static void usb_c(void)
{
	code_is(0xE6u, 0x0000u, "nothing plugged in");
	code_is(0xE8u, 0x0000u, "nothing plugged in");
	tc_st = TYPEC_ATTACHED;
	lanes_now = 4u;
	rate_now = 0x14u;
	code_is(0xE6u, 0x0080u, "attached, no link: the last link setting is not told");
	svc_mon_dp.status = IN_ST_CLOCK;
	code_is(0xE6u, 0x1494u, "in training");
	svc_mon_dp.status = IN_ST_LOCKED;
	code_is(0xE6u, 0x14A4u, "trained");
	svc_mon_dp.status = IN_ST_VIDEO;
	lanes_now = 1u;
	rate_now = 0x06u;
	code_is(0xE6u, 0x06B1u, "a stream");
	svc_mon_dp.info.colour = 2u;
	svc_mon_dp.info.depth = 10u;
	code_is(0xE5u, 0x0A02u, "10 bits of colour form 2");
	svc_mon_dp.info.interlaced = true;
	svc_in_dp.hdr = SVC_HDR_NONE + 2u;
	code_is(0xE5u, 0x0A62u, "interlaced, HLG");
	svc_mon_dp.links = 255u;
	svc_mon_dp.lost = 2u;
	code_is(0xE7u, 0xFF02u, "the counts");
	pd_dp = PD_DP_CONFIGURED;
	code_is(0xE8u, 0x0002u, "Alt Mode");
	edid_flag = 1u;
	code_is(0xE8u, 0x0003u, "and the EDID read");
	pd_dp = PD_DP_CONFIGURED - 1u;
	code_is(0xE8u, 0x0001u, "Alt Mode not configured");
}

int main(void)
{
	shown();
	not_taken();
	fields();
	usb_c();
	return expect_summary("test_svc_mon");
}
