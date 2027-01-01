/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Power saving and key wake of the receiver service (spec/power/power.md P2-P4, KW2-KW7): the
 * no-signal times, the card, the saving entry and the wakes. svc/svc_hdmi.c keeps the receiver
 * states and calls these entries; the state below is shared (the receiver reads it). Code bank 5 in
 * release images, HICODE in DEBUG images (the HR writers are HICODE there); the entries are
 * BANKED, their kernel-doc is in svc/svc_hdmi_pwr.c.
 */
#ifndef SILMA_SVC_SVC_HDMI_PWR_H
#define SILMA_SVC_SVC_HDMI_PWR_H

#include "port/compiler.h"
#include "lib/records.h"   /* bool */
#include "svc/power_key.h" /* SVC_POWER_KEY */
#include "svc/svc_cec.h"   /* SVC_CEC_IMAGE */

/* (the receiver's design state table; moved here from svc/svc_hdmi.c with BL-164) */
#define RX_NOSIGNAL_MS  2500u /* RX_WAIT_CLK: HR flag NOSIGNAL */
#define RX_NEXT_TICK_MS 1u    /* continue in the next kernel pass (timer minimum) */

/* rxp.st bits (software bits) */
#define RXPW_CARDED 0x01u /* the no signal card was asked for this loss (power.md P2a, KW4) */
#define RXPW_KEYED  0x02u /* awake by a key without a signal (power.md KW2-KW7) */
#define RXPW_SAVING 0x04u /* power saving asked of the panel (power.md P2) */
#define RXPW_DARK   0x08u /* with RXPW_SAVING: the display clock is stopped (power.md P7) */
#define RXPW_STANDBY \
	0x10u /* with RXPW_SAVING: a Standby; the source may still send (power.md C1, OF1) */
#define RXPW_KEYOFF 0x20u /* with RXPW_STANDBY: by the POWER key, its source may go (OF2) */

/*
 * power.md P9: the receiver may switch its power groups off. A DP build shares the PHY group with
 * its own receiver, so there only while no source is attached to the USB-C port, and an image with
 * the analog input only without its syncs (a constant 1 in the other builds)
 */
#define RX_MAY_SLEEP ((rxp.st & RXPW_DARK) != 0u && SVC_INPUTS_AWAY)

struct rx_pwr {
	uint16_t t_nosig; /* HPD on or the loss of a published timing: the no-signal origin */
	uint8_t st;       /* RXPW_* bits */
};

extern struct rx_pwr XDATA rxp;

/* this image can sleep with its source sending: HDMI CEC, or a board with a POWER key */
#define SVC_STANDBY_IMAGE (SVC_CEC_IMAGE || SVC_POWER_KEY)
/* asleep by order (power.md C1-C5, OF1-OF3); a constant 0 in an image without both */
#define RX_STANDBY (SVC_STANDBY_IMAGE && (rxp.st & RXPW_STANDBY) != 0u)
/* and by the POWER key: the source's going does not end it (OF2) */
#define RX_KEY_OFF (SVC_POWER_KEY && (rxp.st & RXPW_KEYOFF) != 0u)

uint16_t svc_hdmi_pwr_left(void) BANKED;
bool svc_hdmi_pwr_look(void) BANKED;
void svc_hdmi_pwr_step(void) BANKED;
void svc_hdmi_pwr_wake(void) BANKED;
bool svc_hdmi_pwr_key(void) BANKED;
#if SVC_STANDBY_IMAGE
void svc_hdmi_pwr_standby(void) BANKED;
bool svc_hdmi_pwr_view(void) BANKED;
#endif

#endif /* SILMA_SVC_SVC_HDMI_PWR_H */
