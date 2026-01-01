// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the half line of a bob out of the frame memory (ip/scaler/scaler.c
 * scaler_fields_show): the sense of the compensation against the line
 * buffer's, for the field that comes in and for the one before, with the field flag of the memory
 * turned (576i, 1080i) and as it is (480i); none for the whole picture; the line buffer's own again
 * afterwards.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* the SFR bits and Timer2 bytes (chip_sfr.h declares them for SDCC only) */
#ifndef SILMA_FRAMEMEM
#define SILMA_FRAMEMEM 1 /* the style gate reads this file without the Makefile's switch */
#endif
#define __bit unsigned char /* kernel/kshared.h */
#define __interrupt(n)
#define __at(a)
#define __naked
#define __critical
#define TH2 0u
#define TL2 0u
static unsigned char EX1 = 1;
static unsigned char ET1 = 1;
static unsigned char TR1 = 1;
/* kernel/kirq.h wants the SFR bit as a type the host has not */
#define SILMA_KERNEL_KIRQ_H
static void k_int1_off(void)
{
}

static void k_int1_on(void)
{
}

static volatile uint8_t *model(uint16_t a);
#define REG8(a) (*model((uint16_t)(a)))

#include "ip/scaler/scaler.c"
#include "tests/host/expect.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define EXPECT_EQ(a, b)                                                                     \
	EXPECT((a) == (b), "line %d: %s = %02X, not %02X", __LINE__, #a, (unsigned int)(a), \
	       (unsigned int)(b))

/* what else scaler.c links with; the functions under test use none of it */
union work_arena work_arena;
const struct panel_profile panel;
uint16_t k_pass_tick;

uint8_t disp_sync_bob(uint16_t lines, uint16_t rest, uint16_t ih_total, struct sync_bob XDATA *out)
{
	(void)lines;
	(void)rest;
	(void)ih_total;
	(void)out;
	return E_ARG;
}

void long_div_far(void)
{
}

uint16_t k_now16(void)
{
	return 0u;
}

struct scaler_fields scaler_fields;

void hal_delay_5us(uint8_t n)
{
	(void)n;
}

void frame_mem_restart(void)
{
}

static uint8_t cells[0x10000];

static volatile uint8_t *model(uint16_t a)
{
	return &cells[a];
}

#define SENSE SCALER_SU_CTRL_ODD_V_INV_MASK
#define BOTH  (SCALER_SU_CTRL_ODD_V_EN_MASK | SCALER_SU_CTRL_ODD_V_INV_MASK)

/* @turned: the present field takes the other sense than in the line buffer */
static void one_mode(uint16_t w, uint16_t h, uint8_t turned, uint8_t line_buffer)
{
	uint8_t present = turned ? line_buffer ^ SENSE : line_buffer;

	memset(cells, 0, sizeof(cells));
	store_pic.w = w;
	store_pic.h = h;
	store_pic.words = (uint16_t)(w * 3u / 8u);
	cells[SCALER_SU_CTRL_REG] = line_buffer;
	fields_geometry();
	EXPECT((cells[MEM_IN_LINES_HI_REG] & MEM_IN_LINES_HI_FIELD_INV_MASK) ==
		       (turned ? MEM_IN_LINES_HI_FIELD_INV_ON : 0u),
	       "%u lines: field order", h);
	EXPECT_EQ(cells[SCALER_SU_CTRL_REG], present ^ SENSE); /* the entry shows the field before
								*/
	scaler_fields_show(SCALER_SHOW_FIELD);
	EXPECT_EQ(cells[SCALER_SU_CTRL_REG], present);
	scaler_fields_show(SCALER_SHOW_BOTH);
	EXPECT_EQ(cells[SCALER_SU_CTRL_REG], (uint8_t)(line_buffer & ~BOTH));
	scaler_fields_show(SCALER_SHOW_LAST);
	EXPECT_EQ(cells[SCALER_SU_CTRL_REG], present ^ SENSE);
	fields_leave();
	EXPECT_EQ(cells[SCALER_SU_CTRL_REG], line_buffer);
}

int main(void)
{
	static const uint8_t senses[] = { 0x83u, 0xC3u }; /* without and with the inversion */
	unsigned int i;

	for (i = 0u; i < ARRAY_SIZE(senses); i++) {
		one_mode(1920u, 540u, 1u, senses[i]);
		one_mode(720u, 288u, 1u, senses[i]);
		one_mode(720u, 240u, 0u, senses[i]);
	}
	return expect_summary("test_fields_sense");
}
