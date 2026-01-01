/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The colour look: the link look (loader/first_link.h) that also starts the display side and sends
 * plain colours to the panel for a second (spec/first.md "The colour look"; make first COLOUR=1).
 * The backlight stays off, but not with make first LIGHT=1.
 */
#ifndef SILMA_FIRST_COLOUR_H
#define SILMA_FIRST_COLOUR_H

#include "port/compiler.h"

#ifdef SILMA_FIRST_COLOUR
#define FIRST_COLOUR_IMAGE 1
#else
#define FIRST_COLOUR_IMAGE 0
#endif

#ifdef SILMA_FIRST_HOLD
#define FIRST_HOLD_IMAGE 1
#else
#define FIRST_HOLD_IMAGE 0
#endif

#ifdef SILMA_FIRST_LIGHT
#define FIRST_LIGHT_IMAGE 1
#else
#define FIRST_LIGHT_IMAGE 0
#endif

#if FIRST_COLOUR_IMAGE
/**
 * first_colour() - display clock and timing, video on the trained link, records 3E to 42 of the
 * log, then the idle pattern and the display side off
 *
 * Context: boot, main context, the link trained at 2.7 Gb/s and on the idle pattern. At its end the
 * link has had the idle pattern for longer than the panel wants before its supply goes. Under 1.8
 * seconds, with make first HOLD=1 or LIGHT=1 minutes more.
 */
void first_colour(void);
#else
inline void first_colour(void)
{
}
#endif

#endif /* SILMA_FIRST_COLOUR_H */
