// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Saturation and hue, and the matrix of the colour preset sRGB (ip/colour/sathue.h, design:colour
 * "Saturation and hue"). M = L + s cos h (I - L) + s sin h K on signal codes, F M in linear light
 * behind the input gamma (F: the matrix of the preset). On signal codes the stage has the gains D
 * of the white and the black levels o too: D M with the offsets o. A new preset is then new values
 * of one stage, in one frame. A stored table has a matrix C of its own: C M, its rows closed so
 * that a grey stays. The load order is that of ip/colour/colour.c.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_pipe.h"
#include "ip/colour/colour_presets.h"
#include "ip/colour/colour_srgb.h"
#include "ip/colour/contrast.h"
#include "ip/colour/sathue.h"
#include "lib/records.h" /* bool */
#include "lib/work_arena.h"

#if SILMA_COLOUR_USER

#define N COLOUR_PRESET_CHANNELS

/* the parts of the matrix: colour_presets.h COLOUR_SATHUE_BASE */
enum base_part {
	PART_L,
	PART_I,
	PART_K,
	PARTS,
};

#define FORMS 2u /* on signal codes, behind the input gamma */

static const int16_t CODE parts[FORMS][PARTS][N][N] = COLOUR_SATHUE_BASE;
static const uint16_t CODE sine[COLOUR_SATHUE_OFF + 1u] = COLOUR_SATHUE_SINE;
static const uint8_t CODE drop[COLOUR_SATHUE_OFF + 1u] = COLOUR_SATHUE_DROP;
static const uint8_t CODE srgb_matrix[COLOUR_PRESET_SRGB_BYTES] = COLOUR_PRESET_SRGB_MATRIX;

/* an HDR signal has a matrix of its own, whatever the settings are (design:hdr) */
#if SILMA_HDR_IN
static const uint8_t CODE hdr_matrix[COLOUR_PRESET_SRGB_BYTES] = COLOUR_HDR_MATRIX;
#define IS_HDR() (mx.key.form >= COLOUR_TABLES_HDR)
#else
#define hdr_matrix srgb_matrix
#define IS_HDR()   false
#endif

/* a stored table has one too, from colour_sathue_row() */
#if SILMA_CALIB
static int16_t XDATA cal_mx[N][N];
#define IS_CAL() (mx.key.form >= COLOUR_TABLES_LIGHT && mx.key.form < COLOUR_TABLES_CHAIN)
#else
#define IS_CAL() false
#endif

/* interface codes of mx.want */
#define WANT_OFF   0u
#define WANT_CODES 1u /* on signal codes */
#define WANT_CHAIN 2u /* behind the input gamma */

/* what a matrix is computed from */
struct mx_key {
	uint8_t form; /* the tables around the stage */
	uint8_t sat;  /* as colour_user[COLOUR_USER_SAT] */
	uint8_t hue;
	uint8_t cut[N];
	uint8_t black[N];
};

/* interface codes of mx.loaded */
#define LOADED_NOT     0u
#define LOADED_YES     1u
#define LOADED_REFUSED 2u /* the port did not answer: the stage stays off */

static struct {
	struct mx_key key; /* of the values in port[] */
	uint8_t want;      /* WANT_*, for the next colour_sathue_set() */
	uint8_t on;        /* the stage as written last */
	uint8_t loaded;    /* LOADED_*: whether the chip has port[] */
	uint8_t rows;      /* rows of port[] still to compute, the last one first */
	uint8_t port[COLOUR_PRESET_SRGB_BYTES];
} XDATA mx;

/*
 * the working values of one computation, in the shared work arena (lib/work_arena.h): each is
 * written before it is read within one colour_sathue_prepare(). The helpers below take and give
 * their values here: arguments would cost XDATA for the whole run.
 */
struct mx_work {
	int32_t acc;      /* the sum of products in work, 0 between two sums */
	int16_t v;        /* a value: the next factor, the last result */
	int16_t m;        /* the other factor */
	uint16_t d;       /* the divisor of the sum */
	int16_t f[PARTS]; /* the factors of L, I and K */
	int16_t row[N];   /* the coefficients of a row, codes less the identity */
	uint8_t i;        /* the row */
	uint8_t j;        /* the column */
	uint8_t k;        /* the part */
	uint8_t chain;    /* the preset is in the parts */
	int16_t turn[N];  /* a row of a stored matrix times the quarter turn */
};

WORK_ARENA_FITS(struct mx_work);
#define W (*WORK_ARENA(struct mx_work))

