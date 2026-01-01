// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of an HDMI or DVI input without an AVI InfoFrame after one that had it
 * (hdmirx_mac_avi_none() of ip/hdmi_rx/mac.c) on a model of the two port registers that does what
 * the board showed: while the chip follows the packet, the format and the
 * repetition read as the packet says, and a write goes to the values by hand, which are not seen
 * before the chip stops following.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "hal/reg.h"
#include "chip_fields.h"
#include "tests/host/expect.h"

static uint8_t cells[0x10000];
static uint8_t port_rd(uint8_t index);
static void port_wr(uint8_t index, uint8_t v);

#undef REG8
#define REG8(a) (cells[(uint16_t)(a)])

#define PORT_FN_RD              port_rd
#define PORT_FN_WR              port_wr
#define PORT_FN_UPD(i, keep, v) port_wr(i, (uint8_t)((port_rd(i) & (keep)) | (v)))

#include "ip/hdmi_rx/mac.c"

#define T_AUTO    (HDMIRX_P_CSC_AUTO_CSAM_MASK | HDMIRX_P_CSC_AUTO_PRDSAM_MASK)
#define T_LATCHES (HDMIRX_P_VIDEO_CTRL_EOT_MASK | HDMIRX_P_VIDEO_CTRL_SE_MASK)
#define T_FORMATS 4u
#define T_TIMES   10u /* pixel repetition of CTA-861: once to ten times */

static uint8_t auto_bits;        /* of CA[51] */
static uint8_t csc_pkt, dsc_pkt; /* what the packet says */
static uint8_t csc_hand, dsc_hand;
static uint8_t latches; /* field latches, cleared by a 1 */
static unsigned int bad;

static uint8_t csc(void)
{
	return (auto_bits & HDMIRX_P_CSC_AUTO_CSAM_MASK) != 0u ? csc_pkt : csc_hand;
}

static uint8_t dsc(void)
{
	return (auto_bits & HDMIRX_P_CSC_AUTO_PRDSAM_MASK) != 0u ? dsc_pkt : dsc_hand;
}

uint8_t seq_run(const uint8_t SEQ_CODE *table, const uint8_t XDATA *params,
		struct seq_ctx XDATA *ctx)
{
	(void)table;
	(void)params;
	(void)ctx;
	bad++;
	return SEQ_ERR;
}

void hal_delay_5us(uint8_t n)
{
	(void)n;
	bad++;
}

static uint8_t port_rd(uint8_t index)
{
	if (index == HDMIRX_P_VIDEO_CTRL_INDEX)
		return latches | dsc();
	bad += index != HDMIRX_P_CSC_AUTO_INDEX;
	return auto_bits | csc();
}

static void port_wr(uint8_t index, uint8_t v)
{
	if (index == HDMIRX_P_VIDEO_CTRL_INDEX) {
		latches &= (uint8_t)~v;
		dsc_hand = v & HDMIRX_P_VIDEO_CTRL_DSC_MASK;
		return;
	}
	bad += index != HDMIRX_P_CSC_AUTO_INDEX;
	csc_hand = v & HDMIRX_P_CSC_AUTO_CSC_MASK;
	auto_bits = v & T_AUTO;
}

/* a source with format @f and every pixel @n + 1 times, its packets end, @late: the chip knows it
 */
static void test_end(uint8_t f, uint8_t n, bool late)
{
	uint8_t pb[HDMIRX_AVI_BYTES];
	uint8_t i;

	cells[HDMIRX_PKT_SEEN_REG] = HDMIRX_PKT_SEEN_PIS_AVI;
	csc_pkt = reg_fval_rt(HDMIRX_P_CSC_AUTO_CSC, f);
	dsc_pkt = n;
	EXPECT(hdmirx_mac_avi(pb) && auto_bits == T_AUTO, "%s", "not automatic with a packet");
	EXPECT(csc() == csc_pkt && dsc() == n, "%s", "the packet does not count");
	latches = T_LATCHES;
	hdmirx_mac_field_clear();
	EXPECT(latches == 0u && dsc() == n, "%s", "the field latches are not cleared");

	cells[HDMIRX_PKT_SEEN_REG] = 0u;
	if (late) {
		csc_pkt = 0u;
		dsc_pkt = 0u;
	}
	memset(pb, UINT8_MAX, sizeof(pb));
	hdmirx_mac_avi_none(pb);
	EXPECT(auto_bits == 0u && csc() == 0u, "format %u stays: %u", f, csc());
	EXPECT(dsc() == 0u, "pixels %u times stay: %u", n + 1u, dsc() + 1u);
	for (i = 0u; i < HDMIRX_AVI_BYTES; i++)
		EXPECT(pb[i] == 0u, "byte %u of the last packet", i);
	hdmirx_mac_field_clear();
	EXPECT(dsc() == 0u && csc() == 0u, "%s", "the field check changes the format");
}

int main(void)
{
	uint8_t f, n;

	for (f = 0u; f < T_FORMATS; f++) {
		for (n = 0u; n < T_TIMES; n++) {
			test_end(f, n, false);
			test_end(f, n, true);
		}
	}
	EXPECT(bad == 0u, "%u accesses of something else", bad);
	return expect_summary("test_mac_avi");
}
