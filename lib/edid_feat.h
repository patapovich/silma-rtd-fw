/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Optional features of the served EDID (design:audio): the image's EDID table lists none of them;
 * a feature that is on adds its data blocks to the CTA extension while the table is copied to the
 * DDC RAM. Pure, byte by byte, no buffer; host-tested (tests/host/test_edid_feat.c).
 */
#ifndef SILMA_LIB_EDID_FEAT_H
#define SILMA_LIB_EDID_FEAT_H

#include "port/compiler.h"

#define EDID_FEAT_AUDIO                                                   \
	0x01u /* (feature set bit): basic audio, audio and speaker blocks \
	       */

#define EDID_FEAT_HDR 0x02u /* (feature set bit): HDR blocks, YCbCr (design:hdr) */
#define EDID_FEAT_VRR 0x04u /* (feature set bit): variable refresh (design:vrr) */
#define EDID_FEATS    3u    /* feature n has bit n of the set */

#define EDID_FEAT_BLK_MAX 9u /* the largest feature: the AMD VRR data block */

/* places in the extension block, as offsets of the 256-byte table */
#define EDID_CTA_DTD_AT   0x82u /* where the detailed timings start */
#define EDID_CTA_FLAGS_AT 0x83u /* feature flags and the native timing count */
#define EDID_CTA_SUM_AT   0xFFu /* checksum: the block's bytes sum to 0 */
#define EDID_CTA_AT       0x80u /* first byte of the extension */

/**
 * struct edid_feat - one optional feature (generated: tools/gen_edid.py)
 * @at: table offset where the feature's blocks go (after the video data block)
 * @len: length of the blocks
 * @flags: bits the feature sets in the extension's flags byte
 * @blk: the data blocks
 */
struct edid_feat {
	uint8_t at;
	uint8_t len;
	uint8_t flags;
	uint8_t blk[EDID_FEAT_BLK_MAX];
};

uint8_t edid_feat_byte(const uint8_t CODE *edid, const struct edid_feat CODE *f, uint8_t feat,
		       uint8_t i);

#endif /* SILMA_LIB_EDID_FEAT_H */
