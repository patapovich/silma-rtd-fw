// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Capture stage of the analog input (seq/vga_cap.tsv): it makes both syncs positive, cuts the
 * picture out of the lines and hands a clean frame to the scaler's input. The picture stands at a
 * fixed place behind H (VGA_CAP_H_START); a delay of H covers the rest of the source's blank.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/vga/vga.h"

#define BIT_ON  1u
#define BIT_OFF 0u

/* belief: a delay of 1 clock is the least */
#define H_DELAY_MIN 1u
/* the three parts of the 10-bit H delay */
#define H_DELAY_BIT9 (VGA_CAP_H_DELAY_L_DELAY_WIDTH + VGA_CAP_DELAY_H_H8_WIDTH)
/*
 * belief: the level of H around V sync that asks for the other edge: 4, 6 or
 * 7, or no answer
 */
#define LOOK_TURN 4u
#define LOOK_NOT  5u

/**
 * vga_cap_on() - the capture stage on for the first measure
 *
 * Nothing inverted, V sync past the H timing.
 * Context: main.
 */
void vga_cap_on(void)
{
	vga_seq(VGA_SEQ_CAP_ON);
}

/**
 * vga_cap_signs() - both syncs positive inside the stage
 * @v_positive: 1: the V sync of the pin is positive
 *
 * H is taken as the sync processor hands it on (vga_sync_level()), not as the pin has it: its type
 * detection turns a negative H by itself (the factory files write the
 * same here for either sign of H).
 * Context: main.
 */
void vga_cap_signs(uint8_t v_positive)
{
	uint8_t v = 0u;

	if (v_positive == 0u)
		v = VGA_CAP_SYNC_VS_INV_MASK;
	if (vga_sync_level() == 0u)
		v |= VGA_CAP_SYNC_HS_INV_MASK;
	reg_upd(VGA_CAP_SYNC_REG,
		VGA_CAP_SYNC_VS_RAW_MASK | VGA_CAP_SYNC_VS_INV_MASK | VGA_CAP_SYNC_HS_INV_MASK, v);
}

/**
 * vga_cap_window() - the window of the mode
 * @m: the mode
 * @v_late: lines of its V start that V sync comes later, the rest is the window's start
 *
 * The values act at once.
 * Context: main.
 */
void vga_cap_window(const struct vga_mode XDATA *m, uint8_t v_late)
{
	uint16_t n;
	uint8_t v;

	n = m->width;
	reg_wr(VGA_CAP_WIDTH_L_REG, (uint8_t)n);
	/* the start is below 256: its high bits are 0 */
	reg_wr(VGA_CAP_H_HIGH_REG,
	       reg_fval_rt(VGA_CAP_H_HIGH_WIDTH, REG_VFROM(n, VGA_CAP_WIDTH_L_WIDTH_WIDTH)));
	reg_wr(VGA_CAP_H_START_L_REG, VGA_CAP_H_START - VGA_CAP_H_REG);
	n = m->height;
	reg_wr(VGA_CAP_HEIGHT_L_REG, (uint8_t)n);
	v = reg_fval_rt(VGA_CAP_V_HIGH_HEIGHT, REG_VFROM(n, VGA_CAP_HEIGHT_L_HEIGHT_WIDTH));
	n = m->v_start - v_late;
	v |= reg_fval_rt(VGA_CAP_V_HIGH_START, REG_VFROM(n, VGA_CAP_V_START_L_START_WIDTH));
	reg_wr(VGA_CAP_V_HIGH_REG, v);
	reg_wr(VGA_CAP_V_START_L_REG, (uint8_t)n);
	vga_cap_h_place(m->h_start);
	reg_fwr(VGA_CAP_DELAY_H_V8, BIT_OFF);
	vga_cap_v_place(v_late);
}

/**
 * vga_cap_h_place() - the picture's first clock
 * @h_start: clocks behind the leading edge of H sync, above VGA_CAP_H_START
 *
 * The window stays where the scaler's input expects it, H sync comes later.
 * Context: main.
 */
