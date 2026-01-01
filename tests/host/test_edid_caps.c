// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test (gate edid_caps, design:edid-caps): the EDID lists only what the image shows. Every VIC
 * of the video data block and every detailed timing of the generated EDID (lib/edid_gen.c with the
 * board description) goes through the mode policy (lib/mode_policy.c) with the panel profile's
 * geometry, at the integer rate and, for the CTA 1000/1001 families, at the NTSC rate, for each
 * aspect setting; each must get a plan (E_OK). A VIC without a row in the VIC table is a failure
 * too. An interlaced VIC goes in as the receiver publishes it: one field (the shorter V total,
 * half the active lines, design:interlace). Without bob (POLICY_BOB 0) every interlaced row of the
 * table must be refused with POLICY_REASON_INTERLACE (the gate bites); with bob every one must get
 * a plan, listed or not. A listed AMD VRR range must be shown at
 * tier 0 at both ends (design:vrr). Runs from the repo root (make host-test).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "lib/mode_policy.h"
#include "panel/panel.h"
#include "tests/host/expect.h"

#define VIC_TSV             "spec/video/cta_vics.tsv"
#define VIC_MAX             64
#define EDID_DTD_LEN        18
#define EDID_BASE_DTD       54
#define EDID_BASE_END       126
#define CTA_BLOCK           128 /* offset of the CTA extension block */
#define CTA_FIRST_DB        4   /* first data block inside the extension */
#define CTA_DTD_END         127 /* checksum byte: the last DTD ends before it */
#define CTA_TAG_VIDEO       2
#define CTA_VIC_NATIVE_LO   129
#define CTA_VIC_NATIVE_HI   192
#define CTA_VIC_MASK        0x7F
#define DTD_INTERLACED      0x80
#define FIELDS              2u /* fields per interlaced frame */
#define CTA_TAG_VENDOR      3
#define AMD_OUI_0           0x1A /* OUI 00-00-1A, least significant byte first */
#define AMD_VSDB_LEN        8    /* payload: OUI, version 1.1, min Hz, max Hz, flags */
#define AMD_VSDB_MIN        6    /* offsets from the block header */
#define AMD_VSDB_MAX        7
#define HZ_PER_KHZ          1000UL
#define AMD_VRR_OK          0 /* amd_vrr_end() / check_amd_vrr() results */
#define AMD_VRR_UNREACHABLE 1
#define AMD_VRR_REFUSED     2
/*
 * design:vrr: a VRR frame keeps the line rate and stretches the V blank; frame sync makes the
 * display blank as long as the input blank and the panel shows at most verified_vblank_max of it
 * (spec/panel/lp097qx1_policy.tsv), so with the native timing (92.7 kHz, 1536 active lines)
 * tier 0 ends near 54 Hz: 55-60 Hz must pass, 30 Hz (a 16 ms blank) must fail
 */
#define AMD_VRR_TRY_LO 55
#define AMD_VRR_TRY_HI 60
#define AMD_VRR_BAD_LO 30
#define NTSC_NUM       1000UL
#define NTSC_DEN       1001UL

struct vic_row {
	unsigned int vic;
	unsigned int h_active;
	unsigned int v_active;
	unsigned int h_total;
	unsigned int v_total;
	unsigned long pixel_khz;
	unsigned int ntsc;
	unsigned int interlaced;
	unsigned int pixel_rep;
};

static struct vic_row vics[VIC_MAX];
static unsigned int n_vics;
static unsigned int n_checked;

/* the rows of the VIC table (comment and heading rows skipped) */
static void load_vic_table(void)
{
	FILE *tsv = fopen(VIC_TSV, "r");
	char row[512];

	if (!tsv) {
		perror(VIC_TSV);
		exit(2);
	}
	for (;;) {
		struct vic_row r;

		if (!fgets(row, (int)sizeof(row), tsv))
			break;
		if (row[0] == '#' || strncmp(row, "vic\t", 4) == 0)
			continue;
		if (sscanf(row, "%u\t%u\t%u\t%u\t%u\t%lu\t%u\t%u\t%u", &r.vic, &r.h_active,
			   &r.v_active, &r.h_total, &r.v_total, &r.pixel_khz, &r.ntsc,
			   &r.interlaced, &r.pixel_rep) != 9)
			continue;
		EXPECT(n_vics < VIC_MAX, VIC_TSV ": more than %u rows", VIC_MAX);
		if (n_vics < VIC_MAX)
			vics[n_vics++] = r;
	}
	fclose(tsv);
	EXPECT(n_vics > 0, VIC_TSV ": no VIC rows");
}

