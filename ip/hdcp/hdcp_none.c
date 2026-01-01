// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * HDCP receiver of a board without a key set of its own: the verbs of ip/hdcp/hdcp_rx.h that say
 * "no key" (HDCP_ST_NOKEY) and leave the block off, so a source never starts an authentication.
 */
#include "ip/hdcp/hdcp_rx.h"

struct hdcp_status XDATA hdcp_st;

bool hdcp_rx_load(void) BANKED
{
	hdcp_st.state = HDCP_ST_NOKEY;
	return false;
}

void hdcp_rx_lost(void) BANKED
{
}

void hdcp_rx_aksv(void) BANKED
{
}

void hdcp_rx_poll(void) BANKED
{
}
