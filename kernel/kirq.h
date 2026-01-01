/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Interrupt masks for services: the kernel owns the interrupt enables. k_int1_off() / k_int1_on()
 * bracket main-context access to data the INT1 (debug slave) handler reads or writes.
 */
#ifndef SILMA_KERNEL_KIRQ_H
#define SILMA_KERNEL_KIRQ_H

#include "chip_sfr.h"

/**
 * k_int1_off() - mask the INT1 (debug slave) interrupt
 *
 * Context: main context. Not nestable: the matching k_int1_on() sets EX1 = 1 even when EX1 was
 * 0 before this call, so a section that may already run masked must not use the pair.
 */
inline void k_int1_off(void)
{
	EX1 = 0;
}

/**
 * k_int1_on() - unmask the INT1 (debug slave) interrupt after k_int1_off()
 *
 * Context: main context; ends the section k_int1_off() started (no nesting count).
 */
inline void k_int1_on(void)
{
	EX1 = 1;
}

#endif /* SILMA_KERNEL_KIRQ_H */
