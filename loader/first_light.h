/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The backlight of a first image (spec/first.md "The light look"): only make first LIGHT=1 has it,
 * with the plain colours of the colour look or, with SHOW=1, with the picture of the input.
 */
#ifndef SILMA_FIRST_LIGHT_H
#define SILMA_FIRST_LIGHT_H

#include "port/compiler.h"

#ifdef SILMA_FIRST_LIGHT
#define FIRST_LIGHT_IMAGE 1
#else
#define FIRST_LIGHT_IMAGE 0
#endif

#if FIRST_LIGHT_IMAGE
/* T8, T9 >= 200 ms: the video before the enable and after it */
#define FIRST_LIGHT_VIDEO_MS 200u

/**
 * first_light_on() - the brightness PWM, then the enable of the backlight
 *
 * Context: main context, the panel in sync with the video for FIRST_LIGHT_VIDEO_MS. Some 20 ms.
 */
void first_light_on(void);

/**
 * first_light_off() - the enable, then the PWM, then the time the panel wants the video for
 *
 * Context: main context, the video still running. Some 220 ms.
 */
void first_light_off(void);

/**
 * first_light_rec() - the record 44: pins and PWM of the backlight
 * @a: 0 = on, 1 = off again
 *
 * Context: main context.
 */
void first_light_rec(uint8_t a);
#endif

#endif /* SILMA_FIRST_LIGHT_H */
