// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Numbers of the sampling PLL (lib/vga_clk.h). VCO = crystal x (M + K / 16) / N; the digital loop
 * takes the rest. All rules where no other source is named: never
 * tried on this chip.
 */
#include "lib/vga_clk.h"
#include "chip/chip.h"

/* (unit conversion): line rate in 100 Hz x clocks of a line over this = kHz */
#define HF_PER_KHZ 10u
/* below this sampling clock the VCO runs at four times it, else at twice */
#define SLOW_KHZ       100000ul
#define VCO_SHIFT_SLOW 2u
/* the input is divided by 2 below this VCO clock */
#define N_ONE_KHZ 120000ul
#define N_TWO     2u
/* K has 4 bits behind the point of M: x is M in 1/1024 */
#define X_BITS 10u
#define X_MASK 0x3FFu
#define K_BITS 6u
#define K_MAX  7u
#define K_MASK 0x0Fu

/*
 * charge pump: current = M x this / divider in 0.1 uA; a larger resistor of the
 * loop filter takes less current. Its code counts 2.5 uA steps from 2.5 uA, bit 4 doubles
 */
#define ICP_PER_M    31400ul
#define ICP_STEP     25u
#define ICP_FINE_MAX 15u
#define ICP_DOUBLE   0x10u
#define ICP_MAX      0x1Fu
#define RES_4K_KHZ   360000ul
#define RES_8K_KHZ   120000ul
#define RES_4K_DIV   1100u
#define RES_8K_DIV   2100u
#define RES_16K_DIV  8200u
#define RES_4K       0u
#define RES_8K       2u
#define RES_16K      6u

/* lock threshold by the line rate in 100 Hz */
#define LOCK_HF_1 250u
#define LOCK_HF_2 500u
#define LOCK_HF_3 750u
#define LOCK_MIN  2u /* above LOCK_HF_3; each step down one more */

/*
 * the loop's codes from the delay unit the chip measured: unit = delay units in one clock of the
 * sync processor. a unit outside 20... 400 ps is no measure
 */
#define UNIT_MIN   90u
#define UNIT_MAX   2000u
#define PS_PER_KHZ 1000000ul /* 1 / kHz in ps, over 1000 */
#define KHZ_CUT    1000u
#define I_DIV      1192u
#define I_SHIFT    6u
#define I_MASK     0x7FFFu
#define P_MUL      191ul
#define P_SHIFT    7u
#define HF_ROUND   5u /* half of HF_PER_KHZ */
#define P_BYTE     0xFFu

/*
 * the proportional code has 8 bits; multiplier code 1 + the bits over 8, each
 * with its shift
 */
#define P_BITS   8u
#define P_TIMES4 3u /* codes 2 to 4: x 4 each, the later ones x 2: shifts 0 2 4 6 7 8 9 */
#define P_LAST   6u

/*
 * the edge that latches H sync: it must keep away from the edge of H by this many
 * phase steps of 64; H arrives CHIP_VGA_PATH_NS64 / 64 ns behind the clock's zero phase
 */
#define PHASES      64u
#define PHASE_MASK  0x3Fu
#define EDGE_KEEP   12u
#define PATH_DIV    10000000ul
#define EDGE_RISE   0u /* the rising edge, no clock more */
#define EDGE_FALL   1u /* the falling edge */
#define EDGE_RISE_1 2u /* the rising edge, one clock more */
#define EDGE_FALL_1 3u

/*
 * a move of the running clock: M in the bits from 24 on, K in the four below,
 * then the loop's sum without its last two bits: 2^22 of the sum are one step of K
 */
#define V_M_SHIFT   24u
#define V_K_SHIFT   20u
#define V_SUM_MASK  0xFFFFFul
#define V_SUM_SHIFT 2u
#define SUM_SIGN    0x04u       /* bit 26, in the highest byte */
#define SUM_BORROW  0x2000000ul /* 2^27 of the sum, in V */

/* the trial line is a whole number of these */
#define TRIAL_STEP 4u

/* 32-bit scratch in XDATA: a local would spill into internal RAM */
static struct {
	uint32_t f;
	uint32_t a;
} XDATA vc;

