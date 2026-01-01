// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: the deflate decoder of the installer (spec/update/package.md UP.P.DEFLATE),
 * loader only, written from RFC 1951. The window is the flash the installer has just programmed
 * (upd_out_copy()), so a match may reach the format's whole 32 KB back; XDATA holds the code
 * tables alone.
 *
 * A code table is the symbols in the order of their codes and the number of codes of each length
 * (RFC 1951 3.2.2: codes of one length are consecutive, a longer one begins after the shorter
 * ones). The decoder keeps the distance of the bits read so far from the first code of their
 * length: below the count of that length it is the place of the symbol. That costs some hundred
 * cycles a bit, so the next 8 bits of the stream look the symbol up in a table; only a longer code
 * goes on from there bit by bit.
 *
 * Internal RAM: the three bytes of the input, nothing else (as lib/upd_inst.c).
 */
#include "lib/upd.h"
#include "lib/upd_int.h"

/* 3.2.7: bits of the longest code, codes of each alphabet */
#define INF_BITS   15u
#define INF_LITS   288u /* with the two of the fixed code that no stream uses */
#define INF_DISTS  32u  /* likewise */
#define INF_LENS   19u
#define INF_LIT_N  257u /* fewest literal / length codes of a dynamic block */
#define INF_LIT_HI 286u /* most of them */
#define INF_DIS_HI 30u

/* 3.2.3: block types */
#define INF_RAW   0u
#define INF_FIXED 1u
#define INF_DYN   2u

/* 3.2.5: symbols of the literal / length alphabet */
#define INF_END      256u
#define INF_LEN_MIN  3u
#define INF_LEN_LAST 28u /* length symbol 285: 258 bytes, no extra bits */
#define INF_LEN_MAX  258u
#define INF_LEN_4    8u /* from this length symbol on four share a number of extra bits */
#define INF_DIST_2   4u /* from this distance symbol on two share one */
#define INF_LEN_TOP  4u /* the first of the four, and */
#define INF_DIST_TOP 2u /* the first of the two, before the extra bits */
#define INF_LOW2     3u /* which of the four */

/* 3.2.7: the code length alphabet above the lengths themselves */
#define INF_REP_LAST  16u /* the length before, 3 to 6 times, 2 bits */
#define INF_REP_Z3    17u /* zero, 3 to 10 times, 3 bits */
#define INF_REP_Z11   18u /* zero, 11 to 138 times, 7 bits */
#define INF_REP_MIN   3u  /* of the first two */
#define INF_LAST_BITS 2u
#define INF_Z3_BITS   3u
#define INF_Z11_MIN   11u
#define INF_Z11_BITS  7u

/* 3.2.3, 3.2.7: bits of the block type, and the head of a dynamic block: three counts */
#define INF_KIND_BITS  2u
#define INF_LITS_BITS  5u
#define INF_DISTS_BITS 5u
#define INF_LENS_BITS  4u
#define INF_LEN_N      4u  /* fewest lengths of the code length code */
#define INF_LEN_BITS   3u  /* bits of each */
#define INF_RAW_BITS   16u /* bits of a stored block's length */

/* 3.2.6: the fixed code: how many symbols in a row have which length */
#define FIX_1_N   144u
#define FIX_1_LEN 8u
#define FIX_2_N   112u
#define FIX_2_LEN 9u
#define FIX_3_N   24u
#define FIX_3_LEN 7u
#define FIX_4_N   8u
#define FIX_4_LEN 8u
#define FIX_D_LEN 5u
/* 3.2.7: the order in which a block gives the lengths of the code length codes */
#define INF_ORDER { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 }
/* (C type): bits of a byte */
#define BYTE_BITS 8u

/* The two code tables: codes of each length, and where the symbols of that length begin */
#define T_LIT  0u
#define T_DIST 1u
static uint16_t XDATA inf_cnt[2][INF_BITS + 1u];
static uint16_t XDATA inf_at[2][INF_BITS + 1u];
static uint16_t XDATA inf_sym[INF_LITS + INF_DISTS];
/* code lengths of the block's symbols: literal / length, then distance */
static uint8_t XDATA inf_len[INF_LITS + INF_DISTS];
/*
 * the same tables for codes of up to INF_Q bits, by the next INF_Q bits of the stream: the
 * bits of the code with Q_HIGH for a symbol from 256 on, and the symbol's low byte; for a longer
 * code 0 and how many codes the bits are behind the last one of INF_Q bits
 */