static const struct vic_row *find_vic(unsigned int vic)
{
	unsigned int i;

	for (i = 0; i < n_vics; i++)
		if (vics[i].vic == vic)
			return &vics[i];
	return NULL;
}

/* decide one timing for every aspect setting; return the reason of a refusal, 0 when all plan */
static uint8_t decide_all(const struct policy_in *in, const char *what, int report)
{
	static const uint8_t aspects[] = { POLICY_ASPECT_FULL, POLICY_ASPECT_AUTO };
	struct policy_panel pp = { panel.h_active, panel.v_active, panel.v_start };
	struct mode_decision d;
	unsigned int i;

	for (i = 0; i < sizeof(aspects); i++) {
		memset(&d, 0, sizeof(d));
		if (mode_policy_decide(in, aspects[i], &pp, &d) != E_OK) {
			if (report)
				printf("FAIL %s: %ux%u%s %lu kHz aspect %u refused, reason %u\n",
				       what, in->h_active, in->v_active, in->interlaced ? "i" : "p",
				       (unsigned long)in->pixel_khz, aspects[i], d.reason);
			return d.reason;
		}
		if (report && aspects[i] == POLICY_ASPECT_DEFAULT)
			printf("  %-22s %ux%u %lu kHz: path %u tier %u window %ux%u\n", what,
			       in->h_active, in->v_active, (unsigned long)in->pixel_khz, d.path,
			       d.tier, d.win_w, d.win_h);
	}
	return POLICY_REASON_NONE;
}

static void vic_input(const struct vic_row *r, unsigned long khz, struct policy_in *in)
{
	memset(in, 0, sizeof(*in));
	in->pixel_khz = (uint32_t)khz;
	in->h_total = (uint16_t)r->h_total;
	in->v_total = (uint16_t)r->v_total;
	in->h_active = (uint16_t)r->h_active;
	in->v_active = (uint16_t)r->v_active;
	in->pixel_rep = (uint8_t)r->pixel_rep;
	in->interlaced = r->interlaced != 0;
	in->bob = POLICY_BOB != 0u;
	if (in->interlaced) { /* one field: the shorter half of the frame (interlace.md R1) */
		in->v_total = (uint16_t)(r->v_total / FIELDS);
		in->v_active = (uint16_t)(r->v_active / FIELDS);
	}
}

static void check_vic(unsigned int vic)
{
	const struct vic_row *r = find_vic(vic);
	struct policy_in in;
	char what[32];
	uint8_t reason;

	EXPECT(r, "VIC %u is listed but has no row in the VIC table", vic);
	if (!r)
		return;
	snprintf(what, sizeof(what), "VIC %u", vic);
	vic_input(r, r->pixel_khz, &in);
	reason = decide_all(&in, what, 1);
	EXPECT(reason == POLICY_REASON_NONE,
	       "VIC %u: listed, but the policy refuses it (reason %u)", vic, reason);
	if (r->ntsc) {
		snprintf(what, sizeof(what), "VIC %u x1000/1001", vic);
		vic_input(r, (r->pixel_khz * NTSC_NUM + NTSC_DEN / 2) / NTSC_DEN, &in);
		reason = decide_all(&in, what, 1);
		EXPECT(reason == POLICY_REASON_NONE,
		       "VIC %u at 1000/1001: listed, but the policy refuses it (reason %u)", vic,
		       reason);
	}
	n_checked++;
}

/* the policy input of one detailed timing descriptor; false for a display descriptor */
static int dtd_input(const uint8_t *d, struct policy_in *in)
{
	unsigned int pclk_10khz = (unsigned int)(d[0] | (d[1] << 8));
	unsigned int ha = (unsigned int)(d[2] | ((d[4] >> 4) << 8));
	unsigned int hb = (unsigned int)(d[3] | ((d[4] & 15) << 8));
	unsigned int va = (unsigned int)(d[5] | ((d[7] >> 4) << 8));
	unsigned int vb = (unsigned int)(d[6] | ((d[7] & 15) << 8));

	if (pclk_10khz == 0)
		return 0;
	memset(in, 0, sizeof(*in));
	in->pixel_khz = (uint32_t)pclk_10khz * 10u;
	in->h_total = (uint16_t)(ha + hb);
	in->h_active = (uint16_t)ha;
	in->pixel_rep = 1;
	in->interlaced = (d[17] & DTD_INTERLACED) != 0;
	/* an interlaced DTD gives field lines: the frame has both fields */
	in->v_active = (uint16_t)(in->interlaced ? 2u * va : va);
	in->v_total = (uint16_t)(in->interlaced ? 2u * (va + vb) + 1u : va + vb);
	return 1;
}

