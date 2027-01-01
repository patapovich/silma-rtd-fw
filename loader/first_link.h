/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The link look: the panel look (loader/first_look.h) that also trains the main link while the
 * panel has its supply, reads the panel's verdict and switches the transmitter off again
 * (spec/first.md "The link look"; make first LINK=1). The backlight stays off and no picture is
 * sent.
 */
#ifndef SILMA_FIRST_LINK_H
#define SILMA_FIRST_LINK_H

#include <stdbool.h>
#include <stdint.h>

#include "port/compiler.h"
#include "loader/first_look.h"

#if defined(SILMA_FIRST_LINK) || defined(SILMA_LEARN)
#define FIRST_LINK_IMAGE 1
#else
#define FIRST_LINK_IMAGE 0
#endif

/* first request number of the link look; the panel look's are below. The writes come last
 */
#define FIRST_LINK_RQ       0x10u
#define FIRST_LINK_RQ_WRITE 0x18u

#if FIRST_LINK_IMAGE
#define first_link_is_write(rq) ((rq) >= FIRST_LINK_RQ_WRITE)

/**
 * first_link_off() - transmitter off: idle pattern, bias, link clock and lanes off, weak pull-downs
 * on
 *
 * Context: boot, main context; without the supply of the chip's power group A it does nothing.
 */
void first_link_off(void);

/**
 * first_link() - train the link once per setting, records 38 to 3D of the log, transmitter off
 * @hpd: the tick at which the panel's hot plug rose
 *
 * Return: true when the link was left trained, on the idle pattern: the show look only
 * (loader/first_show.h).
 * Context: main context, the panel's supply on and its AUX answering. Under 1.2 seconds; with
 * the colour look (loader/first_colour.h) under 2.5 seconds.
 */
bool first_link(uint16_t hpd);

/**
 * first_link_request() - command, address, length and data of a request of this file
 * @rq: from FIRST_LINK_RQ on
 *
 * Context: first_look_aux() only.
 */
void first_link_request(uint8_t rq);

/* DPCD 200-207, then 210-217 after first_link_state() */
extern uint8_t XDATA first_link_seen[FIRST_LOOK_LEN];
/* in it the status, DPCD 200-207, then the symbol errors of a lane, low byte first */
#define FIRST_SEEN_LANES      2u /* 202: where the lanes' own status begins */
#define FIRST_SEEN_ERR_LO(ln) ((uint8_t)(8u + ((ln) << 1)))
#define FIRST_SEEN_ERR_HI(ln) ((uint8_t)(FIRST_SEEN_ERR_LO(ln) + 1u))

/**
 * first_link_state() - the panel's link status and its symbol error counts since the last call
 *
 * Return: FL_*; the bytes are in first_link_seen.
 * Context: boot, main context, the panel's supply on.
 */
uint8_t first_link_state(void);
#else
#define first_link_is_write(rq) 0

inline void first_link_off(void)
{
}

inline bool first_link(uint16_t hpd)
{
	(void)hpd;
	return false;
}
#endif

#endif /* SILMA_FIRST_LINK_H */
