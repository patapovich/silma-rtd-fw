/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The flash's write protect pin on the RTD2556T 9.7 inch board (P7.1): never opened. The status
 * register then keeps its value, so flash_open() reads back another one and fails with E_FLASH.
 * The settings need a place in this board's flash first (BL-450).
 */
#ifndef SILMA_BOARD_RTD2556T_97_FLASH_PIN_H
#define SILMA_BOARD_RTD2556T_97_FLASH_PIN_H

/**
 * flash_wp_open() - nothing: the flash stays write protected
 *
 * Context: main context.
 */
inline void flash_wp_open(void)
{
}

/**
 * flash_wp_close() - nothing, see flash_wp_open()
 *
 * Context: main context.
 */
inline void flash_wp_close(void)
{
}

#endif /* SILMA_BOARD_RTD2556T_97_FLASH_PIN_H */
