/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * First include (gcc -include) of every file of tests/host/test_port3.c: the registers of the
 * drivers are cells of its model, for the copies of port D3 behind their own REG8()
 * (ip/hdmi_rx/port3_copy.h), and the bit variables of SDCC are bytes.
 */
#ifndef SILMA_TESTS_HOST_PORT3_HOST_H
#define SILMA_TESTS_HOST_PORT3_HOST_H

#include <stdbool.h>
#include <stdint.h>

#define __bit uint8_t

/* the cell of an XDATA address, the access noted */
uint8_t *port3_cell(uint16_t a);

#define PORT3_CELL(a) (*port3_cell((uint16_t)(a)))

/* the names of the SFRs: the detector's verbs only hold INT0 with one of them */
#define SILMA_CHIP_SFR_FWD_H
extern uint8_t port3_ex0;
#define EX0 port3_ex0

#ifndef PORT3_COPY_FILE /* the files that have no REG8() of their own */
#define REG8(a) PORT3_CELL(a)
#include "hal/reg.h"
#undef XBYTE /* the step tables' way to a register (lib/seq.c) */
#define XBYTE(a) PORT3_CELL(a)
#endif

#endif /* SILMA_TESTS_HOST_PORT3_HOST_H */
