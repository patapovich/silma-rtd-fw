// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the panel profile (panel_profile.c): every derived register byte is computed again
 * from the profile's own numbers with the formulas of spec/edp (display_timing.md, edp_phy.md,
 * seq/display_freerun, dptx_cmu, video_on), and the numbers are checked against
 * spec/panel/lp097qx1.md. The profile is generated (tools/gen_panel.py from
 * hw/panels/lp097qx1.conf); this test does not use the generator, so a wrong formula row shows
 * here.
 */
#include <stdint.h>
#include <string.h>
#include "ip/scaler/dport_idx.h"
#include "lib/panel.h"
#include "tests/host/expect.h"

#define XTAL_KHZ 14318u /* board crystal (spec/board/pcb800869.md) */

static uint32_t dclk_khz(void)
{
	return ((uint32_t)panel.freerun_khz[0] << 16) | ((uint32_t)panel.freerun_khz[1] << 8) |
	       panel.freerun_khz[2];
}

static void pairs(uint8_t *out, const uint8_t *idx, const uint8_t *val, unsigned int n)
{
	unsigned int i;

	for (i = 0; i < n; i++) {
		out[2u * i] = idx[i];
		out[2u * i + 1u] = val[i];
	}
}

static void check_dport(void)
{
	uint8_t a[PANEL_DPORT_A_LEN * 2u];
	uint8_t b[PANEL_DPORT_B_LEN * 2u];
	uint8_t code[PANEL_DPORT_A_LEN * 2u]; /* the indexes of the code, the values of the block */
	uint16_t hbs = panel.h_start;
	uint16_t hbe = (uint16_t)(panel.h_start + panel.h_active);
	uint16_t vbs = panel.v_start;
	uint16_t vbe = (uint16_t)(panel.v_start + panel.v_active);
	uint16_t ht = (uint16_t)(panel.h_total - 4u);
	uint16_t wdv = (uint16_t)(panel.v_total + 64u);
	uint16_t frv = (uint16_t)(panel.v_total + 1u);
	unsigned int i = 0;

#define P(arr, idx, val)                   \
	do {                               \
		arr[i++] = (uint8_t)(idx); \
		arr[i++] = (uint8_t)(val); \
	} while (0)
	P(a, 0x02, panel.h_sync);
	P(a, 0x03, hbs >> 8);
	P(a, 0x04, hbs & 0xFF);
	P(a, 0x09, hbe >> 8);
	P(a, 0x0A, hbe & 0xFF);
	P(a, 0x05, hbs >> 8);
	P(a, 0x06, hbs & 0xFF);
	P(a, 0x07, hbe >> 8);
	P(a, 0x08, hbe & 0xFF);
	P(a, 0x0D, panel.v_sync);
	P(a, 0x0E, vbs >> 8);
	P(a, 0x0F, vbs & 0xFF);
	P(a, 0x14, vbe >> 8);
	P(a, 0x15, vbe & 0xFF);
	P(a, 0x10, vbs >> 8);
	P(a, 0x11, vbs & 0xFF);
	P(a, 0x12, vbe >> 8);
	P(a, 0x13, vbe & 0xFF);
	EXPECT(i == sizeof(a), "display port A length %u", i);
	pairs(code, dport_idx, panel.dport, PANEL_DPORT_A_LEN);
	EXPECT(memcmp(a, code, sizeof(a)) == 0,
	       "display format port writes before P0_28 (seq display_freerun 4-21)");
	i = 0;
	P(b, 0x25, 0x00);
	P(b, 0x00, ht >> 8);
	P(b, 0x01, ht & 0xFF);
	P(b, 0x32, ht >> 8);
	P(b, 0x33, ht & 0xFF);
	P(b, 0x0B, wdv >> 8);
	P(b, 0x0C, wdv & 0xFF);
	P(b, 0x30, frv >> 8);
	P(b, 0x31, frv & 0xFF);
#undef P
	EXPECT(i == sizeof(b), "display port B length %u", i);
	pairs(code, &dport_idx[PANEL_DPORT_A_LEN], &panel.dport[PANEL_DPORT_A_LEN],
	      PANEL_DPORT_B_LEN);
	EXPECT(memcmp(b, code, sizeof(b)) == 0,
	       "display format port writes after P0_28 (seq display_freerun 24-32)");
	EXPECT(panel.dport[20] == 0x9C && panel.dport[24] == 0x4E && panel.dport[26] == 0x0F,
	       "LP097QX1 bytes: H total 9C, watchdog V total 4E, free-run V total 0F");
}

