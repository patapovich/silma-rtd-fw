/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * EDID generator: builds a 256-byte EDID (base block, EDID 1.3, + one CTA-861 extension) from a
 * description. Pure C, no library calls; host-testable (tests/host/test_edid_gen.c checks the
 * PCB800869 description against spec/edid_m0.hex). Layout facts,
 * (spec/edid_m0.md).
 */
#ifndef SILMA_LIB_EDID_GEN_H
#define SILMA_LIB_EDID_GEN_H

#include <stdbool.h>
#include "port/compiler.h"
#include "lib/policy_limits.h" /* POLICY_BOB */

/* two blocks; detailed timings, name and the formulas' rounding */
#define EDID_SIZE        256u /* read by tools/gen_edid.py */
#define EDID_BLOCK_SIZE  (EDID_SIZE >> 1)
#define EDID_MAX_CTA_DTD 4u
#define EDID_MAX_VICS    24u /* must stay below 32 (5-bit block length) */
#define EDID_NAME_LEN    13u
/* the interlaced VICs are listed only in an image that shows them by bob (design:edid-caps) */
#define EDID_ILACE_ON POLICY_BOB
#ifndef SILMA_FRAMEMEM
#define SILMA_FRAMEMEM 0
#endif
/* the timings of 70 to 75 Hz, which only an image that uses a frame memory shows, are listed */
#define EDID_FAST_ON SILMA_FRAMEMEM

/*
 * Chromaticity code: a 10-bit binary fraction, x times EDID_CHROMA_ONE, rounded.
 * The description gives x in units of 1 / EDID_CHROMA_X_UNIT (four decimals, enough for
 * the D65 white point 0.3127; tools/gen_edid.py checks the same unit).
 */
#define EDID_CHROMA_ONE    1024u
#define EDID_CHROMA_X_UNIT 10000u
#define EDID_CHROMA_CODE(x_units)                                                       \
	((uint16_t)(((uint32_t)(x_units) * EDID_CHROMA_ONE + EDID_CHROMA_X_UNIT / 2u) / \
		    EDID_CHROMA_X_UNIT))
/* Screen size bytes in whole cm from a size in mm, rounded. */
#define EDID_MM_PER_CM    10u
#define EDID_MM_TO_CM(mm) ((uint8_t)(((mm) + EDID_MM_PER_CM / 2u) / EDID_MM_PER_CM))
/*
 * Height in mm of a picture of @ha x @va square pixels over the panel's whole width, rounded: the
 * size bytes of a detailed timing give the aspect of its picture, not of the panel
 */
#define EDID_LETTER_MM(w_mm, ha, va) ((uint16_t)(((uint32_t)(w_mm) * (va) + ((ha) >> 1)) / (ha)))
/*
 * The formulas of the board description's expr: rows (design:edid-caps); the same formulas are in
 * tools/edid_values.py (FUNCS), tests/host/test_edid_gen.c compares the bytes of the two.
 */
#define EDID_PICK(on, a, b) ((uint8_t)((on) ? (a) : (b)))
#define EDID_UM_PER_MM      1000UL /* (unit conversion) */
#define EDID_UM_TO_MM(um)   ((uint16_t)(((um) + (EDID_UM_PER_MM >> 1)) / EDID_UM_PER_MM))
/* DTD pixel clock in units of 10 kHz of a timing at @hz, rounded */
#define EDID_PCLK_UNIT_HZ 10000UL
#define EDID_PCLK_10KHZ(h_total, v_total, hz)                                           \
	((uint16_t)(((uint32_t)(h_total) * (v_total) * (hz) + EDID_PCLK_UNIT_HZ / 2u) / \
		    EDID_PCLK_UNIT_HZ))
/*
 * the other way round (design:edid-clocks): the even H total nearest to what gives @hz with a clock
 * (even, as every listed format has it)
 */
#define EDID_H_TOTAL(pclk_10khz, v_total, hz)                                                    \
	((uint16_t)((((uint32_t)(pclk_10khz) * EDID_PCLK_UNIT_HZ + (uint32_t)(v_total) * (hz)) / \
			     ((uint32_t)(v_total) * (hz)) >>                                     \
		     1)                                                                          \
		    << 1))
/*
 * Range limits (whole Hz, whole kHz, 10 MHz steps). V: the lowest frame rate and
 * the highest one the display clock and the panel line rate allow at the display totals @dh x
 * @dv, both rounded down. H: a line rate rounded up, so the range holds it. Pixel clock: the
 * TMDS limit (5 MHz steps) rounded up.
 */
#define EDID_MHZ_PER_HZ      1000UL /* milli-hertz */
#define EDID_HZ_PER_KHZ      1000UL
#define EDID_RANGE_V_LO(mhz) ((uint8_t)((mhz) / EDID_MHZ_PER_HZ))
#define EDID_RANGE_V_CLK(disp_khz, dh, dv) \
	((uint32_t)(disp_khz) * EDID_HZ_PER_KHZ / ((uint32_t)(dh) * (dv)))
