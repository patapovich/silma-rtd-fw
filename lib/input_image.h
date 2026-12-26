/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Which images have HDMI as their one input: all but those with the DP receiver. The input source
 * over DDC/CI is one code there, a select in the others (spec/ddcci/README.md "Input").
 */
#ifndef SILMA_LIB_INPUT_IMAGE_H
#define SILMA_LIB_INPUT_IMAGE_H

#if defined(SILMA_DP) && SILMA_DP
#define SILMA_HDMI_ONLY 0
#else
#define SILMA_HDMI_ONLY 1
#endif

#endif /* SILMA_LIB_INPUT_IMAGE_H */
