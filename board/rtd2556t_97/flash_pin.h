/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The flash's write protect pin on the RTD2556T 9.7 inch board (P7.1,
 * spec/board/rtd2556t_97_pins.tsv): an output only while the write window is open. Let go, the
 * board holds it low and the flash's status register takes no write.
 * ip/flash/flash.c and loader/ldr_flport.c alone include this file, by its plain name: the board's
 * include path picks the pin.
 */
#ifndef SILMA_BOARD_RTD2556T_97_FLASH_PIN_H
#define SILMA_BOARD_RTD2556T_97_FLASH_PIN_H

#include "chip_fields.h"
#include "hal/reg.h"

/**
 * flash_wp_init() - the pin before the first write window of the loader: low and an input
 *
 * Context: loader, once per boot (loader/ldr_flport.c ldr_fl_init()).
 */
inline void flash_wp_init(void)
{
	reg_wr(MCU_FE19_REG, MCU_FE19_LEVEL_LOW);
	reg_wr(P10_29_REG, P10_29_FN_INPUT);
}

/**
 * flash_wp_open() - /WP high: the flash's status register takes a write
 *
 * The level comes before the function, so the pin starts at it.
 *
 * Context: main context, flash_open() only (never-write rules R1.WP and R1.WP.PIN).
 */
inline void flash_wp_open(void)
{
	reg_wr(MCU_FE19_REG, MCU_FE19_LEVEL_HIGH);
	reg_wr(P10_29_REG, P10_29_FN_PUSH_PULL);
}

/**
 * flash_wp_close() - /WP low, then the pin is an input again, as a reset leaves it
 *
 * Context: main context, flash_close().
 */
inline void flash_wp_close(void)
{
	reg_wr(MCU_FE19_REG, MCU_FE19_LEVEL_LOW);
	reg_wr(P10_29_REG, P10_29_FN_INPUT);
}

#endif /* SILMA_BOARD_RTD2556T_97_FLASH_PIN_H */
