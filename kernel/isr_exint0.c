// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * INT0 handler (vector 0x03, low priority): the scaler interrupt class (spec/irq.tsv). M1b alpha
 * enables two sources only, the TMDS clock detector's "count stable" and "count left the window"
 * (ip/hdmi_rx/clkdet.h, spec/seq/rx_clkdet.tsv, stable and unstable watch); M5a adds the HDCP 1.4
 * Aksv interrupt (ip/hdcp/hdcp_irq.h: acknowledged and answered here, counted); every other
 * INT0-class enable stays 0 (spec/seq/rx_irq_route.tsv). INT0 is level triggered (TCON.IT0 =
 * 0): the handler masks and acknowledges what it finds through the interrupt-safe macros of the
 * block (rule L9), notes it for the main loop and leaves EX0 = 0 in every case, so a source it
 * cannot name never repeats the interrupt. The receiver service re-arms in main
 * (hdmirx_clkdet_watch, then EX0 = 1). Rules as INT1: no calls, no runtime helpers, no generic
 * pointers, DPS untouched, FFF4 saved and restored.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/kshared.h"
#include "ip/hdmi_rx/clkdet_irq.h"
#include "ip/hdcp/hdcp_irq.h"

/**
 * isr_exint0() - INT0 handler: the receiver's clock detector
 *
 * Masks and acknowledges the detector's pending sources, hands them to the receiver service
 * (k_tmds_irq, K_RAW_TMDS -> EV_IRQ) and leaves EX0 off until the service re-arms (k_int0_arm()).
 * Sources this build does not enable are counted (k_int0_other) and posted without a source bit.
 *
 * Context: interrupt (INT0, level); keeps the indexed-access address of the main context.
 */
void isr_exint0(void) __interrupt(VEC_INT0)
{
	/* main context may be mid indexed access */
	uint8_t saved_index = reg_rd(MCU_SCA_IND_ADDR_REG);
	uint8_t pending;
	uint8_t aksv; /* nonzero when the Aksv interrupt was answered */

	/*
	 * HDCP 1.4 Aksv (spec/irq.tsv, spec/hdcp/README.md H8): flag acknowledged, key ready set,
	 * so the hardware computes Km / R0 before the source reads R0' (>= 100 ms later)
	 */
	aksv = hdcp_aksv_pending() ? 1u : 0u;
	if (aksv != 0u) {
		hdcp_aksv_ack_ready();
		if (k_hdcp_aksv != UINT8_MAX)
			k_hdcp_aksv++;
	}
	/* the detector's enable-and-flag pairs (P02.EF bits 7:6, P02.E6 bits 1 / 2) */
	pending = hdmirx_clkdet_irq_pending();
	if (pending != 0u) {
		/* enable 0 first, then the write-1-to-clear flag: the INT0 level drops */
		hdmirx_clkdet_irq_mask_ack(pending);
		k_tmds_irq |= pending;
	} else if (aksv == 0u && k_int0_other != UINT8_MAX) {
		/* a source this build does not enable: count it (saturating), never acknowledge it
		 */
		k_int0_other++;
	}
	/*
	 * level source: off until the main loop has re-armed the detector. Posted for an unknown
	 * source too (k_tmds_irq unchanged): the service sets the watch of its state again, else
	 * INT0 would stay off; the storm guard bounds a source that repeats
	 */
	EX0 = 0;
	K_RAW_POST(K_RAW_TMDS);
	reg_wr(MCU_SCA_IND_ADDR_REG, saved_index);
}
