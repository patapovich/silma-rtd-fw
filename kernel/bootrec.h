/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Boot record, crash record and the deliberate reset (spec/debug_slave.md,
 * spec/seq/reset_paths.tsv).
 */
#ifndef SILMA_KERNEL_BOOTREC_H
#define SILMA_KERNEL_BOOTREC_H

#include "port/compiler.h"

extern const uint8_t CODE silma_build_id[4];

/**
 * bootrec_boot() - update the boot record at boot (called from the init code after crt0)
 *
 * Context: crt0, interrupts still off.
 * Return: 1 for safe mode, else 0.
 */
uint8_t bootrec_boot(void);

/**
 * bootrec_count() - read the boot count of the boot record
 *
 * Context: main context.
 * Return: the count of crash-path and deliberate resets since the last stable run.
 */
uint8_t bootrec_count(void);

/**
 * bootrec_cause() - read the reset cause of this boot from the boot record
 *
 * Context: main context.
 * Return: a CAUSE_* value of lib/records.h.
 */
uint8_t bootrec_cause(void);

/**
 * bootrec_uptime() - store this boot's uptime in the boot record
 *
 * Context: main loop, every second.
 */
void bootrec_uptime(void);

/**
 * bootrec_stable() - clear the boot count after 30 s stable in RUN
 *
 * Context: main context.
 */
void bootrec_stable(void);

/**
 * bootrec_set_next_safe() - ask for safe mode at the next boot (debug command C5 04)
 *
 * Context: main context.
 */
void bootrec_set_next_safe(void);

/**
 * bootrec_clear() - clear the boot count and the flags (debug command C5 06)
 *
 * Context: main context.
 */
void bootrec_clear(void);

/**
 * crashrec_clear() - mark the crash record invalid (debug command C5 07)
 *
 * Context: main context.
 */
void crashrec_clear(void);

/**
 * k_reset_deliberate() - deliberate reset (C5 03 or a safe-mode request); never returns
 *
 * Context: main context.
 */
void k_reset_deliberate(void);

#endif /* SILMA_KERNEL_BOOTREC_H */
