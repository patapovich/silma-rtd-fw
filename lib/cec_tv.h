/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * What a TV answers on the CEC bus (spec/cec/README.md "The display as a TV"): one received frame
 * in, the answer and what the display shall do out. Pure logic: no register, no clock, no line.
 * Code bank 7 with its only caller svc/svc_cec.c.
 */
#ifndef SILMA_LIB_CEC_TV_H
#define SILMA_LIB_CEC_TV_H

#include "hal/cec_timing.h"
#include "port/compiler.h"

/**
 * enum cec_tv_act - what a frame asks of the display
 * @CEC_TV_NONE:    nothing
 * @CEC_TV_VIEW:    Text View On or Image View On: wake
 * @CEC_TV_SOURCE:  Active Source at the HDMI input: wake, but not after a Standby
 * @CEC_TV_STANDBY: sleep
 */
enum cec_tv_act {
	CEC_TV_NONE,
	CEC_TV_VIEW,
	CEC_TV_SOURCE,
	CEC_TV_STANDBY,
};

/**
 * struct cec_tv - the display on the bus
 * @own:   its logical address, CEC_BROADCAST = none (it answers nothing then)
 * @power: CEC_M_POWER_* for a Give Device Power Status, set by the caller before a frame
 * @act:   enum cec_tv_act of the last frame
 * @n:     length of the answer to it, 0 = none
 * @out:   the answer, header byte first
 */
struct cec_tv {
	uint8_t own;
	uint8_t power;
	uint8_t act;
	uint8_t n;
	uint8_t out[CEC_FRAME_MAX];
};

extern struct cec_tv XDATA cec_tv;

/**
 * cec_tv_poll() - the frame that asks if somebody has the address cec_tv.own
 */
void cec_tv_poll(void);

/**
 * cec_tv_report() - Report Physical Address: who and where the display is, to everybody
 */
void cec_tv_report(void);

/**
 * cec_tv_serve() - one received frame
 * @f:   the frame, header byte first
 * @len: its length, 1 to CEC_FRAME_MAX
 *
 * Sets cec_tv.act, cec_tv.n and cec_tv.out.
 */
void cec_tv_serve(const uint8_t XDATA *f, uint8_t len);

#endif /* SILMA_LIB_CEC_TV_H */
