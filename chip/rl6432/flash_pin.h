/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The flash's write protect pin on a board with an RL6432 (hw/boards/<board>.conf, board_gen.h): an
 * output only while the write window is open. Let go, the RTD2556T board holds it low and the
 * flash's status register takes no write. ip/flash/flash.c and
 * loader/ldr_flport.c alone include this file, by its plain name: the chip's include path picks it.
 */
#ifndef SILMA_CHIP_RL6432_FLASH_PIN_H
#define SILMA_CHIP_RL6432_FLASH_PIN_H

#include "chip_fields.h"
#include "hal/reg.h"
#include "board_gen.h"

/**
 * flash_wp_init() - the pin before the first write window of the loader: low and an input
 *
 * Context: loader, once per boot (loader/ldr_flport.c ldr_fl_init()).
 */
inline void flash_wp_init(void)
{
	reg_wr(BOARD_PIN_FLASH_PROTECT_REG, BOARD_PIN_FLASH_PROTECT_ON);
	reg_wr(BOARD_PIN_FLASH_PROTECT_FN_REG, BOARD_PIN_FLASH_PROTECT_FN_INPUT);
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
	reg_wr(BOARD_PIN_FLASH_PROTECT_REG, BOARD_PIN_FLASH_PROTECT_OFF);
	reg_wr(BOARD_PIN_FLASH_PROTECT_FN_REG, BOARD_PIN_FLASH_PROTECT_FN);
}

/**
 * flash_wp_close() - /WP low, then the pin is an input again, as a reset leaves it
 *
 * Context: main context, flash_close().
 */
inline void flash_wp_close(void)
{
	reg_wr(BOARD_PIN_FLASH_PROTECT_REG, BOARD_PIN_FLASH_PROTECT_ON);
	reg_wr(BOARD_PIN_FLASH_PROTECT_FN_REG, BOARD_PIN_FLASH_PROTECT_FN_INPUT);
}

#endif /* SILMA_CHIP_RL6432_FLASH_PIN_H */
