// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the LVDS output: lib/lvds_plan.c (limits, bands with the VCO in its range, the way
 * of the clock pair at every wiring) and ip/lvds/lvds_tx.c on a register model with the chip's
 * reset values. The last part sends a pixel through the registers the driver wrote: the bit
 * tables, the clock channel and the mirror as spec/lvds/README.md describes them, and reads it back
 * the way a panel with that wiring does.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "hal/reg.h"
#include "chip_fields.h"
#include "tests/host/expect.h"

static uint8_t fake_rd(uint16_t a);
static void fake_wr(uint16_t a, uint8_t v);

#undef REG8
#define REG8(a) fake_rd((uint16_t)(a))
#undef reg_wr
#define reg_wr(a, v) fake_wr((uint16_t)(a), (uint8_t)(v))
#undef reg_upd
#define reg_upd(a, m, v)                                                            \
	fake_wr((uint16_t)(a), (uint8_t)((fake_rd((uint16_t)(a)) & (uint8_t)~(m)) | \
					 ((uint8_t)(v) & (uint8_t)(m))))
#undef reg_fwr
#define reg_fwr(F, v) reg_upd(F##_REG, F##_MASK, (uint8_t)((v) << F##_SHIFT))
#undef reg_fwr_rt
#define reg_fwr_rt(F, v) reg_fwr(F, v)
#undef reg_fwr_name
#define reg_fwr_name(F, V) reg_upd(F##_REG, F##_MASK, V)

#include "ip/lvds/lvds_tx.c"

#define PWR 0x5500u
#define PAT 0x391Du

static uint8_t regs[0x10000];
static unsigned int bad_order;

static uint8_t fake_rd(uint16_t a)
{
	return regs[a];
}

static void fake_wr(uint16_t a, uint8_t v)
{
	bool pll = (regs[PWR] & 0x08u) != 0u;

	/* only the clock pattern and the power byte may change while the PLL runs */
	if (pll && a != PAT && a != PWR && !(a >= 0x1020u && a <= 0x1029u))
		bad_order++;
	/* no clock on the pair without the PLL, no driver on with another output type */
	if (a == PAT && v != 0u && !pll)
		bad_order++;
	if (a == PWR && (v & 0x80u) != 0u && (regs[0x3900] & 7u) != 1u)
		bad_order++;
	/* the PLL starts with the clock pair standing still */
	if (a == PWR && !pll && (v & 0x08u) != 0u && regs[PAT] != 0u)
		bad_order++;
	regs[a] = v;
}

/* the layout's reset values; the output type as the eDP images leave it */
static void reset(void)
{
	static const uint8_t p39[] = { 0x04u, 0x42u, 0x01u, 0x23u, 0x45u, 0x67u, 0x08u, 0x01u };
	unsigned int i;

	memset(regs, 0, sizeof(regs));
	memcpy(&regs[0x3900], p39, sizeof(p39));
	for (i = 0x390Eu; i <= 0x3915u; i++)
		regs[i] = 0x80u;
	regs[PAT] = 0xE3u;
	regs[0x5501] = 0x0Cu;
	regs[0x5503] = 0x46u;
	for (i = 0x5504u; i <= 0x550Au; i += 2u) {
		regs[i] = 0x60u;
		regs[i + 1u] = 0x30u;
	}
	regs[0x5523] = 0x3Fu;
	regs[0x5533] = 0x3Fu;
	regs[0x5526] = 0x80u;
	regs[0x5536] = 0x80u;
	regs[0x555D] = 0xFCu;
	regs[0x5573] = 0x71u;
	regs[0x38D6] = 0x01u;
	bad_order = 0u;
}

static struct lvds_cfg cfg;
static struct lvds_plan plan;

static uint8_t try_plan(unsigned int flags, unsigned int clk, unsigned long khz)
{
	cfg.flags = (uint8_t)flags;
	cfg.clk = (uint8_t)clk;
	cfg.vcm = 0x0Au;
	cfg.drive = 0x58u;
	return lvds_plan(&cfg, (uint32_t)khz, &plan);
}

