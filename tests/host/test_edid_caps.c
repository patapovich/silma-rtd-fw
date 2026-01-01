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
 * a plan, listed or not. Every established timing bit and every standard timing must have its DMT
 * timing in the DMT table and a plan too; a standard timing whose size and rate a detailed timing
 * of the EDID gives (2048x1536: DMT has none) is that detailed timing. The faster DMT rows the EDID
 * does not list must be refused with POLICY_REASON_F_MAX (the check bites). The range limits must
 * not go below what the measure block of the chip counts. A listed AMD VRR range must be shown at
 * tier 0 at both ends (design:vrr). Runs from the repo root (make host-test).
 *
 * SILMA_FRAMEMEM 1 (test_edid_caps_mem): the same for the images that use the frame memory. The
 * bytes are those of the board that has one (build/board/rtd2556t_97/edid_bytes.c), and the policy
 * may show an input faster than the panel out of the memory. Then once more for such an image on a
 * board whose memory does not answer: the EDID it serves there (EDID_FEAT_NO_FAST), the policy
 * without the memory.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "lib/edid_feat.h"
#include "lib/mode_policy.h"
#include "lib/panel.h"
#include "tests/host/expect.h"

#define VIC_TSV             "spec/video/cta_vics.tsv"
#define VIC_MAX             64
#define DMT_TSV             "spec/video/dmt_timings.tsv"
#define DMT_MAX             32
#define EDID_EST            0x23 /* established timings, 3 bytes */
#define EDID_EST_LEN        3
#define EDID_STD            0x26 /* standard timings, 8 x 2 bytes */
#define EDID_STD_NUM        8
#define EDID_STD_UNUSED     0x01
#define EDID_RANGE_TAG      0xFD
#define RANGE_V_MIN         5 /* offsets in the range limits descriptor */
#define RANGE_V_MAX         6
#define RANGE_H_MIN         7
#define RANGE_H_MAX         8
#define RANGE_PCLK          9
#define RANGE_PCLK_KHZ      10000UL
#define MHZ_PER_HZ          1000UL /* milli-hertz */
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
 * (hw/panels/lp097qx1.conf), so with the native timing (92.7 kHz, 1536 active lines)
 * tier 0 ends near 54 Hz: 55-60 Hz must pass, 30 Hz (a 16 ms blank) must fail
 */
#define AMD_VRR_TRY_LO 55
#define AMD_VRR_TRY_HI 60
#define AMD_VRR_BAD_LO 30
#define PANEL_TOP_HZ   65u
#define NTSC_NUM       1000UL
#define NTSC_DEN       1001UL

/*
 * the EDID of the image: made from the description, or the table of the board with the memory.
 * FAST_LISTED: 720x400 to 1280x1024 at 70 to 75 Hz
 */
#if SILMA_FRAMEMEM
#define FAST_LISTED 9u
static uint8_t memory_answers = 1u;
#define USE_MEMORY(in)  ((in)->store = memory_answers)
#define BOARD_EDID(out) (memcpy(out, board_edid, EDID_SIZE), true)
#else
#define FAST_LISTED     0u
#define USE_MEMORY(in)  ((void)(in))
#define BOARD_EDID(out) edid_gen(&board_edid_cfg, out)
#endif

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

struct dmt_row {
	unsigned int h_active;
	unsigned int v_active;
	unsigned int h_total;
	unsigned int v_total;
	unsigned long pixel_khz;
	unsigned int refresh_hz;
	unsigned int est_byte;
	unsigned int est_bit;
	int listed; /* the EDID names it */
};

static struct dmt_row dmts[DMT_MAX];
static unsigned int n_dmts;
static struct vic_row vics[VIC_MAX];
static unsigned int n_vics;
static unsigned int n_checked;
static unsigned int n_fast; /* listed timings that only the frame memory shows */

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

