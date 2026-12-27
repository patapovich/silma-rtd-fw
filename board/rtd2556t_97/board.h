/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* RTD2556T 9.7 inch board (spec/board/rtd2556t_97.md): the first images and the link */
#ifndef SILMA_BOARD_RTD2556T_97_H
#define SILMA_BOARD_RTD2556T_97_H

#include "port/compiler.h"
#include "lib/edid_gen.h"
#include "lib/records.h" /* bool */

/*
 * LED pins of the board (spec/board/rtd2556t_97.md "Pins"): P8.4 and P8.5, one for each side of the
 * factory firmware's looks
 */
#define BOARD_LEDS 2u /* belief, until somebody has seen them */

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
/*
 * LED1 = P8.4, lit without a picture: "red"; LED2 = P8.5, lit with one: "green". The names follow
 * the first board's looks; which colours this board's LEDs have, nobody has seen yet
 */
#define BOARD_LED1_FOR(c) ((c) == LED_COL_RED || (c) == LED_COL_BOTH)
#define BOARD_LED2_FOR(c) ((c) == LED_COL_GREEN || (c) == LED_COL_BOTH)

/* the EDID table the image serves (tools/first_edid.py; a first image makes it in its folder) */
extern const uint8_t CODE board_edid[EDID_SIZE];

/*
 * HDMI input: receiver port D2 (loader/first_rxmac.c), the lanes as the board wires them (
 *)
 */
#define BOARD_HDMI_PORT    2u
#define BOARD_HDMI_SWAP_BR 1u /* 1 = blue and red lanes swapped */
#define BOARD_HDMI_SWAP_PN 1u /* 1 = P and N of every lane swapped */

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