static void check_cmu(void)
{
	uint32_t f = (uint32_t)panel.link_rate * 270000u; /* kHz: DPCD 0x100 code x 0.27 Gb/s */
	uint32_t two = 2u * XTAL_KHZ;
	uint32_t n = f / two - 4u;
	uint32_t fr = (f % two) * 4096u / two;

	EXPECT(n == 90u && fr == 1175u, "CMU N.F at 2.7 Gb/s: N %u F %u", (unsigned int)n,
	       (unsigned int)fr);
	EXPECT(panel.cmu[0] == (uint8_t)(fr & 0xFFu), "EDPTX_CMU_F = F[7:0]: %02X", panel.cmu[0]);
	EXPECT(panel.cmu[1] == (uint8_t)(((n & 0x0Fu) << 4) | (fr >> 8)), "EDPTX_CMU_NF: %02X",
	       panel.cmu[1]);
	EXPECT(panel.cmu[2] == (uint8_t)(0x80u | (n >> 4)), "EDPTX_CMU_N: %02X", panel.cmu[2]);
	EXPECT(panel.cmu[0] == 0x97 && panel.cmu[1] == 0xA4 && panel.cmu[2] == 0x85,
	       "spec bytes 85 A4 97 (DD DE DF)");
}

/*
 * transmitter SSC (spec/edp/edp_phy.md "Spread spectrum"): tbase = crystal / 32 kHz rounded to a
 * multiple of 4; measured unit: peak-to-peak spread = step x tbase / 16 F
 * codes, so 0.5 % of the link clock N.F gives the step.
 */
static void check_ssc(void)
{
	uint32_t f = (uint32_t)panel.link_rate * 270000u;
	uint32_t two = 2u * XTAL_KHZ;
	uint32_t nf = (f / two) * 4096u + (f % two) * 4096u / two; /* N.F in F codes */
	uint32_t tbase = (XTAL_KHZ + 64u) / 128u * 4u;
	uint32_t step = (nf * 16u * 5u + 500u * tbase) / (1000u * tbase);
	uint32_t span = step * tbase / 16u;
	uint32_t want = nf * 5u / 1000u;

	EXPECT(nf == 386199u && tbase == 448u && step == 69u,
	       "SSC: N.F %u F codes, tbase %u, step %u at 2.7 Gb/s", (unsigned int)nf,
	       (unsigned int)tbase, (unsigned int)step);
	EXPECT(panel.ssc_set[0] == (uint8_t)(tbase >> 8) && panel.ssc_set[1] == (uint8_t)tbase &&
		       panel.ssc_set[2] == (uint8_t)(step >> 8) &&
		       panel.ssc_set[3] == (uint8_t)step,
	       "SSC bytes E1-E4: %02X %02X %02X %02X", panel.ssc_set[0], panel.ssc_set[1],
	       panel.ssc_set[2], panel.ssc_set[3]);
	EXPECT(panel.ssc_set[0] == 0x01 && panel.ssc_set[1] == 0xC0 && panel.ssc_set[2] == 0x00 &&
		       panel.ssc_set[3] == 0x45,
	       "spec bytes E1-E4 01 C0 00 45 (bench step 69)");
	EXPECT(span + 1u >= want && span <= want + want / 100u,
	       "SSC depth %u F codes = 0.5 %% of %u within one step, never above 0.5 %% + 1 %%",
	       (unsigned int)span, (unsigned int)nf);
	EXPECT((panel.ssc_set[0] & 0xF0u) == 0u && tbase % 4u == 0u,
	       "tbase: 12 bits, a multiple of 4");
}

