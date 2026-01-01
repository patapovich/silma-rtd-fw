/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The learner's place in the include path of a board (spec/learn/README.md): it names no pin. The
 * pins come from the host, loader/learn_pins.c.
 */
#ifndef SILMA_LEARN_BOARD_PINS_H
#define SILMA_LEARN_BOARD_PINS_H

/**
 * gpio_backlight_off() - nothing: after the crash path's restart learn_restore() puts the pins back
 *
 * Context: any.
 */
inline void gpio_backlight_off(void)
{
}

/**
 * gpio_hotplug_show() - nothing: the hot plug is one of the pins to be found
 *
 * Context: main context.
 */
inline void gpio_hotplug_show(void)
{
}

#endif /* SILMA_LEARN_BOARD_PINS_H */
