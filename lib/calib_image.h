/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Which images keep a calibration table and have the colour preset that shows it
 * (spec/ddcci/README.md "Calibration table"): those with the user colours, on a board whose flash
 * table has the two sectors. A table may have a colour matrix (points 256 .. 258).
 */
#ifndef SILMA_LIB_CALIB_IMAGE_H
#define SILMA_LIB_CALIB_IMAGE_H

#include "flash_layout.h"
#include "lib/colour_image.h"

#if SILMA_COLOUR_USER && defined(FLASH_CALIB_A_START)
#define SILMA_CALIB 1
#else
#define SILMA_CALIB 0
#endif

#endif /* SILMA_LIB_CALIB_IMAGE_H */