/* colour.matrix: the largest coefficient code; the smallest is -CODE_MAX - 1 */
#define CODE_MAX ((int16_t)(COLOUR_MATRIX_COEF_SIGN - 1u))

/* colour.sathue: a black level is 4 of the 12-bit codes an offset counts */
#define OFS_SHIFT COLOUR_OFS_HI_SHIFT

/* colour.sathue: the coefficient code of one step of keep */
#define KEEP_STEP (COLOUR_SATHUE_ONE / COLOUR_PRESET_CUT_ONE)

#define PER_CENT 100u /* unit of the saturation */

/* a product more in the sum: W.v x W.m */
static void add(void)
{
	int32_t p = (int32_t)W.v * W.m;

	W.acc += p;
}

/* nearest gives -NEAR_BIAS.. NEAR_BIAS - 1, more than any use of it needs */
#define NEAR_BIAS 0x2000u
#define NEAR_SPAN (NEAR_BIAS << 1)

/*
 * W.v = the sum / W.d (up to COLOUR_SATHUE_ONE) to the nearest, a half up; the next sum starts at
 * 0. colour.sathue: the bias makes the sum positive, so the division rounds down on both
 * sides of 0.
 */
static void nearest(void)
{
	W.acc += W.acc;
	W.acc += (int32_t)((uint32_t)W.d * (NEAR_SPAN + 1u));
	W.v = -(int16_t)NEAR_BIAS;
	if (W.acc > 0) {
		W.d += W.d;
		W.acc = (int32_t)((uint32_t)W.acc / W.d);
		W.v = (int16_t)NEAR_BIAS - 1;
		if (W.acc < (int32_t)NEAR_SPAN)
			W.v = (int16_t)((uint16_t)W.acc - NEAR_BIAS);
	}
	W.acc = 0;
}

/* W.row[@i] = W.v as a coefficient code */
static void put_row(uint8_t i)
{
	if (W.v > CODE_MAX)
		W.v = CODE_MAX;
	if (W.v < -CODE_MAX - 1)
		W.v = -CODE_MAX - 1;
	W.row[i] = W.v;
}

/* the factors of the settings */
static void factors(void)
{
	uint8_t s = colour_user[COLOUR_USER_SAT] ^ COLOUR_SATHUE_OFF;

	W.acc = 0;
	/* per cent: 2 a step up to the unchanged picture, 1 a step above it */
	W.m = s <= COLOUR_SATHUE_OFF ? (uint8_t)(s + s) : (uint8_t)(s + COLOUR_SATHUE_OFF);
	s = colour_user[COLOUR_USER_HUE] ^ COLOUR_SATHUE_OFF;
	s = s < COLOUR_SATHUE_OFF ? (uint8_t)(COLOUR_SATHUE_OFF - s) :
				    (uint8_t)(s - COLOUR_SATHUE_OFF);
	W.v = (int16_t)(COLOUR_SATHUE_ONE - drop[s] - drop[s]);
	add();
	W.d = PER_CENT;
	nearest();
	W.f[PART_I] = W.v;
	W.f[PART_L] = (int16_t)COLOUR_SATHUE_ONE - W.v;
	W.v = (int16_t)sine[s];
	add();
	W.d = PER_CENT;
	nearest();
	if ((colour_user[COLOUR_USER_HUE] ^ COLOUR_SATHUE_OFF) < COLOUR_SATHUE_OFF)
		W.v = -W.v;
	W.f[PART_K] = W.v;
}

/* what the gain stage keeps of a channel, in 1 / COLOUR_PRESET_CUT_ONE: 1 .. 256 */
static uint16_t keep(uint8_t ch)
{
	return COLOUR_PRESET_CUT_ONE - mx.key.cut[ch];
}

#if SILMA_CALIB
/* row W.i of C K: a stored matrix before the quarter turn; C L is L, as the rows of C sum to 1 */
static void cal_turn(void)
{
	for (W.j = 0u; W.j < N; W.j++) {
		for (W.k = 0u; W.k < N; W.k++) {
			W.v = parts[0][PART_K][W.k][W.j];
			W.m = cal_mx[W.i][W.k];
			add();
		}
		W.d = COLOUR_SATHUE_ONE;
		nearest();
		W.turn[W.j] = W.v;
	}
}

/* what a stored matrix has in the place of I and of K */
static void cal_part(void)
{
	if (W.k == PART_I)
		W.v = cal_mx[W.i][W.j];
	if (W.k == PART_K)
		W.v = W.turn[W.j];
}
#else
#define cal_turn() ((void)0)
#define cal_part() ((void)0)
#endif