/* the rows of the DMT table (comment and heading rows skipped) */
static void load_dmt_table(void)
{
	FILE *tsv = fopen(DMT_TSV, "r");
	char row[512];

	if (!tsv) {
		perror(DMT_TSV);
		exit(2);
	}
	while (fgets(row, (int)sizeof(row), tsv)) {
		struct dmt_row r = { 0 };

		if (row[0] == '#' || strncmp(row, "h_active\t", 9) == 0)
			continue;
		if (sscanf(row, "%u\t%u\t%u\t%u\t%lu\t%u\t%i\t%u", &r.h_active, &r.v_active,
			   &r.h_total, &r.v_total, &r.pixel_khz, &r.refresh_hz, (int *)&r.est_byte,
			   &r.est_bit) != 8) {
			EXPECT(0, DMT_TSV ": bad row: %s", row);
			continue;
		}
		EXPECT(n_dmts < DMT_MAX, DMT_TSV ": more than %u rows", DMT_MAX);
		if (n_dmts < DMT_MAX)
			dmts[n_dmts++] = r;
	}
	fclose(tsv);
	EXPECT(n_dmts > 0, DMT_TSV ": no rows");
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
 * (not fail for another reason). The board with the memory has no description here.
 */
#if SILMA_FRAMEMEM
#define check_amd_vrr_bites() ((void)0)
#else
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

#endif

static const uint8_t *range_limits(const uint8_t *e)
{
	unsigned int off;

	for (off = EDID_BASE_DTD; off + EDID_DTD_LEN <= EDID_BASE_END; off += EDID_DTD_LEN)
		if (e[off] == 0 && e[off + 1] == 0 && e[off + 3] == EDID_RANGE_TAG)
			return e + off;
	return NULL;
}

/* a DMT timing through the policy: the reason of a refusal, 0 when every aspect plans */
static uint8_t decide_dmt(const struct dmt_row *r, int report)
{
	struct policy_in in;
	char what[40];

	memset(&in, 0, sizeof(in));
	in.pixel_khz = (uint32_t)r->pixel_khz;
	in.h_total = (uint16_t)r->h_total;
	in.v_total = (uint16_t)r->v_total;
	in.h_active = (uint16_t)r->h_active;
	in.v_active = (uint16_t)r->v_active;
	in.pixel_rep = 1;
	USE_MEMORY(&in);
	snprintf(what, sizeof(what), "DMT %ux%u@%u", r->h_active, r->v_active, r->refresh_hz);
	return decide_all(&in, what, report);
}

/* a DMT timing the EDID names: a plan from the policy, inside the range limits of the EDID */
static void check_dmt(struct dmt_row *r, const uint8_t *range)
{
	unsigned long line_hz = r->pixel_khz * HZ_PER_KHZ / r->h_total;
	uint8_t reason = decide_dmt(r, 1);

	r->listed = 1;
	n_checked++;
	n_fast += r->refresh_hz > PANEL_TOP_HZ;
	EXPECT(reason == POLICY_REASON_NONE,
	       "DMT %ux%u@%u: listed, but the policy refuses it (reason %u)", r->h_active,
	       r->v_active, r->refresh_hz, reason);
	EXPECT(r->pixel_khz <= range[RANGE_PCLK] * RANGE_PCLK_KHZ &&
		       line_hz >= range[RANGE_H_MIN] * HZ_PER_KHZ &&
		       line_hz <= range[RANGE_H_MAX] * HZ_PER_KHZ &&
		       r->refresh_hz >= range[RANGE_V_MIN] && r->refresh_hz <= range[RANGE_V_MAX],
	       "DMT %ux%u@%u: outside the range limits", r->h_active, r->v_active, r->refresh_hz);
}

/* every established timing bit has its row in the DMT table and is shown */
static void check_established(const uint8_t *e, const uint8_t *range)
{
	unsigned int byte, bit, i;

	for (byte = EDID_EST; byte < EDID_EST + EDID_EST_LEN; byte++) {
		for (bit = 0; bit < 8; bit++) {
			if (!(e[byte] >> bit & 1u))
				continue;
			for (i = 0; i < n_dmts; i++)
				if (dmts[i].est_byte == byte && dmts[i].est_bit == bit)
					break;
			EXPECT(i < n_dmts, "established timing 0x%02X bit %u: no DMT row", byte,
			       bit);
			if (i < n_dmts)
				check_dmt(&dmts[i], range);
		}
	}
}

/* a detailed timing with this size and rate (rounded to whole Hz)? */
static int dtd_gives(const uint8_t *d, unsigned int h, unsigned int v, unsigned int hz)
{
	struct policy_in in;
	unsigned long frame;

	if (!dtd_input(d, &in) || in.h_active != h || in.v_active != v)
		return 0;
	frame = (unsigned long)in.h_total * in.v_total;
	return ((unsigned long)in.pixel_khz * HZ_PER_KHZ + frame / 2) / frame == hz;
}

/* every standard timing: a detailed timing of the EDID, or its DMT row, which must be shown */
static void check_standard(const uint8_t *e, const uint8_t *range)
{
	static const unsigned int num[] = { 10, 3, 4, 9 }, den[] = { 16, 4, 5, 16 }; /* EDID 1.3 */
	unsigned int s, i, off;

	for (s = 0; s < EDID_STD_NUM; s++) {
		const uint8_t *p = e + EDID_STD + 2u * s;
		unsigned int h = (p[0] + 31u) * 8u, hz = (p[1] & 63u) + 60u;
		unsigned int v = h * num[p[1] >> 6] / den[p[1] >> 6];
		int dtd = 0;

		if (p[0] == EDID_STD_UNUSED && p[1] == EDID_STD_UNUSED)
			continue;
		for (off = EDID_BASE_DTD; off + EDID_DTD_LEN <= EDID_BASE_END; off += EDID_DTD_LEN)
			dtd |= dtd_gives(e + off, h, v, hz);
		for (off = CTA_BLOCK + e[CTA_BLOCK + 2];
		     off + EDID_DTD_LEN <= CTA_BLOCK + CTA_DTD_END; off += EDID_DTD_LEN)
			dtd |= dtd_gives(e + off, h, v, hz);
		if (dtd) {
			printf("  standard timing %u %ux%u@%u: a detailed timing\n", s + 1, h, v,
			       hz);
			continue; /* check_dtd() has judged it */
		}
		for (i = 0; i < n_dmts; i++)
			if (dmts[i].h_active == h && dmts[i].v_active == v &&
			    dmts[i].refresh_hz == hz)
				break;
		EXPECT(i < n_dmts, "standard timing %u %ux%u@%u: no DTD and no DMT row", s + 1, h,
		       v, hz);
		if (i < n_dmts)
			check_dmt(&dmts[i], range);
	}
}

/* the DMT check bites: a row over the EDID's top rate is not listed and is refused as too fast */
static void check_dmt_refused(const uint8_t *range)
{
	unsigned int i, n = 0;

	for (i = 0; i < n_dmts; i++) {
		if (dmts[i].refresh_hz <= range[RANGE_V_MAX])
			continue;
		n++;
		EXPECT(!dmts[i].listed, "DMT row %u is over the range limits but listed", i + 1);
		EXPECT(decide_dmt(&dmts[i], 0) == POLICY_REASON_F_MAX,
		       "DMT %ux%u@%u: not refused as too fast", dmts[i].h_active, dmts[i].v_active,
		       dmts[i].refresh_hz);
	}
	EXPECT(n > 0, "no DMT row over the range limits: the check does not bite");
}

/* the range limits invite nothing slower than the measure block of the chip counts */
static void check_range_floor(const uint8_t *range)
{
	EXPECT(range[RANGE_H_MIN] * HZ_PER_KHZ >= POLICY_IN_LINE_RATE_MIN_HZ,
	       "range limits: H %u kHz under the measure floor", range[RANGE_H_MIN]);
	EXPECT(range[RANGE_V_MIN] * MHZ_PER_HZ >= POLICY_IN_FRAME_RATE_MIN_MHZ,
	       "range limits: V %u Hz under the measure floor", range[RANGE_V_MIN]);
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

/*
 * for the list tools/edid_fit.py makes for a panel of another size
 * (tests/host/test_panel_sizes.py): what this policy says of every format of the two tables, one
 * line each: a name, 1 = shown at every rate it has
 */
static void print_shown(void)
{
	struct policy_in in;
	unsigned int i;
	int ok;

	for (i = 0; i < n_vics; i++) {
		if (vics[i].interlaced)
			continue;
		vic_input(&vics[i], vics[i].pixel_khz, &in);
		ok = decide_all(&in, "", 0) == POLICY_REASON_NONE;
		if (vics[i].ntsc) {
			vic_input(&vics[i],
				  (vics[i].pixel_khz * NTSC_NUM + NTSC_DEN / 2) / NTSC_DEN, &in);
			ok &= decide_all(&in, "", 0) == POLICY_REASON_NONE;
		}
		printf("SHOWN VIC%u %d\n", vics[i].vic, ok);
	}
	for (i = 0; i < n_dmts; i++)
		printf("SHOWN DMT%ux%u@%u %d\n", dmts[i].h_active, dmts[i].v_active,
		       dmts[i].refresh_hz, decide_dmt(&dmts[i], 0) == POLICY_REASON_NONE);
}

/*
 * OTHER_PANEL = 1: built for a panel of another size than the board's own. The two checks that show
 * that this test bites have numbers of the own panel and are left out, print_shown() is added
 */
#ifndef OTHER_PANEL
#define OTHER_PANEL 0
#endif

#if SILMA_FRAMEMEM
/*
 * no memory answers: the image serves the base block of EDID_FEAT_NO_FAST (ip/ddc/ddc_feat.c). The
 * VICs and detailed timings are judged without the memory anyway
 */
static void check_without_memory(uint8_t *e)
{
	const struct edid_swap *s = board_edid_no_fast;
	const uint8_t *range;
	unsigned int i;

	do
		e[s->at] = s->v;
	while (s++->at != EDID_BASE_SUM_AT);
	memory_answers = 0u;
	n_fast = 0;
	for (i = 0; i < n_dmts; i++)
		dmts[i].listed = 0;
	range = range_limits(e);
	EXPECT(range, "no range limits descriptor without the memory");
	if (!range)
		return;
	check_established(e, range);
	check_standard(e, range);
	if (!OTHER_PANEL)
		check_dmt_refused(range);
	check_range_floor(range);
	EXPECT(n_fast == 0, "%u timings over 65 Hz listed without the memory", n_fast);
	memory_answers = 1u;
}
#else
static void check_without_memory(uint8_t *e)
{
	(void)e; /* an image that does not use the memory has one EDID */
}
#endif

int main(void)
{
	static uint8_t e[EDID_SIZE];
	const uint8_t *cta = e + CTA_BLOCK;
	const uint8_t *range;
	unsigned int off, i, n_vdb = 0;

	load_vic_table();
	load_dmt_table();
	EXPECT(BOARD_EDID(e), "edid_gen failed");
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
	range = range_limits(e);
	EXPECT(range, "no range limits descriptor");
	if (range) {
		check_established(e, range);
		check_standard(e, range);
		if (!OTHER_PANEL)
			check_dmt_refused(range);
		check_range_floor(range);
	}
	EXPECT(check_amd_vrr(e, 1) == AMD_VRR_OK,
	       "the listed AMD VRR range is not shown at tier 0");
	check_interlace_refused();
	EXPECT(n_fast == FAST_LISTED, "%u timings over 65 Hz listed, want %u", n_fast, FAST_LISTED);
	check_without_memory(e);
	if (!OTHER_PANEL)
		check_amd_vrr_bites();
	else
		print_shown();
	printf("test_edid_caps: %u listed timings checked (%u VICs)\n", n_checked, n_vdb);
	return expect_summary("test_edid_caps");
}
