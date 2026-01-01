/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The flash's write protect pin on a board with an RL6492 (hw/boards/<board>.conf, board_gen.h).
 * ip/flash/flash.c and loader/ldr_flport.c alone include this file, by its plain name: the chip's
 * include path picks it.
 */
#ifndef SILMA_CHIP_RL6492_FLASH_PIN_H
#define SILMA_CHIP_RL6492_FLASH_PIN_H

#include "chip_fields.h"
#include "hal/reg.h"
#include "board_gen.h"

/**
 * flash_wp_init() - the pin as gpio_safe_init() sets it: the latch low (safe), then push-pull
 *
 * Context: bank 0 programs, once per boot (loader/ldr_flport.c ldr_fl_init()); an image has done
 * it in gpio_safe_init().
 */
inline void flash_wp_init(void)
{
	reg_wr(BOARD_PIN_FLASH_PROTECT_REG, BOARD_PIN_FLASH_PROTECT_ON);
	reg_wr(BOARD_PIN_FLASH_PROTECT_FN_REG, BOARD_PIN_FLASH_PROTECT_FN);
}

/**
 * flash_wp_open() - /WP high: the flash's status register takes a write
 *
 * Context: main context, flash_open() only (never-write rule R1.WP).
 */
inline void flash_wp_open(void)
{
	reg_wr(BOARD_PIN_FLASH_PROTECT_REG, BOARD_PIN_FLASH_PROTECT_OFF);
}

/**
 * flash_wp_close() - /WP low
 *
 * Context: main context, flash_close().
 */
inline void flash_wp_close(void)
{
	reg_wr(BOARD_PIN_FLASH_PROTECT_REG, BOARD_PIN_FLASH_PROTECT_ON);
}

#endif /* SILMA_CHIP_RL6492_FLASH_PIN_H */
