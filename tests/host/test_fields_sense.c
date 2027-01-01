// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the half line of a bob out of the frame memory (ip/scaler/scaler.c
 * scaler_fields_show): the sense of the compensation against the line
 * buffer's, for the field that comes in and for the one before, with the field flag of the memory
 * turned (576i, 1080i) and as it is (480i); none for the whole picture; the line buffer's own again
 * afterwards. And the way of a picture turned by 180 degrees into the memory and out of it: its
 * addresses, the block that turns the lines, the order of the first frame read
 *.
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
	LDIV.q = LDIV.d != 0u ? LDIV.n / LDIV.d : UINT32_MAX;
	LDIV.n = LDIV.d != 0u ? LDIV.n % LDIV.d : LDIV.n;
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

/* a register of three bytes, the high one first */
static uint32_t three(uint16_t at)
{
	return (uint32_t)cells[at] << 16 | (uint32_t)cells[at + 1u] << 8 | cells[at + 2u];
}

struct turned {
	uint16_t w, h;
	uint8_t row, column; /* from line to line: rows of 512 bytes x 2, 16-bit words */
	uint32_t in_last;    /* the last line, as the writing side counts it */
	uint32_t out_last;   /* the same in 16-bit words */
};

/*
 * the addresses by hand: 640 x 3 = 1920 bytes take 2048 of a line, the last line starts at
 * 479 x 2048 = 0xEF800; 1024 x 768 is the one of the bench
 */
static const struct turned turned[] = {
	{ 640u, 480u, 0x08u, 0x00u, 0x0EF800uL, 0x077C00uL },
	{ 1024u, 768u, 0x0Cu, 0x00u, 0x23F400uL, 0x11FA00uL },
	{ 1920u, 1080u, 0x16u, 0x80u, 0x60F080uL, 0x307880uL },
};

/* one field each: 720 x 3 = 2160 bytes take 2304, the last line starts at 239 x 2304 = 0x86700 */
static const struct turned turned_fields[] = {
	{ 1920u, 540u, 0x16u, 0x80u, 0x306C80uL, 0x183680uL },
	{ 720u, 240u, 0x08u, 0x80u, 0x086680uL, 0x043380uL },
};