#define INF_Q  8u
#define Q_HIGH 0x80u
static uint8_t XDATA inf_q_len[2][1u << INF_Q];
static uint8_t XDATA inf_q_sym[2][1u << INF_Q];
/*
 * The input: the byte being taken apart, least significant bit first (the bits taken are shifted
 * out, zeros come in), its bits left, and the byte after it; inf_end once that one is not there.
 * The three bytes every symbol needs lie in internal RAM: the loader has it, no image links this
 * file
 */
static uint8_t DATA inf_byte;
static uint8_t DATA inf_left;
static uint8_t DATA inf_after;
static bool8_t XDATA inf_end;

static const uint8_t CODE inf_order[INF_LENS] = INF_ORDER;

/* 2^n, and 0 for 8: a product with it is a shift, which the MCU does in one step */
static const uint8_t CODE inf_pow[INF_Q + 1u] = { 1u << 0, 1u << 1, 1u << 2, 1u << 3, 1u << 4,
						  1u << 5, 1u << 6, 1u << 7, 0 };

/* go on to the next byte of the stream; upd_bad when there is none */
static void inf_step(void)
{
	if (inf_end)
		upd_bad = 1;
	inf_byte = inf_after;
	inf_left = BYTE_BITS;
	inf_after = 0;
	if (!upd_in_more())
		inf_end = 1;
	else
		inf_after = upd_in_get();
}

/* the next 8 bits of the stream, zeros behind its end */
static uint8_t inf_peek(void)
{
	return inf_byte | LO8((uint16_t)inf_after * inf_pow[inf_left]);
}

/* take @n bits (1 to 8) off the stream */
static void inf_skip(uint8_t n)
{
	static uint8_t XDATA k;

	k = n;
	if (k > inf_left) {
		k -= inf_left;
		inf_step();
	}
	inf_left -= k;
	inf_byte = HI8((uint16_t)inf_byte * inf_pow[BYTE_BITS - k]);
}

/* a number of @n bits, at most 8, least significant bit first (RFC 1951 3.1.1) */
static uint8_t inf_bits(uint8_t n)
{
	static uint8_t XDATA v;

	if (!n)
		return 0;
	v = inf_peek() & (uint8_t)(inf_pow[n] - 1u);
	inf_skip(n);
	return v;
}

/* the same of up to 16 bits */
static uint16_t inf_wide(uint8_t n)
{
	static uint8_t XDATA lo;

	if (n <= BYTE_BITS)
		return inf_bits(n);
	lo = inf_bits(BYTE_BITS);
	return U16(inf_bits(n - BYTE_BITS), lo);
}

/* the low INF_Q bits of a code of @k bits as they come: its first bit is the lowest */
static uint8_t inf_turn(uint8_t code, uint8_t k)
{
	uint8_t at = 0;

	while (k--) {
		at = (uint8_t)(at << 1) | (code & 1u);
		code >>= 1;
	}
	return at;
}

/* the table of the short codes of code table @t, and where a longer one goes on */
static void inf_quick(uint8_t t)
{
	static uint16_t XDATA code;
	static uint16_t XDATA i;
	static uint16_t XDATA at;
	static uint16_t XDATA s;
	static uint8_t XDATA k;
	static uint8_t XDATA tab;

	tab = t;
	code = 0;
	for (k = 1; k <= INF_Q; k++) {
		code <<= 1;
		for (i = 0; i < inf_cnt[tab][k]; i++) {
			s = inf_sym[inf_at[tab][k] + i];
			/* the bits behind the code may be anything */
			for (at = inf_turn(LO8(code), k); at < 1u << INF_Q; at += 1u << k) {
				inf_q_len[tab][at] = HI8(s) ? k | Q_HIGH : k;
				inf_q_sym[tab][at] = LO8(s);
			}
			code++;
		}
	}
	for (i = 0; code < 1u << INF_Q; i++) {
		at = inf_turn(LO8(code), INF_Q);
		inf_q_len[tab][at] = 0;
		inf_q_sym[tab][at] = LO8(i);
		code++;
	}
}

/*
 * make code table @t of the @n symbols whose lengths begin at inf_len[@from]; 0 when the lengths
 * are no code: more codes than the bits can tell apart, or fewer, but for one code alone or none
 */
