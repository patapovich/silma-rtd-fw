/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The states of the LED service (svc/svc_led.c), the same numbers on every board: the status block
 * (ST_LED) shows them. The looks of the factory firmware stand in spec/board/<board>.md; searching,
 * power saving and picture show the LED settings (spec/led_menu.md).
 */
#ifndef SILMA_SVC_LED_STATES_H
#define SILMA_SVC_LED_STATES_H

/* spec/board/pcb800869.md "M0 states" */
#define LED_ST_BOOT             0u /* all dark */
#define LED_ST_HOLDOFF          1u /* all lit */
#define LED_ST_RUN              2u /* the same; searching: the look No picture */
#define LED_ST_SAFE             3u /* the same; one LED toggles */
#define LED_SAFE_HALF_PERIOD_MS 500u
/* factory state table, spec/board/pcb800869.md "M2 states" */
#define LED_ST_SAVE   4u /* power saving; the look No picture */
#define LED_ST_ACTIVE 5u /* picture active; the look With picture */

#endif /* SILMA_SVC_LED_STATES_H */
