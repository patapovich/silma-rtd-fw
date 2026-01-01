/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Infrared remote service (spec/ir/README.md): called at every key sample by svc/svc_keys.c, its
 * events take the same way as the rocker's. DEBUG images without LAB and DP; the others get empty
 * hooks.
 */
#ifndef SILMA_SVC_SVC_IR_H
#define SILMA_SVC_SVC_IR_H

#include "lib/key_event.h"
#include "port/compiler.h"

#if defined(SILMA_DEBUG) && SILMA_DEBUG && !(defined(SILMA_LAB) && SILMA_LAB) && \
	!(defined(SILMA_DP) && SILMA_DP)
/**
 * struct ir_svc - the state of the service, read by the bench (cleared at boot)
 * @on:      1 = the decoder runs
 * @fed:     IR_GOT_* of a code fed by the debug command, taken at the next key sample
 * @last_ev: last KEV_* given, with KEV_REPEAT
 * @seen:    decoder flags of the last key sample (IR_STATUS)
 * @flags:   every decoder flag seen since the start of the decoder
 * @noise:   key samples with a decoder flag but without a code, up to 65535
 * @polls:   key samples with the decoder on (wraps)
 */
struct ir_svc {
	uint8_t on;
	uint8_t fed;
	uint8_t last_ev;
	uint8_t seen;
	uint8_t flags;
	uint16_t noise;
	uint16_t polls;
};

extern struct ir_svc XDATA ir_svc;

/**
 * svc_ir_tick() - one key sample of the remote
 *
 * On a dark display a command of the board's remote tells the receiver service (EV_KEY, key wake
 * KW1) and gives no event. Context: main; BANKED: code bank 7.
 * Return: KEV_* with KEV_REPEAT, KEV_NONE = nothing.
 */
uint8_t svc_ir_tick(void) BANKED;

/**
 * svc_ir_dbg() - debug command C5 46 o v (spec/ir/README.md "Debug command C5 46 o v")
 * @op: DBG_IR_*
 * @v:  its argument
 *
 * Context: main; BANKED: code bank 7.
 */
void svc_ir_dbg(uint8_t op, uint8_t v) BANKED;
#else
#define svc_ir_tick()     KEV_NONE
#define svc_ir_dbg(op, v) ((void)(op), (void)(v))
#endif

#endif /* SILMA_SVC_SVC_IR_H */
