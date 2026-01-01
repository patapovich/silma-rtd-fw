/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Chip interface: the constants pure code needs (chip/<chip>/chip_cfg.h) and the power groups a
 * block needs before its registers exist (chip/<chip>/chip.c). One chip per build (INTERFACES L4).
 */
#ifndef SILMA_CHIP_CHIP_H
#define SILMA_CHIP_CHIP_H

#include "port/compiler.h"
#include "lib/records.h" /* bool, E_* */
#include "chip_cfg.h"
#include "lib/hdmi2_image.h"

/* power groups of chip_pwr_up_step() */
#define CHIP_PWR_DISPLAY 0u /* group A: up by ip/pwr, down with CHIP_SLEEP_DISPLAY only */
#define CHIP_PWR_HDMI_RX 1u /* the receiver's PHY and MAC groups, then its clock dividers */

uint8_t chip_pwr_up_step(uint8_t group);
uint8_t chip_pwr_error(void);
void chip_pwr_down(uint8_t group);
#if HDMI2_IMAGE
void chip_pwr_again(void);
#endif
bool chip_pwr_is_up(uint8_t group);

/* scaler interrupt routing: only the receiver sources reach INT0 (main, INT0 masked) */
void chip_hdmi_irq_route(void);
/*
 * the on-line timing watch sources of INT0 (design:events E1) armed (on: each source whose flag is
 * clear) or masked; the handler side is chip_irq.h (main; masks the interrupts itself)
 */
void chip_hdmi_irq_watch(bool on);

#if SILMA_DP
/* the USB-C block's power group of the DP build (ip/dp_rx/dp_pwr_rl6492.c) */
uint8_t chip_dp_pwr_up(void) BANKED;
/* the receive PHY's power group (the HDMI receiver's) is up: the DP lanes can lock */
bool chip_dp_rx_ready(void) BANKED;
/*
 * the USB-C port's step tables (chip/<chip>/chip_dp.c): set-up as a sink, attach on CC1 (cc1 != 0)
 * or CC2, detach; the flag clears and the attach state machine's arm stay with ip/typec
 */
void chip_typec_setup(void) BANKED;
void chip_typec_attach(uint8_t cc1) BANKED;
void chip_typec_detach(void) BANKED;
/*
 * the USB-C combo PHY's DP lanes (ip/typec/dp_lanes_rl6492.c), by the plug orientation (cc1 != 0:
 * on CC1) and the pin assignment (CHIP_DP_PIN_*, codes of this interface)
 */
#define CHIP_DP_PIN_C 0u /* four DP lanes */
#define CHIP_DP_PIN_E 1u /* four DP lanes, the other lane order and AUX */
#define CHIP_DP_PIN_D 2u /* the first two lanes of C; the other two pairs are USB 3 */
void chip_dp_lanes(uint8_t cc1, uint8_t pin) BANKED;
/* its first part, a step table (chip/<chip>/chip_dp.c) */
void chip_dp_lane_init(void) BANKED;
#endif

#endif /* SILMA_CHIP_CHIP_H */
