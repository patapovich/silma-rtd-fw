// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * EDID generator. Byte layout: (base block), (extension)
 * (vendor block). No library calls (no memset/memcpy): the target build links no string helpers.
 */
#include "lib/edid_gen.h"

/* fields of a byte that holds parts of several values */
#define LOW4 0x0Fu
#define LOW2 0x03u

/* the base block: places, counts and what the codes count from */
#define HEADER_LAST 7u /* the header: 00, six times FF, 00 */
#define LETTER_M    0x1Fu
#define SERIAL_AT   12u
#define SERIAL_LEN  4u
#define CHROMA_N    8u
#define CHROMA_AT   27u /* their high bytes */
#define STD_N       8u
#define STD_AT      38u
#define STD_H_LESS  31u /* H active / 8 less this */
#define STD_HZ_LESS 60u
#define STD_HZ_M    0x3Fu
#define DTD_AT      54u
#define DTD_LEN     18u
#define SUM_AT      (EDID_BLOCK_SIZE - 1u)
/* a display descriptor: three zero bytes, its tag, zero, the data */
#define DESC_ZEROS     3u
#define DESC_TAG_RANGE 0xFDu
#define DESC_TAG_NAME  0xFCu
#define DESC_DATA      5u
#define DESC_END       0x0Au /* line feed: the end of the data, */
#define DESC_PAD       0x20u /* spaces behind it */
#define RANGE_PAD_AT   12u

/* the extension block; the head of a data block = its tag in bits 7:5 and its length */
#define CTA_TAG        0x02u
#define CTA_HEAD       4u
#define CTA_FLAGS_M    0xF0u
#define CTA_BLK_VIDEO  0x40u
#define CTA_BLK_VENDOR 0x60u
#define CTA_BLK_EXT    0xE0u /* its second byte is the extended tag */
#define CTA_EXT_VCAPS  0x00u /* video capability data block */
#define VCAPS_LEN      2u
#define VENDOR_HEAD    4u /* of a vendor block: head and id (3) */
/* the vendor block: its id, its length without and with the highest TMDS clock */
#define OUI_HDMI     0x000C03ul
#define HDMI_LEN     5u
#define HDMI_LEN_MAX 7u
/* the two blocks of variable refresh: ids, lengths, unused bytes in the second */
#define OUI_AMD  0x00001Aul
#define AMD_LEN  8u
#define OUI_HF   0xC45DD8ul
#define HF_LEN   10u
#define HF_ZEROS 4u

static void put_dtd(uint8_t XDATA *p, const struct edid_dtd CODE *d)
{
	p[0] = LO8(d->pclk_10khz);
	p[1] = HI8(d->pclk_10khz);
	p[2] = LO8(d->h_active);
	p[3] = LO8(d->h_blank);
	p[4] = (uint8_t)((uint8_t)((HI8(d->h_active) & LOW4) << 4) | (HI8(d->h_blank) & LOW4));
	p[5] = LO8(d->v_active);
	p[6] = LO8(d->v_blank);
	p[7] = (uint8_t)((uint8_t)((HI8(d->v_active) & LOW4) << 4) | (HI8(d->v_blank) & LOW4));
	p[8] = LO8(d->h_front);
	p[9] = LO8(d->h_sync);
	p[10] = (uint8_t)((uint8_t)((d->v_front & LOW4) << 4) | (d->v_sync & LOW4));
	p[11] = (uint8_t)((uint8_t)((HI8(d->h_front) & LOW2) << 6) |
			  (uint8_t)((HI8(d->h_sync) & LOW2) << 4) |
			  (uint8_t)(((d->v_front >> 4) & LOW2) << 2) | ((d->v_sync >> 4) & LOW2));
	p[12] = LO8(d->h_mm);
	p[13] = LO8(d->v_mm);
	p[14] = (uint8_t)((uint8_t)((HI8(d->h_mm) & LOW4) << 4) | (HI8(d->v_mm) & LOW4));
	p[15] = 0u;
	p[16] = 0u;
	p[17] = d->flags;
}