static bool8_t inf_table(uint8_t t, uint16_t from, uint16_t n)
{
	static uint16_t XDATA next[INF_BITS + 1u];
	static uint16_t XDATA room;
	static uint16_t XDATA at;
	static uint16_t XDATA used;
	static const uint8_t XDATA *XDATA len;
	static uint8_t XDATA tab;
	uint16_t s;
	uint8_t k;

	tab = t;
	len = &inf_len[from];
	for (k = 0; k <= INF_BITS; k++)
		inf_cnt[tab][k] = 0;
	for (s = 0; s < n; s++) {
		k = len[s];
		inf_cnt[tab][k]++;
	}
	room = 1;
	at = tab == T_LIT ? 0u : INF_LITS;
	used = 0;
	for (k = 1; k <= INF_BITS; k++) {
		room <<= 1;
		if (inf_cnt[tab][k] > room)
			return 0;
		room -= inf_cnt[tab][k];
		used += inf_cnt[tab][k];
		next[k] = at;
		inf_at[tab][k] = at;
		at += inf_cnt[tab][k];
	}
	if (room && used > 1u)
		return 0;
	for (s = 0; s < n; s++) {
		k = len[s];
		if (k) {
			inf_sym[next[k]] = s;
			next[k]++;
		}
	}
	inf_quick(tab);
	return 1;
}

/*
 * the symbol of table @t whose code goes on behind INF_Q bits, which are @first codes after the
 * last one of that length; upd_bad when the bits are no code of the table
 */
static uint16_t inf_search(uint8_t t, uint8_t first)
{
	static uint16_t XDATA code;
	static uint8_t XDATA tab;
	static uint8_t XDATA k;

	tab = t;
	code = first;
	for (k = INF_Q + 1u; k <= INF_BITS && !upd_bad; k++) {
		code <<= 1;
		code |= inf_bits(1);
		if (code < inf_cnt[tab][k])
			return inf_sym[inf_at[tab][k] + code];
		code -= inf_cnt[tab][k];
	}
	upd_bad = 1;
	return INF_END;
}

/* the next symbol of table @t */
static uint16_t inf_next(uint8_t t)
{
	static uint8_t XDATA tab;
	static uint8_t XDATA at;
	static uint8_t XDATA n;

	tab = t;
	at = inf_peek();
	n = inf_q_len[tab][at];
	if (!n) {
		inf_skip(INF_Q);
		return inf_search(tab, inf_q_sym[tab][at]);
	}
	inf_skip(n & (uint8_t)~Q_HIGH);
	return U16(n & Q_HIGH ? 1u : 0u, inf_q_sym[tab][at]);
}

/* bytes of the match of length symbol @s, counted from the first one (RFC 1951 3.2.5) */
static uint16_t inf_match_len(uint8_t s)
{
	static uint8_t XDATA e;
	static uint16_t XDATA base;

	if (s < INF_LEN_4)
		return s + INF_LEN_MIN;
	if (s == INF_LEN_LAST)
		return INF_LEN_MAX;
	/* from symbol 8 on four symbols share a number of extra bits */
	e = (uint8_t)((s >> 2) - 1u);
	base = (uint16_t)(INF_LEN_TOP + (s & INF_LOW2)) << e;
	return base + INF_LEN_MIN + inf_bits(e);
}

/* how far back the match of distance symbol @s begins (RFC 1951 3.2.5) */
static uint16_t inf_match_dist(uint8_t s)
{
	static uint8_t XDATA e;
	static uint16_t XDATA base;

	if (s < INF_DIST_2)
		return s + 1u;
	/* from symbol 4 on two symbols share a number of extra bits */
	e = (uint8_t)((s >> 1) - 1u);
	base = (uint16_t)(INF_DIST_TOP + (s & 1u)) << e;
	return base + 1u + inf_wide(e);
}

/* the symbols of a block up to its end, with the tables made before */
static void inf_block(void)
{
	static uint16_t XDATA s;
	static uint16_t XDATA len;

	while (!upd_bad) {
		s = inf_next(T_LIT);
		if (s == INF_END)
			return;
		if (s < INF_END) {
			if (upd_out_n == upd_reck.raw)
				break;
			upd_out_put(LO8(s));
			continue;
		}
		s -= INF_END + 1u;
		if (s > INF_LEN_LAST)
			break;
		len = inf_match_len(LO8(s));
		s = inf_next(T_DIST);
		if (s >= INF_DIS_HI)
			break;
		upd_out_copy(inf_match_dist(LO8(s)), len);
	}
	upd_bad = 1;
}

