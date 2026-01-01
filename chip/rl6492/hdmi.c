// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The hot-plug line of the HDMI connector on a board with an RL6492. Which level of the pin shows a
 * display to the source is in hw/boards/<board>.conf (BOARD_PIN_HDMI_HPD_ON of board_gen.h); a
 * transistor between pin and connector inverts it. Only writer of the pin besides the start-up pin
 * set-up (never-write rule M1B.HPD).
 */
#include "board.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "board_gen.h"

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
		reg_wr(BOARD_PIN_HDMI_HPD_REG, BOARD_PIN_HDMI_HPD_ON);
	else
		reg_wr(BOARD_PIN_HDMI_HPD_REG, BOARD_PIN_HDMI_HPD_OFF);
}

/**
 * board_hdmi_hpd_up() - the hot-plug line is raised
 *
 * From the level on the pin, which gpio_safe_init() made an output.
 *
 * Context: main.
 * Return: true = board_hdmi_hpd(true) was the last call, false = low, as after a reset.
 */
bool board_hdmi_hpd_up(void)
{
	return reg_rd(BOARD_PIN_HDMI_HPD_REG) == BOARD_PIN_HDMI_HPD_ON;
}
