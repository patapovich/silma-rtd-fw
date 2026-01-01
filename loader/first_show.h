/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The show look: the input look (loader/first_input.h) whose picture also goes to the panel
 * (spec/first.md "The show look"; make first SHOW=1). The panel gets its supply once the picture is
 * on the display side, is asked and trained as in the link look, and keeps supply and link. The
 * backlight stays off, but with LIGHT=1 it is on for some minutes from every new picture on.
 */
#ifndef SILMA_FIRST_SHOW_H
#define SILMA_FIRST_SHOW_H

#include <stdbool.h>
#include <stdint.h>

#include "port/compiler.h"

#ifdef SILMA_FIRST_SHOW
#define FIRST_SHOW_IMAGE 1
#else
#define FIRST_SHOW_IMAGE 0
#endif

#if FIRST_SHOW_IMAGE
/**
 * first_show_start() - the record 54, the panel still off
 *
 * Context: boot, main context, of first_input_start() only.
 */
void first_show_start(void);

/**
 * first_show_pass() - start the panel once, put the stream on the link, look at the link once a
 * second, and bring the record 54 up to date in the log
 * @picture: the picture is on the display side, in frame sync
 *
 * Context: main loop, every look of first_input_pass(), after the display side. The look that
 * starts the panel takes under 4 seconds, one that starts the stream some 60 ms.
 */
void first_show_pass(bool picture);

/**
 * first_show_video() - does the panel get the frames of the display side?
 *
 * Context: main context.
 */
bool first_show_video(void);

/**
 * first_show_idle() - the idle pattern in place of the frames, before the display clock changes
 *
 * Context: main context, the display timing still running. Some 45 ms, 220 more with the backlight
 * on, which goes off first; nothing without video.
 */
void first_show_idle(void);
#else
inline void first_show_start(void)
{
}

inline void first_show_pass(bool picture)
{
	(void)picture;
}

inline bool first_show_video(void)
{
	return false;
}

inline void first_show_idle(void)
{
}
#endif

#endif /* SILMA_FIRST_SHOW_H */