/*
 * row W.i: L + a (I - L) + b K; on signal codes times the gain of the channel, its diagonal from
 * the other two so that a grey has just that gain; behind the input gamma the preset has the white
 */
static void form_row(void)
{
	const int16_t CODE *t;

	if (IS_CAL())
		cal_turn();
	for (W.j = 0u; W.j < N; W.j++) {
		t = &parts[W.chain][PART_L][W.i][W.j];
		for (W.k = 0u; W.k < PARTS; W.k++) {
			W.v = *t;
			t += N * N;
			if (IS_CAL())
				cal_part();
			W.m = W.f[W.k];
			add();
		}
		W.d = COLOUR_SATHUE_ONE;
		nearest();
		if (W.chain == 0u) {
			W.m = (int16_t)keep(W.i);
			add();
			W.d = COLOUR_PRESET_CUT_ONE;
			nearest();
		} else if (W.j == W.i) {
			W.v -= (int16_t)COLOUR_SATHUE_ONE;
		}
		put_row(W.j);
	}
	if (W.chain != 0u)
		return;
	W.row[W.i] = 0;
	W.v = (int16_t)(keep(W.i) * KEEP_STEP) - (int16_t)COLOUR_SATHUE_ONE;
	for (W.j = 0u; W.j < N; W.j++)
		W.v -= W.row[W.j];
	put_row(W.i);
}

/*
 * one row more of the values of mx.key in the form of the port. A row takes about 3 ms, so each is
 * a main loop event of its own.
 */
static void compute(void)
{
	uint8_t XDATA *p;
	uint8_t lo;

	W.chain = mx.want == WANT_CHAIN && !IS_CAL() ? 1u : 0u;
	if (W.chain != 0u && (IS_HDR() || (mx.key.sat | mx.key.hue) == 0u)) {
		for (lo = 0u; lo < sizeof(mx.port); lo++)
			mx.port[lo] = IS_HDR() ? hdr_matrix[lo] : srgb_matrix[lo];
		mx.rows = 0u;
		return;
	}
	factors();
	mx.rows--;
	W.i = mx.rows;
	form_row();
	p = &mx.port[(uint8_t)(W.i * (uint8_t)(N << 1))];
	for (W.j = 0u; W.j < N; W.j++) {
		W.v = W.row[W.j];
		lo = (uint8_t)(LO8(W.v) << COLOUR_MATRIX_COEF_HI_POS);
		if (W.v < 0)
			lo |= 1u;
		*p++ = lo;
		*p++ = LO8((uint16_t)W.v >> COLOUR_MATRIX_COEF_LO_SHIFT);
	}
	/* a level XOR its zero is its distance from the zero; the preset sRGB has none */
	W.v = (int8_t)mx.key.black[W.i] * (int16_t)(1u << OFS_SHIFT);
	lo = (uint8_t)((COLOUR_MATRIX_COEFS + W.i) << 1);
	mx.port[lo] = HI8((uint16_t)W.v & COLOUR_MATRIX_OFS_MASK);
	mx.port[lo + 1u] = LO8(W.v);
}

/* one byte of the key; true when it changed */
static bool key_put(uint8_t XDATA *k, uint8_t v)
{
	if (*k == v)
		return false;
	*k = v;
	return true;
}

/* the settings and the white as the key (its form: the plan); true when anything changed */
static bool key_new(void)
{
	bool diff = false;
	uint8_t i;

	if (key_put(&mx.key.sat, colour_user[COLOUR_USER_SAT]))
		diff = true;
	if (key_put(&mx.key.hue, colour_user[COLOUR_USER_HUE]))
		diff = true;
	for (i = 0u; i < N; i++) {
		if (key_put(&mx.key.cut[i], colour_white.cut[i]))
			diff = true;
		if (key_put(&mx.key.black[i], colour_white.black[i]))
			diff = true;
	}
	return diff;
}