static void turn_mode(const struct turned *m, uint8_t early)
{
	uint8_t in = MEM_IN_CTRL_CAPTURE_ON | MEM_IN_CTRL_VS_RESET_ON;
	uint8_t out = MEM_MAIN_CTRL_DISPLAY_ON |
		      reg_fval(MEM_MAIN_CTRL_SOURCE, CHIP_MEM_MAIN_SOURCE_CAPTURE);

	memset(cells, 0, sizeof(cells));
	memset(&scaler_fields, 0, sizeof(scaler_fields));
	cells[MEM_IN_CTRL_REG] = in;
	cells[MEM_MAIN_CTRL_REG] = out;
	cells[MEM_TURN_CTRL_REG] = MEM_TURN_CTRL_CLK_ON;
	cells[MEM_IN_LINES_HI_REG] = MEM_IN_LINES_HI_FRAME_MODE_FRAME;
	cells[MEM_MAIN_LINES_HI_REG] = MEM_MAIN_LINES_HI_FRAME_MODE_FRAME;
	store_pic.w = m->w;
	store_pic.h = m->h;
	cells[SCALER_SU_CTRL_REG] = BOTH;
	scaler_store = SCALER_STORE_TURN;
	EXPECT(scaler_store_in(early) == 1u, "%u x %u goes in", m->w, m->h);
	/* a field turned round lies where the other one does, on both sides of the V sync */
	EXPECT_EQ(cells[SCALER_SU_CTRL_REG],
		  scaler.field != SCALER_FIELD_OFF ? BOTH ^ SENSE : BOTH);
	EXPECT_EQ(cells[MEM_MAIN_CTRL_REG], MEM_MAIN_CTRL_DISPLAY_ON);
	EXPECT((cells[MEM_IN_LINES_HI_REG] & MEM_IN_LINES_HI_FIELD_INV_MASK) == 0u, "as it comes");
	EXPECT(scaler_fields.on == 0u, "nothing to put together");
	EXPECT(scaler_store_in(early) == SCALER_STORE_THERE, "it is there");
	EXPECT_EQ(cells[MEM_IN_CTRL_REG], in | MEM_IN_CTRL_ROTATE180_ON);
	EXPECT_EQ(cells[MEM_IN_TEST_REG], MEM_IN_TEST_ROTATE_DBUF_ON);
	EXPECT_EQ(cells[MEM_MAIN_TEST_REG], early ? 0u : MEM_MAIN_TEST_TURN_FIRST_BACKWARD);
	EXPECT_EQ(cells[MEM_TURN_CTRL_REG], MEM_TURN_CTRL_TURN_ON | MEM_TURN_CTRL_CLK_ON);
	EXPECT((cells[MEM_TURN_WIDTH_HI_REG] << 8 | cells[MEM_TURN_WIDTH_REG]) == m->w,
	       "%u pixels are turned", m->w);
	EXPECT_EQ(cells[MEM_IN_LINE_STEP_HI_REG], m->row);
	EXPECT_EQ(cells[MEM_IN_LINE_STEP_REG], m->column);
	EXPECT_EQ(cells[MEM_MAIN_LINE_STEP_HI_REG], m->row);
	EXPECT_EQ(cells[MEM_MAIN_LINE_STEP_REG], m->column);
	EXPECT(three(MEM_MAIN_START_H_REG) == m->out_last, "%u x %u: read from %06X", m->w, m->h,
	       three(MEM_MAIN_START_H_REG));
	EXPECT(three(MEM_IN_START_H_REG) == m->in_last, "%u x %u: written from %06X", m->w, m->h,
	       three(MEM_IN_START_H_REG));
	EXPECT((cells[MEM_IN_LINES_HI_REG] & MEM_IN_LINES_HI_FRAME_MODE_MASK) == 0u &&
		       (cells[MEM_MAIN_LINES_HI_REG] & MEM_MAIN_LINES_HI_FRAME_MODE_MASK) == 0u,
	       "line by line");
	/* and out: nothing of it stays, the caller hears that the delay was another one */
	EXPECT(scaler_store_out() == SCALER_STORE_TURN, "it was turned");
	EXPECT_EQ(cells[MEM_IN_CTRL_REG], in);
	EXPECT_EQ(cells[MEM_MAIN_CTRL_REG], out);
	EXPECT_EQ(cells[SCALER_SU_CTRL_REG], BOTH);
	EXPECT_EQ(cells[MEM_IN_TEST_REG], 0u);
	EXPECT_EQ(cells[MEM_MAIN_TEST_REG], 0u);
	EXPECT_EQ(cells[MEM_TURN_CTRL_REG], MEM_TURN_CTRL_CLK_ON);
	EXPECT((cells[MEM_IN_LINES_HI_REG] & MEM_IN_LINES_HI_FRAME_MODE_MASK) != 0u, "a frame");
	EXPECT(scaler_store_out() == 0u, "it is out");
	/* black: the block that turns the lines lets a shorter line of the next input pass */
	cells[MEM_TURN_CTRL_REG] = 0u;
	scaler_turn_stop();
	EXPECT_EQ(cells[MEM_TURN_CTRL_REG], 0u); /* not turned: nothing written */
	EXPECT(scaler_store_in(early) == 1u, "in again");
	scaler_turn_stop();
	EXPECT_EQ(cells[MEM_TURN_CTRL_REG], MEM_TURN_CTRL_CLK_ON);
	EXPECT(scaler_store_out() == SCALER_STORE_TURN, "it was still in the memory");
}