static void check_dtd(const uint8_t *d, const char *what)
{
	struct policy_in in;
	uint8_t reason;

	if (!dtd_input(d, &in))
		return; /* display descriptor, not a timing */
	reason = decide_all(&in, what, 1);
	EXPECT(reason == POLICY_REASON_NONE, "%s: listed, but the policy refuses it (reason %u)",
	       what, reason);
	n_checked++;
}

/*
 * One end of an AMD VRR range (design:vrr): a VRR source keeps the pixel clock and the H total of
 * the preferred timing (first base block DTD) and stretches the V total, so the frame at @hz has
 * V total = clock / (H total x hz) lines, rounded up (the longer blank: the strict side), never
 * fewer than the DTD's. Tier 0 (verified) only: a listed range must never land on a limit nobody
 * has watched. Return: AMD_VRR_OK, AMD_VRR_UNREACHABLE (no such frame from the preferred timing)
 * or AMD_VRR_REFUSED (the policy refuses it or needs tier 1 or 2).
 */
static int amd_vrr_end(const uint8_t *edid, unsigned int hz, int report)
{
	static const uint8_t aspects[] = { POLICY_ASPECT_FULL, POLICY_ASPECT_AUTO };
	struct policy_panel pp = { panel.h_active, panel.v_active, panel.v_start };
	struct mode_decision d;
	struct policy_in in;
	unsigned long vt, line_hz;
	unsigned int i;

	if (hz == 0 || !dtd_input(edid + EDID_BASE_DTD, &in)) {
		if (report)
			printf("FAIL AMD VRR %u Hz: no frame rate or no preferred timing\n", hz);
		return AMD_VRR_UNREACHABLE;
	}
	line_hz = (unsigned long)in.h_total * hz;
	vt = ((unsigned long)in.pixel_khz * HZ_PER_KHZ + line_hz - 1u) / line_hz;
	if (vt < in.v_total || vt > UINT16_MAX) {
		if (report)
			printf("FAIL AMD VRR %u Hz: V total %lu, the preferred timing has %u\n", hz,
			       vt, in.v_total);
		return AMD_VRR_UNREACHABLE;
	}
	in.v_total = (uint16_t)vt;
	for (i = 0; i < sizeof(aspects); i++) {
		memset(&d, 0, sizeof(d));
		if (mode_policy_decide(&in, aspects[i], &pp, &d) != E_OK ||
		    d.tier != POLICY_TIER_VERIFIED) {
			if (report)
				printf("FAIL AMD VRR %u Hz: V total %lu, reason %u tier %u\n", hz,
				       vt, d.reason, d.tier);
			return AMD_VRR_REFUSED;
		}
	}
	if (report)
		printf("  AMD VRR end %u Hz: V total %lu, tier 0\n", hz, vt);
	return AMD_VRR_OK;
}

/* the AMD VRR block of the CTA extension (OUI 00-00-1A): 1 and its range, or 0 */
static int find_amd_vrr(const uint8_t *edid, unsigned int *lo, unsigned int *hi)
{
	const uint8_t *cta = edid + CTA_BLOCK;
	unsigned int off;

	for (off = CTA_FIRST_DB; off < cta[2];) {
		unsigned int tag = cta[off] >> 5, len = cta[off] & 31u;

		if (tag == CTA_TAG_VENDOR && len >= AMD_VSDB_LEN && cta[off + 1] == AMD_OUI_0 &&
		    cta[off + 2] == 0 && cta[off + 3] == 0) {
			*lo = cta[off + AMD_VSDB_MIN];
			*hi = cta[off + AMD_VSDB_MAX];
			return 1;
		}
		off += 1 + len;
	}
	return 0;
}

/*
 * A listed AMD VRR range: both ends shown at tier 0. The board's own EDID has no block while the
 * receiver parks on a changing V total, so there this passes empty; check_amd_vrr_bites() runs it
 * on a range. Return: AMD_VRR_OK (also with no block), else the AMD_VRR_* of the first bad end.
 */
