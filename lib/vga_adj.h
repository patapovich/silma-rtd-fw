/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * What the automatic adjustment of an analog input makes of its measures (spec/vga/README.md
 * "Automatic adjustment"): clocks of a line from the width seen, the place of the picture, the
 * sampling phase from the sharpness at each phase, the gain from the brightest value. Pure; host
 * test tests/host/test_vga_adj.c. Called by ip/vga/vga_auto.c.
 */
#ifndef SILMA_LIB_VGA_ADJ_H
#define SILMA_LIB_VGA_ADJ_H

#include "port/compiler.h"

/* phases of the search, every second of the 64 */
#define VGA_ADJ_PHASES 32u
#define VGA_ADJ_STEP   2u

/* the code a white of the source shall have: the brightest one that is not cut off */
#define VGA_ADJ_WHITE 254u

/**
 * struct vga_box - the edges of what is lit, counted from the leading edges of the syncs
 * @left: first clock
 * @right: last clock
 * @top: first line
 * @bottom: last line
 */
struct vga_box {
	uint16_t left;
	uint16_t right;
	uint16_t top;
	uint16_t bottom;
};

uint16_t vga_adj_total(uint16_t h_total, uint16_t width, uint16_t seen) BANKED;
uint16_t vga_adj_place(uint16_t start, uint16_t size, uint16_t first, uint16_t last) BANKED;
uint8_t vga_adj_phase(const uint8_t XDATA *sums) BANKED;
uint8_t vga_adj_gain(uint8_t code, uint8_t white) BANKED;

#endif /* SILMA_LIB_VGA_ADJ_H */
