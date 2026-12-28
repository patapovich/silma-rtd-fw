/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Infrared remote decoder of the chip, set to the NEC protocol (spec/ir/README.md). Verbs only; no
 * interrupt: svc/svc_ir.c polls. Main context, code bank 7 with its caller (docs/banking.md).
 */
#ifndef SILMA_IP_IR_IR_H
#define SILMA_IP_IR_IR_H

#include "lib/ir_key.h"
#include "port/compiler.h"

void ir_start(void);
void ir_stop(void);

/**
 * ir_poll() - take one code out of the decoder
 * @code:  filled when a code was there
 * @flags: the decoder flags of this look (IR_STATUS)
 *
 * Every flag seen is cleared. Context: main.
 * Return: IR_GOT_*
 */
uint8_t ir_poll(struct ir_code XDATA *code, uint8_t XDATA *flags);
void ir_flush(void);
void ir_pin(void); /* ip/ir/ir_pin.c */

#endif /* SILMA_IP_IR_IR_H */
