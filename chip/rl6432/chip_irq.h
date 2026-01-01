/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Interrupt-safe macros of the on-line timing watch (the names of chip/rl6492/chip_irq.h, which
 * kernel/isr_exint0.c uses). STAND-IN: chip_hdmi_irq_watch() of chip/rl6432/chip.c enables no watch
 * source, so none is ever pending and there is nothing to mask (BL-447).
 */
#ifndef SILMA_CHIP_RL6432_CHIP_IRQ_H
#define SILMA_CHIP_RL6432_CHIP_IRQ_H

#define chip_watch_irq_pending() 0
#define chip_watch_irq_mask()    ((void)0)

#endif /* SILMA_CHIP_RL6432_CHIP_IRQ_H */