/**
 * vga_clk_fits() - can the converter sample this line?
 * @hf: line rate in 100 Hz
 * @h_total: clocks of a line
 *
 * Context: main.
 * Return: true inside the limits of clock and line.
 */
bool vga_clk_fits(uint16_t hf, uint16_t h_total) BANKED
{
	return h_total <= VGA_CLK_LINE_MAX && (uint32_t)hf * h_total <= VGA_CLK_MAX;
}

/**
 * vga_clk_trial() - clocks of a line for the first measure, before the mode is known
 * @hf: line rate in 100 Hz, not 0
 *
 * As many as the limits let through: the widths of the syncs are measured best so.
 *
 * Context: main.
 * Return: the clocks of a line.
 */
uint16_t vga_clk_trial(uint16_t hf) BANKED
{
	vc.a = VGA_CLK_MAX / hf;
	if (vc.a > VGA_CLK_LINE_MAX)
		vc.a = VGA_CLK_LINE_MAX;
	return (uint16_t)vc.a & (uint16_t)~(TRIAL_STEP - 1u);
}

/* the charge pump's current code and the resistor for the VCO clock in vc.f */
static void charge_pump(struct vga_clk XDATA *c)
{
	uint16_t s;

	vc.a = ICP_PER_M * c->m;
	if (vc.f >= RES_4K_KHZ) {
		c->res = RES_4K;
		vc.a /= RES_4K_DIV;
	} else if (vc.f >= RES_8K_KHZ) {
		c->res = RES_8K;
		vc.a /= RES_8K_DIV;
	} else {
		c->res = RES_16K;
		vc.a /= RES_16K_DIV;
	}
	s = (uint16_t)vc.a / ICP_STEP;
	if (s)
		s--;
	if (s > ICP_FINE_MAX)
		s = (s >> 1u) | ICP_DOUBLE;
	c->icp = s > ICP_MAX ? ICP_MAX : (uint8_t)s;
}

/**
 * vga_clk_div() - the PLL's dividers, charge pump and lock threshold
 * @c: @hf and @h_total in, everything but the loop's codes out
 *
 * Context: main.
 */
void vga_clk_div(struct vga_clk XDATA *c) BANKED
{
	uint16_t x;

	vc.f = (uint32_t)c->hf * c->h_total / HF_PER_KHZ;
	c->slow = vc.f < SLOW_KHZ;
	vc.f <<= c->slow ? VCO_SHIFT_SLOW : 1u; /* the VCO's clock from here on */
	c->n = vc.f >= N_ONE_KHZ ? 1u : N_TWO;
	vc.a = (vc.f * c->n << X_BITS) / CHIP_XTAL_KHZ;
	x = (uint16_t)vc.a;
	c->m = (uint8_t)(x >> X_BITS);
	c->k = (uint8_t)((x & X_MASK) >> K_BITS);
	if (c->k > K_MAX)
		c->m++; /* K counts down from the next M: 4 bits with a sign */
	c->k &= K_MASK;
	charge_pump(c);
	c->lock = LOCK_MIN;
	if (c->hf <= LOCK_HF_3)
		c->lock++;
	if (c->hf <= LOCK_HF_2)
		c->lock++;
	if (c->hf <= LOCK_HF_1)
		c->lock++;
}

/**
 * vga_clk_loop() - the codes of the digital loop
 * @c: as vga_clk_div() left it; @i, @p and @p_scale out
 * @unit: the chip's own measure, delay units in one clock of the sync processor
 *
 * Context: main.
 * Return: false when @unit is no measure (nothing written).
 */