static void put_zero(uint8_t XDATA *p, uint8_t n)
{
	while (n != 0u) {
		*p = 0u;
		p++;
		n--;
	}
}

uint8_t edid_block_sum(const uint8_t XDATA *blk, uint8_t n)
{
	uint8_t s = 0u;

	do {
		s = (uint8_t)(s + *blk);
		blk++;
	} while (--n != 0u);
	return s;
}

static uint8_t letter(char c)
{
	return (uint8_t)((uint8_t)c - (uint8_t)'A' + 1u) & LETTER_M;
}

/* base block bytes 0-24: header, maker, product, date, version, basic display data */
static void put_identity(const struct edid_cfg CODE *cfg, uint8_t XDATA *out)
{
	uint8_t i;
	uint16_t mfg;

	out[0] = 0x00u;
	for (i = 1u; i < HEADER_LAST; i++)
		out[i] = U8_MAX;
	out[7] = 0x00u;
	/* manufacturer: three 5-bit letters, big-endian */
	mfg = (uint16_t)((uint16_t)letter(cfg->mfg[0]) << 10);
	mfg |= (uint16_t)((uint16_t)letter(cfg->mfg[1]) << 5);
	mfg |= (uint16_t)letter(cfg->mfg[2]);
	out[8] = HI8(mfg);
	out[9] = LO8(mfg);
	out[10] = LO8(cfg->product);
	out[11] = HI8(cfg->product);
	put_zero(out + SERIAL_AT, SERIAL_LEN); /* no serial number */
	out[16] = cfg->week;
	out[17] = cfg->year_since_1990;
	out[18] = cfg->version;
	out[19] = cfg->revision;
	out[20] = cfg->input;
	out[21] = cfg->h_cm;
	out[22] = cfg->v_cm;
	out[23] = cfg->gamma_code;
	out[24] = cfg->features;
}

/* base block bytes 25-37: chromaticity, established timings */
static void put_colour(const struct edid_cfg CODE *cfg, uint8_t XDATA *out)
{
	uint8_t i;

	/* chromaticity: low 2 bits packed in bytes 25/26, high 8 bits in 27..34 */
	out[25] = (uint8_t)((uint8_t)((cfg->chroma[0] & LOW2) << 6) |
			    (uint8_t)((cfg->chroma[1] & LOW2) << 4) |
			    (uint8_t)((cfg->chroma[2] & LOW2) << 2) |
			    (uint8_t)(cfg->chroma[3] & LOW2));
	out[26] = (uint8_t)((uint8_t)((cfg->chroma[4] & LOW2) << 6) |
			    (uint8_t)((cfg->chroma[5] & LOW2) << 4) |
			    (uint8_t)((cfg->chroma[6] & LOW2) << 2) |
			    (uint8_t)(cfg->chroma[7] & LOW2));
	for (i = 0u; i < CHROMA_N; i++)
		out[CHROMA_AT + i] = (uint8_t)(cfg->chroma[i] >> 2);
	out[35] = cfg->established[0];
	out[36] = cfg->established[1];
	out[37] = cfg->established[2];
}

/* base block bytes 38-53: standard timings */
static void put_std(const struct edid_cfg CODE *cfg, uint8_t XDATA *out)
{
	uint8_t XDATA *p;
	uint8_t i;

	for (i = 0u; i < STD_N; i++) {
		p = out + STD_AT + (uint8_t)(i << 1);
		if (cfg->std[i].h_active == 0u) {
			p[0] = 0x01u;
			p[1] = 0x01u;
		} else {
			p[0] = (uint8_t)((cfg->std[i].h_active >> 3) - STD_H_LESS);
			p[1] = (uint8_t)((uint8_t)((cfg->std[i].aspect & LOW2) << 6) |
					 (uint8_t)((cfg->std[i].refresh - STD_HZ_LESS) & STD_HZ_M));
		}
	}
}

