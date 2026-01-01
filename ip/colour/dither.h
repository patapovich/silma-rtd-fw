/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * D-domain dither of the display path (spec/chip/rl6492/regs.tsv COLOR_DDITHER*, design:dither):
 * the last stage before the panel, 12-bit data to the panel's 8 bits with a temporal pattern.
 * Owner: svc_disp; it and the display free run (ip/scaler, off) are the only writers of these
 * registers. Display power group up. Main context only.
 */
#ifndef SILMA_IP_COLOUR_DITHER_H
#define SILMA_IP_COLOUR_DITHER_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/**
 * colour_dither() - D-domain dither on or off
 * @on: true = load the dither, sequence and temporal tables and the port registers
 *      (spec/colour/dither_tables.tsv, the values reference build loads), then dither + temporal
 * on; false = dither off (the control byte only: the tables stay)
 *
 * The tables are loaded at every turn-on, so a display power cut in between does not matter.
 * With the dither on the display CRC changes from frame to frame (temporal pattern): a proof of
 * the display CRC turns it off first (debug command C5 4B).
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_dither(bool on) BANKED;

#endif
