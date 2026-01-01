// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The clock detector of the second HDMI connector: ip/hdmi_rx/clkdet.c with the registers of port
 * D3 (ip/hdmi_rx/port3.h). In the code bank of that file, so its verbs are plain functions.
 */
#include "ip/hdmi_rx/port3_copy.h"

#define REG8(a) PORT3_CELL((a) + PORT3_MOVE + REG_CONST_CHECK(PORT3_OTHER(a)))

#include "chip/chip.h"
#include "chip_sfr.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/clkdet_irq.h"
#include "ip/hdmi_rx/port3.h"

uint8_t hdmirx3_clkdet_flags(void) BANKED
{
	return hdmirx_clkdet_state();
}

#undef BANKED
#define BANKED

#define hdmirx_clkdet_init   hdmirx3_clkdet_init
#define hdmirx_clkdet_window hdmirx3_clkdet_window
#define hdmirx_clkdet_watch  hdmirx3_clkdet_watch
#define hdmirx_clkdet_count  hdmirx3_clkdet_count

#include "ip/hdmi_rx/clkdet.c"