/* a stored block: its length twice, the second time inverted, then the bytes */
static void inf_raw(void)
{
	static uint16_t XDATA n;

	if (inf_left)
		inf_skip(inf_left); /* the rest of the byte is not used */
	n = inf_wide(INF_RAW_BITS);
	if (inf_wide(INF_RAW_BITS) != (uint16_t)~n || n > upd_reck.raw - upd_out_n) {
		upd_bad = 1;
		return;
	}
	while (n && !upd_bad) {
		upd_out_put(inf_bits(BYTE_BITS));
		n--;
	}
}

/* @n times the length @v from inf_len[@at] on */
static void inf_fill(uint16_t at, uint16_t n, uint8_t v)
{
	while (n--)
		inf_len[at++] = v;
}

/* the tables of the fixed code (RFC 1951 3.2.6) */
static bool8_t inf_fixed(void)
{
	inf_fill(0, FIX_1_N, FIX_1_LEN);
	inf_fill(FIX_1_N, FIX_2_N, FIX_2_LEN);
	inf_fill(FIX_1_N + FIX_2_N, FIX_3_N, FIX_3_LEN);
	inf_fill(FIX_1_N + FIX_2_N + FIX_3_N, FIX_4_N, FIX_4_LEN);
	inf_fill(INF_LITS, INF_DISTS, FIX_D_LEN);
	if (!inf_table(T_LIT, 0, INF_LITS))
		return 0;
	return inf_table(T_DIST, INF_LITS, INF_DISTS);
}

/* the tables a block brings with it (RFC 1951 3.2.7) */
static bool8_t inf_dynamic(void)
{
	static uint16_t XDATA lits;
	static uint16_t XDATA all;
	static uint16_t XDATA at;
	static uint16_t XDATA n;
	static uint8_t XDATA i;
	static uint8_t XDATA s;
	static uint8_t XDATA last;

	lits = inf_bits(INF_LITS_BITS) + INF_LIT_N;
	all = inf_bits(INF_DISTS_BITS) + 1u;
	n = inf_bits(INF_LENS_BITS) + INF_LEN_N;
	if (lits > INF_LIT_HI || all > INF_DIS_HI)
		return 0;
	all += lits;
	inf_fill(0, INF_LENS, 0);
	for (i = 0; i < LO8(n); i++)
		inf_len[inf_order[i]] = inf_bits(INF_LEN_BITS);
	if (!inf_table(T_LIT, 0, INF_LENS))
		return 0;
	last = 0;
	for (at = 0; at < all; at += n) {
		s = LO8(inf_next(T_LIT));
		if (upd_bad)
			return 0;
		n = 1;
		if (s < INF_REP_LAST) {
			last = s;
		} else if (s == INF_REP_LAST) {
			if (!at)
				return 0;
			n = inf_bits(INF_LAST_BITS) + INF_REP_MIN;
		} else {
			last = 0;
			n = s == INF_REP_Z3 ? inf_bits(INF_Z3_BITS) + INF_REP_MIN :
					      inf_bits(INF_Z11_BITS) + INF_Z11_MIN;
		}
		if (n > all - at)
			return 0;
		inf_fill(at, n, last);
	}
	/* a block without a code for its end never ends */
	if (!inf_len[INF_END] || !inf_table(T_LIT, 0, lits))
		return 0;
	return inf_table(T_DIST, lits, all - lits);
}

void upd_inflate(void)
{
	static uint8_t XDATA final;
	static uint8_t XDATA kind;
	static bool8_t XDATA ok;

	inf_end = 0;
	inf_after = 0;
	inf_step(); /* the first byte is the one after now, the next step takes it */
	inf_left = 0;
	do {
		final = inf_bits(1);
		kind = inf_bits(INF_KIND_BITS);
		if (kind == INF_RAW) {
			inf_raw();
			continue;
		}
		ok = 0;
		if (kind == INF_FIXED)
			ok = inf_fixed();
		else if (kind == INF_DYN)
			ok = inf_dynamic();
		if (ok)
			inf_block();
		else
			upd_bad = 1;
	} while (!final && !upd_bad);
	if (!inf_end)
		upd_bad = 1; /* a byte behind the stream */
}