/* base block bytes 54-125: the four 18-byte descriptors */
static void put_descriptors(const struct edid_cfg CODE *cfg, uint8_t XDATA *out)
{
	uint8_t XDATA *p;
	uint8_t i;

	/* descriptors 1 and 2: detailed timings */
	put_dtd(out + DTD_AT, &cfg->dtd[0]);
	put_dtd(out + DTD_AT + DTD_LEN, &cfg->dtd[1]);
	/* descriptor 3: range limits */
	p = out + DTD_AT + (DTD_LEN << 1);
	put_zero(p, DESC_ZEROS);
	p[3] = DESC_TAG_RANGE;
	p[4] = 0x00u;
	p[5] = cfg->range_v_min;
	p[6] = cfg->range_v_max;
	p[7] = cfg->range_h_min;
	p[8] = cfg->range_h_max;
	p[9] = cfg->range_pclk_10mhz;
	p[10] = cfg->range_timing;
	p[11] = DESC_END;
	for (i = RANGE_PAD_AT; i < DTD_LEN; i++)
		p[i] = DESC_PAD;
	/* descriptor 4: monitor name */
	p = out + DTD_AT + (DTD_LEN << 1) + DTD_LEN;
	put_zero(p, DESC_ZEROS);
	p[3] = DESC_TAG_NAME;
	p[4] = 0x00u;
	for (i = 0u; i < EDID_NAME_LEN; i++)
		p[DESC_DATA + i] = (uint8_t)cfg->name[i];
}

/* head and id of a vendor-specific data block of @len bytes; returns the place behind them */
static uint8_t XDATA *put_vendor(uint8_t XDATA *p, uint32_t oui, uint8_t len)
{
	p[0] = (uint8_t)(CTA_BLK_VENDOR | len);
	p[1] = LO8(oui);
	p[2] = HI8(oui);
	p[3] = HI8_24(oui);
	return p + VENDOR_HEAD;
}

/*
 * HDMI vendor-specific data block at p[n]: tag 3, IEEE OUI 00-0C-03 (least significant byte first);
 * returns the offset after it
 */
static uint8_t put_hdmi_block(const struct edid_cfg CODE *cfg, uint8_t XDATA *p, uint8_t n)
{
	uint8_t len = (cfg->hdmi_max_tmds_5mhz != 0u) ? HDMI_LEN_MAX : HDMI_LEN;

	p = put_vendor(p + n, OUI_HDMI, len);
	p[0] = cfg->hdmi_phys_a;
	p[1] = cfg->hdmi_phys_b;
	if (cfg->hdmi_max_tmds_5mhz != 0u) {
		p[2] = cfg->hdmi_options;
		p[3] = cfg->hdmi_max_tmds_5mhz;
	}
	return (uint8_t)(n + 1u + len);
}

/*
 * AMD VRR vendor-specific data block at p[n] (design:vrr): tag 3, IEEE OUI 00-00-1A (least
 * significant byte first), version 1.1, minimum and maximum refresh in Hz, flags 0 (no MCCS range
 * switch). No public AMD document: the layout is the one the public EDID decoder edid-decode
 * prints; returns the offset after it, or @n when the description has no range
 */
static uint8_t put_amd_block(const struct edid_cfg CODE *cfg, uint8_t XDATA *p, uint8_t n)
{
	if (cfg->amd_vrr_max_hz == 0u)
		return n;
	p = put_vendor(p + n, OUI_AMD, AMD_LEN);
	p[0] = 0x01u; /* version 1 */
	p[1] = 0x01u; /* .1 */
	p[2] = cfg->amd_vrr_min_hz;
	p[3] = cfg->amd_vrr_max_hz;
	p[4] = 0x00u;
	return (uint8_t)(n + 1u + AMD_LEN);
}

