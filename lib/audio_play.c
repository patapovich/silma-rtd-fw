// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Audio math of a playing image (spec/audio/README.md A4, A5, A12, C1); pure, lib/audio_play.h. */
#include "lib/audio_play.h"
#include "lib/audio.h"

/* the sum of AUDIO_LOOKS counts of 2 ms at each rate code, rounded (A4, A5) */
#define RATE_SUM(fs) \
	((uint16_t)(((fs) * AUDIO_LOOKS + (AUDIO_HZ_PER_COUNT >> 1)) / AUDIO_HZ_PER_COUNT))
static const uint16_t CODE rate_sum[AUDIO_CODE_TOP + 1u] = {
	0u,
	RATE_SUM(AUDIO_FS_32K),
	RATE_SUM(AUDIO_FS_44K1),
	RATE_SUM(AUDIO_FS_48K),
	RATE_SUM(AUDIO_FS_32K << 1),
	RATE_SUM(AUDIO_FS_44K1 << 1),
	RATE_SUM(AUDIO_FS_48K << 1),
	RATE_SUM(AUDIO_FS_32K << 2),
	RATE_SUM(AUDIO_FS_44K1 << 2),
	RATE_SUM(AUDIO_FS_48K << 2),
};

/*
 * a rate may be off by 1/32 (3.1 %): real sources are 0.1 % off, the
 * nearest two rates are 8 % apart, and the 34.2 kHz some starts send is 6.7 % above 32 kHz
 */
#define RATE_TOL_SHIFT 5u

/* a ramp has 512 steps, 64 dB in 1/8 dB; the wait ends at 400 ms */
#define WINDOW_MUL   25u /* window = 0.4 s x fs / 512 = (counts in 2 ms) x 25 / 64 */
#define WINDOW_SHIFT 6u  /* see WINDOW_MUL */
#define LOOKS_SHIFT  3u  /* log2 of AUDIO_LOOKS */
STATIC_ASSERT(AUDIO_LOOKS == 1u << LOOKS_SHIFT, "LOOKS_SHIFT is log2 of AUDIO_LOOKS");

/* the highest codes of the two lower DAC clock ranges, 64 kHz and 128 kHz */
#define CODE_64K  4u
#define CODE_128K 7u

/* 0x3FFF = 163 x 100 + 83, so vol x 0x3FFF / 100 needs 16 bits only */
#define VOL_STEP (AUDIO_DVC_TARGET / AUDIO_VOL_MAX)
#define VOL_REST (AUDIO_DVC_TARGET % AUDIO_VOL_MAX)

/**
 * audio_play_rate_fits() - do the sample counts agree with the rate code?
 * @code: rate code of the receiver (A4)
 * @sum: sum of AUDIO_LOOKS counts of the 2 ms window (A5)
 *
 * Return: true when the code names a rate and the sum is within 1/32 of that rate's
 */
bool audio_play_rate_fits(uint8_t code, uint16_t sum)
{
	uint16_t want;

	if (code == 0u || code > AUDIO_CODE_TOP)
		return false;
	want = rate_sum[code];
	if (sum > want)
		sum = (uint16_t)(sum - want);
	else
		sum = (uint16_t)(want - sum);
	return sum <= (uint16_t)(want >> RATE_TOL_SHIFT);
}

/**
 * audio_play_range() - DAC clock range of a rate code (A12)
 * @code: rate code
 *
 * Return: AUDIO_RANGE_*
 */
uint8_t audio_play_range(uint8_t code)
{
	if (code <= CODE_64K)
		return AUDIO_RANGE_LOW;
	if (code <= CODE_128K)
		return AUDIO_RANGE_MID;
	return AUDIO_RANGE_HIGH;
}

/**
 * audio_play_window() - zero-cross window of the volume block for a rate code (A14)
 * @code: rate code, 1 .. AUDIO_CODE_TOP
 *
 * A ramp step waits for a zero cross, at most this many samples: a full ramp ends within 400 ms at
 * every rate, also in silence.
 *
 * Return: window in samples
 */
uint8_t audio_play_window(uint8_t code)
{
	return (uint8_t)((uint16_t)((rate_sum[code] >> LOOKS_SHIFT) * WINDOW_MUL) >> WINDOW_SHIFT);
}

/**
 * audio_vol_target() - volume target of a volume (C1, linear)
 * @vol: 0-100; above 100 counts as 100
 *
 * Return: 0 .. AUDIO_DVC_TARGET
 */
uint16_t audio_vol_target(uint8_t vol)
{
	if (vol > AUDIO_VOL_MAX)
		vol = AUDIO_VOL_MAX;
	return (uint16_t)((uint16_t)(vol * VOL_STEP) +
			  (uint16_t)((uint16_t)(vol * VOL_REST) / AUDIO_VOL_MAX));
}
