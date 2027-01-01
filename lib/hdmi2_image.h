/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Images with the board's second HDMI connector: the list of timings on its own DDC channel and its
 * hot plug (ip/ddc/ddc_second.c, chip/<chip>/hdmi.c), the drivers of its receiver
 * (ip/hdmi_rx/port3.h) and the choice of the connector (svc/svc_hdmi.c rx_port()).
 */
#ifndef SILMA_LIB_HDMI2_IMAGE_H
#define SILMA_LIB_HDMI2_IMAGE_H

/*
 * the images with the frame memory, the normal ones of the board that has the connector. In
 * the others (FRAMEMEM=0, for the bench) it stays dead, and the menu's row Input falls back to Auto
 */
#ifndef HDMI2_IMAGE /* the host tests set it */
#if defined(SILMA_FRAMEMEM) && SILMA_FRAMEMEM
#include "board_wiring.h" /* BOARD_HDMI2; an image for a board nobody knows has no such file */
#define HDMI2_IMAGE BOARD_HDMI2
#else
#define HDMI2_IMAGE 0
#endif
#endif

#endif /* SILMA_LIB_HDMI2_IMAGE_H */