static void test_limits(void)
{
	static const struct {
		unsigned int flags, clk;
		unsigned long khz;
		unsigned int want;
	} t[] = {
		{ 0u, LVDS_CLK_ON_CK, 24999ul, LVDS_E_SLOW },
		{ 0u, LVDS_CLK_ON_CK, 25000ul, LVDS_OK },
		{ 0u, LVDS_CLK_ON_CK, 93000ul, LVDS_OK },
		{ 0u, LVDS_CLK_ON_CK, 93001ul, LVDS_E_FAST },
		{ LVDS_F_TWO, LVDS_CLK_ON_CK, 49998ul, LVDS_E_SLOW },
		{ LVDS_F_TWO, LVDS_CLK_ON_CK, 148500ul, LVDS_OK },
		{ LVDS_F_TWO, LVDS_CLK_ON_CK, 186000ul, LVDS_OK },
		{ LVDS_F_TWO, LVDS_CLK_ON_CK, 209250ul, LVDS_E_FAST },
		{ LVDS_F_TWO, LVDS_CLK_ON_P1, 148500ul, LVDS_E_PADS },
		{ LVDS_F_TWO, LVDS_CLK_ON_P2, 148500ul, LVDS_E_PADS },
		{ 0u, LVDS_CLK_ON_P2, 65000ul, LVDS_OK },
		{ 0u, LVDS_CLK_PADS_N, 65000ul, LVDS_E_PADS },
	};
	unsigned int i;

	for (i = 0u; i < ARRAY_LEN(t); i++) {
		unsigned int got = try_plan(t[i].flags, t[i].clk, t[i].khz);

		EXPECT(got == t[i].want, "row %u: %u, want %u", i, got, t[i].want);
	}
}

/* every clock of one port: the bit rate inside its interpolator band and the VCO near 1.5-3 GHz */
static void test_bands(void)
{
	static const double low[] = { 0.0, 250.0, 400.0, 600.0 };
	static const double high[] = { 250.0, 400.0, 600.0, 1000.0 };
	unsigned long khz;

	for (khz = LVDS_PORT_KHZ_MIN; khz <= LVDS_PORT_KHZ_MAX; khz += 7ul) {
		/* the source's margin of 16/15 on the bit rate in MHz */
		double rate = (double)khz * 7.0 / 1000.0 * 16.0 / 15.0;
		double vco;

		EXPECT(try_plan(0u, LVDS_CLK_ON_CK, khz) == LVDS_OK, "%lu refused", khz);
		EXPECT(rate > low[plan.pi_band] - 0.1 && rate < high[plan.pi_band] + 0.1,
		       "%lu kHz: %.1f MHz in band %u", khz, rate, plan.pi_band);
		vco = rate * (double)(1u << plan.div);
		EXPECT(vco > 1499.0 && vco < 3001.0, "%lu kHz: VCO %.0f MHz", khz, vco);
	}
}

/*
 * One port as the registers say: which lane content comes out of the pads 0, 1, 2, clock, 3 (in
 * this order), negative = plus and minus turned. Contents: data pair 0, 1, 2, clock = 3, pair 3 = 4
 */
#define IS_CLK 3
static void lanes(int out[5])
{
	unsigned int ord = regs[0x3906];
	unsigned int ch = ord >> 1 & 3u;
	int pre[5];
	unsigned int i, at = ch == 0u ? 3u : ch;
	int next = 0;

	for (i = 0u; i < 5u; i++) {
		if (i == at)
			pre[i] = IS_CLK;
		else
			pre[i] = next == IS_CLK ? (next += 2, 4) : next++;
	}
	for (i = 0u; i < 5u; i++) {
		int turned = (int)((ord ^ ord >> 4) & 1u);
		int c = pre[(ord & 1u) != 0u ? 4u - i : i] + 1;

		out[i] = turned ? -c : c;
	}
}

/* the seven slots of a data pair, first slot in bit 6, as the bit table of the registers says */
static unsigned int slots(int pair, unsigned int r, unsigned int g, unsigned int b)
{
	unsigned int conv = regs[0x3901];
	/* where bit 0 of the six bits on pairs 0 to 2 comes from, and the two on pair 3 */
	unsigned int lo = (conv & 1u) != 0u ? 2u : 0u, hi = lo != 0u ? 0u : 6u;
	unsigned int drop = (conv >> 1 & 3u) == 0u ? 0xFCu : 0xFFu;
	unsigned int r6, g6, b6;

	r &= drop;
	g &= drop;
	b &= drop;
	r6 = r >> lo & 63u;
	g6 = g >> lo & 63u;
	b6 = b >> lo & 63u;
	switch (pair) {
	case 0:
		return (g6 & 1u) << 6 | r6;
	case 1:
		return (b6 & 3u) << 5 | g6 >> 1;
	case 2:
		return 0x40u | b6 >> 2; /* data enable on, both syncs off */
	default:
		return (b >> hi & 3u) << 4 | (g >> hi & 3u) << 2 | (r >> hi & 3u);
	}
}

