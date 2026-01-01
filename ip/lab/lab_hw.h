/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB register pokes (ip/lab/lab_hw.c): the option steps of the LAB options record and the
 * deferred register write of C5 23. LAB builds only; svc/svc_lab.c is the only caller.
 */
#ifndef SILMA_IP_LAB_HW_H
#define SILMA_IP_LAB_HW_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

void lab_hw_clk_restore(void) BANKED;
void lab_hw_auxps_iosc(void) BANKED;
void lab_hw_sbu_input(void) BANKED;
uint8_t lab_hw_peek(uint16_t addr) BANKED;
uint8_t lab_hw_poke(uint16_t addr, uint8_t mask, bool w1c, uint8_t v) BANKED;
void lab_hw_ride_through(bool on) BANKED;

/*
 * LAB test L15 ride-through (C5 3A, lab_hw_ride_through()); 0 at boot (XDATA cleared) = the
 * default. Bits that the arm block (ip/scaler/scaler.c) takes out of the on-line range watchdog
 * enables and out of the range faults, and the MEASURE_RANGE_* bits the glitch look drops.
 */
extern uint8_t XDATA lab_hw_arm_off;
extern uint8_t XDATA lab_hw_fault_off;
extern uint8_t XDATA lab_hw_range_drop;

#endif /* SILMA_IP_LAB_HW_H */
