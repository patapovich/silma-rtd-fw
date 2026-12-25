/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* PCB800869 board facts used by M0 and M2 (spec/board/pcb800869.md). */
#ifndef SILMA_BOARD_PCB800869_H
#define SILMA_BOARD_PCB800869_H

#include "port/compiler.h"
#include "lib/edid_feat.h"
#include "lib/edid_gen.h"
#include "lib/records.h" /* bool */

/* LEDs on the board (spec/board/pcb800869.md pins 45, 46); 0 hides the LED page */
#define BOARD_LEDS 2u

/*
 * LED states (spec/board/pcb800869.md, "M0 states"): the shown state of svc/svc_led.c
 * (status block ST_LED); the comments give the factory looks, the user states (searching,
 * power saving, picture active) show the LED settings (spec/led_menu.md)
 */
#define LED_ST_BOOT             0u /* LED2 off, LED1 off */
#define LED_ST_HOLDOFF          1u /* both on */
#define LED_ST_RUN              2u /* LED2 off, LED1 (red) on; user state Searching */
#define LED_ST_SAFE             3u /* LED2 off, LED1 toggles every 500 ms */
#define LED_SAFE_HALF_PERIOD_MS 500u
/*
 * M2 states (factory state table: spec/board/pcb800869.md "M2 states"); the
 * searching state is LED_ST_RUN
 */
#define LED_ST_SAVE   4u /* power saving: LED2 off, LED1 (red) on; user state No signal */
#define LED_ST_ACTIVE 5u /* picture active: LED2 on, LED1 off; user state Picture */
/*
 * the board's LED data (spec/led_menu.md "Swap and the pins"): which LED a colour
 * choice (svc/svc.h enum led_colour, after Swap) lights. LED1 = red (pin 45, dimmed by PWM0,
 * hal/led_pwm.h), LED2 = green (pin 46, dimmed by the tick slots, hal/led_soft.h). A board with
 * one LED lights it for every colour but Off: BOARD_LED1_FOR(c) ((c) != LED_COL_OFF), LED2 0.
 */
#define BOARD_LED1_FOR(c) ((c) == LED_COL_RED || (c) == LED_COL_BOTH)
#define BOARD_LED2_FOR(c) ((c) == LED_COL_GREEN || (c) == LED_COL_BOTH)

/* the EDID description (host test of lib/edid_gen.c) and the table the image serves (gen_edid.py)
 */
extern const struct edid_cfg CODE board_edid_cfg;
extern const uint8_t CODE board_edid[EDID_SIZE];
/* the audio blocks a DEBUG image can add to it (gen_edid.py from the board's audio description) */
extern const struct edid_feat CODE board_edid_audio;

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

/* the external lines INT0 and INT1 of the chip: 1 = left on, quiet on this board */
#define BOARD_EXT_INT_LINES 1u

void board_hdmi_hpd(bool asserted);
bool board_hdmi_hpd_up(void);
void board_audio_pins(void);
void board_ir_pin(void);

#endif /* SILMA_BOARD_PCB800869_H */
