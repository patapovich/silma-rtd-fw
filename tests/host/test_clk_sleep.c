// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the clock part of the power saving (svc/svc_clk_sleep.c, spec/power/power.md P10):
 * the block clocks leave the M2PLL before it stops and return after it runs, the delay loops and
 * the status follow the profile, a second stop or start does nothing, a boot on the crystal is
 * left alone, an abnormal PLL keeps everything on the crystal until the next try and a display that
 * listens to HDMI CEC keeps the RUN clock, as an open update session does.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lib/records.h"

/* kernel/kshared.h holds SDCC bits and interrupt vectors: what this module uses of it */
#define SILMA_KERNEL_KSHARED_H
static uint16_t reload;
static uint8_t errors;
static void st_put16(uint8_t at, uint16_t v)
{
	if (at == ST_RELOAD)
		reload = v;
}

static void st_set_error(uint8_t e)
{
	errors = (uint8_t)(errors | e);
}

#define SVC_CEC_IMAGE 1 /* an image with the CEC service */
#define SILMA_UPD     1 /* and with the updater */
#include "svc/svc_clk_sleep.c"
#include "tests/host/expect.h"

#define T_LOOPS_RUN 61u /* any count of the RUN calibration */

volatile uint16_t hal_loops5;

void hal_loops5_set(uint16_t loops)
{
	hal_loops5 = loops;
}

struct cec_svc cec_svc;
static uint8_t profile;
static bool pll_good;
static bool session;   /* an update session is open */
static char calls[16]; /* one letter per verb, in order */

static void call(char c)
{
	size_t n = strlen(calls);

	if (n < sizeof(calls) - 1u)
		calls[n] = c;
}

bool svc_upd_hold(void)
{
	return session;
}

uint8_t k_get_clock(void)
{
	return profile;
}

void k_set_clock(uint8_t p)
{
	profile = p;
}

void edp_sysclk_xtal(void)
{
	call('s');
}

uint8_t edp_gdiclk_xtal(void)
{
	call('g');
	return 0u;
}

void clk_pll_stop(void)
{
	call('P');
}

bool clk_pll_resume(void)
{
	call('R');
	EXPECT(hal_loops5 < T_LOOPS_RUN, "%s", "the start waits with the crystal's delay loops");
	return pll_good;
}

void edp_sysclk_select(void)
{
	call('S');
}

void edp_gdiclk_select(void)
{
	call('G');
}

static void start(uint8_t p)
{
	profile = p;
	hal_loops5 = T_LOOPS_RUN;
	reload = 0u;
	errors = 0u;
	pll_good = true;
	memset(calls, 0, sizeof(calls));
}

static void test_cycle(void)
{
	start(CLK_PROFILE_RUN);
	EXPECT(svc_clk_wake() && calls[0] == '\0', "%s", "awake: a start does nothing");
	svc_clk_sleep();
	EXPECT(strcmp(calls, "sgP") == 0, "stop: block clocks first, then the PLL: %s", calls);
	EXPECT(profile == CLK_PROFILE_XTAL && reload == T2_RELOAD_XTAL, "%s", "stop: the status");
	/* 87698 / 14318 kHz = 6.13: 61 loops at RUN take as long as 9.96 on the crystal */
	EXPECT(hal_loops5 >= 10u && hal_loops5 <= 12u, "stop: %u delay loops",
	       (unsigned int)hal_loops5);
	svc_clk_sleep();
	EXPECT(strcmp(calls, "sgP") == 0, "%s", "a second stop does nothing");
	EXPECT(svc_clk_wake(), "%s", "start: RUN");
	EXPECT(strcmp(calls, "sgPRSG") == 0, "start: the PLL, then the block clocks: %s", calls);
	EXPECT(profile == CLK_PROFILE_RUN && reload == T2_RELOAD_RUN, "%s", "start: the status");
	EXPECT(hal_loops5 == T_LOOPS_RUN, "start: %u delay loops", (unsigned int)hal_loops5);
	EXPECT(svc_clk_wake() && strcmp(calls, "sgPRSG") == 0, "%s", "a second start does nothing");
	EXPECT(errors == 0u, "%s", "no error");
}

static void test_bad_pll(void)
{
	start(CLK_PROFILE_RUN);
	svc_clk_sleep();
	pll_good = false;
	EXPECT(!svc_clk_wake() && errors == ERR_M2PLL, "%s", "abnormal PLL: said and recorded");
	EXPECT(strcmp(calls, "sgPR") == 0 && profile == CLK_PROFILE_XTAL, "%s",
	       "abnormal PLL: the block clocks stay on the crystal");
	svc_clk_sleep();
	EXPECT(strcmp(calls, "sgPR") == 0, "%s", "abnormal PLL: no second stop");
	pll_good = true;
	EXPECT(svc_clk_wake() && profile == CLK_PROFILE_RUN && hal_loops5 == T_LOOPS_RUN, "%s",
	       "the next try brings RUN back");
}

static void test_crystal_boot(void)
{
	start(CLK_PROFILE_XTAL);
	svc_clk_sleep();
	EXPECT(svc_clk_wake() && calls[0] == '\0', "%s", "a boot on the crystal: nothing");
}

static void test_cec(void)
{
	start(CLK_PROFILE_RUN);
	cec_svc.on = 1u;
	svc_clk_sleep();
	EXPECT(calls[0] == '\0' && profile == CLK_PROFILE_RUN, "%s", "CEC listens: RUN stays");
	EXPECT(svc_clk_wake() && calls[0] == '\0', "%s", "CEC listens: nothing to start");
	cec_svc.on = 0u;
	svc_clk_sleep();
	EXPECT(profile == CLK_PROFILE_XTAL, "%s", "CEC off: the crystal");
	EXPECT(svc_clk_wake(), "%s", "and back");
}

static void test_update(void)
{
	start(CLK_PROFILE_RUN);
	svc_clk_sleep();
	session = true; /* opened while asleep: the next look starts the PLL, and it stays on */
	EXPECT(svc_clk_wake() && profile == CLK_PROFILE_RUN, "%s", "update: the look's RUN clock");
	calls[0] = '\0';
	svc_clk_sleep();
	EXPECT(calls[0] == '\0' && profile == CLK_PROFILE_RUN, "%s", "update: RUN stays");
	session = false;
	svc_clk_sleep();
	EXPECT(profile == CLK_PROFILE_XTAL, "%s", "update over: the crystal");
	EXPECT(svc_clk_wake(), "%s", "and back");
}

int main(void)
{
	test_cycle();
	test_bad_pll();
	test_crystal_boot();
	test_cec();
	test_update();
	return expect_summary("test_clk_sleep");
}
