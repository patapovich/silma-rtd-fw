// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Sync processor of the analog input (seq/vga_sync.tsv, spec/vga/README.md "From nothing to a
 * picture": the search for syncs): edges on the H pin, period and width of H sync, the kind of
 * syncs, and the flags of a signal that changed or went. It runs from a clock of its own
 * (CHIP_SYNCP_KHZ), so it works without the converter and the sampling PLL.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/vga/vga.h"

/*
 * belief: an H sync is shorter than a seventh of the line and 4
 * clocks or longer; else the other sign is tried
 */
#define PULSE_PART 7u
#define PULSE_MIN  4u
/* belief: a level longer than a third of the line is of V sync (composite) */
#define LEVEL_PART 3u
/* belief: 2 clocks of debounce in both places */
#define DEBOUNCE 2u
/*
 * belief: the clamp is counted from the trailing edge of H; lines around V
 * without one
 */
#define MASK_FRONT  2u
#define MASK_BACK   1u
#define COAST_FRONT 2u
#define COAST_BACK  1u

#define BIT_ON  1u
#define BIT_OFF 0u

/* a register of the block's port by its name: the index, then the data byte */
#define SYNC_PORT_WR(R, v)                                                    \
	((void)REG_CONST_CHECK(R##_PORT_ADDR != VGA_CLAMP_G_START_PORT_ADDR), \
	 reg_fwr(VGA_SYNC_PORT_ADDR_ADDR, R##_INDEX),                         \
	 reg_wr(R##_PORT_ADDR, (uint8_t)((v) | R##_FIXED)))

struct vga_sync XDATA vga_sync;

/* the flags of 0x4E that say the signal is another one or gone */
#define CHANGED                                                          \
	(VGA_SYNC_FLAGS_OVERFLOW_MASK | VGA_SYNC_FLAGS_PERIOD_CHG_MASK | \
	 VGA_SYNC_FLAGS_POL_CHG_MASK | VGA_SYNC_FLAGS_MISS32_MASK)

/**
 * vga_sync_on() - the sync processor and the H trigger on, edge detectors on
 *
 * Syncs come from the pins.
 * Context: main.
 */
void vga_sync_on(void)
{
	vga_seq(VGA_SEQ_SYNC_ON);
	SYNC_PORT_WR(VGA_SYNC_DEBOUNCE, reg_fval(VGA_SYNC_DEBOUNCE_LEN, DEBOUNCE));
	SYNC_PORT_WR(VGA_SYNC_DETECT, reg_fval(VGA_SYNC_DETECT_HS, BIT_ON) |
					      reg_fval(VGA_SYNC_DETECT_GREEN, BIT_ON) |
					      reg_fval(VGA_SYNC_DETECT_DEBOUNCE, DEBOUNCE));
	SYNC_PORT_WR(VGA_CLAMP_EDGE, reg_fval(VGA_CLAMP_EDGE_MASK_FRONT, MASK_FRONT));
	SYNC_PORT_WR(VGA_CLAMP_MASK, reg_fval(VGA_CLAMP_MASK_MASK_BACK, MASK_BACK));
	SYNC_PORT_WR(VGA_COAST_LINES, reg_fval(VGA_COAST_LINES_FRONT, COAST_FRONT) |
					      reg_fval(VGA_COAST_LINES_BACK, COAST_BACK));
	SYNC_PORT_WR(VGA_SYNC_WINDOW, REG_FIELDS_OFF);
	SYNC_PORT_WR(VGA_SYNC_MEAS_SEL, reg_fval(VGA_SYNC_MEAS_SEL_WINDOW_HS, BIT_ON));
	SYNC_PORT_WR(VGA_CLAMP_CTRL,
		     reg_fval(VGA_CLAMP_CTRL_ON2, BIT_ON) | reg_fval(VGA_CLAMP_CTRL_ON, BIT_ON));
}

/**
 * vga_sync_off() - the sync processor off
 *
 * Context: main.
 */
void vga_sync_off(void)
{
	vga_seq(VGA_SEQ_SYNC_OFF);
}

/**
 * vga_sync_look() - one look for edges on the H pin begins
 *
 * vga_sync_seen() ends it 300 us later or more.
 * Context: main.
 */
void vga_sync_look(void)
{
	reg_clear(VGA_SYNC_SEEN_HS);
}

/**
 * vga_sync_seen() - edges came on the H pin
 *
 * Context: main.
 * Return: 1: since vga_sync_look(), 0: none.
 */
uint8_t vga_sync_seen(void)
{
	return reg_ftest(VGA_SYNC_SEEN_HS);
}

/**
 * vga_sync_stable() - the stable measure of H starts
 * @inv: 1: with the pin's signal inverted
 *
 * A type detection of the last try ends first: it turns the signal by itself.
 * Context: main.
 */
void vga_sync_stable(uint8_t inv)
{
	vga_sync.inv = inv;
	/* no type detection from the last try: it turns the signal by itself */
	reg_fwr(VGA_SYNC_SEL_TYPE_RUN, BIT_OFF);
	reg_fwr_rt(VGA_SYNC_OUT_RAW_INV, inv);
	reg_fwr(VGA_SYNC_STABLE_RUN, BIT_OFF);
	reg_fwr(VGA_SYNC_STABLE_RUN, BIT_ON);
}

/**
 * vga_sync_is_stable() - the stable measure has a result
 *
 * Context: main.
 * Return: 1: vga_sync_read() may take it, 0: not yet.
 */
uint8_t vga_sync_is_stable(void)
{
	return reg_ftest(VGA_SYNC_STABLE_STABLE);
}

/**
 * vga_sync_read() - the stable period and pulse into vga_sync
 *
 * Context: main.
 * Return: 1, 0: they are no H sync (another sign may be right).
 */
uint8_t vga_sync_read(void)
{
	uint16_t n;
	uint8_t high;

	reg_fwr(VGA_SYNC_STABLE_POP, BIT_ON);
	/* both registers count from 0 */
	n = (uint16_t)reg_frd(VGA_SYNC_PERIOD_H_PERIOD) << VGA_SYNC_PERIOD_L_PERIOD_WIDTH;
	n |= reg_rd(VGA_SYNC_PERIOD_L_REG);
	vga_sync.period = n + 1u;
	n = (uint16_t)reg_frd(VGA_SYNC_HIGH_H_HIGH) << VGA_SYNC_HIGH_L_HIGH_WIDTH;
	n |= reg_rd(VGA_SYNC_HIGH_L_REG);
	n++;
	high = vga_sync_level();
	if (high == 0u)
		n = vga_sync.period - n;
	vga_sync.pulse = n;
	vga_sync.positive = high ^ vga_sync.inv;
	if (n < PULSE_MIN || n >= vga_sync.period / PULSE_PART)
		return 0u;
	return 1u;
}

/**
 * vga_sync_type_start() - the detection of the kind of syncs starts
 *
 * It needs two frames. The stable measure and its change flags run on with it.
 * Context: main.
 */
void vga_sync_type_start(void)
{
	uint16_t level = vga_sync.period / LEVEL_PART;

	reg_fwr_name(VGA_SYNC_SEEN_VS_LEVEL_SEL, VGA_SYNC_SEEN_VS_LEVEL_SEL_SET_LEVEL);
	reg_fwr_rt(VGA_SYNC_TYPE_VS_LEVEL, REG_VFROM(level, VGA_SYNC_VS_LEVEL_L_VS_LEVEL_WIDTH));
	reg_fwr_rt(VGA_SYNC_VS_LEVEL_L_VS_LEVEL, (uint8_t)level);
	reg_fwr(VGA_SYNC_STABLE_RUN, BIT_OFF);
	reg_upd(VGA_SYNC_SEL_REG, VGA_SYNC_SEL_TYPE_RUN_MASK | VGA_SYNC_SEL_SPLIT_MASK,
		REG_FIELDS_OFF);
	/* stays on: the stable measure and the change flags run on with it */
	reg_fwr(VGA_SYNC_SEL_TYPE_RUN, BIT_ON);
}

/**
 * vga_sync_type() - which kind of syncs is it
 *
 * Context: main.
 * Return: VGA_STEP_OK for H and V on two pins, VGA_STEP_BAD for every other kind (first scope of
 * the spec), VGA_STEP_NONE without a complete signal, VGA_STEP_BUSY: not ready.
 */
uint8_t vga_sync_type(void)
{
	uint8_t v = reg_rd(VGA_SYNC_TYPE_REG);

	if (REG_VTEST(VGA_SYNC_TYPE_READY, v) == 0u)
		return VGA_STEP_BUSY;
	v &= VGA_SYNC_TYPE_TYPE_MASK;
	if (v == VGA_SYNC_TYPE_TYPE_SEPARATE)
		return VGA_STEP_OK;
	if (v == VGA_SYNC_TYPE_TYPE_NONE || v == VGA_SYNC_TYPE_TYPE_H_ONLY)
		return VGA_STEP_NONE;
	return VGA_STEP_BAD;
}

/**
 * vga_sync_v() - a V sync edge came
 *
 * Context: main.
 * Return: 1: since the last time this answered 1, 0: none.
 */
uint8_t vga_sync_v(void)
{
	if (reg_ftest(VGA_SYNC_FLAGS_VS_EDGE) == 0u)
		return 0u;
	reg_clear(VGA_SYNC_FLAGS_VS_EDGE);
	return 1u;
}

/**
 * vga_sync_clear() - the flags of a change and of the V edge start anew
 *
 * Context: main.
 */
void vga_sync_clear(void)
{
	reg_wr_byte(VGA_SYNC_FLAGS, CHANGED | VGA_SYNC_FLAGS_VS_EDGE_MASK);
}

/**
 * vga_sync_changed() - H sync changed or went
 *
 * Context: main.
 * Return: not 0: since vga_sync_clear().
 */
uint8_t vga_sync_changed(void)
{
	return reg_rd(VGA_SYNC_FLAGS_REG) & CHANGED;
}

/**
 * vga_sync_level() - the sign of H behind the processor
 *
 * It may have turned the pin's signal by itself.
 * Context: main.
 * Return: 1: positive, 0: negative.
 */
uint8_t vga_sync_level(void)
{
	return reg_frd(VGA_SYNC_STABLE_HIGH);
}