bool vga_clk_loop(struct vga_clk XDATA *c, uint16_t unit) BANKED
{
	uint8_t s;

	if (unit < UNIT_MIN || unit > UNIT_MAX)
		return false;
	vc.a = (uint32_t)unit * CHIP_SYNCP_KHZ / KHZ_CUT;
	vc.a = PS_PER_KHZ / vc.a; /* one delay unit in ps */
	/* M without the step up of a negative K */
	vc.a *= (uint32_t)c->hf * (uint8_t)(c->k > K_MAX ? c->m - 1u : c->m);
	vc.a = (vc.a / I_DIV) >> I_SHIFT;
	c->i = (uint16_t)vc.a & I_MASK;
	if (!c->i)
		c->i = 1u;
	vc.a = P_MUL * CHIP_XTAL_KHZ * c->i;
	vc.a = (vc.a / (uint16_t)((c->n * c->hf + HF_ROUND) / HF_PER_KHZ)) >> P_SHIFT;
	for (s = 0u; s < P_LAST; s++)
		if (!(vc.a >> (uint8_t)(s + P_BITS)))
			break;
	if (s) /* rounded */
		vc.a = ((vc.a >> (uint8_t)(s + (s < P_TIMES4 ? s : P_TIMES4) - 1u)) + 1u) >> 1u;
	if (vc.a > P_BYTE)
		vc.a = P_BYTE;
	c->p = vc.a ? (uint8_t)vc.a : 1u;
	c->p_scale = s + 1u;
	return true;
}

/**
 * vga_clk_move() - other clocks in a line for the PLL as it runs
 * @c: its numbers and @sum, the loop's sum it has now; @h_total, @m, @k and the @sum to start from
 *     out
 * @h_total: the new clocks of a line, close to the ones it has
 *
 * What the loop has found is the exact clock: it is scaled, not computed anew from the line rate,
 * which is known to 0.2 % only. The output divider, N and the loop's codes stay.
 *
 * Context: main.
 */
void vga_clk_move(struct vga_clk XDATA *c, uint16_t h_total) BANKED
{
	/* one operation a line: a temporary would spill into internal RAM */
	vc.a = c->k > K_MAX ? c->m - 1u : c->m;
	vc.a <<= V_M_SHIFT;
	vc.f = c->k;
	vc.f <<= V_K_SHIFT;
	vc.a += vc.f;
	vc.f = c->sum;
	vc.f >>= V_SUM_SHIFT;
	vc.a += vc.f;
	if ((uint8_t)(c->sum >> V_M_SHIFT) & SUM_SIGN)
		vc.a -= SUM_BORROW;
	vc.f = vc.a / c->h_total;
	if (h_total >= c->h_total) {
		vc.f *= (uint16_t)(h_total - c->h_total);
		vc.a += vc.f;
	} else {
		vc.f *= (uint16_t)(c->h_total - h_total);
		vc.a -= vc.f;
	}
	c->h_total = h_total;
	vc.f = vc.a & V_SUM_MASK;
	vc.f <<= V_SUM_SHIFT;
	c->sum = vc.f;
	c->m = (uint8_t)(vc.a >> V_M_SHIFT);
	c->k = (uint8_t)(vc.a >> V_K_SHIFT) & K_MASK;
	if (c->k > K_MAX)
		c->m++;
}

/**
 * vga_clk_edge() - the clock edge that may latch H sync at a sampling phase
 * @c: @hf and @h_total of the running clock
 * @phase: sampling phase, 0 ... 63
 *
 * Context: main.
 * Return: the code of P30.A2 bits 4:3: bit 0 the falling edge, bit 1 one clock more.
 */
uint8_t vga_clk_edge(const struct vga_clk XDATA *c, uint8_t phase) BANKED
{
	uint8_t e, lo, hi;

	/* 210 MHz x the longest path stays under 2^32 */
	vc.a = (uint32_t)c->hf * c->h_total * CHIP_VGA_PATH_NS64 / PATH_DIV;
	e = (uint8_t)vc.a & PHASE_MASK;
	lo = (e + PHASES - EDGE_KEEP) & PHASE_MASK;
	hi = (e + EDGE_KEEP) & PHASE_MASK;
	if (lo < hi) {
		if (phase <= lo)
			return EDGE_RISE;
		return phase <= hi ? EDGE_FALL_1 : EDGE_RISE_1;
	}
	if (phase < hi)
		return EDGE_FALL;
	return phase < lo ? EDGE_RISE : EDGE_FALL_1;
}
