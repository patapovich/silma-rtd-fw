/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The learner's place for the pins of a board's file (spec/learn/README.md): it has no such file.
 * Written by hand; tools/gen_board.py makes the header of this name for a real board.
 */
#ifndef SILMA_LEARN_BOARD_GEN_H
#define SILMA_LEARN_BOARD_GEN_H

#include "chip_fields.h"
#include "hal/reg.h"

/*
 * the one pin that the power-up of the display group holds: pin 38 released, the regulator of the
 * core that is switched off with the group (spec/learn/writes.tsv, FE07)
 */
#define BOARD_PINS_HELD() reg_wr_byte(SYS_PIN_VCCK_OFF, SYS_PIN_VCCK_OFF_PORT47_PIN_REG_HIGH)

#endif /* SILMA_LEARN_BOARD_GEN_H */
