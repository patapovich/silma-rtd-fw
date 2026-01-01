/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The register blocks of the analog input behind the input verbs (ip/in/in.h in_vga_*,
 * spec/vga/README.md): sync processor, sampling PLL, converter and capture stage. Only
 * ip/vga/in_vga.c includes this; the blocks share its code bank, so the calls are plain (but for
 * vga_seq()). Nothing
 * here waits for the source: each block has a look that answers at once, in_vga.c keeps the time.
 * Yes and no are bytes, 0 = no: the images have no bit of internal RAM left for a bool. Main
 * context only. No board has the input yet: it passes in the emulator, no more.
 */
#ifndef SILMA_IP_VGA_VGA_H
#define SILMA_IP_VGA_VGA_H

#include "port/compiler.h"
#include "lib/vga_adj.h"
#include "lib/vga_mode.h"

/**
 * struct vga_sync - what the sync processor says about H sync
 * @period: clocks of a line, in clocks of CHIP_SYNCP_KHZ
 * @pulse: H sync width, the same clocks
 * @positive: 1: high-going at the pin
 * @inv: 1: the pin's signal is inverted before the processor (the second try)
 */
struct vga_sync {
	uint16_t period;
	uint16_t pulse;
	uint8_t positive;
	uint8_t inv;
};

extern struct vga_sync XDATA vga_sync;

/* vga_sync_type, vga_pll_step results (software codes) */
#define VGA_STEP_BUSY 0u /* not ready, look again */
#define VGA_STEP_OK   1u /* ready: syncs on two pins; the PLL is locked */
#define VGA_STEP_BAD  2u /* ready, but no such input; the PLL cannot make this clock */
#define VGA_STEP_NONE 3u /* the detection sees no complete signal */

/* the step tables of the blocks (software codes) */
#define VGA_SEQ_SYNC_ON   0u
#define VGA_SEQ_SYNC_OFF  1u
#define VGA_SEQ_ADC_CLOCK 2u
#define VGA_SEQ_ADC_SET   3u
#define VGA_SEQ_PLL_BASE  4u
#define VGA_SEQ_PLL_GO    5u
#define VGA_SEQ_PLL_OFF   6u
#define VGA_SEQ_CAP_ON    7u

/**
 * vga_seq() - play one of the step tables (ip/vga/vga_seq.c)
 * @n: VGA_SEQ_*
 *
 * Context: main.
 */
void vga_seq(uint8_t n) BANKED;

void vga_sync_on(void);
void vga_sync_off(void);
void vga_sync_look(void);
uint8_t vga_sync_seen(void);
void vga_sync_stable(uint8_t inv);
uint8_t vga_sync_is_stable(void);
uint8_t vga_sync_read(void);
void vga_sync_type_start(void);
uint8_t vga_sync_type(void);
uint8_t vga_sync_v(void);
void vga_sync_clear(void);
uint8_t vga_sync_changed(void);
uint8_t vga_sync_level(void);

void vga_adc_on(void);
void vga_adc_off(void);
void vga_adc_clamp(uint16_t porch);
void vga_adc_levels(const uint8_t XDATA *v);
uint8_t vga_adc_clamp_end(void);

void vga_pll_start(uint16_t hf, uint16_t h_total);
uint8_t vga_pll_step(void);
uint8_t vga_pll_phase(uint8_t phase);
void vga_pll_move(uint16_t h_total);
uint8_t vga_pll_moved(void);
uint8_t vga_pll_slow(void);
void vga_pll_off(void);

void vga_cap_on(void);
void vga_cap_signs(uint8_t v_positive);
void vga_cap_window(const struct vga_mode XDATA *m, uint8_t v_late);
void vga_cap_h_place(uint16_t h_start);
void vga_cap_v_place(uint8_t lines);
void vga_cap_h_edge(uint8_t code);
void vga_cap_v_clear(void);
uint8_t vga_cap_v_seen(void);
uint8_t vga_cap_v_edge(uint8_t last);
void vga_cap_frame_clear(void);
uint8_t vga_cap_frame_seen(void);

/* the area of the next measure, clocks and lines behind the leading edges of the syncs */
extern struct vga_box XDATA vga_meter_area;

void vga_meter_stop(void);
void vga_meter_edges(void);
uint8_t vga_meter_busy(void);
uint8_t vga_meter_box(struct vga_box XDATA *b);
void vga_meter_sweep(uint8_t phases, uint8_t step, uint8_t diff);
void vga_meter_sweep_go(void);
uint32_t vga_meter_sum(void);
void vga_meter_peak(uint8_t bright);
void vga_meter_colours(uint8_t XDATA *c);

/**
 * struct vga_now - the mode as it is sampled now (ip/vga/vga_auto.c, in_vga.c)
 * @m: what its syncs say
 * @mode: clocks of a line, place and size; @mode.from: where it was found
 * @base_total: clocks of a line that a hand's middle value stands for
 * @base_h: H start of the middle
 * @base_v: V start of the middle
 * @phase: sampling phase, 0 ... 63
 * @v_window: V start of the stage's window
 * @v_late: lines V sync comes later now; both together are the picture's V start
 * @known: 1: the values were kept
 * @kept: a counter that moves with every value that was kept
 */
struct vga_now {
	struct vga_meas m;
	struct vga_mode mode;
	uint16_t base_total;
	uint16_t base_h;
	uint16_t base_v;
	uint8_t phase;
	uint8_t v_window;
	uint8_t v_late;
	uint8_t known;
	uint8_t kept;
};

extern struct vga_now XDATA vga_now;

/* belief: the phase before the search of the best one (spec/vga/README.md) */
#define VGA_PHASE_START 31u

void vga_auto_mode(void);
void vga_auto_new(void);
void vga_auto_stop(void);
uint8_t vga_auto_step(void);
void vga_auto_ask(uint8_t what);
uint8_t vga_auto_result(void);
uint8_t vga_auto_get(uint8_t what);
uint8_t vga_auto_put(uint8_t what, uint8_t v);

/*
 * belief: the stage hands the picture on with its first pixel this many clocks behind H;
 * the rest of the way is a delay. As the capture's H start that is 2 less
 */
#define VGA_CAP_H_START 12u
#define VGA_CAP_H_REG   2u /* belief: the register is that much smaller */

#endif /* SILMA_IP_VGA_VGA_H */
