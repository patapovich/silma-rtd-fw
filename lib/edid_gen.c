// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * EDID generator. Byte layout: (base block), (extension)
 * (vendor block). No library calls (no memset/memcpy): the target build links no string helpers.
 */
#include "lib/edid_gen.h"

static void put_dtd(uint8_t XDATA *p, const struct edid_dtd CODE *d)
{
	p[0] = LO8(d->pclk_10khz);
	p[1] = HI8(d->pclk_10khz);
	p[2] = LO8(d->h_active);
	p[3] = LO8(d->h_blank);
	p[4] = (uint8_t)((uint8_t)((HI8(d->h_active) & 0x0Fu) << 4) | (HI8(d->h_blank) & 0x0Fu));
	p[5] = LO8(d->v_active);
	p[6] = LO8(d->v_blank);
	p[7] = (uint8_t)((uint8_t)((HI8(d->v_active) & 0x0Fu) << 4) | (HI8(d->v_blank) & 0x0Fu));
	p[8] = LO8(d->h_front);
	p[9] = LO8(d->h_sync);
	p[10] = (uint8_t)((uint8_t)((d->v_front & 0x0Fu) << 4) | (d->v_sync & 0x0Fu));
	p[11] = (uint8_t)((uint8_t)((HI8(d->h_front) & 0x03u) << 6) |
			  (uint8_t)((HI8(d->h_sync) & 0x03u) << 4) |
			  (uint8_t)(((d->v_front >> 4) & 0x03u) << 2) | ((d->v_sync >> 4) & 0x03u));
	p[12] = LO8(d->h_mm);
	p[13] = LO8(d->v_mm);
	p[14] = (uint8_t)((uint8_t)((HI8(d->h_mm) & 0x0Fu) << 4) | (HI8(d->v_mm) & 0x0Fu));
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
	return (uint8_t)((uint8_t)c - (uint8_t)'A' + 1u) & 0x1Fu;
}

/* base block bytes 0-24: header, maker, product, date, version, basic display data */
static void put_identity(const struct edid_cfg CODE *cfg, uint8_t XDATA *out)
{
	uint8_t i;
	uint16_t mfg;

	out[0] = 0x00u;
	for (i = 1u; i < 7u; i++)
		out[i] = 0xFFu;
	out[7] = 0x00u;
	/* manufacturer: three 5-bit letters, big-endian */
	mfg = (uint16_t)((uint16_t)letter(cfg->mfg[0]) << 10);
	mfg |= (uint16_t)((uint16_t)letter(cfg->mfg[1]) << 5);
	mfg |= (uint16_t)letter(cfg->mfg[2]);
	out[8] = HI8(mfg);
	out[9] = LO8(mfg);
	out[10] = LO8(cfg->product);
	out[11] = HI8(cfg->product);
	put_zero(out + 12, 4u); /* no serial number */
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
	out[25] = (uint8_t)((uint8_t)((cfg->chroma[0] & 3u) << 6) |
			    (uint8_t)((cfg->chroma[1] & 3u) << 4) |
			    (uint8_t)((cfg->chroma[2] & 3u) << 2) | (uint8_t)(cfg->chroma[3] & 3u));
	out[26] = (uint8_t)((uint8_t)((cfg->chroma[4] & 3u) << 6) |
			    (uint8_t)((cfg->chroma[5] & 3u) << 4) |
			    (uint8_t)((cfg->chroma[6] & 3u) << 2) | (uint8_t)(cfg->chroma[7] & 3u));
	for (i = 0u; i < 8u; i++)
		out[27u + i] = (uint8_t)(cfg->chroma[i] >> 2);
	out[35] = cfg->established[0];
	out[36] = cfg->established[1];
	out[37] = cfg->established[2];
}

/* base block bytes 38-53: standard timings */
static void put_std(const struct edid_cfg CODE *cfg, uint8_t XDATA *out)
{
	uint8_t XDATA *p;
	uint8_t i;

	for (i = 0u; i < 8u; i++) {
		p = out + 38u + (uint8_t)(i << 1);
		if (cfg->std[i].h_active == 0u) {
			p[0] = 0x01u;
			p[1] = 0x01u;
		} else {
			p[0] = (uint8_t)((cfg->std[i].h_active >> 3) - 31u);
			p[1] = (uint8_t)((uint8_t)((cfg->std[i].aspect & 3u) << 6) |
					 (uint8_t)((cfg->std[i].refresh - 60u) & 0x3Fu));
		}
	}
}

