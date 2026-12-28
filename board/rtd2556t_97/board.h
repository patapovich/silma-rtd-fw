/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* RTD2556T 9.7 inch board (spec/board/rtd2556t_97.md): the first images and the link */
#ifndef SILMA_BOARD_RTD2556T_97_H
#define SILMA_BOARD_RTD2556T_97_H

#include "port/compiler.h"
#include "lib/edid_gen.h"
#include "lib/records.h"  /* bool */
#include "board_wiring.h" /* LEDs, HDMI wiring: hw/boards/rtd2556t_97.conf */

/*
 * states of the LED service (svc/svc_led.c). The factory firmware has the looks of the first board:
 * one LED while it searches and in power saving, the other one with a picture, none when off
 */
#define LED_ST_BOOT             0u
#define LED_ST_HOLDOFF          1u
#define LED_ST_RUN              2u   /* the numbers of the first board */
#define LED_ST_SAFE             3u   /* the same */
#define LED_ST_SAVE             4u   /* the same */
#define LED_ST_ACTIVE           5u   /* the same */
#define LED_SAFE_HALF_PERIOD_MS 500u /* the same */

/* the EDID table the image serves (tools/first_edid.py; a first image makes it in its folder) */
extern const uint8_t CODE board_edid[EDID_SIZE];

/*
 * the external lines INT0 and INT1 of the chip: something on this board holds both low all the
 * time, and with a line on the INT1 handler never lets the main loop run. 0 =
 * off. A first image leaves them on and looks for itself (loader/first_int1.c)
 */
#ifdef SILMA_FIRST
#define BOARD_EXT_INT_LINES 1u
#else
#define BOARD_EXT_INT_LINES 0u
#endif

void board_hdmi_hpd(bool asserted);
bool board_hdmi_hpd_up(void);

#endif /* SILMA_BOARD_RTD2556T_97_H */