static int check_amd_vrr(const uint8_t *edid, int report)
{
	unsigned int lo, hi;
	int r;

	if (!find_amd_vrr(edid, &lo, &hi))
		return AMD_VRR_OK;
	if (report)
		printf("  AMD VRR range %u-%u Hz\n", lo, hi);
	if (lo > hi) {
		if (report)
			printf("FAIL AMD VRR range: minimum above maximum\n");
		return AMD_VRR_UNREACHABLE;
	}
	r = amd_vrr_end(edid, lo, report);
	return r != AMD_VRR_OK ? r : amd_vrr_end(edid, hi, report);
}

/*
 * The AMD VRR check bites (design:vrr): the board description with a range inside the panel's
 * blank limit must pass, one whose low end needs a longer blank must be refused by the policy
 * (not fail for another reason).
 */
static void check_amd_vrr_bites(void)
{
	static uint8_t e[EDID_SIZE];
	struct edid_cfg c = board_edid_cfg;

	c.amd_vrr_min_hz = AMD_VRR_TRY_LO;
	c.amd_vrr_max_hz = AMD_VRR_TRY_HI;
	EXPECT(edid_gen(&c, e), "edid_gen with an AMD VRR range failed");
	EXPECT(check_amd_vrr(e, 1) == AMD_VRR_OK, "AMD VRR %u-%u Hz not shown at tier 0",
	       AMD_VRR_TRY_LO, AMD_VRR_TRY_HI);
	c.amd_vrr_min_hz = AMD_VRR_BAD_LO;
	EXPECT(edid_gen(&c, e), "edid_gen with an AMD VRR range failed");
	EXPECT(check_amd_vrr(e, 0) == AMD_VRR_REFUSED,
	       "AMD VRR %u Hz (blank over the panel limit) was not refused by the policy",
	       AMD_VRR_BAD_LO);
}

/*
 * the gate bites: every interlaced row of the table is refused while the image has no deinterlace;
 * with bob every one is shown
 */
static void check_interlace_refused(void)
{
	struct policy_in in;
	unsigned int i;
	char what[32];

	for (i = 0; i < n_vics; i++) {
		if (!vics[i].interlaced)
			continue;
		snprintf(what, sizeof(what), "VIC %u", vics[i].vic);
		vic_input(&vics[i], vics[i].pixel_khz, &in);
		if (POLICY_BOB)
			EXPECT(decide_all(&in, what, 1) == POLICY_REASON_NONE,
			       "VIC %u (interlaced) refused in a bob image", vics[i].vic);
		else
			EXPECT(decide_all(&in, what, 0) == POLICY_REASON_INTERLACE,
			       "VIC %u (interlaced) is not refused as interlaced", vics[i].vic);
	}
}

int main(void)
{
	static uint8_t e[EDID_SIZE];
	const uint8_t *cta = e + CTA_BLOCK;
	unsigned int off, i, n_vdb = 0;

	load_vic_table();
	EXPECT(edid_gen(&board_edid_cfg, e), "edid_gen failed");
	for (off = EDID_BASE_DTD; off + EDID_DTD_LEN <= EDID_BASE_END; off += EDID_DTD_LEN) {
		char what[32];

		snprintf(what, sizeof(what), "DTD at 0x%02X", off);
		check_dtd(e + off, what);
	}
	for (off = CTA_FIRST_DB; off < cta[2];) {
		unsigned int tag = cta[off] >> 5, len = cta[off] & 31u;

		if (tag == CTA_TAG_VIDEO) {
			for (i = 1; i <= len; i++) {
				unsigned int v = cta[off + i];

				if (v >= CTA_VIC_NATIVE_LO && v <= CTA_VIC_NATIVE_HI)
					v &= CTA_VIC_MASK;
				check_vic(v);
				n_vdb++;
			}
		}
		off += 1 + len;
	}
	EXPECT(n_vdb > 0, "no VIC in the video data block");
	for (off = cta[2]; off + EDID_DTD_LEN <= CTA_DTD_END; off += EDID_DTD_LEN) {
		char what[32];

		snprintf(what, sizeof(what), "CTA DTD at 0x%02X", CTA_BLOCK + off);
		check_dtd(cta + off, what);
	}
	EXPECT(check_amd_vrr(e, 1) == AMD_VRR_OK,
	       "the listed AMD VRR range is not shown at tier 0");
	check_interlace_refused();
	check_amd_vrr_bites();
	printf("test_edid_caps: %u listed timings checked (%u VICs)\n", n_checked, n_vdb);
	return expect_summary("test_edid_caps");
}