/* base block bytes 54-125: the four 18-byte descriptors */
static void put_descriptors(const struct edid_cfg CODE *cfg, uint8_t XDATA *out)
{
	uint8_t XDATA *p;
	uint8_t i;

	/* descriptors 1 and 2: detailed timings */
	put_dtd(out + 54, &cfg->dtd[0]);
	put_dtd(out + 72, &cfg->dtd[1]);
	/* descriptor 3: range limits */
	p = out + 90;
	put_zero(p, 3u);
	p[3] = 0xFDu;
	p[4] = 0x00u;
	p[5] = cfg->range_v_min;
	p[6] = cfg->range_v_max;
	p[7] = cfg->range_h_min;
	p[8] = cfg->range_h_max;
	p[9] = cfg->range_pclk_10mhz;
	p[10] = cfg->range_timing;
	p[11] = 0x0Au;
	for (i = 12u; i < 18u; i++)
		p[i] = 0x20u;
	/* descriptor 4: monitor name */
	p = out + 108;
	put_zero(p, 3u);
	p[3] = 0xFCu;
	p[4] = 0x00u;
	for (i = 0u; i < EDID_NAME_LEN; i++)
		p[5u + i] = (uint8_t)cfg->name[i];
}

/*
 * HDMI vendor-specific data block at p[n]: tag 3, IEEE OUI 00-0C-03 (least significant byte first);
 * returns the offset after it
 */
static uint8_t put_hdmi_block(const struct edid_cfg CODE *cfg, uint8_t XDATA *p, uint8_t n)
{
	p[n] = (uint8_t)(0x60u | ((cfg->hdmi_max_tmds_5mhz != 0u) ? 7u : 5u));
	p[n + 1u] = 0x03u;
	p[n + 2u] = 0x0Cu;
	p[n + 3u] = 0x00u;
	p[n + 4u] = cfg->hdmi_phys_a;
	p[n + 5u] = cfg->hdmi_phys_b;
	n = (uint8_t)(n + 6u);
	if (cfg->hdmi_max_tmds_5mhz != 0u) {
		p[n] = 0x00u; /* no deep colour, no other options */
		p[n + 1u] = cfg->hdmi_max_tmds_5mhz;
		n = (uint8_t)(n + 2u);
	}
	return n;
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
	p[n] = (uint8_t)(0x60u | 8u);
	p[n + 1u] = 0x1Au;
	p[n + 2u] = 0x00u;
	p[n + 3u] = 0x00u;
	p[n + 4u] = 0x01u; /* version 1 */
	p[n + 5u] = 0x01u; /* .1 */
	p[n + 6u] = cfg->amd_vrr_min_hz;
	p[n + 7u] = cfg->amd_vrr_max_hz;
	p[n + 8u] = 0x00u;
	return (uint8_t)(n + 9u);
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
	p[n] = (uint8_t)(0x60u | 10u);
	p[n + 1u] = 0xD8u;
	p[n + 2u] = 0x5Du;
	p[n + 3u] = 0xC4u;
	p[n + 4u] = 0x01u; /* version 1 */
	put_zero(p + n + 5u, 4u);
	p[n + 9u] = cfg->hf_vrr_min_hz;
	p[n + 10u] = cfg->hf_vrr_max_hz;
	return (uint8_t)(n + 11u);
}

/* CTA-861 extension block at p: false when the description does not fit */
static bool put_cta(const struct edid_cfg CODE *cfg, uint8_t XDATA *p)
{
	uint8_t i;
	uint8_t n = 4u;

	p[0] = 0x02u;
	p[1] = cfg->cta_revision;
	p[3] = (uint8_t)((uint8_t)(cfg->cta_flags & 0xF0u) | (cfg->cta_native_dtds & 0x0Fu));
	/* video data block: tag 2 */
	if (cfg->n_vics > EDID_MAX_VICS) /* EDID_MAX_VICS < 32: fits the 5-bit length */
		return false;
	if (cfg->n_vics != 0u) {
		p[n] = (uint8_t)(0x40u | cfg->n_vics);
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
	p[2] = n; /* detailed timings start here */
	if (cfg->n_cta_dtd > EDID_MAX_CTA_DTD ||
	    (uint16_t)n + (uint16_t)cfg->n_cta_dtd * 18u > 127u) {
		return false;
	}
	for (i = 0u; i < cfg->n_cta_dtd; i++) {
		put_dtd(p + n, &cfg->cta_dtd[i]);
		n = (uint8_t)(n + 18u);
	}
	put_zero(p + n, (uint8_t)(127u - n));
	p[127] = (uint8_t)(0u - edid_block_sum(p, 127u));
	return true;
}

bool edid_gen(const struct edid_cfg CODE *cfg, uint8_t XDATA *out)
{
	put_identity(cfg, out);
	put_colour(cfg, out);
	put_std(cfg, out);
	put_descriptors(cfg, out);
	out[126] = 1u; /* one extension block */
	out[127] = (uint8_t)(0u - edid_block_sum(out, 127u));
	return put_cta(cfg, out + 128);
}
