/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Interrupt-safe macros of the TMDS clock detector (INTERFACES rule L9): the INT0 handler finds and
 * acknowledges the detector's two interrupt sources with these, without a call. Kept apart from
 * clkdet.h so that the verb header names no register (services and the host build include it).
 */
#ifndef SILMA_IP_HDMI_RX_CLKDET_IRQ_H
#define SILMA_IP_HDMI_RX_CLKDET_IRQ_H

#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/clkdet.h"
#include "lib/hdmi2_image.h"

/* an interrupt is pending where its enable and its flag are both 1 */
#define CLKDET_STABLE_PEND \
	(HDMIRX_DET_STABLE_IRQ_STABLE_IRQ_EN_MASK | HDMIRX_DET_STABLE_IRQ_STABLE_FLAG_MASK)
#define CLKDET_UNSTABLE_PEND \
	(HDMIRX_DET_CTRL_UNSTABLE_IRQ_EN_MASK | HDMIRX_DET_CTRL_UNSTABLE_FLAG_MASK)

/*
 * Interrupt-safe (L9): which detector interrupts are pending, CLKDET_IRQ_* bits. Two direct reads,
 * no write (seq/rx_clkdet.tsv): stable = enable and flag of HDMIRX_DET_STABLE_IRQ (bits
 * 7:6), unstable = enable and flag of HDMIRX_DET_CTRL (bits 1 and 2).
 */
#define hdmirx_clkdet_irq_pending()                                                                \
	((uint8_t)(((REG8(HDMIRX_DET_STABLE_IRQ_REG) & CLKDET_STABLE_PEND) == CLKDET_STABLE_PEND ? \
			    CLKDET_IRQ_STABLE :                                                    \
			    0u) |                                                                  \
		   ((REG8(HDMIRX_DET_CTRL_REG) & CLKDET_UNSTABLE_PEND) == CLKDET_UNSTABLE_PEND ?   \
			    CLKDET_IRQ_UNSTABLE :                                                  \
			    0u)))

/*
 * Interrupt-safe (L9): mask, then acknowledge the pending interrupts p (CLKDET_IRQ_* bits): the
 * enable is written 0 first, then the write-1-to-clear flag, so the INT0 level drops and stays low
 * until main re-arms with hdmirx_clkdet_watch(). Stable: HDMIRX_DET_STABLE_IRQ bits 7:6 end as 0 /
 * 0 (the arming wrote them 1 / clear); unstable: HDMIRX_DET_CTRL bit 1 = 0, bit 2 cleared. A void
 * expression (no outer cast: SDCC refuses a cast of void to void).
 */
#define hdmirx_clkdet_irq_mask_ack(p)                                                       \
	((((p) & CLKDET_IRQ_STABLE) ? (reg_fwr(HDMIRX_DET_STABLE_IRQ_STABLE_IRQ_EN, false), \
				       reg_clear(HDMIRX_DET_STABLE_IRQ_STABLE_FLAG)) :      \
				      (void)0),                                             \
	 (((p) & CLKDET_IRQ_UNSTABLE) ? (reg_fwr(HDMIRX_DET_CTRL_UNSTABLE_IRQ_EN, false),   \
					 reg_clear(HDMIRX_DET_CTRL_UNSTABLE_FLAG)) :        \
					(void)0))

/*
 * Read-only: the detector's run and done bits, flags and enables as CLKDET_ST_* bits
 * (seq/rx_clkdet.tsv): direct reads, no write, no latch. For the DEBUG read-out of the
 * receiver service (tells a held-back stable flag from an interrupt that is
 * not delivered).
 */
#define hdmirx_clkdet_state()                                                                  \
	((uint8_t)((reg_frd(HDMIRX_DET_STABLE_IRQ_STABLE_FLAG) ? CLKDET_ST_STABLE : 0u) |      \
		   (reg_frd(HDMIRX_DET_CTRL_UNSTABLE_FLAG) ? CLKDET_ST_UNSTABLE : 0u) |        \
		   (reg_frd(HDMIRX_DET_STABLE_IRQ_STABLE_IRQ_EN) ? CLKDET_ST_STABLE_EN : 0u) | \
		   (reg_frd(HDMIRX_DET_CTRL_UNSTABLE_IRQ_EN) ? CLKDET_ST_UNSTABLE_EN : 0u) |   \
		   (reg_frd(HDMIRX_DET_CTRL_START) ? CLKDET_ST_RUN : 0u) |                     \
		   (reg_frd(HDMIRX_DET_CTRL_DONE) ? CLKDET_ST_DONE : 0u)))

/*
 * Interrupt-safe (L9): the same two for the detector of a second HDMI connector (port D3 of the
 * RL6432, lib/hdmi2_image.h). The port that is not received has both enables 0, so its flags never
 * count, and the handler needs to know nothing of the ports
 */
#if HDMI2_IMAGE
#define hdmirx3_clkdet_irq_pending()                                                \
	((uint8_t)(((REG8(HDMIRX_PORT3_DET_STABLE_IRQ_REG) & CLKDET_STABLE_PEND) == \
				    CLKDET_STABLE_PEND ?                            \
			    CLKDET_IRQ_STABLE :                                     \
			    0u) |                                                   \
		   ((REG8(HDMIRX_PORT3_DET_CTRL_REG) & CLKDET_UNSTABLE_PEND) ==     \
				    CLKDET_UNSTABLE_PEND ?                          \
			    CLKDET_IRQ_UNSTABLE :                                   \
			    0u)))
#define hdmirx3_clkdet_irq_mask_ack(p)                                                            \
	((((p) & CLKDET_IRQ_STABLE) ? (reg_fwr(HDMIRX_PORT3_DET_STABLE_IRQ_STABLE_IRQ_EN, false), \
				       reg_clear(HDMIRX_PORT3_DET_STABLE_IRQ_STABLE_FLAG)) :      \
				      (void)0),                                                   \
	 (((p) & CLKDET_IRQ_UNSTABLE) ? (reg_fwr(HDMIRX_PORT3_DET_CTRL_UNSTABLE_IRQ_EN, false),   \
					 reg_clear(HDMIRX_PORT3_DET_CTRL_UNSTABLE_FLAG)) :        \
					(void)0))
#else
#define hdmirx3_clkdet_irq_pending()   0u
#define hdmirx3_clkdet_irq_mask_ack(p) ((void)(p))
#endif

#endif /* SILMA_IP_HDMI_RX_CLKDET_IRQ_H */