#define EDID_RANGE_V_HI(disp_khz, line_hz, dh, dv)                         \
	((uint8_t)(EDID_RANGE_V_CLK(disp_khz, dh, dv) < (line_hz) / (dv) ? \
			   EDID_RANGE_V_CLK(disp_khz, dh, dv) :            \
			   (line_hz) / (dv)))
#define EDID_RANGE_H_HI(line_hz) ((uint8_t)(((line_hz) + EDID_HZ_PER_KHZ - 1u) / EDID_HZ_PER_KHZ))
#define EDID_TMDS_STEPS          2u /* 5 MHz steps of the HDMI block in a 10 MHz range step */
#define EDID_RANGE_PCLK(tmds_5mhz) \
	((uint8_t)(((tmds_5mhz) + EDID_TMDS_STEPS - 1u) / EDID_TMDS_STEPS))

/* Detailed timing descriptor fields (EDID byte 17 flags passed as they are). */
struct edid_dtd {
	uint16_t pclk_10khz;
	uint16_t h_active;
	uint16_t h_blank;
	uint16_t h_front;
	uint16_t h_sync;
	uint16_t v_active;
	uint16_t v_blank;
	uint8_t v_front;
	uint8_t v_sync;
	uint16_t h_mm;
	uint16_t v_mm;
	uint8_t flags;
};

/*
 * Standard timing: horizontal pixels, aspect code (EDID 1.3: 0 16:10, 1 4:3, 2 5:4, 3 16:9),
 * refresh in Hz. h_active = 0 marks an unused slot (bytes 01 01).
 */
struct edid_std {
	uint16_t h_active;
	uint8_t aspect;
	uint8_t refresh;
};

/* what the HDMI Forum block can say of a variable refresh, Hz */
#define EDID_HF_VRR_MIN_TOP 48u
#define EDID_HF_VRR_MAX_LOW 100u

struct edid_cfg {
	char mfg[3]; /* three letters 'A'..'Z' */
	uint16_t product;
	uint8_t week;
	uint8_t year_since_1990;
	uint8_t version;
	uint8_t revision;
	uint8_t input; /* byte 0x14 */
	uint8_t h_cm;
	uint8_t v_cm;
	uint8_t gamma_code; /* gamma x 100 - 100 */
	uint8_t features;   /* byte 0x18 */
	uint16_t chroma[8]; /* 10-bit codes: Rx Ry Gx Gy Bx By Wx Wy (value x 1024, rounded) */
	uint8_t established[3];
	struct edid_std std[8];
	struct edid_dtd dtd[2]; /* base block descriptors 1 and 2 (detailed timings) */
	uint8_t range_v_min;    /* Hz */
	uint8_t range_v_max;
	uint8_t range_h_min; /* kHz */
	uint8_t range_h_max;
	uint8_t range_pclk_10mhz;
	uint8_t range_timing;     /* byte 10 of the range descriptor */
	char name[EDID_NAME_LEN]; /* monitor name, already padded (0x0A then spaces) */
	/* CTA-861 extension */
	uint8_t cta_revision;
	uint8_t cta_flags;       /* byte 3 bits 7:4 (underscan, audio, YCbCr 4:4:4, 4:2:2) */
	uint8_t cta_native_dtds; /* byte 3 bits 3:0 */
	uint8_t n_vics;
	uint8_t vics[EDID_MAX_VICS];
	uint8_t hdmi_phys_a; /* physical address A.B.C.D as two bytes */
	uint8_t hdmi_phys_b;
	uint8_t hdmi_options;       /* byte 6 of the block, 0x10 = 30 bits a pixel */
	uint8_t hdmi_max_tmds_5mhz; /* 0 = field omitted, the options too */
	/* AMD VRR data block (design:vrr): refresh range in Hz; max 0 = block omitted */
	uint8_t amd_vrr_min_hz;
	uint8_t amd_vrr_max_hz;
	/*
	 * HDMI Forum block with a VRR range in Hz (design:vrr): lowest rate, 0 = block omitted, at
	 * most EDID_HF_VRR_MIN_TOP; highest rate, 0 = the rate of each timing, else from
	 * EDID_HF_VRR_MAX_LOW
	 */
	uint8_t hf_vrr_min_hz;
	uint8_t hf_vrr_max_hz;
	uint8_t video_caps; /* byte of the video capability data block, 0 = block omitted */
	uint8_t n_cta_dtd;
	struct edid_dtd cta_dtd[EDID_MAX_CTA_DTD];
};

/**
 * edid_gen() - build the 256 EDID bytes from a description
 * @cfg: the EDID description
 * @out: 256 bytes for the result
 *
 * Context: any (pure).
 * Return: true on success, false if the description does not fit the CTA block.
 */
bool edid_gen(const struct edid_cfg CODE *cfg, uint8_t XDATA *out);

/**
 * edid_block_sum() - sum of @n bytes, modulo 256
 * @blk: the bytes
 * @n: number of bytes
 *
 * Context: any (pure).
 * Return: the sum; 0 for a block with a valid checksum.
 */
uint8_t edid_block_sum(const uint8_t XDATA *blk, uint8_t n);

#endif /* SILMA_LIB_EDID_GEN_H */
