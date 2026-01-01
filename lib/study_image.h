/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * SILMA_STUDY: 1 in an image with the bench studies: the 8051 core test C5 41 (spec/core_test.md)
 * and the colour stage proof C5 49 (design:colour). DEBUG images without LAB and DP, which have no
 * room for them. A DEBUG image with the image updater (layout L1b, spec/update/protocol.md
 * UP.T.IMAGE) leaves them out as well: the updater takes 14 KB of its code banks. The condition
 * `study` of spec/build/modules.tsv links the same modules.
 */
#ifndef SILMA_LIB_STUDY_IMAGE_H
#define SILMA_LIB_STUDY_IMAGE_H

#if defined(SILMA_DEBUG) && SILMA_DEBUG && !(defined(SILMA_LAB) && SILMA_LAB) && \
	!(defined(SILMA_DP) && SILMA_DP) && !defined(SILMA_UPD)
#define SILMA_STUDY 1
#else
#define SILMA_STUDY 0
#endif

#endif /* SILMA_LIB_STUDY_IMAGE_H */
