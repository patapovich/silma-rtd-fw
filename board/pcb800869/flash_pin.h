/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The flash's write protect pin on PCB800869 (P4.2, spec/board/pcb800869_pins.tsv).
 * ip/flash/flash.c and loader/ldr_flport.c alone include this file, by its plain name: the board's
 * include path picks the pin.
 */
#ifndef SILMA_BOARD_PCB800869_FLASH_PIN_H
#define SILMA_BOARD_PCB800869_FLASH_PIN_H

#include "chip_fields.h"
#include "hal/reg.h"

/**
 * flash_wp_init() - the pin as gpio_safe_init() sets it: the latch low (safe), then push-pull
 *
 * Context: bank 0 programs, once per boot (loader/ldr_flport.c ldr_fl_init()); an image has done
 * it in gpio_safe_init().
 */
inline void flash_wp_init(void)
{
	reg_wr_byte(SYS_PIN_FLASH_WP, SYS_PIN_FLASH_WP_PORT42_PIN_REG_LOW);
	reg_wr_byte(SYS_PINFN_FLASH_WP, SYS_PINFN_FLASH_WP_FN_PUSH_PULL);
}

/**
 * flash_wp_open() - /WP high: the flash's status register takes a write
 *
 * Context: main context, flash_open() only (never-write rule R1.WP).
 */
inline void flash_wp_open(void)
{
	reg_wr_byte(SYS_PIN_FLASH_WP, SYS_PIN_FLASH_WP_PORT42_PIN_REG_HIGH);
}

/**
 * flash_wp_close() - /WP low
 *
 * Context: main context, flash_close().
 */
inline void flash_wp_close(void)
{
	reg_wr_byte(SYS_PIN_FLASH_WP, SYS_PIN_FLASH_WP_PORT42_PIN_REG_LOW);
}

#endif /* SILMA_BOARD_PCB800869_FLASH_PIN_H */