void vga_cap_h_place(uint16_t h_start)
{
	uint16_t n = H_DELAY_MIN;
	uint8_t v;

	if (h_start > VGA_CAP_H_START)
		n = h_start - VGA_CAP_H_START;
	reg_wr(VGA_CAP_H_DELAY_L_REG, (uint8_t)n);
	v = reg_fval_rt(VGA_CAP_DELAY_H_H8, REG_VFROM(n, VGA_CAP_H_DELAY_L_DELAY_WIDTH));
	v |= reg_fval_rt(VGA_CAP_DELAY_H_H9, REG_VFROM(n, H_DELAY_BIT9));
	reg_upd(VGA_CAP_DELAY_H_REG, VGA_CAP_DELAY_H_H8_MASK | VGA_CAP_DELAY_H_H9_MASK, v);
}

/**
 * vga_cap_v_place() - V sync comes this many lines later
 * @lines: of a shown picture one more or one less than before: a jump would take the display's
 * frame with it
 *
 * Context: main.
 */
void vga_cap_v_place(uint8_t lines)
{
	reg_wr(VGA_CAP_V_DELAY_L_REG, lines);
}

/**
 * vga_cap_h_edge() - the clock edge that takes H at the sampling phase
 * @code: code of vga_pll_phase()
 *
 * Context: main.
 */
void vga_cap_h_edge(uint8_t code)
{
	reg_upd(VGA_CAP_EDGE_REG, VGA_CAP_EDGE_H_LATE_MASK | VGA_CAP_EDGE_H_EDGE_MASK,
		REG_VPLACE(VGA_CAP_EDGE_H_EDGE, code));
}

/**
 * vga_cap_v_clear() - the flags of a frame start anew
 *
 * Context: main.
 */
void vga_cap_v_clear(void)
{
	reg_upd(VGA_CAP_FLAGS_REG, VGA_CAP_FLAGS_NOKEEP_MASK,
		VGA_CAP_FLAGS_VS_MASK | VGA_CAP_FLAGS_DE_START_MASK | VGA_CAP_FLAGS_DE_END_MASK);
}

/**
 * vga_cap_v_seen() - V sync started
 *
 * Context: main.
 * Return: not 0: since vga_cap_v_clear().
 */
uint8_t vga_cap_v_seen(void)
{
	return reg_ftest(VGA_CAP_FLAGS_VS);
}

/**
 * vga_cap_v_edge() - the H edge that takes V sync, by the level of H around V
 * @last: 1: the second frame, no answer counts as one
 *
 * Context: main.
 * Return: 1: set, 0: no answer after this frame, look at a second one.
 */
uint8_t vga_cap_v_edge(uint8_t last)
{
	uint8_t look = reg_frd(VGA_CAP_EDGE_VS_LOOK);
	uint8_t turn = BIT_OFF;

	if (look == 0u && last == 0u)
		return 0u;
	if (look == 0u || (look >= LOOK_TURN && look != LOOK_NOT))
		turn = BIT_ON;
	reg_fwr_rt(VGA_CAP_SYNC_FIELD_EDGE, turn);
	reg_fwr_rt(VGA_CAP_EDGE_V_EDGE, turn);
	return 1u;
}

/**
 * vga_cap_frame_clear() - the flag of the picture's begin starts anew
 *
 * Context: main.
 */
void vga_cap_frame_clear(void)
{
	reg_clear(VGA_CAP_FLAGS_DE_START);
}

/**
 * vga_cap_frame_seen() - a picture began: V sync is behind it
 *
 * The frame measure has the flag of V sync, this one is of the automatic adjustment.
 * Context: main.
 * Return: not 0: since vga_cap_frame_clear().
 */
uint8_t vga_cap_frame_seen(void)
{
	return reg_ftest(VGA_CAP_FLAGS_DE_START);
}