static void check_dpll(void)
{
	uint32_t d = dclk_khz();
	uint32_t x16 = d * 16u;
	uint32_t p = (x16 <= 600000u) ? 3u : (x16 <= 1200000u) ? 2u : (x16 <= 2400000u) ? 1u : 0u;
	uint32_t vco = d * (1u << p) * 2u;              /* kHz */
	uint64_t nf = ((uint64_t)vco << 20) / XTAL_KHZ; /* N.F with a 20-bit fraction */
	uint32_t n = (uint32_t)(nf >> 20);
	uint32_t fr = (uint32_t)(nf & 0xFFFFFu);
	uint32_t icp = ((n * 1400u * 628u * 20u / 1804u / 1300u) + 25u) / 50u - 1u;
	uint32_t ipi = (vco < 320000u) ? 3u : (vco < 380000u) ? 2u : (vco < 525000u) ? 1u : 0u;

	EXPECT(d == (uint32_t)panel.h_total * panel.v_total * 60u / 1000u,
	       "DCLK = H total x V total x 60 Hz: %u kHz", (unsigned int)d);
	EXPECT(p == 0u && n == 28u && fr == 0xAEEF1u, "DPLL p %u N %u F %05X", (unsigned int)p,
	       (unsigned int)n, (unsigned int)fr);
	EXPECT(panel.dpll_div == (uint8_t)((p << 5) | 0x10u | 0x08u), "DPLL_DIV %02X",
	       panel.dpll_div);
	EXPECT(panel.dpll_cp == (uint8_t)((icp << 5) | 0x1Bu) && icp == 3u,
	       "DPLL_CP %02X (Icp code %u)", panel.dpll_cp, (unsigned int)icp);
	EXPECT(panel.dpll_bias == (uint8_t)((ipi << 5) | 0x02u),
	       "DPLL_BIAS %02X (PI current code %u)", panel.dpll_bias, (unsigned int)ipi);
	EXPECT(panel.dpll_nf[PANEL_DPLL_NF2_IDX] ==
		       (uint8_t)((((n - 2u) & 0x0Fu) << 4) | (fr >> 16)),
	       "DPLL_NF2 %02X", panel.dpll_nf[PANEL_DPLL_NF2_IDX]);
	EXPECT(panel.dpll_nf[PANEL_DPLL_NF3_IDX] == (uint8_t)((fr >> 8) & 0xFFu), "DPLL_NF3 %02X",
	       panel.dpll_nf[PANEL_DPLL_NF3_IDX]);
	EXPECT(panel.dpll_nf[PANEL_DPLL_NF4_IDX] == (uint8_t)(fr & 0xFFu), "DPLL_NF4 %02X",
	       panel.dpll_nf[PANEL_DPLL_NF4_IDX]);
	EXPECT(panel.dpll_nf[PANEL_DPLL_NF1_IDX] == (uint8_t)(0x80u | ((n - 2u) >> 4)),
	       "DPLL_NF1 %02X", panel.dpll_nf[PANEL_DPLL_NF1_IDX]);
}

