// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the panel's data as a block (spec/edp/panel_block.md) and of its check at start
 * (svc/svc_panel_data.c). The compiled bytes are those the generator counted: size and sum, by a
 * CRC written here a second time. Then planted faults: a damaged block, a foreign one, and values
 * out of bounds under a right sum. Every one is refused with its own code, and the values at the
 * bounds are taken. Built once for each board of the firmware.
 */
#include <stdint.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/panel.h"
#include "tests/host/expect.h"

static struct panel_profile blk;

/* CRC-16/CCITT-FALSE, bit by bit */
static uint16_t crc_bits(const uint8_t *p, unsigned int n)
{
	uint32_t c = 0xFFFFu;
	int i;

	while (n-- != 0u) {
		c ^= (uint32_t)*p++ << 8;
		for (i = 0; i < 8; i++)
			c = ((c & 0x8000u) != 0u ? (c << 1) ^ 0x1021u : c << 1) & 0xFFFFu;
	}
	return (uint16_t)c;
}

static void image_block(void)
{
	blk = panel;
}

static void check_image(void)
{
	EXPECT(panel.magic[0] == 'S' && panel.magic[1] == 'P' && panel.layout == 1u, "head");
	EXPECT(panel.size == sizeof(panel), "size %u, the struct has %u", panel.size,
	       (unsigned int)sizeof(panel));
	EXPECT(sizeof(panel) <= 0x7000u - PANEL_BLOCK_AT, "the block ends before the boot marker");
	EXPECT(crc_bits((const uint8_t *)&panel, sizeof(panel) - 2u) == panel.sum, "sum %04X",
	       panel.sum);
}

/* kernel/kshared.h holds SDCC bits and fixed places: the one record this file writes */
#define SILMA_KERNEL_KSHARED_H
#include "lib/records.h"
static volatile uint8_t st_pid[PID_SIZE];

#define panel blk
#include "svc/svc_panel_data.c"

static void seal(void)
{
	blk.sum = crc_bits((const uint8_t *)&blk, sizeof(blk) - 2u);
}

static void look(const char *what, uint8_t code)
{
	uint8_t got;

	st_pid[PID_RESULT] = 0u;
	got = pnl_data_check();
	EXPECT(got == code, "%s: %u, should be %u", what, got, code);
	EXPECT(st_pid[PID_RESULT] == (code != 0u ? (PID_BAD_DATA | code) : 0u), "%s: record %02X",
	       what, st_pid[PID_RESULT]);
	image_block();
}

/* one value in place of the image's, under a right sum */
#define VALUE(what, set, code)    \
	do {                      \
		set;              \
		seal();           \
		look(what, code); \
	} while (0)

static void khz(uint32_t v)
{
	blk.freerun_khz[0] = (uint8_t)(v >> 16);
	blk.freerun_khz[1] = (uint8_t)(v >> 8);
	blk.freerun_khz[2] = (uint8_t)v;
}

static void check_damage(void)
{
	unsigned int i;

	look("the image's own", 0u);
	/* every single bit from the sum's first byte on, and of the head */
	for (i = 0u; i < sizeof(blk) * 8u; i++) {
		((uint8_t *)&blk)[i / 8u] ^= (uint8_t)(1u << (i % 8u));
		EXPECT(pnl_data_check() != 0u, "bit %u flipped: taken", i);
		image_block();
	}
	memset(&blk, 0xFF, sizeof(blk));
	look("erased flash", PANEL_BAD_MAGIC);
	memset(&blk, 0, sizeof(blk));
	look("zeros", PANEL_BAD_MAGIC);
	blk.magic[0] ^= 1u;
	look("first byte", PANEL_BAD_MAGIC);
	blk.h_total ^= 1u;
	look("a bit of the timing", PANEL_BAD_SUM);
	VALUE("layout number 2", blk.layout = 2u, PANEL_BAD_LAYOUT);
	VALUE("one byte short", blk.size--, PANEL_BAD_SIZE);
}

static void check_values(void)
{
	VALUE("supply back at once", blk.t_vcc_off_min = 0u, PANEL_BAD_WAITS);
	VALUE("supply back after 499 ms", blk.t_vcc_off_min = 499u, PANEL_BAD_WAITS);
	VALUE("supply back after 500 ms", blk.t_vcc_off_min = 500u, 0u);
	VALUE("light with the picture", blk.t_bl_after_video = 49u, PANEL_BAD_WAITS);
	VALUE("light 50 ms after it", blk.t_bl_after_video = 50u, 0u);
	VALUE("picture gone with the light", blk.t_video_after_bl_off = 0u, PANEL_BAD_WAITS);
	VALUE("first wait over 5 s", blk.t_vcc_settle = 5001u, PANEL_BAD_WAITS);
	VALUE("last wait over 5 s", blk.t_vcc_off_min = 5001u, PANEL_BAD_WAITS);
	VALUE("last wait 5 s", blk.t_vcc_off_min = 5000u, 0u);
	VALUE("0 lanes", blk.lanes = 0u, PANEL_BAD_LINK);
	VALUE("3 lanes", blk.lanes = 3u, PANEL_BAD_LINK);
	VALUE("8 lanes", blk.lanes = 8u, PANEL_BAD_LINK);
	VALUE("lane speed 5.4", blk.link_rate = 0x14u, PANEL_BAD_LINK);
	VALUE("7 bits", blk.bpc = 7u, PANEL_BAD_LINK);
	VALUE("12 bits", blk.bpc = 12u, PANEL_BAD_LINK);
	VALUE("v total below the picture", blk.v_total = (uint16_t)(blk.v_active - 1u),
	      PANEL_BAD_TIMING);
	VALUE("no width", blk.h_active = 0u, PANEL_BAD_TIMING);
	VALUE("picture past the total", blk.h_start = blk.h_total, PANEL_BAD_TIMING);
	VALUE("total of 14 bits", blk.v_total = 8192u, PANEL_BAD_TIMING);
	VALUE("300 MHz", khz(300000u), PANEL_BAD_CLOCK);
	VALUE("above the chip", khz(CHIP_DCLK_MAX_KHZ + 1u), PANEL_BAD_CLOCK);
	VALUE("the chip's most", khz(CHIP_DCLK_MAX_KHZ), 0u);
	VALUE("24 MHz", khz(24000u), PANEL_BAD_CLOCK);
	VALUE("limits the wrong way round", blk.tier[1].dclk_max_khz = 40000u, PANEL_BAD_LIMITS);
	VALUE("no lowest clock", blk.tier[0].dclk_min_khz = 0u, PANEL_BAD_LIMITS);
	VALUE("h totals the wrong way round", blk.tier[0].dh_max = (uint16_t)(blk.dh_min - 1u),
	      PANEL_BAD_LIMITS);
	VALUE("no shortest h total", blk.dh_min = 0u, PANEL_BAD_LIMITS);
	VALUE("no shortest v total", blk.dv_min_full = 0u, PANEL_BAD_LIMITS);
	VALUE("none in a window", blk.dv_min_win = 0u, PANEL_BAD_LIMITS);
	VALUE("multiple of 0", blk.dh_mult = 0u, PANEL_BAD_LIMITS);
}

int main(void)
{
	check_image();
	image_block();
	check_damage();
	check_values();
	return expect_summary("test_panel_block");
}
