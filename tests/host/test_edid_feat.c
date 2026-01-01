// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/edid_feat with the board's real table, audio and HDR blocks: a sink's view of
 * the result. The base block is unchanged; the extension is walked block by block: the
 * same blocks as before in the same order plus those of each feature set, the
 * timings unchanged behind them, the flags byte with basic audio, room left for the checksum.
 * With SILMA_FRAMEMEM: the table of a silent board, whose AMD VRR block names the range that the
 * display follows in the preferred timing (design:vrr).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "lib/edid_feat.h"
#if SILMA_FRAMEMEM
#include "panel_policy.h"
#endif
#include "tests/host/expect.h"

#define CTA_TAG(b) ((b) >> 5)
#define CTA_LEN(b) ((b) & 0x1Fu)

#if SILMA_FRAMEMEM
#define SILENT 1
#else
#define SILENT 0
#endif

static uint8_t out[EDID_SIZE];

/* the copy loop of ip/ddc/ddc_feat.c, with the checksum of each block */
static void build(uint8_t feat)
{
	uint8_t sum = 0;
	unsigned int i;

	for (i = 0; i < EDID_SIZE; i++) {
		if (i == EDID_CTA_AT)
			sum = 0;
		out[i] = i == EDID_CTA_SUM_AT ?
				 (uint8_t)(0u - sum) :
				 edid_feat_byte(board_edid, board_edid_feat, feat, (uint8_t)i);
		sum = (uint8_t)(sum + out[i]);
	}
	EXPECT(sum == 0u, "extension checksum %02X", sum);
}

static void test_base(void)
{
	EXPECT(memcmp(out, board_edid, EDID_CTA_AT) == 0, "base block changed");
}

static void test_blocks(uint8_t feat)
{
	const uint8_t *old = board_edid + EDID_CTA_AT;
	const uint8_t *new = out + EDID_CTA_AT;
	unsigned int n = 4;
	unsigned int o = 4;
	unsigned int audio = 0;
	unsigned int speaker = 0;
	unsigned int hdr = 0;
	unsigned int deep = 0;
	unsigned int o_end;
	unsigned int amd = 0;
	const struct edid_feat *vrr = &board_edid_feat[2]; /* EDID_FEAT_VRR */
	unsigned int colour = 0;
	static const uint8_t light[] = { 0x2C, 0x2C, 0x53 };
	unsigned int on = (feat & EDID_FEAT_AUDIO) != 0u && !SILENT ? 1u : 0u;
	unsigned int hon = (feat & EDID_FEAT_HDR) ? 1u : 0u;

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
		} else if (CTA_TAG(new[n]) == 7u && new[n + 1] == 6u) {
			/*
			 * SDR gamma, PQ, HLG; static metadata type 1; of a measured panel the
			 * light: here 129.7 cd/m2 twice and 0.137
			 */
			hdr++;
			EXPECT((len == 4u || (len == 7u && memcmp(new + n + 4, light, 3) == 0)) &&
				       new[n + 2] == 0x0Du && new[n + 3] == 0x01u,
			       "HDR static metadata");
		} else if (CTA_TAG(new[n]) == 7u && new[n + 1] == 5u) {
			colour++;
			EXPECT(len == 4u && new[n + 2] == 0xC0u && new[n + 3] == 0x00u,
			       "colorimetry: BT.2020 RGB and YCbCr");
		} else if (vrr->len != 0u && len == vrr->len &&
			   memcmp(new + n, vrr->blk, len) == 0) {
			amd++;
		} else {
			/* byte 6 of the HDMI block, bits 4, 5: 30, 36 bits */
			if (CTA_TAG(new[n]) == 3u && new[n + 1] == 0x03u && len > 6u)
				deep += new[n + 6] == 0x30u ? 1u : 0x100u;
			EXPECT(o < old[2] && memcmp(new + n, old + o, len) == 0,
			       "block at %u is the old one at %u", n, o);
			o += len;
		}
		n += len;
	}
	EXPECT(n == new[2] && o == old[2], "blocks end at the timings: %u / %u", n, o);
	EXPECT(amd == ((feat & EDID_FEAT_VRR) != 0u && vrr->len != 0u ? 1u : 0u),
	       "set %u: %u AMD VRR blocks", feat, amd);
	EXPECT(audio == on && speaker == on && hdr == hon && colour == hon,
	       "set %u: %u audio, %u speaker, %u HDR, %u colorimetry blocks", feat, audio, speaker,
	       hdr, colour);
	/* with every set, but not on the silent board: its receiver refuses them */
	EXPECT(deep == (SILENT ? 0x100u : 1u), "set %u: HDMI block with 30 and 36 bits: %X", feat,
	       deep);
	/* YCbCr 4:4:4 and 4:2:2 come with HDR alone (design:ycc) */
	EXPECT(new[3] == (old[3] | (on != 0u ? 0x40u : 0u) | (hon != 0u ? 0x30u : 0u)) &&
		       (old[3] & 0x70u) == 0u,
	       "flags %02X", new[3]);
	EXPECT(memcmp(new + n, old + o, 127u - n) == 0, "timings and padding moved as they were");
	o_end = o;
	for (; o < 127u; o++) {
		if (o >= 127u - (n - o_end))
			EXPECT(old[o] == 0u, "byte %02X of the table was lost", o);
	}
}

