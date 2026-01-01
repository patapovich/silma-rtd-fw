/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* INT1 of a first image: what holds the line, and the way round it (spec/first.md) */
#ifndef SILMA_FIRST_INT1_H
#define SILMA_FIRST_INT1_H

#include "port/compiler.h"

/*
 * first_int1_look: 1 = the core saw INT1 asserted at this step, with no host on the slave and none
 * of its interrupts on
 */
#define I1_AS_SET   0x01u /* as dbgslave_init() leaves it */
#define I1_NO_DDC   0x02u /* the DDC class routed away: only the line itself is left */
#define I1_FLAG_CLR 0x04u /* the event flag of the line cleared */
#define I1_LINE_OFF 0x08u /* the line switched off */
#define I1_OFF_BUF  0x10u /* line off, buffer empty interrupt on: made on purpose */
#define I1_OFF_SCL  0x20u /* line off, clock activity interrupt of DDC1 on: another one */
#define I1_EDID_CLR 0x40u /* line on, the EDID flags of every channel cleared */
/* first_int0_look: the same for INT0, which no first image uses */
#define I0_AS_SET   0x01u
#define I0_FLAG_CLR 0x02u
#define I0_LINE_OFF 0x04u

/* first_int1_way: what the image does about it */
#define I1_WAY_NONE 0x00u /* INT1 was quiet: nothing */
#define I1_WAY_FLAG 0x01u /* the event flag was left over: cleared */
#define I1_WAY_OFF  0x02u /* the line stays off; the DDC interrupts come through */
#define I1_WAY_EDID 0x03u /* the EDID flags are cleared in every pass */
#define I1_WAY_POLL 0x04u /* no quiet line: INT1 on only for an event of the slave */

/**
 * first_int1_check() - look which source holds INT1 without a host, and take the way round it
 *
 * The slave is parked for the look (about 0.1 ms) and connected again at the end.
 * Context: boot, main context, after dbgslave_init() and hal_delay_cal().
 */
void first_int1_check(void);

/**
 * first_int1_on() - end of a k_int1_off() section in a first image: INT1 on, not with I1_WAY_POLL
 *
 * Context: main context.
 */
void first_int1_on(void);

/**
 * first_int1_rest() - with I1_WAY_POLL: INT1 off again after the slave was connected with it on
 *
 * Context: main context.
 */
void first_int1_rest(void);

/**
 * first_int1_pass() - what has to be done again: the EDID flags, and a look at the INT1 count
 *
 * A line that fires all the time although the look found a way changes the way to I1_WAY_POLL.
 * Context: main context, once a pass.
 */
void first_int1_pass(void);

/**
 * first_int1_serve() - I1_WAY_POLL: let INT1 in when the slave has an event, else keep it off
 *
 * Context: main context, every turn of the loop; returns at once with any other way.
 */
void first_int1_serve(void);

extern uint8_t XDATA first_int1_look;
extern uint8_t XDATA first_int0_look;
extern uint8_t XDATA first_int1_way;

#endif /* SILMA_FIRST_INT1_H */