/* what a panel makes of the pairs of a port; false: a pair it needs is not there */
static bool panel_reads(const int out[5], const unsigned int pads[5], unsigned int flags,
			bool has_clk, const unsigned int in[3], unsigned int got[3])
{
	unsigned int s[5];
	unsigned int i, r6, g6, b6;
	bool six = (flags & LVDS_F_6BIT) != 0u;

	for (i = 0u; i < 5u; i++) {
		int c = out[pads[i]];
		bool turned = c < 0;

		if (pads[i] == 3u && !has_clk) {
			/* no such pads: fine only when the panel wants its clock there */
			if (i != 3u)
				return false;
			continue;
		}
		/* the board turned the pairs exactly when its description says so */
		if (turned != (((flags & LVDS_F_MIRROR) != 0u) != ((flags & LVDS_F_PN) != 0u)))
			return false;
		c = (turned ? -c : c) - 1;
		if (i == 3u ? c != IS_CLK : c == IS_CLK)
			return false;
		s[i] = i == 3u ? 0u : slots(c == 4 ? 3 : c, in[0], in[1], in[2]);
	}
	r6 = s[0] & 63u;
	g6 = s[0] >> 6 | (s[1] & 31u) << 1;
	b6 = s[1] >> 5 | (s[2] & 15u) << 2;
	if (six) {
		got[0] = r6 << 2;
		got[1] = g6 << 2;
		got[2] = b6 << 2;
	} else if ((flags & LVDS_F_JEIDA) != 0u) {
		got[0] = r6 << 2 | (s[4] & 3u);
		got[1] = g6 << 2 | (s[4] >> 2 & 3u);
		got[2] = b6 << 2 | (s[4] >> 4 & 3u);
	} else {
		got[0] = r6 | (s[4] & 3u) << 6;
		got[1] = g6 | (s[4] >> 2 & 3u) << 6;
		got[2] = b6 | (s[4] >> 4 & 3u) << 6;
	}
	return true;
}

static void bring_up(void)
{
	lvds_pads_on(plan.two);
	lvds_setup(&cfg, &plan);
	lvds_clock(&plan);
	lvds_drivers(true);
	lvds_pll_on();
	lvds_clk_on();
}

/* every description: a pixel sent and read back the panel's way, on both ports */
static void test_pixel(void)
{
	static const unsigned int px[3] = { 0xA5u, 0x3Cu, 0x96u };
	unsigned int f, clk, i, tried = 0u;

	for (f = 0u; f < 64u; f++) {
		for (clk = 0u; clk < LVDS_CLK_PADS_N; clk++) {
			/* the panel's pair i (0, 1, 2, clock, 3) hangs on these pads of the port */
			unsigned int pads[5], got[3] = { 0u, 0u, 0u };
			unsigned int at = clk == LVDS_CLK_ON_CK ? 3u : clk;
			unsigned int k = 0u;
			unsigned int mask = (f & LVDS_F_6BIT) != 0u ? 0xFCu : 0xFFu;
			int out[5];

			reset();
			if (try_plan(f, clk, (f & LVDS_F_TWO) != 0u ? 130000ul : 65000ul) !=
			    LVDS_OK)
				continue;
			bring_up();
			tried++;
			/* data pairs in order on the pads the clock leaves free, or from the end */
			pads[3] = at;
			for (i = 0u; i < 5u; i++) {
				unsigned int pad = (f & LVDS_F_MIRROR) != 0u ? 4u - i : i;

				if (pad == at)
					continue;
				pads[k == 3u ? 4u : k] = pad;
				k++;
			}
			lanes(out);
			EXPECT(panel_reads(out, pads, f, true, px, got) &&
				       got[0] == (px[0] & mask) && got[1] == (px[1] & mask) &&
				       got[2] == (px[2] & mask),
			       "flags %02X clock %u port A: %02X %02X %02X", f, clk, got[0], got[1],
			       got[2]);
			if ((f & LVDS_F_TWO) != 0u)
				EXPECT(panel_reads(out, pads, f, false, px, got) &&
					       got[2] == (px[2] & mask),
				       "flags %02X clock %u port B", f, clk);
			EXPECT(bad_order == 0u, "flags %02X: %u writes at a wrong time", f,
			       bad_order);
		}
	}
	EXPECT(tried == 32u * LVDS_CLK_PADS_N + 32u, "%u descriptions tried", tried);
}

