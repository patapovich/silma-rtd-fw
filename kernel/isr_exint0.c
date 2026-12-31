// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * INT0 handler (vector 0x03, low priority): the scaler interrupt class (irq.tsv). M1b alpha
 * enables two sources only, the TMDS clock detector's "count stable" and "count left the window"
 * (ip/hdmi_rx/clkdet.h, seq/rx_clkdet.tsv, stable and unstable watch); M5a adds the HDCP 1.4
 * Aksv interrupt (ip/hdcp/hdcp_irq.h: acknowledged and answered here, counted); the event path's
 * step E1 adds the on-line timing watch (chip_irq.h: the over-range flags of the on-line measure
 * and the scaler's input H / V sync errors and line buffer faults, masked here, posted as
 * K_RAW_MEAS; design:events); every other INT0-class enable stays 0 (seq/rx_irq_route.tsv).
 * INT0 is level triggered (TCON.IT0 = 0): the handler masks and acknowledges what it finds through
 * the interrupt-safe macros of the block (rule L9), notes it for the main loop and leaves EX0 = 0
 * in every case, so a source it cannot name never repeats the interrupt. The receiver service
 * re-arms in main (hdmirx_clkdet_watch, then EX0 = 1). Rules as INT1: no calls, no runtime helpers,
 * no generic pointers, DPS untouched, FFF4 saved and restored.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/kshared.h"
#include "ip/hdmi_rx/clkdet_irq.h"
#include "ip/hdcp/hdcp_irq.h"
#include "chip_irq.h"

/* sources the handler served besides the clock detector (local bits) */
#define NAMED_AKSV  0x01u
#define NAMED_WATCH 0x02u
#define NAMED_PORT3 0x04u /* the detector of the second HDMI connector */

/**
 * isr_exint0() - INT0 handler: the receiver's clock detector and its on-line timing watch
 *
 * Masks and acknowledges the detector's pending sources, hands them to the receiver service
 * (k_tmds_irq, K_RAW_TMDS -> EV_IRQ) and leaves EX0 off until the service re-arms (k_int0_arm()).
 * A pending on-line watch source is masked (EX0 = 0 for the page-00 one), its flag left latched,
 * and posted (K_RAW_MEAS -> EV_MEAS). Sources this build does not enable are counted (k_int0_other)
 * and posted without a source bit.
 *
 * Context: interrupt (INT0, level); keeps the indexed-access address of the main context.
 */
void isr_exint0(void) __interrupt(VEC_INT0)
{
	/* main context may be mid indexed access */
	uint8_t saved_index = reg_rd(MCU_SCA_IND_ADDR_REG);
	uint8_t pending;
	uint8_t named; /* NAMED_* bits of the sources served besides the detector */

	/*
	 * HDCP 1.4 Aksv (irq.tsv, spec/hdcp/README.md H8): flag acknowledged, key ready set,
	 * so the hardware computes Km / R0 before the source reads R0' (>= 100 ms later)
	 */
	named = hdcp_aksv_pending() ? NAMED_AKSV : 0u;
	if (named != 0u) {
		hdcp_aksv_ack_ready();
		if (k_hdcp_aksv != UINT8_MAX)
			k_hdcp_aksv++;
	}
	/*
	 * on-line timing watch (design:events E1): the on-line measure's enables 0 (the page-00
	 * one is masked by the service, chip_irq.h), the flags stay latched for the receiver's
	 * glitch look (the same reads as its poll); the service turns EX0 on again itself
	 */
	if (chip_watch_irq_pending()) {
		chip_watch_irq_mask();
		named |= NAMED_WATCH;
		K_RAW_POST(K_RAW_MEAS);
	}
	if (HDMI2_IMAGE) { /* the detector of the second HDMI connector, as the first one below */
		pending = hdmirx3_clkdet_irq_pending();
		/* cppcheck-suppress knownConditionTrueFalse ; images without that connector */
		if (pending != 0u) {
			hdmirx3_clkdet_irq_mask_ack(pending);
			k_tmds_irq |= pending;
			named |= NAMED_PORT3;
			K_RAW_POST(K_RAW_TMDS);
		}
	}
	/* the detector's enable-and-flag pairs (P02.EF bits 7:6, P02.E6 bits 1 / 2) */
	pending = hdmirx_clkdet_irq_pending();
	if (pending != 0u) {
		/* enable 0 first, then the write-1-to-clear flag: the INT0 level drops */
		hdmirx_clkdet_irq_mask_ack(pending);
		k_tmds_irq |= pending;
		K_RAW_POST(K_RAW_TMDS);
	} else if (named == 0u) {
		/* a source this build does not enable: count it (saturating), never acknowledge it
		 */
		if (k_int0_other != UINT8_MAX)
			k_int0_other++;
		K_RAW_POST(K_RAW_TMDS);
	} else if ((named & NAMED_WATCH) == 0u) {
		K_RAW_POST(K_RAW_TMDS); /* the Aksv alone: the re-arm of EV_IRQ as before */
	}
	/*
	 * level source: off until the main loop has re-armed the detector. Posted for an unknown
	 * source too (k_tmds_irq unchanged): the service sets the watch of its state again, else
	 * INT0 would stay off; the storm guard bounds a source that repeats. An on-line watch entry
	 * re-arms through EV_MEAS (each watch source comes at most once per clear of its flag)
	 */
	EX0 = 0;
	reg_wr(MCU_SCA_IND_ADDR_REG, saved_index);
}
