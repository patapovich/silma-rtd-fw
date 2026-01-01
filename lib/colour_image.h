/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Which images take the user colours: gains, black levels and a colour temperature over DDC/CI
 * (spec/ddcci/README.md "User colours"). A DEBUG DP image has no room for them, as for the preset
 * sRGB: it neither answers nor lists their codes.
 */
#ifndef SILMA_LIB_COLOUR_IMAGE_H
#define SILMA_LIB_COLOUR_IMAGE_H

#if defined(SILMA_DEBUG) && SILMA_DEBUG && defined(SILMA_DP) && SILMA_DP
#define SILMA_COLOUR_USER 0
#else
#define SILMA_COLOUR_USER 1
#endif

#endif /* SILMA_LIB_COLOUR_IMAGE_H */