static void check_stream(void)
{
	uint32_t d = dclk_khz();
	uint32_t ls = 27000u * panel.link_rate; /* link symbol clock, kHz */
	uint32_t mvid = (uint32_t)(((uint64_t)d * 32768u * 2u + ls) / (2u * ls)); /* rounded */
	uint32_t bits = (uint32_t)panel.bpc * 3u;
	uint32_t tu10 =
		(uint32_t)((uint64_t)8u * 32u * bits * d * 10u / ((uint64_t)panel.lanes * 8u * ls));
	uint32_t tu = (tu10 + 5u) / 10u; /* eighths, via a x10 rounding step */
	uint32_t vdata =
		((uint32_t)panel.h_active * bits + panel.lanes * 8u - 1u) / (panel.lanes * 8u);
	const uint16_t msa[8] = { panel.h_total, panel.h_start, panel.h_active, panel.h_sync,
				  panel.v_total, panel.v_start, panel.v_active, panel.v_sync };
	unsigned int k;

	EXPECT(mvid == 0x6159u, "Mvid %06X", (unsigned int)mvid);
	EXPECT(panel.mvid[0] == (uint8_t)(mvid >> 16) && panel.mvid[1] == (uint8_t)(mvid >> 8) &&
		       panel.mvid[2] == (uint8_t)mvid,
	       "Mvid bytes");
	EXPECT(panel.nvid[0] == 0x00 && panel.nvid[1] == 0x80 && panel.nvid[2] == 0x00,
	       "Nvid 008000");
	for (k = 0; k < 8u; k++) {
		EXPECT(panel.msa[2u * k] == (uint8_t)(msa[k] >> 8) &&
			       panel.msa[2u * k + 1u] == (uint8_t)(msa[k] & 0xFFu),
		       "MSA field %u", k);
	}
	EXPECT(panel.misc0 == (uint8_t)((panel.bpc == 8u ? 1u : 0u) << 5), "MSA MISC0 %02X",
	       panel.misc0);
	EXPECT(panel.tu_size_symbols == 0x20, "TU size 32");
	EXPECT(tu == 146u && panel.tu_valid[0] == (uint8_t)(tu >> 3) &&
		       panel.tu_valid[1] == (uint8_t)(tu & 7u),
	       "valid symbols per TU %u eighths: %02X %02X", (unsigned int)tu, panel.tu_valid[0],
	       panel.tu_valid[1]);
	EXPECT(vdata == 1536u && panel.vdata[0] == (uint8_t)(vdata >> 8) &&
		       panel.vdata[1] == (uint8_t)(vdata & 0xFFu),
	       "video data per line %u", (unsigned int)vdata);
}

static void check_numbers(void)
{
	/* spec/panel/lp097qx1.md */
	EXPECT(panel.t_vcc_settle == 10 && panel.t_hpd_timeout == 200 &&
		       panel.t_lt_after_hpd == 50 && panel.t_bl_after_video == 200 &&
		       panel.t_video_after_bl_off == 200 && panel.t_vcc_after_idle == 40 &&
		       panel.t_vcc_off_min == 600,
	       "power sequence times");
	EXPECT(panel.t_vcc_off_min >= 500u && panel.t_bl_after_video >= 200u &&
		       panel.t_video_after_bl_off >= 200u && panel.t_lt_after_hpd >= 50u,
	       "datasheet minimums T6, T8, T9, T3");
	EXPECT(panel.h_total == 2208 && panel.h_active == 2048 && panel.h_start == 48 &&
		       panel.h_sync == 4,
	       "horizontal timing");
	EXPECT(panel.v_total == 1550 && panel.v_active == 1536 && panel.v_start == 6 &&
		       panel.v_sync == 2,
	       "vertical timing");
	EXPECT(panel.v_total + 1u >= 1525u && panel.v_total + 1u <= 1584u,
	       "free-run V total in the datasheet range");
	EXPECT(dclk_khz() == 205344u, "DCLK 205.344 MHz");
	EXPECT(panel.bpc == 8 && panel.link_rate == 0x0A && panel.lanes == 4 &&
		       panel.msa_timing_par_ignore == 1 && panel.ssc == 0,
	       "link: 8 bpc, 2.7 Gb/s, 4 lanes, MSA ignore, no downspread");
	EXPECT(panel.swing_level == 2 && panel.preemph_level == 0 && panel.drive == 0xC0 &&
		       panel.preemph == 0x04,
	       "fixed level: swing 2, pre-emphasis 0 = drive C0, pre-emphasis code 04");
	EXPECT(panel.h_total % 4u == 0u, "H total a multiple of 4 (4 lanes)");
}

int main(void)
{
	check_numbers();
	check_dport();
	check_cmu();
	check_ssc();
	check_dpll();
	check_stream();
	return expect_summary("test_panel_profile");
}
