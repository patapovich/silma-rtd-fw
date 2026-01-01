/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Port driver of the USB-C video port (DP build only): sets the CC logic, the PD block and the
 * VBUS converter up as a sink, follows the hardware attach state machine and VBUS, and runs the
 * sink policy of lib/pd against the PD block through the message layer (ip/typec/typec_pd.h).
 * Polled from the main loop: no interrupt enable of the three blocks is on (the interrupt route of
 * the port is open).
 */
#ifndef SILMA_IP_TYPEC_H
#define SILMA_IP_TYPEC_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* port states, typec_state (this module's codes) */
#define TYPEC_OFF      0u /* not set up */
#define TYPEC_DETACHED 1u /* set up, nothing attached (or no VBUS) */
#define TYPEC_ATTACHED 2u /* attached as sink with VBUS: the sink policy runs */
#define TYPEC_HARD_RESET \
	3u /* a hard reset was sent or seen: waiting for VBUS to go and come back */

/**
 * typec_setup() - set the port up as a sink and arm the attach state machine
 *
 * Once, after the USB-C power group is up (in_dp_power_up()). Also sets the sink policy up,
 * detached, with the board's port description.
 *
 * Context: main.
 */
void typec_setup(void) BANKED;

/**
 * typec_pass() - one main loop pass of the port
 * @now: the millisecond clock (k_now16())
 *
 * Reads the attach state and VBUS, runs the attach and detach set-ups, hands received messages
 * and transmit results to the sink policy and starts what it asks for: one transmit at a time.
 *
 * Context: main.
 */
void typec_pass(uint16_t now) BANKED;

/**
 * typec_state() - the port state
 *
 * Context: main.
 *
 * Return: TYPEC_*.
 */
uint8_t typec_state(void) BANKED;

/**
 * typec_talks() - USB PD messages are being exchanged
 *
 * A source waits 30 ms at most for some of the answers, and a Linux source gives DP up
 * when one of its discovery does not come: no hold of the core longer than that while this is set.
 *
 * Context: main.
 *
 * Return: 1 from an attach, a received message or a hard reset until a second went by without one.
 */
uint8_t typec_talks(void) BANKED;

#endif /* SILMA_IP_TYPEC_H */
