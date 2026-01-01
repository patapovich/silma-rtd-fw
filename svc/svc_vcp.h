/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The VCP codes of the user colours (spec/ddcci/README.md "User colours"): the interface between
 * the DDC/CI service (svc/svc_ddcci.c, code bank 6) and svc/svc_vcp.c (code bank 7). An image
 * without the user colours (lib/colour_image.h) answers none of them.
 */
#ifndef SILMA_SVC_SVC_VCP_H
#define SILMA_SVC_SVC_VCP_H

#include <stdint.h>
#include "port/compiler.h"
#include "lib/colour_image.h"
#include "lib/records.h" /* bool */

#if SILMA_COLOUR_USER
/**
 * svc_vcp_colour_get() - Get VCP of a code of the user colours
 * @vcp: the VCP code
 * @preset: the live colour preset (SV_COLOUR), COLOUR_PRESET_USER included: the values of another
 *          preset are those it has in the gain stage
 *
 * Context: main context; BANKED: code bank 7.
 * Return: the maximum in the high byte (never 0) and the value in the low byte; 0 for another code
 * and for a write-only one.
 */
uint16_t svc_vcp_colour_get(uint8_t vcp, uint8_t preset) BANKED;

/**
 * svc_vcp_colour_set() - Set VCP of a code of the user colours
 * @vcp: the VCP code
 * @v: the new value, a value above 255 as 255
 * @preset: the live colour preset: a gain or black level set under another preset than the user
 *          colours starts from the values of that preset
 *
 * Changes the values of ip/colour/contrast.h and ip/colour/sathue.h only: the caller hands the
 * preset to the settings store and, when it took it, calls svc_disp_user().
 *
 * Context: main context; BANKED: code bank 7.
 * Return: the preset to set, @preset for saturation and hue; SV_NONE for another code, a read-only
 * one and a restore with value 0.
 */
uint8_t svc_vcp_colour_set(uint8_t vcp, uint8_t v, uint8_t preset) BANKED;

/**
 * svc_vcp_gamma_get() - Get VCP 0x72, the gamma choice in use
 *
 * Context: main context; BANKED: code bank 7.
 * Return: the value, spec/ddcci/README.md "Gamma"; the choice sRGB has no MCCS value and answers
 * that of 2.2, the nearest power law.
 */
uint16_t svc_vcp_gamma_get(void) BANKED;

/**
 * svc_vcp_gamma_set() - Set VCP 0x72
 * @v: the value, spec/ddcci/README.md "Gamma"
 *
 * Changes colour_user_gamma (ip/colour/contrast.h) only: the caller calls svc_disp_user().
 *
 * Context: main context; BANKED: code bank 7.
 * Return: false for a value that is no choice, nothing changed then.
 */
bool svc_vcp_gamma_set(uint16_t v) BANKED;

/* whether svc_vcp_colour_get() knew the code, from its return value */
#define svc_vcp_colour_known(cur) ((cur) != 0u)
#else
#define svc_vcp_colour_get(vcp, preset) ((void)(vcp), (void)(preset), (uint16_t)0u)
#define svc_vcp_colour_known(cur)       ((void)(cur), false)
#define svc_vcp_gamma_get()             0u
#endif

#endif /* SILMA_SVC_SVC_VCP_H */
