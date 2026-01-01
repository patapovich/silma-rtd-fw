// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The capabilities string of this image (spec/ddcci/vcp.tsv) and its reply, lib/mccs.h. The string
 * lies in the code bank of its reader: bank 7, as bank 6 of DP images has no room for them. Host
 * test tests/host/test_mccs.c.
 */
#include "lib/mccs.h"
#include "lib/settings_values.h"

static const char CODE caps[] = SV_CAPS;
#define CAPS_LEN ((uint16_t)(sizeof(caps) - 1u))

/* the arguments (volatile: reloaded, never an IRAM spill) */
static uint8_t XDATA *volatile XDATA c_out;
static uint16_t XDATA c_off;

/**
 * mccs_reply_caps() - build one capabilities reply fragment
 * @out: reply buffer of at least MCCS_CAPS_OVERHEAD + @chunk_max bytes
 * @offset: the string offset the host asked for (echoed)
 * @chunk_max: string bytes per fragment at most (the slave buffer's room); above
 *             MCCS_CAPS_FRAGMENT_MAX it is limited to that
 *
 * Bytes: 6E 80|(3+k) E3 oh ol, k string bytes from @offset, cs. k is the rest of the string after
 * @offset, at most @chunk_max; at or past the end k = 0, which ends the string for the host
 * (DDC/CI 1.1). The terminating zero is not sent.
 *
 * Context: main only; not reentrant (c_out, c_off); BANKED: code bank 7.
 * Return: the reply size, MCCS_CAPS_OVERHEAD + k; 0 (no reply built) for @chunk_max 0, which would
 * end the string at every offset.
 */
uint8_t mccs_reply_caps(uint8_t XDATA *out, uint16_t offset, uint8_t chunk_max) BANKED
{
	uint16_t rest = offset < CAPS_LEN ? (uint16_t)(CAPS_LEN - offset) : 0u;
	uint8_t k = chunk_max > MCCS_CAPS_FRAGMENT_MAX ? MCCS_CAPS_FRAGMENT_MAX : chunk_max;
	uint8_t i = 0u;
	uint8_t j;
	uint8_t cs = MCCS_REPLY_CS_SEED;

	c_out = out;
	c_off = offset;

	if (!k)
		return 0u;
	if (rest < k)
		k = (uint8_t)rest;
	c_out[i++] = MCCS_DISPLAY_ADDR;
	c_out[i++] = MCCS_LEN_FLAG | (MCCS_CAPS_OVERHEAD - MCCS_REPLY_EXTRA + k);
	c_out[i++] = MCCS_OP_CAPS_REPLY;
	c_out[i++] = HI8(c_off);
	c_out[i++] = LO8(c_off);
	for (j = 0u; j < k; j++)
		c_out[i++] = (uint8_t)caps[c_off + j];
	for (j = 0u; j < i; j++)
		cs ^= c_out[j];
	c_out[i] = cs;
	return i + 1u;
}