/* spec/seq/lvds_tx.tsv: bytes of a 1920x1080 panel, two ports, VESA, 148.5 MHz */
static void test_bytes(void)
{
	static const struct {
		uint16_t a;
		uint8_t v;
	} want[] = {
		{ 0x3900u, 0x01u }, { 0x3901u, 0x42u }, { 0x3902u, 0x01u }, { 0x3906u, 0x08u },
		{ 0x3907u, 0x01u }, { 0x390Eu, 0x80u }, { 0x390Fu, 0x80u }, { 0x391Du, 0xE3u },
		{ 0x5500u, 0xF8u }, { 0x5501u, 0x6Au }, { 0x5503u, 0x45u }, { 0x5504u, 0x40u },
		{ 0x5506u, 0x40u }, { 0x5508u, 0x40u }, { 0x550Au, 0x40u }, { 0x5505u, 0x30u },
		{ 0x550Cu, 0x58u }, { 0x550Du, 0xFEu }, { 0x550Eu, 0xFCu }, { 0x550Fu, 0x05u },
		{ 0x5520u, 0x00u }, { 0x5521u, 0x80u }, { 0x5523u, 0x3Fu }, { 0x5526u, 0x80u },
		{ 0x5530u, 0x08u }, { 0x5531u, 0x80u }, { 0x5533u, 0x3Fu }, { 0x5536u, 0x80u },
		{ 0x5570u, 0x03u }, { 0x5572u, 0x00u }, { 0x5573u, 0xF0u }, { 0x38D6u, 0x20u },
		{ 0x38D7u, 0x50u }, { 0x555Du, 0xFCu }, { 0x1020u, 0x04u }, { 0x1029u, 0x04u },
	};
	unsigned int i;

	reset();
	EXPECT(try_plan(LVDS_F_TWO, LVDS_CLK_ON_CK, 148500ul) == LVDS_OK, "refused");
	bring_up();
	for (i = 0u; i < ARRAY_LEN(want); i++)
		EXPECT(regs[want[i].a] == want[i].v, "%04X = %02X, want %02X", want[i].a,
		       regs[want[i].a], want[i].v);
	lvds_stop();
	EXPECT(regs[PWR] == 0xE4u && regs[PAT] == 0u, "stopped: %02X %02X", regs[PWR], regs[PAT]);
	lvds_clock(&plan);
	lvds_drivers(false);
	EXPECT(regs[PWR] == 0x64u && regs[0x1020] == 0u && regs[0x1029] == 0u, "drivers off: %02X",
	       regs[PWR]);
	lvds_pads_off();
	EXPECT(regs[PWR] == 0x04u, "pads off: %02X", regs[PWR]);
	EXPECT(bad_order == 0u, "%u writes at a wrong time", bad_order);
	/* swapped ports, one port */
	reset();
	EXPECT(try_plan(LVDS_F_TWO | LVDS_F_SWAP, 0u, 148500ul) == LVDS_OK, "refused");
	bring_up();
	EXPECT(regs[0x3902] == 0x10u, "swap: %02X", regs[0x3902]);
	reset();
	EXPECT(try_plan(LVDS_F_HS_INV | LVDS_F_VS_INV, 0u, 65000ul) == LVDS_OK, "refused");
	bring_up();
	EXPECT(regs[0x3901] == 0x02u && regs[0x3902] == 0x00u && regs[0x3907] == 0x0Du &&
		       regs[0x5530] == 0x00u && regs[0x5526] == 0x00u && regs[0x5536] == 0x80u,
	       "one port: %02X %02X %02X %02X %02X %02X", regs[0x3901], regs[0x3902], regs[0x3907],
	       regs[0x5530], regs[0x5526], regs[0x5536]);
}

int main(void)
{
	test_limits();
	test_bands();
	test_pixel();
	test_bytes();
	return expect_summary("test_lvds");
}
