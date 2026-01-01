/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The pins of the RTD2556T 9.7 inch board as the crash and reset paths need them: none. Which pin
 * switches the panel's supply and its backlight is not known (spec/board/rtd2556t_97.md), and a
 * first image leaves every pin as the reset left it, so there is no backlight to switch off.
 */
#ifndef SILMA_BOARD_RTD2556T_97_BOARD_PINS_H
#define SILMA_BOARD_RTD2556T_97_BOARD_PINS_H

/**
 * gpio_backlight_off() - nothing to do: no image of this board switches the backlight on
 *
 * Context: any.
 */
inline void gpio_backlight_off(void)
{
}

#endif /* SILMA_BOARD_RTD2556T_97_BOARD_PINS_H */
