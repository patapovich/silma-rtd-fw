/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * HDMI CEC service (spec/cec/README.md "The display as a TV"): called at every key sample by
 * svc/svc_keys.c. It takes the address of the TV, answers the other devices and tells the receiver
 * service to wake or to sleep; the bench can also run the driver alone with its debug command.
 * DEBUG images without LAB and DP; the others get empty hooks.
 */
#ifndef SILMA_SVC_SVC_CEC_H
#define SILMA_SVC_SVC_CEC_H

#include "ip/cec/cec.h"
#include "port/compiler.h"

/* 1 = this image has the service (a host test sets it itself) */
#ifndef SVC_CEC_IMAGE
#if defined(SILMA_DEBUG) && SILMA_DEBUG && !(defined(SILMA_LAB) && SILMA_LAB) && \
	!(defined(SILMA_DP) && SILMA_DP)
#define SVC_CEC_IMAGE 1
#else
#define SVC_CEC_IMAGE 0
#endif
#endif

#if SVC_CEC_IMAGE
/**
 * struct cec_svc - the state of the service, read by the bench (cleared at boot)
 * @on:     DBG_CEC_ON = the driver listens, DBG_CEC_TV = and the display is a TV on the bus
 * @result: enum cec_result of the last frame sent, CEC_NONE = under way
 * @sent:   results given (wraps)
 * @got:    frames received (wraps)
 * @rx_len: length of the newest one
 * @rx:     its bytes
 * @tx_len: bytes put for the next frame
 * @tx:     these bytes
 * @busy:   a TV's own frame is under way: no received frame is looked at
 * @ready:  the TV has asked for its address (cec_tv.own)
 * @wait:   key samples until it asks again
 * @fed:    length of the frame in @tx that counts as received, 0 = none
 * @sleep:  the newest wish of the other devices: 1 = Standby, 0 = the picture
 * @want:   what the bench asked for: @on, unless the setting holds the TV off
 * @off:    the setting HDMI CEC is Off (spec/settings/values.tsv cec)
 */
struct cec_svc {
	uint8_t on;
	uint8_t result;
	uint8_t sent;
	uint8_t got;
	uint8_t rx_len;
	uint8_t rx[CEC_FRAME_MAX];
	uint8_t tx_len;
	uint8_t tx[CEC_FRAME_MAX];
	uint8_t busy;
	uint8_t ready;
	uint8_t wait;
	uint8_t fed;
	uint8_t sleep;
	uint8_t want;
	uint8_t off;
};

extern struct cec_svc XDATA cec_svc;

/* the driver listens: its bit engine needs the RUN clock (spec/cec/README.md "Asleep") */
#define svc_cec_listens() (cec_svc.on != 0u)

/* what EV_CEC asks of the receiver service: true = sleep, false = wake */
#define svc_cec_sleep() (cec_svc.sleep != 0u)

/**
 * svc_cec_tick() - one look: the result of a frame, a received frame and the answer to it
 *
 * Context: main; BANKED: code bank 7.
 */
void svc_cec_tick(void) BANKED;

/**
 * svc_cec_dbg() - debug command C5 47 o v (spec/cec/README.md "Debug command C5 47 o v")
 * @op: DBG_CEC_*
 * @v:  its argument
 *
 * Context: main; BANKED: code bank 7.
 */
void svc_cec_dbg(uint8_t op, uint8_t v) BANKED;

/**
 * svc_cec_setting() - the setting HDMI CEC from the settings store
 * @on: 0 = the display is no TV on the bus and does not listen, else it is one when it has a line
 *
 * No board has the line yet: here the line is the bench's CEC_POWER command.
 * Context: main; BANKED: code bank 7.
 */
void svc_cec_setting(uint8_t on) BANKED;

/**
 * svc_cec_quiet() - the core may stand still for a flash erase
 *
 * Context: main; BANKED: code bank 7. Return: false while a frame runs or waits.
 */
bool svc_cec_quiet(void) BANKED;
#else
#define svc_cec_tick()      ((void)0)
#define svc_cec_dbg(op, v)  ((void)(op), (void)(v))
#define svc_cec_setting(on) ((void)(on))
#define svc_cec_quiet()     true
#define svc_cec_listens()   false
#endif

#endif /* SILMA_SVC_SVC_CEC_H */
