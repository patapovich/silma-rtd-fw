/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* svc_start.h - the cards of the first start (svc/svc_start.c, spec/osd/STYLE.md "First start") */
#ifndef SILMA_SVC_START_H
#define SILMA_SVC_START_H

#include <stdint.h>
#include "port/compiler.h"

/**
 * svc_start_arm() - the cards may come, if the store says so, or not in this run
 * @how: SVC_START_ARM: they may (a settings reset, the start of a release image), SVC_START_NOT
 *       (the start of a DEBUG image, where a measurement would find them on its picture)
 *
 * Context: main; BANKED.
 */
#define SVC_START_ARM 0u
#define SVC_START_NOT 1u
#if SILMA_DEBUG
#define SVC_START_BOOT SVC_START_NOT /* what the start of the image says */
#else
#define SVC_START_BOOT SVC_START_ARM
#endif
void svc_start_arm(uint8_t how) BANKED;

/**
 * svc_start_due() - the cards wait for a picture
 *
 * Context: main; BANKED.
 * Return: 1 when they come next, so the signal card of that picture stays away, else 0.
 */
uint8_t svc_start_due(void) BANKED;

/**
 * svc_start_tick() - at every key sample: the first card when its time has come, the end of a card
 *
 * Context: main; BANKED, called by the firmware menu (svc/svc_menu.c).
 */
void svc_start_tick(void) BANKED;

/**
 * svc_start_key() - a key event, before the menu sees it
 * @ev: KEV_* with KEV_REPEAT
 *
 * Context: main; BANKED, called by the firmware menu (svc/svc_menu.c).
 * Return: 1 when a card took the key, 0 when it is the menu's.
 */
uint8_t svc_start_key(uint8_t ev) BANKED;

#endif /* SILMA_SVC_START_H */
