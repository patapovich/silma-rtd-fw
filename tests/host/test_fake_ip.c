// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Host test of the fake block drivers: calls kept in order, scripted return values. */
#include <stddef.h>
#include "tests/host/expect.h"
#include "tests/host/fake_ip/fake_ip.h"

static void test_log(void)
{
	fake_reset();
	board_hdmi_hpd(false);
	hdmirx_phy_init();
	hdmirx_clkdet_window(1000u, 1100u);
	board_hdmi_hpd(true);
	EXPECT(fake_calls() == 4u, "four calls recorded, got %u", fake_calls());
	EXPECT(fake_find("hdmirx_phy_init", 0) == 1, "phy init second");
	EXPECT(fake_call_at(2)->arg[0] == 1000u && fake_call_at(2)->arg[1] == 1100u,
	       "window arguments kept");
	EXPECT(fake_find("board_hdmi_hpd", 1) == 3 && fake_call_at(3)->arg[0] == 1u,
	       "HPD asserted last");
	EXPECT(fake_count("board_hdmi_hpd") == 2u, "two HPD calls");
	EXPECT(fake_find("measure_start", 0) == -1, "no measurement");
	EXPECT(!fake_call_at(4), "nothing past the end");
}

static void test_script(void)
{
	static const uint16_t steps[] = { 1u, 1u, 0u };
	static const uint16_t count[] = { 0u, 1036u };

	fake_reset();
	fake_script("hdmirx_phy_lock_step", steps, 3u);
	fake_script("hdmirx_clkdet_count", count, 2u);
	EXPECT(hdmirx_clkdet_count() == 0u, "no count ready first");
	EXPECT(hdmirx_clkdet_count() == 1036u && hdmirx_clkdet_count() == 1036u,
	       "last value repeats");
	EXPECT(hdmirx_phy_lock_step() == 1u && hdmirx_phy_lock_step() == 1u, "two busy steps");
	EXPECT(hdmirx_phy_lock_step() == 0u, "then done");
	EXPECT(measure_poll() == 0u && !chip_pwr_is_up(1u), "no script: 0 / false");
	fake_reset();
	EXPECT(hdmirx_clkdet_count() == 0u && fake_calls() == 1u, "reset drops scripts and log");
}

int main(void)
{
	test_log();
	test_script();
	return expect_summary("fake_ip");
}
