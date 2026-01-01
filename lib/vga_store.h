/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * What an analog input keeps (spec/vga/README.md "What is kept"): clock, phase and place of the
 * last modes, and the levels of the converter. The bytes are the ones the settings log saves
 * (spec/settings/README.md "Analog input slots"). The key of a mode is what is measured of it, line
 * rate, lines and polarity, not a row of a table: two cards never share a value by mistake, and a
 * new table changes nothing. Pure; host test tests/host/test_vga_store.c.
 */
#ifndef SILMA_LIB_VGA_STORE_H
#define SILMA_LIB_VGA_STORE_H

#include "port/compiler.h"
#include "lib/vga_mode.h"

#define VGA_STORE_MODES  8u /* the oldest one gives way */
#define VGA_STORE_ENTRY  8u /* bytes of a mode */
#define VGA_STORE_LEVELS 6u /* gain of red, green, blue, offset of red, green, blue */
/* the levels byte: they are measured ones */
#define VGA_STORE_LEVELS_OK 1u

/**
 * struct vga_tune - how a mode is sampled
 * @h_total: clocks of a line
 * @h_start: first clock of the picture behind H sync
 * @v_start: first line behind V sync
 * @phase: sampling phase, 0 ... 63
 */
struct vga_tune {
	uint16_t h_total;
	uint16_t h_start;
	uint8_t v_start;
	uint8_t phase;
};

/**
 * struct vga_store - the bytes that are kept
 * @mode: the modes, the last used one first; all bits set: none
 * @level: the converter's levels
 * @level_ok: VGA_STORE_LEVELS_OK
 * @spare: all bits set
 */
struct vga_store {
	uint8_t mode[VGA_STORE_MODES][VGA_STORE_ENTRY];
	uint8_t level[VGA_STORE_LEVELS];
	uint8_t level_ok;
	uint8_t spare;
};

extern struct vga_store XDATA vga_store;
extern uint8_t XDATA vga_store_gen; /* moves with every change of a byte of it */

uint8_t vga_store_clear(void) BANKED;
uint8_t vga_store_find(const struct vga_meas XDATA *m, struct vga_tune XDATA *t) BANKED;
void vga_store_put(const struct vga_meas XDATA *m, const struct vga_tune XDATA *t) BANKED;

#endif /* SILMA_LIB_VGA_STORE_H */
