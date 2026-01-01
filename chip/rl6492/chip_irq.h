/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Interrupt-safe macros (INTERFACES rule L9) of the scaler interrupt routing block of the receiver
 * (the chip glue's chip_hdmi_irq_route() / chip_hdmi_irq_watch(), spec/seq/rx_irq_route.tsv): the
 * on-line timing watch sources of the INT0 class (design:events, step E1, spec/irq.tsv rows
 * "scaler input H / V error", "scaler line buffer over / underflow" and "on-line measure
 * over-range"). The INT0 handler finds and masks them with these, without a call.
 *
 * Only the enable goes to 0, the flag stays latched: INT0 is the AND of enable and flag, so the
 * level drops all the same, and the flags stay for the receiver's glitch look, which reads them as
 * its poll does (design:glitch triggers (c) and (d)) and whose display arm block clears them. The
 * interrupt adds the time of a glitch, not another meaning of it. The handler masks the on-line
 * measure's enables (page 16); the input sync error and line buffer enables are on page 00, which
 * no handler writes (spec/edp/never_write_panel.tsv rule M1A.ISR): there EX0 = 0 keeps the level
 * away until the receiver service masks them in main (chip_hdmi_irq_watch()) before INT0 is on
 * again.
 */
#ifndef SILMA_CHIP_RL6492_CHIP_IRQ_H
#define SILMA_CHIP_RL6492_CHIP_IRQ_H

#include "chip_fields.h"
#include "hal/reg.h"

/* a source is pending where its enable and its flag are both 1 */
#define CHIP_IRQ_HS_PEND \
	(MEAS_ONLINE_IRQ_RANGE_HS_OVR_IRQ_EN_MASK | MEAS_ONLINE_IRQ_RANGE_HS_OVER_RANGE_MASK)
#define CHIP_IRQ_VS_PEND \
	(MEAS_ONLINE_IRQ_RANGE_VS_OVR_IRQ_EN_MASK | MEAS_ONLINE_IRQ_RANGE_VS_OVER_RANGE_MASK)
#define CHIP_IRQ_HP_PEND \
	(MEAS_ONLINE_IRQ_RANGE_HS_PULSE_OVR_IRQ_EN_MASK | MEAS_ONLINE_IRQ_RANGE_HS_PULSE_OVR_MASK)
#define CHIP_IRQ_SYNC_ERR \
	(SCALER_FAULT_STATUS_INPUT_VS_ERR_MASK | SCALER_FAULT_STATUS_INPUT_HS_ERR_MASK)
#define CHIP_IRQ_BUFFER \
	(SCALER_FAULT_STATUS_FIFO_OVERFLOW_MASK | SCALER_FAULT_STATUS_FIFO_UNDERFLOW_MASK)

/*
 * Interrupt-safe (L9): nonzero when an on-line watch source is pending: one of the three over-range
 * pairs of MEAS_ONLINE_IRQ_RANGE (enables 2:0, flags 6:4), or the flags of SCALER_FAULT_STATUS with
 * their enable: input H / V sync error (6:5, SYS_IRQ_CTRL0.irq_ihv_en), line buffer over /
 * underflow (1:0, SYS_IRQ_CTRL0.irq_buffer_en). Reads only.
 */
#define chip_watch_irq_pending()                                                     \
	((REG8(MEAS_ONLINE_IRQ_RANGE_REG) & CHIP_IRQ_HS_PEND) == CHIP_IRQ_HS_PEND || \
	 (REG8(MEAS_ONLINE_IRQ_RANGE_REG) & CHIP_IRQ_VS_PEND) == CHIP_IRQ_VS_PEND || \
	 (REG8(MEAS_ONLINE_IRQ_RANGE_REG) & CHIP_IRQ_HP_PEND) == CHIP_IRQ_HP_PEND || \
	 (reg_ftest(SYS_IRQ_CTRL0_IRQ_IHV_EN) &&                                     \
	  (REG8(SCALER_FAULT_STATUS_REG) & CHIP_IRQ_SYNC_ERR)) ||                    \
	 (reg_ftest(SYS_IRQ_CTRL0_IRQ_BUFFER_EN) &&                                  \
	  (REG8(SCALER_FAULT_STATUS_REG) & CHIP_IRQ_BUFFER)))

/*
 * Interrupt-safe (L9): the on-line measure's three watch enables 0, the flags untouched:
 * MEAS_ONLINE_IRQ_RANGE written whole with 0 (its flags are write-1-to-clear, so a 0 leaves them;
 * bits 7 and 3 are not written bits). One write; not the page-00 enables (see above).
 */
#define chip_watch_irq_mask() reg_wr_byte(MEAS_ONLINE_IRQ_RANGE, REG_FIELDS_OFF)

#endif /* SILMA_CHIP_RL6492_CHIP_IRQ_H */
