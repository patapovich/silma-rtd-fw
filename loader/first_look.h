/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The panel look: a core image that switches the supply of an unknown panel on for a moment, asks
 * the panel who it is over AUX and switches it off again (spec/first.md "The panel look"; make
 * first LOOK=1). The backlight stays off; only the link look (loader/first_link.h) starts a link
 * and only the colour look (loader/first_colour.h) sends a picture.
 */
#ifndef SILMA_FIRST_LOOK_H
#define SILMA_FIRST_LOOK_H

#include <stdbool.h>
#include <stdint.h>

#include "port/compiler.h"

#ifdef SILMA_FIRST_LOOK
#define FIRST_LOOK_IMAGE 1
#else
#define FIRST_LOOK_IMAGE 0
#endif

#if FIRST_LOOK_IMAGE
/**
 * first_look_off() - backlight off, then the panel's supply off, whatever a restart left there
 *
 * Context: boot, main context, before anything else writes a pin.
 */
void first_look_off(void);

/**
 * first_look() - supply on, the panel's DPCD and EDID, supply off: records 31 to 37 of the log
 *
 * Return: true when supply and trained link were left on: the show look only
 * (loader/first_show.h).
 * Context: main context, M2PLL running (the AUX clock comes from it). Under 4 seconds.
 */
bool first_look(void);

/* results of first_look_aux(), the detail of a record */
#define FL_OK     0u
#define FL_NACK   1u
#define FL_DEFER  2u /* still after the last try */
#define FL_SILENT 3u /* no reply */
#define FL_SHORT  4u /* fewer bytes than asked for */

#define FIRST_LOOK_LEN 16u /* most bytes of one AUX transaction */

/* the panel's answer or the bytes of a record, their number, EDPTX_AUX_REPLY of the last one */
extern uint8_t XDATA first_look_buf[FIRST_LOOK_LEN];
extern uint8_t XDATA first_look_n;
extern uint8_t XDATA first_look_reply;

/**
 * first_look_aux() - one AUX transaction with the panel, repeated on DEFER
 * @rq: which one: RQ_* of loader/first_look.c, or from FIRST_LINK_RQ on of loader/first_link.c
 *
 * Return: FL_*; the bytes of a read are in first_look_buf, their number in first_look_n.
 * Context: boot, main context, the panel's supply on.
 */
uint8_t first_look_aux(uint8_t rq);

/**
 * first_look_wait() - wait on the tick, with the watchdog fed
 * @ms: at least this long, at most 1 ms more
 *
 * Context: boot, main context.
 */
void first_look_wait(uint16_t ms);
#else
inline void first_look_off(void)
{
}
#endif

#endif /* SILMA_FIRST_LOOK_H */