static void test_turned(void)
{
	unsigned int i;

	for (i = 0u; i < ARRAY_SIZE(turned); i++) {
		turn_mode(&turned[i], 0u);
		turn_mode(&turned[i], 1u);
	}
	/* an interlaced input: each field alone, whatever is planned for two of them */
	scaler.field = SCALER_FIELD_MAC | SCALER_FIELD_FLIP;
	for (i = 0u; i < ARRAY_SIZE(turned_fields); i++) {
		turn_mode(&turned_fields[i], 0u);
		turn_mode(&turned_fields[i], 1u);
	}
	scaler.field = SCALER_FIELD_OFF;
	/* the native picture: 24 pitches of 256 bytes x 1536 lines are more than the memory has */
	store_pic.w = 2048u;
	store_pic.h = 1536u;
	EXPECT(scaler_store_in(0u) == 0u && scaler_store_lead == 0u, "too large");
	scaler_store = 0u;
}

/*
 * a trip of the display watchdog that no fault flag tells: the chip took the
 * frame sync off and put the background on. A free run the firmware asked for is none
 */
static void test_tripped(void)
{
	scaler_watchdog_arm();
	memset(cells, 0, sizeof(cells)); /* the ones it wrote cleared the flags */
	scaler_frame_sync(true);
	EXPECT_EQ(cells[DTG_CTRL_REG], 0x0Bu); /* as the board reads with a picture shown */
	EXPECT(!scaler_watchdog_tripped(), "armed, a picture that follows");
	scaler_background(true);
	EXPECT(!scaler_watchdog_tripped(), "black by the firmware (AV mute)");
	cells[DTG_CTRL_REG] = 0x23u; /* as the board read after the trip */
	EXPECT(scaler_faults() == SCALER_FAULT_NONE, "no fault flag tells it");
	EXPECT(scaler_watchdog_tripped(), "the chip took the frame sync off");
	scaler_frame_sync(false);
	EXPECT(!scaler_watchdog_tripped(), "a free run of our own");
	cells[DTG_CTRL_REG] = 0x23u;
	scaler_watchdog_disarm();
	EXPECT(!scaler_watchdog_tripped(), "disarmed");
}

/* a source whose frames lose their first line: the watchdog stays off, the flags are cleared */
static void test_loose(void)
{
	scaler_watchdog_arm();
	EXPECT_EQ(cells[DTG_WDOG_CTRL_REG], 0xAEu);
	EXPECT(cells[MEAS_ONLINE_WDOG_RANGE_REG] != 0u, "the range watch on");
	scaler_loose = 1u;
	scaler_watchdog_arm();
	EXPECT_EQ(cells[DTG_WDOG_CTRL_REG], 0x01u);
	EXPECT_EQ(cells[MEAS_ONLINE_WDOG_RANGE_REG], 0u);
	EXPECT_EQ(cells[MEAS_VS_TIMEOUT_CTRL_REG], 0u);
	cells[DTG_CTRL_REG] = 0x0Bu;
	cells[SCALER_FAULT_STATUS_REG] = 0x20u;
	EXPECT(!scaler_watchdog_tripped(), "a fault flag takes nothing away");
	cells[SCALER_FAULT_STATUS_REG] = 0u;
	scaler_loose = 0u;
	scaler_watchdog_arm();
	EXPECT_EQ(cells[DTG_WDOG_CTRL_REG], 0xAEu);

	/* the first lost line under a shown picture: off at once, but a trip of before is told */
	scaler_watchdog_loosen();
	EXPECT(scaler_loose == 1u && cells[DTG_WDOG_CTRL_REG] == 0x01u, "off at once");
	EXPECT(!scaler_watchdog_tripped(), "the picture stands");
	cells[DTG_CTRL_REG] = 0x23u;
	EXPECT(scaler_watchdog_tripped(), "the chip was faster");
	scaler_watchdog_disarm();
	cells[DTG_WDOG_CTRL_REG] = 0x55u;
	scaler_watchdog_loosen();
	EXPECT(cells[DTG_WDOG_CTRL_REG] == 0x55u, "not armed: nothing written");
	EXPECT(!scaler_watchdog_tripped(), "not armed, nothing trips");
	scaler_loose = 0u;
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
	test_turned();
	test_tripped();
	test_loose();
	return expect_summary("test_fields_sense");
}