/* values, scale, apply flag (when each acts: colour_sathue_load()); the enable as it is */
static void load(void)
{
	uint8_t i = COLOUR_MATRIX_RESET_READS;

	reg_clr(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_WR_READY_MASK);
	reg_set(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_PORT_RESET_MASK);
	while (reg_ftest(COLOR_PROC_CTRL_SRGB_PORT_RESET) != 0u) {
		if (--i == 0u) {
			mx.loaded = LOADED_REFUSED;
			mx.want = WANT_OFF;
			return;
		}
	}
	reg_upd(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_COEF_WR_ENABLE_MASK,
		COLOR_PROC_CTRL_SRGB_COEF_WR_ENABLE_AUTO);
	i = 0u;
	do {
		reg_wr(COLOR_MATRIX_DATA_REG, mx.port[i]);
	} while (++i != sizeof(mx.port));
	/* cppcheck-suppress knownConditionTrueFalse ; images without HDR */
	if (mx.want == WANT_CHAIN && IS_HDR())
		reg_upd(COLOR_MATRIX_SCALE_SRGB_PRECI_REG, COLOR_MATRIX_SCALE_SRGB_PRECI_MASK,
			COLOUR_HDR_SCALE);
	else if (mx.want == WANT_CHAIN && !IS_CAL() && (mx.key.sat | mx.key.hue) == 0u)
		reg_upd(COLOR_MATRIX_SCALE_SRGB_PRECI_REG, COLOR_MATRIX_SCALE_SRGB_PRECI_MASK,
			COLOUR_PRESET_SRGB_SCALE);
	else
		reg_upd(COLOR_MATRIX_SCALE_SRGB_PRECI_REG, COLOR_MATRIX_SCALE_SRGB_PRECI_MASK,
			COLOUR_SATHUE_SCALE);
	reg_set(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_WR_READY_APPLY);
	mx.loaded = LOADED_YES;
}

/* the stage off, its values forgotten */
static void off(void)
{
	if (mx.on != 0u)
		reg_fwr_name(COLOR_PROC_CTRL_SRGB_ENABLE, COLOR_PROC_CTRL_SRGB_ENABLE_OFF);
	mx.on = 0u;
	mx.loaded = LOADED_NOT;
}

/* what the next picture has; the white follows */
static void plan_as(uint8_t w)
{
	mx.want = w;
	colour_white.in_matrix = w == WANT_CODES ? 1u : 0u;
}

#if SILMA_CALIB
void colour_sathue_row(uint8_t row, const uint8_t XDATA *p) BANKED
{
	uint8_t i;

	for (i = 0u; i < N; i++) {
		cal_mx[row][i] = (int16_t)U16(p[0], p[1]);
		p += sizeof(uint16_t);
	}
	mx.key.form = COLOUR_TABLES_NONE; /* the next plan takes the values as new */
}
#endif

bool colour_sathue_plan(uint8_t form, bool shown) BANKED
{
	uint8_t w = WANT_OFF;

	if (form >= COLOUR_TABLES_LIGHT)
		w = WANT_CHAIN;
	else if ((colour_user[COLOUR_USER_SAT] | colour_user[COLOUR_USER_HUE]) != 0u)
		w = WANT_CODES;
	if (mx.loaded == LOADED_REFUSED)
		w = WANT_OFF;
	if (w != WANT_OFF && form != mx.key.form) {
		if (mx.on != 0u && shown) {
			plan_as(WANT_OFF);
			return true;
		}
		off();
		mx.key.form = form;
		mx.rows = N;
	}
	plan_as(w);
	return false;
}

void colour_sathue_skip(void) BANKED
{
	plan_as(WANT_OFF);
}

uint8_t colour_sathue_prepare(void) BANKED
{
	if (mx.want == WANT_OFF)
		return COLOUR_MATRIX_READY;
	if (key_new()) {
		mx.loaded = LOADED_NOT;
		mx.rows = N;
	}
	if (mx.rows != 0u) {
		compute();
		return COLOUR_MATRIX_MORE;
	}
	if (mx.loaded != LOADED_NOT)
		return COLOUR_MATRIX_READY;
	if (mx.on != 0u)
		return COLOUR_MATRIX_BLANK;
	reg_clr(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_ENABLE_MASK);
	load();
	reg_set(CLK_DCLK_GATE1_REG, CLK_DCLK_GATE1_SRGB_CLKEN_MASK);
	/* refused: the plan again, the gains get the white back */
	return mx.loaded == LOADED_REFUSED ? COLOUR_MATRIX_MORE : COLOUR_MATRIX_READY;
}

void colour_sathue_load(void) BANKED
{
	load();
}

void colour_sathue_set(void) BANKED
{
	if (mx.want == WANT_OFF) {
		off();
		return;
	}
	if (mx.on == 0u)
		reg_fwr_name(COLOR_PROC_CTRL_SRGB_ENABLE, COLOR_PROC_CTRL_SRGB_ENABLE_ON);
	mx.on = 1u;
}

void colour_sathue_forget(void) BANKED
{
	off();
}

#endif /* SILMA_COLOUR_USER */
