/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The panel look: a core image that switches the supply of an unknown panel on for a moment, asks
 * the panel who it is over AUX and switches it off again (spec/first.md "The panel look"; make
 * first LOOK=1). The backlight stays off and no link is started.
 */
#ifndef SILMA_FIRST_LOOK_H
#define SILMA_FIRST_LOOK_H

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
 * first_look() - supply on, the panel's DPCD and EDID, supply off: records 31 to 35 of the log
 *
 * Context: boot, main context, M2PLL running (the AUX clock comes from it). Under 2 seconds.
 */
void first_look(void);
#else
inline void first_look_off(void)
{
}
#endif

#endif /* SILMA_FIRST_LOOK_H */
