// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the DP input's lane receivers (ip/dp_rx/dp_lane.c, seq/dprx_lanes.tsv) with the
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
#undef reg_clear
#define reg_clear(F) fake_wr((uint16_t)(F##_REG), (uint8_t)((REG8(F##_REG) & F##_KEEP) | F##_CLEAR))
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

static uint8_t fake_rd(uint16_t a)
{
	uint8_t v = mem[a];

	if (a == 0x0B12u) {
		bool on = (v & 0x80u) != 0u && (crc_select == 2u || crc_select == ((v >> 6) & 1u));

		v = (uint8_t)((v & 0xF0u) | (on ? crc_lanes : 0u));
		if (++crc_reads == crc_glitch)
			v &= 0xFEu;
	}
	return v;
}

static bool lanes_good;     /* the alignment comes back after its clear */
static uint8_t bad_symbols; /* physical lanes with invalid symbols now */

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
	} else if (a == 0x0B0Eu) {
		if ((v & 0xC0u) == 0xC0u && (old & 0x80u) == 0u)
			deskews++;
		/* the sticky flag goes by a write of 1 only, and is back at once on good lanes */
		mem[a] = (uint8_t)((v & 0xEFu) | ((v & 0x10u) != 0u ? 0u : old & 0x10u));
		if (lanes_good)
			mem[a] |= 0x10u;
	} else if (a == 0x0B06u) {
		mem[a] = (uint8_t)((v & 0xF0u) | (old & 0x0Fu & (uint8_t)~v) | bad_symbols);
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
	for (p = 0u; p < 4u; p++) {
		mem[0x1C47u + p] = 0xFFu; /* the calibration ends at once */
		mem[0x1C75u + p] = (uint8_t)(FOUND + p);
	}
	band_off = 0;
	counts = true;
	crc_lanes = 0x0Fu;
	crc_select = 2u;
	crc_glitch = 0;
	crc_reads = 0;
	deskews = 0;
	lanes_good = true;
	bad_symbols = 0u;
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

/* register values by link rate: RBR, HBR, HBR2 (seq/dprx_lanes.tsv) */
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

static void test_end(void)
{
	start(0x4Bu);
	dp_lane_cr(HBR2, 4u);
	dp_lane_eq(HBR2, 4u, 4u, 0x22u);
	dp_lane_end();
	EXPECT((mem[0x0B0E] & 0xC0u) == 0x40u && (mem[0x0B07] & 0x20u) == 0u,
	       "end: deskew %02X, descrambler %02X", mem[0x0B0E], mem[0x0B07]);
}

/* one look at the lanes of a link of @lanes lanes: the flags are cleared, then judged */
static void test_alive(uint8_t lanes)
{
	uint8_t used;

	start(0x4Bu); /* logical lane 0 = physical lane 3, 1 = 2, 2 = 0, 3 = 1 */
	used = lanes == 1u ? 0x08u : (lanes == 2u ? 0x0Cu : 0x0Fu);
	dp_lane_cr(HBR2, lanes);
	dp_lane_eq(HBR2, lanes, lanes, 0x22u);
	dp_lane_end();
	mem[0x0B06] = 0xA0u;
	/* the flag of before says nothing: it must come back after the clear */
	mem[0x0B0E] |= 0x10u;
	lanes_good = false;
	spins = 0u;
	EXPECT(!dp_lane_alive() && deskews == 1 && spins >= 15u && spins < 40u,
	       "x%u: not aligned: the wider deskew (%d, %lu steps)", lanes, deskews, spins);
	EXPECT(!dp_lane_alive() && deskews == 1, "x%u: switched once", lanes);
	lanes_good = true;
	spins = 0u;
	EXPECT(dp_lane_alive() && spins < 6u, "x%u: good (%lu steps)", lanes, spins);
	EXPECT(mem[0x0B06] == 0xA0u, "x%u: the P / N swap stays (%02X)", lanes, mem[0x0B06]);
	/* aligned, but noise on a lane in use; on one that is not used it does not matter */
	bad_symbols = 0x08u;
	EXPECT(!dp_lane_alive(), "x%u: invalid symbols", lanes);
	bad_symbols = (uint8_t)(0x0Fu & (uint8_t)~used);
	EXPECT(dp_lane_alive(), "x%u: noise on an unused lane (%02X)", lanes, bad_symbols);
	bad_symbols = 0u;
	EXPECT(dp_lane_alive(), "x%u: good again", lanes);
	/* a link that stood keeps its deskew when the lanes go */
	dp_lane_again();
	EXPECT(dp_lane_alive(), "x%u: good after the second adaptation", lanes);
	deskews = 0;
	lanes_good = false;
	EXPECT(!dp_lane_alive() && deskews == 0, "x%u: gone: nothing switched", lanes);
}

/* the pump current of the link rate stands after pattern 2 and after the second adaptation */
static void test_again(uint8_t rate, uint8_t pump)
{
	uint8_t band;

	start(0x4Bu);
	band_off = 3;
	dp_lane_cr(rate, 4u);
	dp_lane_eq(rate, 4u, 4u, 0x22u);
	EXPECT(mem[0x1C5D] == pump && mem[0x1C5E] == pump && mem[0x1C4D] == 0xFFu,
	       "rate %02X, pattern 2: pump %02X %02X, data %02X", rate, mem[0x1C5D], mem[0x1C5E],
	       mem[0x1C4D]);
	EXPECT(mem[0x1A30] == 0x77u, "the lane regulators on (%02X)", mem[0x1A30]);
	dp_lane_end();
	band = mem[0x1C59];
	mem[0x0B0E] |= 0x90u; /* aligned, with the wider deskew */
	mem[0x1C5D] = 0u;
	starts = 0;
	spins = 0u;
	dp_lane_again();
	EXPECT(starts == 1 && start_rd(0x1C4Du) == 0x0Fu && start_rd(0x1A20u) == 0xF0u,
	       "again: one lock search (%d), the lane data held back (%02X)", starts,
	       start_rd(0x1C4Du));
	EXPECT(spins >= 42u && spins < 140u, "again: %lu steps", spins);
	EXPECT(mem[0x1C5D] == pump && mem[0x1C4D] == 0xFFu && mem[0x1A20] == 0xFFu,
	       "again: pump %02X, data %02X", mem[0x1C5D], mem[0x1C4D]);
	EXPECT(mem[0x1C59] == band && band != FOUND, "again: the corrected band stays (%02X, %02X)",
	       mem[0x1C59], band);
	EXPECT((mem[0x0B0E] & 0xC0u) == 0x40u && (mem[0x0B01] & 0x02u) == 0u,
	       "again: deskew anew (%02X), out of reset (%02X)", mem[0x0B0E], mem[0x0B01]);
}

int main(void)
{
	test_matrix();
	test_waits();
	test_band();
	test_eq();
	test_end();
	test_alive(4u);
	test_alive(2u);
	test_alive(1u);
	test_again(RBR, 0xEEu);
	test_again(HBR, 0xDDu);
	test_again(HBR2, 0xCCu);
	return expect_summary("test_dp_lane");
}
