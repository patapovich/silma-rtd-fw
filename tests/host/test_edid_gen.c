// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test: the EDID generator with the PCB800869 description must give exactly spec/edid_m0.hex,
 * with valid checksums, and every detailed timing inside the range-limits descriptor and the HDMI
 * TMDS limit; the description with every VIC must give spec/edid_bob.hex (spec/edid_m0.md, "Checks
 * every image build runs"). usage: test_edid_gen SPEC_HEX [OUT_BIN]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "tests/host/expect.h"

#define BOB_HEX "spec/edid_bob.hex"

static int read_hex(const char *path, uint8_t *buf, int max)
{
	FILE *f = fopen(path, "r");
	char line[512];
	int n = 0;

	if (!f) {
		perror(path);
		exit(2);
	}
	while (fgets(line, sizeof(line), f)) {
		const char *p = line;
		char *colon;

		if (line[0] == '#' || line[0] == '\n')
			continue;
		colon = strchr(line, ':');
		if (colon)
			p = colon + 1;
		for (;;) {
			char *end;
			unsigned long v = strtoul(p, &end, 16);

			if (end == p)
				break;
			if (n < max)
				buf[n] = (uint8_t)v;
			n++;
			p = end;
		}
	}
	fclose(f);
	return n;
}

static void check_dtd(const uint8_t *d, const uint8_t *range, unsigned int tmds_mhz,
		      const char *what)
{
	unsigned int pclk = (unsigned int)(d[0] | (d[1] << 8)) * 10000u;
	unsigned int ha = (unsigned int)(d[2] | ((d[4] >> 4) << 8));
	unsigned int hb = (unsigned int)(d[3] | ((d[4] & 15) << 8));
	unsigned int va = (unsigned int)(d[5] | ((d[7] >> 4) << 8));
	unsigned int vb = (unsigned int)(d[6] | ((d[7] & 15) << 8));
	double hfreq_khz = (double)pclk / (ha + hb) / 1000.0;
	double vfreq = (double)pclk / (ha + hb) / (va + vb);

	if (pclk == 0)
		return;
	EXPECT(vfreq >= range[5] - 0.5 && vfreq <= range[6] + 0.5, "%s: V %.3f Hz outside %u-%u",
	       what, vfreq, range[5], range[6]);
	EXPECT(hfreq_khz >= range[7] - 0.5 && hfreq_khz <= range[8] + 0.5,
	       "%s: H %.3f kHz outside %u-%u", what, hfreq_khz, range[7], range[8]);
	EXPECT(pclk <= range[9] * 10000000u, "%s: pixel clock %u above the range limit", what,
	       pclk);
	EXPECT(tmds_mhz == 0 || pclk <= tmds_mhz * 1000000u,
	       "%s: pixel clock %u above the TMDS limit", what, pclk);
}

/* the bob form (design:interlace) in every build: the description with all its VICs listed */
static void check_bob_form(void)
{
	static uint8_t want[EDID_SIZE], got[EDID_SIZE];
	struct edid_cfg c = board_edid_cfg;
	unsigned int i;

	for (i = 0; i < EDID_MAX_VICS && c.vics[i] != 0; i++)
		;
	c.n_vics = (uint8_t)i;
	EXPECT(read_hex(BOB_HEX, want, EDID_SIZE) == EDID_SIZE, BOB_HEX ": not %u bytes",
	       EDID_SIZE);
	EXPECT(edid_gen(&c, got), "edid_gen of the bob form failed");
	EXPECT(memcmp(got, want, EDID_SIZE) == 0, "the bob form differs from " BOB_HEX);
}

/*
 * The HDMI Forum block (design:vrr): 11 bytes before the detailed timings, only with a range it can
 * say; a range over its limits is refused, not cut
 */
static void check_hf_form(void)
{
	static const uint8_t blk[] = { 0x6A, 0xD8, 0x5D, 0xC4, 1, 0, 0, 0, 0, 48, 120 };
	static uint8_t own[EDID_SIZE], got[EDID_SIZE];
	struct edid_cfg c = board_edid_cfg;
	unsigned int at;

	c.video_caps = 0; /* the block behind it */
	EXPECT(edid_gen(&c, own), "edid_gen failed");
	at = 128u + own[130];
	c.n_cta_dtd = 1; /* room */
	c.hf_vrr_min_hz = blk[9];
	c.hf_vrr_max_hz = blk[10];
	EXPECT(edid_gen(&c, got) && got[130] == own[130] + sizeof(blk) &&
		       memcmp(got + at, blk, sizeof(blk)) == 0,
	       "HDMI Forum block");
	EXPECT(memcmp(got + at + sizeof(blk), own + at, 18) == 0, "the timing behind it");
	c.hf_vrr_min_hz = EDID_HF_VRR_MIN_TOP + 1u;
	EXPECT(!edid_gen(&c, got), "a lowest rate over 48 Hz passed");
	c.hf_vrr_min_hz = EDID_HF_VRR_MIN_TOP;
	c.hf_vrr_max_hz = EDID_HF_VRR_MAX_LOW - 1u;
	EXPECT(!edid_gen(&c, got), "a highest rate under 100 Hz passed");
	c.hf_vrr_max_hz = 0;
	EXPECT(edid_gen(&c, got) && got[at + 10] == 0, "no highest rate");
}

int main(int argc, char **argv)
{
	static uint8_t want[EDID_SIZE];
	static uint8_t got[EDID_SIZE];
	unsigned int i;
	int n;
	const uint8_t *range;
	const uint8_t *cta;
	unsigned int tmds = 0;
	unsigned int off;

	if (argc < 2) {
		fprintf(stderr, "usage: %s SPEC_HEX [OUT_BIN]\n", argv[0]);
		return 2;
	}
	n = read_hex(argv[1], want, EDID_SIZE);
	check_hf_form();
	EXPECT(n == EDID_SIZE, "spec hex has %d bytes, expected %u", n, EDID_SIZE);
	memset(got, 0xEE, sizeof(got));
	EXPECT(edid_gen(&board_edid_cfg, got), "edid_gen failed");
	for (i = 0; i < EDID_SIZE; i++) {
		EXPECT(got[i] == want[i], "byte 0x%02X: generated 0x%02X, spec 0x%02X", i, got[i],
		       want[i]);
	}
	EXPECT(edid_block_sum(got, 128) == 0, "base block checksum");
	EXPECT(edid_block_sum(got + 128, 128) == 0, "extension checksum");
	check_bob_form();
	/* range limits descriptor: the descriptor with tag FD */
	range = NULL;
	for (off = 54; off < 126; off += 18)
		if (got[off] == 0 && got[off + 1] == 0 && got[off + 3] == 0xFD)
			range = got + off;
	EXPECT(range, "no range limits descriptor");
	/* HDMI VSDB TMDS limit */
	cta = got + 128;
	for (off = 4; off < cta[2];) {
		unsigned int tag = cta[off] >> 5, len = cta[off] & 31u;

		if (tag == 3 && len >= 7 && cta[off + 1] == 0x03 && cta[off + 2] == 0x0C &&
		    cta[off + 3] == 0x00) {
			tmds = cta[off + 7] * 5u;
		}
		off += 1 + len;
	}
	EXPECT(tmds == 260, "HDMI TMDS limit %u MHz, expected 260", tmds);
	if (range) {
		check_dtd(got + 54, range, tmds, "DTD 1");
		check_dtd(got + 72, range, tmds, "DTD 2");
		for (off = cta[2]; off + 18 <= 127; off += 18) {
			char what[32];

			snprintf(what, sizeof(what), "CTA DTD at 0x%02X", 128 + off);
			check_dtd(cta + off, range, tmds, what);
		}
	}
	if (argc > 2) {
		FILE *f = fopen(argv[2], "wb");

		if (f) {
			fwrite(got, 1, sizeof(got), f);
			fclose(f);
		}
	}
	return expect_summary("test_edid_gen");
}