/*
 * HDMI Forum vendor-specific data block at p[n] (design:vrr): tag 3, IEEE OUI C4-5D-D8 (least
 * significant byte first), version 1, no higher clock and no other feature, the VRR range: the
 * lowest rate in bits 5:0, the highest in the last byte (its bits 9:8 are 0 here). No public
 * document: layout and limits are those of the public EDID decoder edid-decode
 */
static uint8_t put_hf_block(const struct edid_cfg CODE *cfg, uint8_t XDATA *p, uint8_t n)
{
	if (cfg->hf_vrr_min_hz == 0u)
		return n;
	p = put_vendor(p + n, OUI_HF, HF_LEN);
	p[0] = 0x01u; /* version 1 */
	put_zero(p + 1, HF_ZEROS);
	p[5] = cfg->hf_vrr_min_hz;
	p[6] = cfg->hf_vrr_max_hz;
	return (uint8_t)(n + 1u + HF_LEN);
}

/*
 * video capability data block at p[n], behind the vendor blocks: ip/ddc/ddc_dp.c takes
 * an extended block in front of the HDMI block for one of HDR; returns the offset after it
 */
static uint8_t put_caps_block(const struct edid_cfg CODE *cfg, uint8_t XDATA *p, uint8_t n)
{
	if (cfg->video_caps == 0u)
		return n;
	p += n;
	p[0] = (uint8_t)(CTA_BLK_EXT | VCAPS_LEN);
	p[1] = CTA_EXT_VCAPS;
	p[2] = cfg->video_caps;
	return (uint8_t)(n + 1u + VCAPS_LEN);
}

/* CTA-861 extension block at p: false when the description does not fit */
static bool put_cta(const struct edid_cfg CODE *cfg, uint8_t XDATA *p)
{
	uint8_t i;
	uint8_t n = CTA_HEAD;

	p[0] = CTA_TAG;
	p[1] = cfg->cta_revision;
	p[3] = (uint8_t)((uint8_t)(cfg->cta_flags & CTA_FLAGS_M) | (cfg->cta_native_dtds & LOW4));
	/* video data block: tag 2 */
	if (cfg->n_vics > EDID_MAX_VICS) /* EDID_MAX_VICS < 32: fits the 5-bit length */
		return false;
	if (cfg->n_vics != 0u) {
		p[n] = (uint8_t)(CTA_BLK_VIDEO | cfg->n_vics);
		n++;
		for (i = 0u; i < cfg->n_vics; i++) {
			p[n] = cfg->vics[i];
			n++;
		}
	}
	n = put_hdmi_block(cfg, p, n);
	n = put_amd_block(cfg, p, n);
	if (cfg->hf_vrr_min_hz > EDID_HF_VRR_MIN_TOP ||
	    (cfg->hf_vrr_max_hz != 0u && cfg->hf_vrr_max_hz < EDID_HF_VRR_MAX_LOW))
		return false;
	n = put_hf_block(cfg, p, n);
	n = put_caps_block(cfg, p, n);
	p[2] = n; /* detailed timings start here */
	if (cfg->n_cta_dtd > EDID_MAX_CTA_DTD ||
	    (uint16_t)n + (uint16_t)cfg->n_cta_dtd * DTD_LEN > SUM_AT) {
		return false;
	}
	for (i = 0u; i < cfg->n_cta_dtd; i++) {
		put_dtd(p + n, &cfg->cta_dtd[i]);
		n = (uint8_t)(n + DTD_LEN);
	}
	put_zero(p + n, (uint8_t)(SUM_AT - n));
	p[127] = (uint8_t)(0u - edid_block_sum(p, SUM_AT));
	return true;
}

bool edid_gen(const struct edid_cfg CODE *cfg, uint8_t XDATA *out)
{
	put_identity(cfg, out);
	put_colour(cfg, out);
	put_std(cfg, out);
	put_descriptors(cfg, out);
	out[126] = 1u; /* one extension block */
	out[127] = (uint8_t)(0u - edid_block_sum(out, SUM_AT));
	return put_cta(cfg, out + EDID_BLOCK_SIZE);
}
