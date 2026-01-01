/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * HDMI CEC frames (spec/cec/README.md). The interface names no pin, no timer and no register: this
 * chip has no CEC block, so ip/cec/cec_soft.c fills it with the bit engine of the kernel tick
 * (hal/cec_isr.h); a chip with a block fills it with the block's address field and FIFOs. Main
 * context, code bank 7 with its caller (docs/banking.md).
 */
#ifndef SILMA_IP_CEC_CEC_H
#define SILMA_IP_CEC_CEC_H

#include "hal/cec_timing.h"
#include "port/compiler.h"
#include <stdbool.h>

/**
 * enum cec_result - what became of a frame
 * @CEC_NONE: nothing to tell
 * @CEC_OK:   every byte acknowledged; a broadcast: nobody refused it
 * @CEC_NACK: not acknowledged in any try; a broadcast: refused
 * @CEC_LINE: the line was low where this device had let it go, in the last try
 * @CEC_BUSY: no free line within CEC_SEND_MAX_MS
 */
enum cec_result {
	CEC_NONE,
	CEC_OK,
	CEC_NACK,
	CEC_LINE,
	CEC_BUSY,
};

/**
 * cec_start() - listen on the line; the receive ring starts empty
 * @own: logical address 0-14 to acknowledge, CEC_BROADCAST = none
 */
void cec_start(uint8_t own);

/**
 * cec_stop() - let the line go and leave it alone
 *
 * A frame being sent is cut within one step; its cec_send() gets no result.
 */
void cec_stop(void);

/**
 * cec_quiet() - no frame on the line and none of the own ones waits
 *
 * A stop of the core (a flash erase) meets no pull of this device then.
 */
bool cec_quiet(void);

/**
 * cec_address() - another logical address, from the next frame on
 * @own: 0-14, CEC_BROADCAST = none
 */
void cec_address(uint8_t own);

/**
 * cec_send() - hand over one frame; cec_poll() gives its result
 * @f:     the frame, header byte first
 * @len:   1 to CEC_FRAME_MAX bytes
 * @tries: 1 to CEC_TRIES_MAX: how often it is sent when nobody acknowledges
 *
 * A lost arbitration is no try. Return: false: a bad length or count, or a frame is under way.
 */
bool cec_send(const uint8_t XDATA *f, uint8_t len, uint8_t tries);

/**
 * cec_poll() - drive the sending, every few ms
 *
 * Return: CEC_NONE, or once per cec_send() its result.
 */
uint8_t cec_poll(void);

/**
 * cec_take() - the oldest received frame: to the own address or to everybody
 * @f: room for CEC_FRAME_MAX bytes
 *
 * Return: its length, 0 = none.
 */
uint8_t cec_take(uint8_t XDATA *f);

#endif /* SILMA_IP_CEC_CEC_H */
