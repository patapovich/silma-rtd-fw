// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/edid_feat with the board's real table and audio blocks: a sink's view of the
 * result. The base block is unchanged; the extension is walked block by block: the
 * same blocks as before in the same order plus one LPCM audio block and one speaker block, the
 * timings unchanged behind them, the flags byte with basic audio, room left for the checksum.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "lib/edid_feat.h"
#include "tests/host/expect.h"

#define CTA_TAG(b) ((b) >> 5)
#define CTA_LEN(b) ((b) & 0x1Fu)

static uint8_t out[EDID_SIZE];

/* the copy loop of ip/ddc/ddc_feat.c, with the checksum of each block */
static void build(void)
{
	uint8_t sum = 0;
	unsigned int i;

	for (i = 0; i < EDID_SIZE; i++) {
		if (i == EDID_CTA_AT)
			sum = 0;
		out[i] = i == EDID_CTA_SUM_AT ?
				 (uint8_t)(0u - sum) :
				 edid_feat_byte(board_edid, &board_edid_audio, (uint8_t)i);
		sum = (uint8_t)(sum + out[i]);
	}
	EXPECT(sum == 0u, "extension checksum %02X", sum);
}

static void test_base(void)
{
	EXPECT(memcmp(out, board_edid, EDID_CTA_AT) == 0, "base block changed");
}

static void test_blocks(void)
{
	const uint8_t *old = board_edid + EDID_CTA_AT;
	const uint8_t *new = out + EDID_CTA_AT;
	unsigned int n = 4;
	unsigned int o = 4;
	unsigned int audio = 0;
	unsigned int speaker = 0;

	while (n < new[2]) {
		unsigned int len = 1u + CTA_LEN(new[n]);

		if (CTA_TAG(new[n]) == 1u) {
			static const uint8_t sad[] = { 0x09, 0x07, 0x07 };

			audio++;
			EXPECT(len == 4u && memcmp(new + n + 1, sad, sizeof(sad)) == 0,
			       "LPCM 2 channels, 32 / 44.1 / 48 kHz, 16 / 20 / 24 bit");
		} else if (CTA_TAG(new[n]) == 4u) {
			speaker++;
			EXPECT(len == 4u && new[n + 1] == 1u && new[n + 2] == 0u &&
				       new[n + 3] == 0u,
			       "front left / right");
		} else {
			EXPECT(o < old[2] && memcmp(new + n, old + o, len) == 0,
			       "block at %u is the old one at %u", n, o);
			o += len;
		}
		n += len;
	}
	EXPECT(n == new[2] && o == old[2], "blocks end at the timings: %u / %u", n, o);
	EXPECT(audio == 1u && speaker == 1u, "%u audio, %u speaker blocks", audio, speaker);
	EXPECT(new[3] == (old[3] | 0x40u) && (old[3] & 0x40u) == 0u, "flags %02X", new[3]);
	EXPECT(memcmp(new + n, old + o, 127u - n) == 0, "timings and padding moved as they were");
	for (; o < 127u; o++) {
		if (o >= 127u - board_edid_audio.len)
			EXPECT(old[o] == 0u, "byte %02X of the table was lost", o);
	}
}

int main(void)
{
	build();
	test_base();
	test_blocks();
	return expect_summary("test_edid_feat");
}
