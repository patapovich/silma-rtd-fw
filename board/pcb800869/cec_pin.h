/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The HDMI CEC line of the board (spec/cec/README.md "The line"). No chip pin of PCB800869 is known
 * to reach contact 14 of its connector (OF-CEC-PIN) and an unidentified pin
 * is never driven (rule PIN.UNUSED), so the line is a RAM byte here: nothing leaves the chip. The
 * byte behaves like an open drain port pin: 0 written = held low, 1 written = let go, and a read
 * gives the line; the emulator puts its bus model on it. On a board with the wire it becomes the
 * pin in its open drain function, never a push-pull 1.
 */
#ifndef SILMA_BOARD_CEC_PIN_H
#define SILMA_BOARD_CEC_PIN_H

#include "port/compiler.h"

extern volatile uint8_t XDATA cec_wire;

#define BOARD_CEC_HIGH() (cec_wire != 0u)
#define BOARD_CEC_PULL() ((void)(cec_wire = 0u))
#define BOARD_CEC_FREE() ((void)(cec_wire = 1u))

#endif /* SILMA_BOARD_CEC_PIN_H */
