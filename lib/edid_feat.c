// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Optional features of the served EDID: lib/edid_feat.h. */
#include "lib/edid_feat.h"

/**
 * edid_feat_byte() - byte @i of the EDID with a set of features on
 * @edid: the image's 256-byte EDID table
 * @f: the features, EDID_FEATS of them, all with the same place @at: their blocks follow each other
 * @feat: EDID_FEAT_* bits: those that are on
 * @i: byte number
 *
 * The bytes after the insertion move up by the features' length; the table ends with at least that
 * many padding zeros (tools/gen_edid.py checks it). The checksum byte (EDID_CTA_SUM_AT) is not
 * valid here: the caller sums what it writes.
 *
 * Return: the byte
 */
uint8_t edid_feat_byte(const uint8_t CODE *edid, const struct edid_feat CODE *f, uint8_t feat,
		       uint8_t i)
{
	uint8_t hdr = feat & EDID_FEAT_HDR;
	uint8_t v = 0u;

	if (i == EDID_CTA_DTD_AT || i == EDID_CTA_FLAGS_AT)
		v = edid[i];
	for (; feat != 0u; feat >>= 1, f++) {
		if ((feat & 1u) == 0u)
			continue;
		if (i == EDID_CTA_DTD_AT)
			v += f->len;
		if (i == EDID_CTA_FLAGS_AT)
			v |= f->flags;
		if (i < f->at)
			continue;
		i -= f->at;
		if (i < f->len)
			return f->blk[i];
		i += (uint8_t)(f->at - f->len);
	}
	if (i == EDID_CTA_DTD_AT || i == EDID_CTA_FLAGS_AT)
		return v;
	/* behind the last feature that is on @i is the table's own place */
	if (HDMIRX_DEEP_IMAGE && i == board_edid_hdmi_opt && hdr != 0u)
		return EDID_HDMI_OPT_HDR; /* the table has 0 there (tools/gen_edid.py) */
	return edid[i];
}
