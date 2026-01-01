/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* DDC side of a first image (spec/first.md): the EDID and the debug slave on every channel. */
#ifndef SILMA_FIRST_DDC_H
#define SILMA_FIRST_DDC_H

#include <stdbool.h>
#include "port/compiler.h"

/**
 * first_ddc_init() - serve the EDID on the channels that ddc_isp_edid_init() leaves off
 *
 * A chip with one HDMI channel has nothing to do here.
 * Context: boot, main context, after ddc_isp_edid_init().
 * Return: the channels whose DDC RAM does not hold the EDID after two tries (bit = channel code);
 * they stay on NACK.
 */
uint8_t first_ddc_init(void);

/**
 * first_ddc_next() - move the debug slave to the next DDC channel
 *
 * Refused while a command of a host is open. Context: main context, INT1 enabled.
 * Return: true when the slave moved.
 */
bool first_ddc_next(void);

/**
 * first_ddc_ch() - the channel of the debug slave
 *
 * Return: the code of the channel select register.
 */
uint8_t first_ddc_ch(void);

#endif /* SILMA_FIRST_DDC_H */
