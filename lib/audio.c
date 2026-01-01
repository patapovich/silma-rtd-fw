// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Audio math (design:audio, spec/audio/README.md A4-A6, A12, C1); pure, see lib/audio.h. */
#include "lib/audio.h"

/**
 * audio_fs_hz() - sample rate of a receiver rate code (spec/audio/README.md A4)
 * @code: rate code, 1 .. AUDIO_CODE_MAX
 *
 * Return: fs in Hz; 0 for code 0 (no audio) and for a code above AUDIO_CODE_MAX
 */
uint32_t audio_fs_hz(uint8_t code)
{
	uint32_t base;
	uint8_t i;

	if (code == 0u || code > AUDIO_CODE_MAX)
		return 0ul;
	i = (uint8_t)(code - 1u);
	switch (i % AUDIO_FS_BASES) {
	case 0u:
		base = AUDIO_FS_32K;
		break;
	case 1u:
		base = AUDIO_FS_44K1;
		break;
	default:
		base = AUDIO_FS_48K;
		break;
	}
	return base << (i / AUDIO_FS_BASES);
}

/**
 * audio_fs_from_count() - sample rate from the 2 ms sample count (A5, belief OF-AUD-COUNT)
 * @count: samples in the 2 ms window
 *
 * Return: fs in Hz
 */
uint32_t audio_fs_from_count(uint16_t count)
{
	return (uint32_t)count * AUDIO_HZ_PER_COUNT;
}

/**
 * audio_fs_count_ok() - does the 2 ms count agree with the rate code?
 * @code: rate code (A4)
 * @count: samples in the 2 ms window (A5)
 *
 * Samples come in packets of up to four, so a window can miss or gain a part of a packet at its
 * ends: single windows of a steady 48 kHz stream count 95-98. The bound stays
 * below half the distance of the nearest two rates (44.1 and 48 kHz: 88 and 96).
 *
 * Return: true when the code names a rate and the count is within AUDIO_COUNT_TOL of fs x window
 */
bool audio_fs_count_ok(uint8_t code, uint16_t count)
{
	uint32_t fs = audio_fs_hz(code);
	uint32_t got = audio_fs_from_count(count);

	if (fs == 0ul)
		return false;
	if (got > fs)
		return got - fs <= AUDIO_COUNT_TOL * AUDIO_HZ_PER_COUNT;
	return fs - got <= AUDIO_COUNT_TOL * AUDIO_HZ_PER_COUNT;
}

/**
 * audio_muldiv() - floor(a x b / c) without a 64-bit type
 * @a: factor
 * @b: factor
 * @c: divisor, not 0
 *
 * Shift-and-subtract long division of the 64-bit product held as two 32-bit halves. The caller
 * keeps the quotient below 2^32 (the CTS is a 20-bit field, A6).
 *
 * Return: the quotient's low 32 bits; 0 when @c is 0
 */
uint32_t audio_muldiv(uint32_t a, uint32_t b, uint32_t c)
{
	uint32_t hi = 0ul, lo = 0ul, q = 0ul, r = 0ul;
	uint8_t i;

	if (c == 0ul)
		return 0ul;
	/* product: hi:lo = a x b, by bits of b */
	for (i = 0u; i < 32u; i++) {
		hi = (hi << 1) | (lo >> 31);
		lo <<= 1;
		if (b & 0x80000000ul) {
			lo += a;
			if (lo < a)
				hi++;
		}
		b <<= 1;
	}
	/* quotient: one bit of hi:lo per step, remainder below c */
	for (i = 0u; i < 64u; i++) {
		uint8_t top = (uint8_t)(r >> 31);

		r = (r << 1) | (hi >> 31);
		hi = (hi << 1) | (lo >> 31);
		lo <<= 1;
		q <<= 1;
		if (top || r >= c) {
			r -= c;
			q |= 1ul;
		}
	}
	return q;
}

/**
 * audio_cts_expect() - CTS a source sends for a TMDS clock, N and fs (A6)
 * @tmds_khz: TMDS character clock in kHz
 * @n: N of the stream
 * @fs_hz: sample rate in Hz, not 0
 *
 * CTS = f_TMDS x N / (128 x fs), with f_TMDS in kHz: x 1000.
 *
 * Return: expected CTS, rounded down; 0 when @fs_hz is 0
 */
uint32_t audio_cts_expect(uint32_t tmds_khz, uint32_t n, uint32_t fs_hz)
{
	return audio_muldiv(tmds_khz * AUDIO_MS_PER_S, n, AUDIO_ACR_FS_MUL * fs_hz);
}

/**
 * audio_cts_ok() - does a measured CTS fit the TMDS clock?
 * @cts: CTS read from the receiver
 * @tmds_khz: TMDS clock measured by the receiver, kHz
 * @step_khz: measuring step of that clock (the clock is known only within one step)
 * @n: N read from the receiver
 * @fs_hz: sample rate of the rate code
 *
 * The bound is AUDIO_CTS_TOL plus the CTS of one measuring step, rounded up.
 *
 * Return: true when @cts is within the bound of the expected CTS
 */
bool audio_cts_ok(uint32_t cts, uint32_t tmds_khz, uint32_t step_khz, uint32_t n, uint32_t fs_hz)
{
	uint32_t want, tol;

	if (fs_hz == 0ul || n == 0ul || tmds_khz == 0ul)
		return false;
	want = audio_cts_expect(tmds_khz, n, fs_hz);
	tol = AUDIO_CTS_TOL + audio_cts_expect(step_khz, n, fs_hz) + 1ul;
	if (cts > want)
		return cts - want <= tol;
	return want - cts <= tol;
}

/**
 * audio_dac_clk_range() - DAC clock range of a sample rate (A12)
 * @fs_hz: sample rate in Hz
 *
 * Return: AUDIO_DAC_CLK_*
 */
uint8_t audio_dac_clk_range(uint32_t fs_hz)
{
	if (fs_hz <= AUDIO_DAC_CLK_LOW_MAX)
		return AUDIO_DAC_CLK_LOW;
	if (fs_hz <= AUDIO_DAC_CLK_MID_MAX)
		return AUDIO_DAC_CLK_MID;
	return AUDIO_DAC_CLK_HIGH;
}

/**
 * audio_vol_target() - DVC target of a volume (C1, linear)
 * @vol: 0-100; above 100 counts as 100
 *
 * Return: 0 .. AUDIO_DVC_TARGET
 */
uint16_t audio_vol_target(uint8_t vol)
{
	if (vol > AUDIO_VOL_MAX)
		vol = AUDIO_VOL_MAX;
	return (uint16_t)(((uint32_t)vol * AUDIO_DVC_TARGET) / AUDIO_VOL_MAX);
}