/* the size in a detailed timing @d is that of its picture (7.2.2), to one mm */
static void test_size(unsigned int feat, const uint8_t *d)
{
	int ha = d[2] + ((d[4] & 0xF0) << 4);
	int va = d[5] + ((d[7] & 0xF0) << 4);
	int hm = d[12] + ((d[14] & 0xF0) << 4);
	int vm = d[13] + ((d[14] & 0x0F) << 8);

	if (d[0] == 0u && d[1] == 0u)
		return;
	EXPECT(abs(hm * va - vm * ha) <= ha, "set %u: %dx%d as %d x %d mm", feat, ha, va, hm, vm);
}

/*
 * What HDMI 1.4 and CTA-861-F ask of every set of blocks ("shall"; spec/video/hdmi_std.md): the
 * HDMI block in the first extension, 36 bits with any deep colour, a clock limit, both
 * forms of YCbCr or none, basic audio with any audio, the underscan bit, the formats every display
 * takes
 */
static void test_standard(unsigned int feat)
{
	static const uint8_t must[] = { 2u, 17u }; /* 480p and 576p, 4:3 first on this panel */
	const uint8_t *x = out + EDID_CTA_AT;
	unsigned int hdmi = 0, caps = 0, audio = 0, n, i, k;

	EXPECT(x[0] == 2u && x[1] == 3u && out[0x12] == 1u && out[0x13] == 3u, "%s",
	       "EDID 1.3 with a CTA extension 3");
	EXPECT((x[3] & 0x80u) != 0u, "set %u: computers' formats are shown whole", feat);
	EXPECT((x[3] & 0x30u) == 0u || (x[3] & 0x30u) == 0x30u, "set %u: YCbCr", feat);
	for (n = 4; n < x[2]; n += 1u + CTA_LEN(x[n])) {
		if (CTA_TAG(x[n]) == 1u)
			audio++;
		if (CTA_TAG(x[n]) == 7u && x[n + 1] == 0u) {
			caps++;
			EXPECT(x[n + 2] == 0xCAu, "set %u: video capability %02X", feat, x[n + 2]);
		}
		if (CTA_TAG(x[n]) == 3u && x[n + 1] == 3u && x[n + 2] == 0x0Cu && x[n + 3] == 0u) {
			hdmi++;
			EXPECT(x[n + 4] == 0x10u && x[n + 5] == 0u, "set %u: address", feat);
			EXPECT((x[n + 6] & 0x70u) == 0u ||
				       ((x[n + 6] & 0x20u) != 0u && x[n + 7] != 0u),
			       "set %u: deep colour without 36 bits: %02X", feat, x[n + 6]);
			EXPECT(x[n + 7] > 33u, "set %u: clock limit %u", feat, x[n + 7]);
		}
		if (CTA_TAG(x[n]) != 2u)
			continue;
		for (k = 0; k < sizeof(must); k++) {
			for (i = 1; i < CTA_LEN(x[n]) && x[n + i] != must[k]; i++)
				;
			EXPECT(x[n + i] == must[k] && x[n + i + 1] == must[k] + 1u,
			       "set %u: VIC %u, then 16:9", feat, must[k]);
		}
	}
	EXPECT(hdmi == 1u && caps == 1u, "set %u: %u HDMI, %u capability blocks", feat, hdmi, caps);
	EXPECT((audio != 0u) == ((x[3] & 0x40u) != 0u), "set %u: basic audio", feat);
	test_size(feat, out + 54);
	test_size(feat, out + 72);
	for (; n + 18u <= 127u; n += 18u)
		test_size(feat, x + n);
}

