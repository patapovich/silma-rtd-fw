/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_IP_DDC_H
#define SILMA_IP_DDC_H

#include "lib/hdmi2_image.h"
#include "port/compiler.h"

/**
 * ddc_isp_edid_init() - set up the ISP slave and the DDC channels, serve the EDID (phase 04)
 *
 * The EDID is generated into DDC RAM 1, checked and served on the HDMI DDC.
 *
 * Source: seq/ddc_isp_edid.tsv.
 * Context: boot, main context.
 */
void ddc_isp_edid_init(void);

/* the images with the audio output or the frame memory (ip/ddc/ddc_feat.c, code bank 5) */
uint8_t ddc_edid_features(uint8_t feat) BANKED;

/**
 * ddc_dp_edid() - serve the EDID of the USB-C input over the DP receiver's AUX channel
 * @vary: not 0 = offer variable refresh (design:vrr): its range, and the capability
 *
 * DP images (ip/ddc/ddc_dp.c, code bank 7). After ddc_isp_edid_init(), before the AUX replies;
 * again after ddc_edid_features() (svc/svc_audio_set.c).
 * Context: main.
 */
void ddc_dp_edid(uint8_t vary) BANKED;

/**
 * ddc_dp_edid_seen() - has the source read it since ddc_dp_edid_forget()?
 *
 * The chip's EDID read flag of that channel; the AUX channel sets it too.
 * Context: main.
 * Return: not 0 for yes.
 */
uint8_t ddc_dp_edid_seen(void) BANKED;

/**
 * ddc_dp_edid_forget() - a new source, or a new EDID: clear that flag
 *
 * After the first ddc_dp_edid(): the write leaves the EDID served. Context: main.
 */
void ddc_dp_edid_forget(void) BANKED;

/**
 * ddc_vga_edid() - serve the EDID of the analog input on its DDC channel
 *
 * Images with that input (ip/ddc/ddc_vga.c). Once, after ddc_isp_edid_init(); the hardware answers
 * by itself from then on, also in power saving. A copy that does not read back keeps the NACK and
 * sets the error bit ERR_EDID.
 * Context: main.
 */
void ddc_vga_edid(void) BANKED;

/*
 * the EDID of the second HDMI connector (ip/ddc/ddc_second.c), after ddc_isp_edid_init() and again
 * after ddc_edid_features(), with the hot-plug lines low
 */
#if HDMI2_IMAGE
void ddc_second_edid(void) BANKED;
#define ddc_second() ddc_second_edid()
#else
#define ddc_second() ((void)0)
#endif

#endif /* SILMA_IP_DDC_H */
