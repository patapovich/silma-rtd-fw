// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * PCB800869 HDMI connector: the hot-plug line to the source. The pin drives a transistor that
 * inverts it: pin 0 = HPD asserted, pin 1 = HPD low (spec/seq/gpio_safe.tsv step 4,
 *). Only writer of the pin besides the start-up pin set-up (never-write rule M1B.HPD).
 */
#include "board/pcb800869/board.h"
#include "chip_fields.h"
#include "hal/reg.h"

/* pin byte for each state of the hot-plug line (the board transistor inverts the pin) */
#define HPD_PIN_ASSERTED 0x00u
#define HPD_PIN_LOW      0x01u

/**
 * board_hdmi_hpd() - drive the hot-plug line of the HDMI connector
 * @asserted: true raises the hot-plug line (the source fetches the EDID and starts), false
 *            pulls it down
 *
 * Writes the full byte: reading this pin register gives the level seen on the pin rather
 * than the byte last stored, so a read-modify-write would be wrong. Keeping the line down
 * for >= 200 ms before the next raise is left to the caller's timer.
 *
 * Context: main.
 */
void board_hdmi_hpd(bool asserted)
{
	if (asserted)
		reg_wr_byte(SYS_PIN_HDMI_HPD, HPD_PIN_ASSERTED);
	else
		reg_wr_byte(SYS_PIN_HDMI_HPD, HPD_PIN_LOW);
}

/**
 * board_hdmi_hpd_up() - the hot-plug line is raised
 *
 * From the level on the pin, which this board drives push-pull (hal/gpio.c).
 *
 * Context: main.
 * Return: true = board_hdmi_hpd(true) was the last call, false = low, as after a reset.
 */
bool board_hdmi_hpd_up(void)
{
	return reg_rd(SYS_PIN_HDMI_HPD_REG) == HPD_PIN_ASSERTED;
}
