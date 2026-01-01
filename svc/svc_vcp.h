/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The user colours in the settings store and the codes of VCP 0x72 (spec/ddcci/README.md "User
 * colours", "Gamma"): the interface between svc/svc_set.c, svc/svc_ddcci.c (code bank 6) and
 * svc/svc_vcp.c (code bank 7). An image without the user colours (lib/colour_image.h) has none.
 */
#ifndef SILMA_SVC_SVC_VCP_H
#define SILMA_SVC_SVC_VCP_H

#include <stdint.h>
#include "port/compiler.h"
#include "lib/colour_image.h"
#include "lib/settings_values.h"

/* the values of the user colours in the store: the temperature, the gains, the black levels */
#define SV_IS_USER(id) (SILMA_COLOUR_USER && (id) >= SV_COLOUR_TEMP && (id) <= SV_BLACK_BLUE)

#if SILMA_COLOUR_USER
/**
 * svc_vcp_preset() - what a colour preset has for a value of the user colours
 * @id: SV_COLOUR_TEMP .. SV_BLACK_BLUE
 * @preset: any preset but COLOUR_PRESET_USER
 *
 * Context: main context; BANKED: code bank 7.
 * Return: the value in the unit of the store.
 */
uint8_t svc_vcp_preset(uint8_t id, uint8_t preset) BANKED;

/**
 * svc_vcp_user() - one value of the user colours changes
 * @live: the live values of the store by SV_* index
 * @id: SV_COLOUR_TEMP .. SV_BLACK_BLUE
 * @v: the new value, in its range of spec/settings/values.tsv
 *
 * Under a preset the user colours first take what it has in the gain stage, so the picture moves
 * by the one value; then the preset is COLOUR_PRESET_USER. A colour temperature sets the gains.
 *
 * Context: main context; BANKED: code bank 7.
 */
void svc_vcp_user(uint8_t XDATA *live, uint8_t id, uint8_t v) BANKED;

/**
 * svc_vcp_gamma_get() - Get VCP 0x72
 * @choice: the gamma choice in use, SV_GAMMA
 *
 * Context: main context; BANKED: code bank 7.
 * Return: the value, spec/ddcci/README.md "Gamma"; the choice sRGB has no MCCS value and answers
 * that of 2.2, the nearest power law.
 */
uint16_t svc_vcp_gamma_get(uint8_t choice) BANKED;

/**
 * svc_vcp_gamma_choice() - the choice a Set VCP 0x72 asks for
 * @v: the value, spec/ddcci/README.md "Gamma"
 *
 * Context: main context; BANKED: code bank 7.
 * Return: a value of SV_GAMMA, SV_NONE for one that is no choice.
 */
uint8_t svc_vcp_gamma_choice(uint16_t v) BANKED;
#else
#define svc_vcp_preset(id, preset) ((void)(id), (void)(preset), (uint8_t)0u)
#define svc_vcp_user(live, id, v)  ((void)(live), (void)(id), (void)(v))
#define svc_vcp_gamma_get(choice)  ((void)(choice), (uint16_t)0u)
#endif

#endif /* SILMA_SVC_SVC_VCP_H */