#if SILMA_FRAMEMEM
/* 1: the display follows a source at @hz with the line rate @line and @active lines of picture */
static int followed(uint32_t hz, uint32_t line, uint32_t active)
{
	uint32_t lines = line / hz;

	return lines >= PANEL_POLICY_DV_MIN_FULL &&
	       (lines - active) * 1000000u <= PANEL_POLICY_FOLLOW_VBLANK_MAX_US * line;
}

/* the range of the AMD VRR block: whole Hz of the preferred timing, as wide as the display follows
 */
static void test_range(void)
{
	const uint8_t *d = &board_edid[54]; /* the first detailed timing */
	const uint8_t *amd = board_edid_feat[2].blk;
	uint32_t h_total = d[2] + ((d[4] & 0xF0u) << 4) + d[3] + ((d[4] & 0x0Fu) << 8);
	uint32_t active = d[5] + ((d[7] & 0xF0u) << 4);
	uint32_t v_total = active + d[6] + ((d[7] & 0x0Fu) << 8);
	uint32_t line = (d[0] + 256u * d[1]) * 10000u / h_total;
	uint8_t lo = amd[6];
	uint8_t hi = amd[7];

	EXPECT(board_edid_feat[2].len == 9u && lo < hi, "AMD VRR %u to %u Hz", lo, hi);
	EXPECT(followed(lo, line, active) && !followed(lo - 1u, line, active), "lowest %u Hz", lo);
	/* the timing's own rate is the highest a source can reach; the block may say more */
	EXPECT((line + v_total / 2u) / v_total == 60u && !followed(61u, line, active),
	       "the timing's rate: %u lines a second, %u a frame", line, v_total);
	EXPECT(hi >= 60u && hi - lo == 11u, "highest %u Hz: more than 10 above the lowest", hi);
	EXPECT(board_edid_feat[0].len == 0u && board_edid_feat[0].flags == 0u, "%s",
	       "a silent board offers no audio");
}

/*
 * EDID_FEAT_NO_FAST: of the base block only the established timings of 70 to 75 Hz,
 * 1152x864@75 and the highest V rate change, and the block still sums to 0; the extension is the
 * one of the other features
 */
static void test_no_fast(uint8_t feat)
{
	static uint8_t full[EDID_SIZE];
	uint8_t sum = 0u;
	unsigned int i;

	build(feat);
	memcpy(full, out, sizeof(full));
	/* as ip/ddc/ddc_feat.c does it */
	i = 0u;
	do {
		out[board_edid_no_fast[i].at] = board_edid_no_fast[i].v;
	} while (board_edid_no_fast[i++].at != EDID_BASE_SUM_AT);
	EXPECT(memcmp(out + EDID_CTA_AT, full + EDID_CTA_AT, EDID_SIZE - EDID_CTA_AT) == 0,
	       "set %u: the extension changed", feat);
	for (i = 0u; i < EDID_CTA_AT; i++) {
		sum = (uint8_t)(sum + out[i]);
		if (i == 0x23u)
			EXPECT(full[i] == 0xADu && out[i] == 0x21u, "640x480, 800x600: %02X",
			       out[i]);
		else if (i == 0x24u)
			EXPECT(full[i] == 0xCFu && out[i] == 0x08u, "1024x768: %02X", out[i]);
		else if (i == 0x30u || i == 0x31u)
			EXPECT(full[i] == (i == 0x30u ? 0x71u : 0x4Fu) && out[i] == 0x01u,
			       "1152x864@75: %02X", out[i]);
		else if (i == 0x60u)
			EXPECT(full[i] == 76u && out[i] == 65u, "highest V rate %u", out[i]);
		else if (i != EDID_BASE_SUM_AT)
			EXPECT(out[i] == full[i], "byte %02X: %02X", i, out[i]);
	}
	EXPECT(sum == 0u, "base block checksum %02X", sum);
}
#endif

int main(void)
{
	uint8_t feat;

#if SILMA_FRAMEMEM
	test_range();
#endif

	for (feat = 0u; feat < 1u << EDID_FEATS; feat++) {
		build(feat);
		test_base();
		test_blocks(feat);
		test_standard(feat);
#if SILMA_FRAMEMEM
		test_no_fast(feat);
#endif
	}
	return expect_summary("test_edid_feat");
}
