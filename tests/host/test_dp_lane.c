// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the DP input's lane receivers (ip/dp_rx/dp_lane.c, spec/seq/dprx_lanes.tsv) with the
 * chip's generated step tables on a register model: the lane start, the lock search, the clock
 * counter and the pattern CRC flags (write 1 clears) by physical lane.
 * Cases: three link rates with 1, 2 and 4 lanes on the four lane maps of the board: the registers
 * that differ by rate have the rate's values when the lock search starts; only the active lanes'
 * receivers are on; the bands the lanes found are in use; the lane flags come out by logical lane;
 * the band correction up and down, without counts and at the end of the range; a lane whose
 * pattern CRC fails once; either CRC select is enough; the end of a training and the one switch to
 * the wider deskew.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "hal/delay.h"
#include "hal/reg.h"
#include "chip_fields.h"
#include "tests/host/expect.h"

static uint8_t fake_rd(uint16_t a);
static void fake_wr(uint16_t a, uint8_t v);

#undef REG8
#define REG8(a) fake_rd((uint16_t)(a))
#undef reg_wr
#define reg_wr(a, v) fake_wr((uint16_t)(a), (uint8_t)(v))
#undef reg_wr_byte
#define reg_wr_byte(R, v) fake_wr((uint16_t)(R##_REG), (uint8_t)(v))
#undef reg_fwr
#define reg_fwr(F, v)                \
	fake_wr((uint16_t)(F##_REG), \
		(uint8_t)((fake_rd((uint16_t)(F##_REG)) & F##_KEEP) | F##_FIXED | reg_fval(F, v)))
#undef reg_fwr_rt
#define reg_fwr_rt(F, v)                                                                   \
	fake_wr((uint16_t)(F##_REG), (uint8_t)((fake_rd((uint16_t)(F##_REG)) & F##_KEEP) | \
					       F##_FIXED | reg_fval_rt(F, v)))
/* kernel/kshared.h has SDCC bit variables the host compiler has no type for */
#define SILMA_KERNEL_KSHARED_H

#include "ip/dp_rx/dp_lane.c"

#define RBR  0x06u
#define HBR  0x0Au
#define HBR2 0x14u

#define TARGET 10000 /* the clock count of a lane on its band, long window */
#define SLOPE  50    /* counts per band */
#define FOUND  0x50u /* the band physical lane 0 finds; lane p: FOUND + p */

volatile uint16_t hal_loops5 = 50u;

static uint8_t mem[0x10000];
static int band_off;       /* the right band lies this far above the found one */
static bool counts;        /* the clock counter works */
static uint8_t crc_lanes;  /* physical lanes whose pattern CRC is good */
static uint8_t crc_other;  /* physical lanes that are good with the other P / N swap only */
static uint8_t crc_select; /* the select the CRC is good with: 0, 1, or 2 = both */
static int crc_glitch;     /* this flag read (from 1) shows lane 0 bad */
static int crc_reads;
static int deskews;                        /* switches to the wider deskew */
static int starts;                         /* lock searches started */
static uint8_t at_start[0x10000 - 0xE000]; /* pages 17, 1A, 1C when the search started */
static unsigned long spins;

static uint8_t start_rd(uint16_t a)
{
	return at_start[a & 0x1FFFu];
}

static void clock_window(void)
{
	uint8_t p = mem[0x0B51] & 3u;
	long c = TARGET;

	if (!counts)
		return;
	if ((mem[0x0B50] & 0x20u) == 0u) /* pattern 1: the short window, the clock still right */
		c /= 4;
	else
		c += (long)SLOPE * ((int)mem[0x1C59u + p] - (int)(FOUND + p) - band_off);
	mem[0x0B53] = (uint8_t)(c >> 8);
	mem[0x0B54] = (uint8_t)c;
	mem[0x0B50] |= 0x40u;
}

/* the P / N swap of the start: physical lanes 0 and 2, as on the board with CC1 */
#define POL 0x50u

static uint8_t fake_rd(uint16_t a)
{
	uint8_t v = mem[a];

	if (a == 0x0B12u) {
		bool on = (v & 0x80u) != 0u && (crc_select == 2u || crc_select == ((v >> 6) & 1u));

		v = (uint8_t)((v & 0xF0u) |
			      (on ? crc_lanes ^ (crc_other & ((mem[0x0B06] ^ POL) >> 4)) : 0u));
		if (++crc_reads == crc_glitch)
			v &= 0xFEu;
	}
	return v;
}

static void fake_wr(uint16_t a, uint8_t v)
{
	uint8_t old = mem[a];
	uint16_t i;

	mem[a] = v;
	if (a == 0x0B12u) {
		EXPECT((v & 0x0Fu) == 0x0Fu, "every CRC flag is cleared (%02X)", v);
	} else if (a == 0x0B50u) {
		mem[a] &= 0xBFu;
		if ((v & 0x80u) != 0u)
			clock_window();
	} else if (a == 0x1C4Eu && v == 0x1Fu && old != 0x1Fu) {
		starts++;
		for (i = 0x1700u; i < 0x1D00u; i++)
			at_start[i & 0x1FFFu] = mem[i];
	} else if (a == 0x0B0Eu && (v & 0xC0u) == 0xC0u && (old & 0x80u) == 0u) {
		deskews++;
	}
}

/* the tables of this module are writes and short waits only (lib/seq.c has its own test) */
uint8_t seq_run(const uint8_t SEQ_CODE *t, const uint8_t XDATA *params, struct seq_ctx XDATA *ctx)
{
	uint16_t a;

	(void)params;
	(void)ctx;
	while (*t != SEQ_OP_END) {
		a = (uint16_t)(((uint16_t)t[1] << 8) | t[2]);
		if (*t == SEQ_OP_W) {
			fake_wr(a, t[3]);
			t += 4;
		} else if (*t == SEQ_OP_RMW) {
			fake_wr(a, (uint8_t)((fake_rd(a) & (uint8_t)~t[3]) | t[4]));
			t += 5;
		} else if (*t == SEQ_OP_WAIT_US) {
			spins += (t[1] + 4u) / 5u;
			t += 2;
		} else {
			EXPECT(0, "table step %02X", *t);
			return SEQ_ERR;
		}
	}
	return SEQ_DONE;
}

void hal_delay_5us(uint8_t n)
{
	spins += n;
}

void hal_spin(uint16_t n)
{
	spins += n / hal_loops5;
}

static struct seq_ctx ctx;

static void start(uint8_t map)
{
	uint8_t p;

	memset(mem, 0, sizeof(mem));
	(void)seq_run(seq_dp_lane_init, NULL, &ctx);
	mem[0x0B03] = map;
	mem[0x0B06] = POL;
	for (p = 0u; p < 4u; p++) {
		mem[0x1C47u + p] = 0xFFu; /* the calibration ends at once */
		mem[0x1C75u + p] = (uint8_t)(FOUND + p);
	}
	band_off = 0;
	counts = true;
	crc_lanes = 0x0Fu;
	crc_other = 0u;
	crc_select = 2u;
	crc_glitch = 0;
	crc_reads = 0;
	deskews = 0;
	starts = 0;
	spins = 0u;
}

static uint8_t phys_of(uint8_t map, uint8_t lanes)
{
	uint8_t act = 0u;
	uint8_t l;

	for (l = 0u; l < lanes; l++)
		act |= (uint8_t)(1u << ((map >> (2u * l)) & 3u));
	return act;
}

/* register values by link rate: RBR, HBR, HBR2 (spec/seq/dprx_lanes.tsv) */
static const struct {
	uint16_t a;
	uint8_t v[3];
} by_rate[] = {
	{ 0x1A03u, { 0x00u, 0x00u, 0x55u } }, { 0x1A04u, { 0x0Fu, 0x0Fu, 0xFFu } },
	{ 0x1A10u, { 0x55u, 0x55u, 0x22u } }, { 0x1A12u, { 0x11u, 0x00u, 0x00u } },
	{ 0x1A14u, { 0x11u, 0x88u, 0xCCu } }, { 0x1A23u, { 0xA0u, 0x60u, 0x20u } },
	{ 0x1A25u, { 0x16u, 0x15u, 0x14u } }, { 0x1A29u, { 0x61u, 0x61u, 0x29u } },
	{ 0x1A26u, { 0x63u, 0x63u, 0x2Bu } }, { 0x1A2Au, { 0x05u, 0x06u, 0x03u } },
};

static void test_matrix(void)
{
	static const uint8_t rates[] = { RBR, HBR, HBR2 };
	static const uint8_t maps[] = { 0x4Bu, 0xE1u, 0xB4u, 0x1Eu };
	static const uint8_t counts_of[] = { 1u, 2u, 4u };
	uint8_t r, m, n, i, act, lanes;

	for (r = 0u; r < 3u; r++)
		for (m = 0u; m < 4u; m++)
			for (n = 0u; n < 3u; n++) {
				lanes = counts_of[n];
				start(maps[m]);
				act = phys_of(maps[m], lanes);
				dp_lane_cr(rates[r], lanes);
				EXPECT(starts == 1, "one lock search in pattern 1 (%d)", starts);
				for (i = 0u; i < ARRAY_LEN(by_rate); i++)
					EXPECT(start_rd(by_rate[i].a) == by_rate[i].v[r],
					       "rate %02X: %04X is %02X, want %02X", rates[r],
					       by_rate[i].a, start_rd(by_rate[i].a),
					       by_rate[i].v[r]);
				EXPECT(mem[0x1A22] == (uint8_t)((act << 4) | act),
				       "map %02X x%u: lanes on %02X", maps[m], lanes, mem[0x1A22]);
				for (i = 0u; i < 4u; i++)
					EXPECT(mem[0x1C59u + i] == FOUND + i, "band %u in use", i);
				EXPECT((mem[0x0B07] & 0x20u) != 0u && (mem[0x0B05] & 0x10u) != 0u,
				       "pattern 1: descrambler %02X, comma %02X", mem[0x0B07],
				       mem[0x0B05]);
				/* every physical lane alone: its logical lane, if active */
				for (i = 0u; i < 4u; i++) {
					mem[0x0B14] =
						(uint8_t)(0x10u << ((maps[m] >> (2u * i)) & 3u));
					EXPECT(dp_lane_cr_ok() == (i < lanes ? 1u << i : 0u),
					       "map %02X x%u: pattern 1 of logical lane %u",
					       maps[m], lanes, i);
				}
				dp_lane_eq(rates[r], lanes, (uint8_t)(0x80u | lanes), 0x22u);
				EXPECT(mem[0x1A22] == (uint8_t)((act << 4) | act),
				       "pattern 2 keeps the lanes on (%02X)", mem[0x1A22]);
				for (i = 0u; i < 4u; i++) {
					crc_lanes = (uint8_t)(1u << ((maps[m] >> (2u * i)) & 3u));
					EXPECT(dp_lane_eq_ok() == (i < lanes ? 1u << i : 0u),
					       "map %02X x%u: pattern 2 of logical lane %u",
					       maps[m], lanes, i);
				}
			}
}

/* the waits the lanes need, in 5 us steps */
static void test_waits(void)
{
	start(0x4Bu);
	dp_lane_cr(HBR2, 4u);
	EXPECT(spins >= 167u && spins < 260u, "HBR2 pattern 1: %lu steps", spins);
	start(0x4Bu);
	dp_lane_cr(HBR, 4u);
	EXPECT(spins >= 334u && spins < 430u, "HBR pattern 1: %lu steps", spins);
	start(0x4Bu);
	dp_lane_cr(RBR, 4u);
	EXPECT(spins >= 438u && spins < 530u, "RBR pattern 1: %lu steps", spins);
	spins = 0u;
	dp_lane_eq(RBR, 4u, 4u, 0x22u);
	EXPECT(spins >= 438u && spins < 560u, "pattern 2: %lu steps", spins);
}

static void fit(int off, bool count, uint8_t want0, const char *what)
{
	start(0x4Bu);
	counts = count;
	band_off = off;
	dp_lane_cr(HBR2, 4u);
	dp_lane_eq(HBR2, 4u, 4u, 0x22u);
	EXPECT(mem[0x1C59] == want0, "%s: band %02X, want %02X", what, mem[0x1C59], want0);
}

static void test_band(void)
{
	uint8_t p;

	fit(0, true, FOUND, "on the band");
	fit(3, true, FOUND + 4u, "3 bands low: the first band at or above the count");
	fit(-3, true, FOUND - 3u, "3 bands high");
	fit(0, false, FOUND, "no clock count");
	/* the end of the range: no try above it */
	start(0x4Bu);
	for (p = 0u; p < 4u; p++)
		mem[0x1C75u + p] = 0xFEu;
	dp_lane_cr(HBR2, 4u);
	dp_lane_eq(HBR2, 4u, 4u, 0x22u);
	EXPECT(mem[0x1C59] == 0xFEu, "the highest bands stay (%02X)", mem[0x1C59]);
	/* one lane: the others are not corrected */
	start(0x4Bu);
	band_off = -3;
	dp_lane_cr(HBR2, 1u);
	dp_lane_eq(HBR2, 1u, 1u, 0x22u);
	EXPECT(mem[0x1C5C] == FOUND + 3u - 3u && mem[0x1C59] == FOUND,
	       "map 4B x1: physical lane 3 corrected (%02X), lane 0 not (%02X)", mem[0x1C5C],
	       mem[0x1C59]);
}

static void test_eq(void)
{
	start(0xE4u); /* logical = physical */
	dp_lane_cr(HBR2, 4u);
	dp_lane_eq(HBR2, 4u, 0x84u, 0x22u);
	EXPECT((mem[0x0B07] & 0x20u) != 0u && (mem[0x0B05] & 0x10u) == 0u,
	       "pattern 2: scrambling off as written (%02X), comma on (%02X)", mem[0x0B07],
	       mem[0x0B05]);
	EXPECT(dp_lane_eq_ok() == 0x0Fu, "all lanes good");
	crc_select = 0u;
	EXPECT(dp_lane_eq_ok() == 0x0Fu, "good with select 0 only");
	crc_select = 1u;
	EXPECT(dp_lane_eq_ok() == 0x0Fu, "good with select 1 only");
	crc_reads = 0;
	crc_glitch = 17;
	EXPECT(dp_lane_eq_ok() == 0x0Eu, "lane 0 bad in one read");
	crc_glitch = 0;
	crc_lanes = 0x0Bu;
	EXPECT(dp_lane_eq_ok() == 0x0Bu, "lane 2 bad");
	EXPECT((mem[0x0B12] & 0x80u) == 0u, "the CRC is off after the check");
}

#if SILMA_DEBUG
/* DEBUG: a lane that fails the pattern keeps the other P / N swap only when it passes with it */
static void test_swap(void)
{
	memset(&dp_swap, 0, sizeof(dp_swap));
	start(0x4Bu); /* logical 0-3 = physical 3, 2, 0, 1 */
	dp_lane_cr(HBR2, 4u);
	dp_lane_eq(HBR2, 4u, 0x84u, 0x22u);
	crc_lanes = 0x0Au;
	EXPECT(dp_lane_eq_ok() == 0x09u, "physical 0 and 2 bad (%02X)", dp_lane_eq_ok());
	EXPECT(dp_lane_swap_try() == 0x09u && (mem[0x0B06] & 0xF0u) == POL,
	       "bad both ways: the swap as before (%02X)", mem[0x0B06]);
	EXPECT(dp_swap.tried == 0x05u && dp_swap.good == 0u, "tried %02X, good %02X", dp_swap.tried,
	       dp_swap.good);
	crc_other = 0x01u;
	EXPECT(dp_lane_swap_try() == 0x0Du && (mem[0x0B06] & 0xF0u) == 0x40u,
	       "physical 0 good the other way: kept (%02X)", mem[0x0B06]);
	EXPECT(dp_lane_eq_ok() == 0x0Du, "and good in the next check");
	EXPECT(dp_swap.pol == POL && dp_swap.tried == 0x05u && dp_swap.good == 0x01u,
	       "before %02X, tried %02X, good %02X", dp_swap.pol, dp_swap.tried, dp_swap.good);

	/* one lane in use: the others are not touched */
	start(0x4Bu);
	dp_lane_cr(HBR2, 1u);
	dp_lane_eq(HBR2, 1u, 1u, 0x22u);
	crc_lanes = 0u;
	EXPECT(dp_lane_swap_try() == 0u && (mem[0x0B06] & 0xF0u) == POL && dp_swap.tried == 0x0Du,
	       "one lane: only physical 3 tried (%02X)", dp_swap.tried);
}
#endif

static void test_end(void)
{
	start(0x4Bu);
	dp_lane_cr(HBR2, 4u);
	dp_lane_eq(HBR2, 4u, 4u, 0x22u);
	dp_lane_end();
	EXPECT((mem[0x0B0E] & 0xC0u) == 0x40u && (mem[0x0B07] & 0x20u) == 0u,
	       "end: deskew %02X, descrambler %02X", mem[0x0B0E], mem[0x0B07]);
	mem[0x0B0E] |= 0x10u;
	EXPECT(dp_lane_aligned() && deskews == 0, "aligned: nothing switched");
	mem[0x0B0E] &= 0xEFu;
	spins = 0u;
	EXPECT(!dp_lane_aligned() && deskews == 1 && spins >= 600u,
	       "not aligned: the wider deskew, 3 ms (%lu)", spins);
	spins = 0u;
	EXPECT(!dp_lane_aligned() && deskews == 1 && spins == 0u, "switched once");
	mem[0x0B0E] |= 0x10u;
	EXPECT(dp_lane_aligned(), "aligned with the wider deskew");
}

int main(void)
{
	test_matrix();
	test_waits();
	test_band();
	test_eq();
#if SILMA_DEBUG
	test_swap();
#endif
	test_end();
	return expect_summary("test_dp_lane");
}
