/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* PCB800869 board facts used by M0 and M2 (spec/board/pcb800869.md). */
#ifndef SILMA_BOARD_PCB800869_H
#define SILMA_BOARD_PCB800869_H

#include "port/compiler.h"
#include "lib/edid_gen.h"
#include "lib/records.h" /* bool */

/* LEDs on the board (spec/board/pcb800869.md pins 45, 46); 0 hides the LED page */
#define BOARD_LEDS 2u

/*
 * LED states (spec/board/pcb800869.md, "M0 states"): values for LED2 (FE0F) and LED1
 * (FE0E), 0 = on
 */
#define LED_ST_BOOT             0u /* LED2 off, LED1 off */
#define LED_ST_HOLDOFF          1u /* both on */
#define LED_ST_RUN              2u /* LED2 off, LED1 (red) on */
#define LED_ST_SAFE             3u /* LED2 off, LED1 toggles every 500 ms */
#define LED_SAFE_HALF_PERIOD_MS 500u
/*
 * M2 states (factory state table: spec/board/pcb800869.md "M2 states"); the
 * searching state is LED_ST_RUN
 */
#define LED_ST_SAVE   4u /* power saving: LED2 off, LED1 (red) on */
#define LED_ST_ACTIVE 5u /* picture active: LED2 on, LED1 off */
/* half period of the power-save breathing pulse (slow, USER Amendment 10 "Breathing slow")
 */
#define LED_BREATH_HALF_MS 1500u

/* the EDID description (host test of lib/edid_gen.c) and the table the image serves (gen_edid.py)
 */
extern const struct edid_cfg CODE board_edid_cfg;
extern const uint8_t CODE board_edid[EDID_SIZE];

/*
 * the HDMI connector is wired to receiver port D1 (spec/seq/rx_mac_init.tsv: HPD sense on
 * pin 20 = D1)
 */
#define BOARD_HDMI_PORT 1u
/*
 * lane swaps at the receiver input (spec/seq/rx_mac_init.tsv step 31; byte: no
 * swap on this board)
 */
#define BOARD_HDMI_SWAP_BR 0u /* 1 = blue and red lanes swapped */
#define BOARD_HDMI_SWAP_PN 0u /* 1 = P and N of every lane swapped */

void board_hdmi_hpd(bool asserted);

#endif /* SILMA_BOARD_PCB800869_H */
