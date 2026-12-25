/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The POWER key of a board that has one (spec/power/power.md "Off and on by the POWER key"): the
 * keys service and the bench's key command switch the display off with it, the receiver service
 * keeps it off (svc/svc_hdmi_pwr.h).
 */
#ifndef SILMA_SVC_POWER_KEY_H
#define SILMA_SVC_POWER_KEY_H

#include "keys_cfg.h" /* BOARD_KEY_POWER */
#include "kernel/k.h"
#include "lib/key_event.h"

/*
 * 1 = this image switches the display off with the key (a host test sets it itself). Not with the
 * DP input: its input service wakes the panel for a picture whatever switched it off, and no board
 * with a POWER key has that input
 */
#ifndef SVC_POWER_KEY
#if defined(BOARD_KEY_POWER) && !(defined(SILMA_DP) && SILMA_DP)
#define SVC_POWER_KEY 1
#else
#define SVC_POWER_KEY 0
#endif
#endif

/* a POWER press on a lit display: an open menu closes, else it would be there at the next light */
#define svc_power_key_off()                     \
	do {                                    \
		svc_menu_key(KEV_CLOSE);        \
		k_post(SVC_HDMI, EV_POWER_KEY); \
	} while (0)

#endif /* SILMA_SVC_POWER_KEY_H */
