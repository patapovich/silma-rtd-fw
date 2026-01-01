// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/audio: every rate code (spec/audio/README.md A4), the 2 ms count and its +-3
 * bound (A5), audio_muldiv() against 64-bit arithmetic, the expected CTS of the standard's
 * recommended N at common TMDS clocks (A6), the CTS bound with the clock's measuring
 * step, the DAC clock range (A12) and the volume law (C1).
 */
#include <stdint.h>
#include <stdio.h>

#include "lib/audio.h"
#include "tests/host/expect.h"

#define EXPECT_EQ(a, b)                                                       \
	do {                                                                  \
		unsigned long got_ = (unsigned long)(a);                      \
		unsigned long want_ = (unsigned long)(b);                     \
		EXPECT(got_ == want_, "%s = %lu, want %lu", #a, got_, want_); \
	} while (0)

static void test_codes(void)
{
	static const uint32_t want[] = { 0,     32000, 44100,  48000,  64000,
					 88200, 96000, 128000, 176400, 192000 };
	unsigned int c;

	for (c = 0; c < ARRAY_LEN(want); c++)
		EXPECT_EQ(audio_fs_hz((uint8_t)c), want[c]);
	EXPECT_EQ(audio_fs_hz(10u), 0u);
	EXPECT_EQ(audio_fs_hz(0xFFu), 0u);
}

static void test_count(void)
{
	uint16_t n;

	/* fs x 2 ms: 64 / 88 / 96 samples (88.2 rounds either way) */
	EXPECT_EQ(audio_fs_from_count(96u), 48000u);
	EXPECT(audio_fs_count_ok(1u, 64u), "32 kHz, 64");
	EXPECT(audio_fs_count_ok(2u, 88u), "44.1 kHz, 88");
	EXPECT(audio_fs_count_ok(2u, 89u), "44.1 kHz, 89");
	EXPECT(audio_fs_count_ok(3u, 93u) && audio_fs_count_ok(3u, 99u), "48 kHz +-3");
	EXPECT(!audio_fs_count_ok(3u, 92u) && !audio_fs_count_ok(3u, 100u), "48 kHz +-4 refused");
	/* no count agrees with both codes of the nearest two rates */
	for (n = 0u; n < 200u; n++)
		EXPECT(!audio_fs_count_ok(2u, n) || !audio_fs_count_ok(3u, n),
		       "44.1 and 48 kHz, %u", n);
	EXPECT(!audio_fs_count_ok(3u, 88u), "48 kHz code, 44.1 kHz count");
	EXPECT(audio_fs_count_ok(9u, 384u), "192 kHz, 384");
	EXPECT(!audio_fs_count_ok(0u, 0u), "no audio");
}

static void test_muldiv(void)
{
	static const uint32_t v[] = {
		0u, 1u, 3u, 127u, 6144u, 148500000u, 0x7FFFFFFFu, 0xFFFFFFFFu
	};
	unsigned int i, j, k;

	for (i = 0; i < 8u; i++)
		for (j = 0; j < 8u; j++)
			for (k = 1; k < 8u; k++) {
				uint64_t q = (uint64_t)v[i] * v[j] / v[k];

				if (q > 0xFFFFFFFFull)
					continue;
				EXPECT(audio_muldiv(v[i], v[j], v[k]) == (uint32_t)q,
				       "muldiv %u %u %u", (unsigned int)v[i], (unsigned int)v[j],
				       (unsigned int)v[k]);
			}
	EXPECT_EQ(audio_muldiv(5u, 7u, 0u), 0u);
}

static void test_cts(void)
{
	/* HDMI-1.4b recommended N and CTS: 25.2 MHz, 74.25 MHz, 148.5 MHz */
	EXPECT_EQ(audio_cts_expect(25200u, 4096u, 32000u), 25200u);
	EXPECT_EQ(audio_cts_expect(25200u, 6272u, 44100u), 28000u);
	EXPECT_EQ(audio_cts_expect(25200u, 6144u, 48000u), 25200u);
	EXPECT_EQ(audio_cts_expect(74250u, 6272u, 44100u), 82500u);
	EXPECT_EQ(audio_cts_expect(74250u, 6144u, 48000u), 74250u);
	EXPECT_EQ(audio_cts_expect(148500u, 6144u, 48000u), 148500u);
	EXPECT_EQ(audio_cts_expect(148500u, 24576u, 192000u), 148500u);
	EXPECT_EQ(audio_cts_expect(148500u, 6144u, 0u), 0u);
	/* bound: the CTS of one measuring step + 1 + AUDIO_CTS_TOL (1 kHz step: 3 counts) */
	EXPECT(audio_cts_ok(148500u, 148500u, 1u, 6144u, 48000u), "exact");
	EXPECT(audio_cts_ok(148503u, 148500u, 1u, 6144u, 48000u), "+3 at 1 kHz = 1 count");
	EXPECT(!audio_cts_ok(148504u, 148500u, 1u, 6144u, 48000u), "+4 refused");
	EXPECT(audio_cts_ok(148497u, 148500u, 1u, 6144u, 48000u), "-3 kept");
	EXPECT(!audio_cts_ok(148496u, 148500u, 1u, 6144u, 48000u), "-4 refused");
	EXPECT(!audio_cts_ok(74250u, 148500u, 1u, 6144u, 48000u), "half the clock refused");
	EXPECT(!audio_cts_ok(148500u, 148500u, 1u, 0u, 48000u), "N 0 refused");
	EXPECT(!audio_cts_ok(148500u, 148500u, 1u, 6144u, 0u), "fs 0 refused");
	EXPECT(!audio_cts_ok(0u, 0u, 1u, 6144u, 48000u), "TMDS clock 0 refused");
	/*
	 * a measured clock with a 27 kHz step (the receiver's clock detector): the step's CTS is
	 * allowed
	 */
	EXPECT(audio_cts_ok(148500u, 148473u, 27u, 6144u, 48000u),
	       "-27 kHz within one 27 kHz step");
	EXPECT(!audio_cts_ok(148500u, 148473u, 1u, 6144u, 48000u),
	       "-27 kHz refused with a 1 kHz step");
	EXPECT(!audio_cts_ok(148500u, 148440u, 27u, 6144u, 48000u),
	       "-60 kHz refused with a 27 kHz step");
}

static void test_dac_and_vol(void)
{
	EXPECT_EQ(audio_dac_clk_range(48000u), AUDIO_DAC_CLK_LOW);
	EXPECT_EQ(audio_dac_clk_range(64000u), AUDIO_DAC_CLK_LOW);
	EXPECT_EQ(audio_dac_clk_range(88200u), AUDIO_DAC_CLK_MID);
	EXPECT_EQ(audio_dac_clk_range(128000u), AUDIO_DAC_CLK_MID);
	EXPECT_EQ(audio_dac_clk_range(176400u), AUDIO_DAC_CLK_HIGH);
	EXPECT_EQ(audio_vol_target(0u), 0u);
	EXPECT_EQ(audio_vol_target(50u), 0x1FFFu);
	EXPECT_EQ(audio_vol_target(100u), 0x3FFFu);
	EXPECT_EQ(audio_vol_target(200u), 0x3FFFu);
}

int main(void)
{
	test_codes();
	test_count();
	test_muldiv();
	test_cts();
	test_dac_and_vol();
	return expect_summary("test_audio");
}
