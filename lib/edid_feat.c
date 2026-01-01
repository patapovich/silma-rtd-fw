// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Optional features of the served EDID: lib/edid_feat.h. */
#include "lib/edid_feat.h"

/**
 * edid_feat_byte() - byte @i of the EDID with one feature on
 * @edid: the image's 256-byte EDID table
 * @f: the feature
 * @i: byte number
 *
 * The bytes after the insertion move up by the feature's length; the table ends with at least that
 * many padding zeros (tools/gen_edid.py checks it). The checksum byte (EDID_CTA_SUM_AT) is not
 * valid here: the caller sums what it writes.
 *
 * Return: the byte
 */
uint8_t edid_feat_byte(const uint8_t CODE *edid, const struct edid_feat CODE *f, uint8_t i)
{
	if (i == EDID_CTA_DTD_AT)
		return (uint8_t)(edid[i] + f->len);
	if (i == EDID_CTA_FLAGS_AT)
		return edid[i] | f->flags;
	if (i < f->at)
		return edid[i];
	i -= f->at;
	if (i < f->len)
		return f->blk[i];
	return edid[(uint8_t)(i + f->at - f->len)];
}
