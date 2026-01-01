/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Interrupt-safe macros of the HDCP 1.4 receiver (INTERFACES rule L9): the INT0 handler finds and
 * acknowledges the Aksv interrupt with these, without a call and without an indirect port
 * (design:rx-rules no port in a handler). Kept apart from hdcp_rx.h so that the verb header names
 * no register.
 */
#ifndef SILMA_IP_HDCP_HDCP_IRQ_H
#define SILMA_IP_HDCP_HDCP_IRQ_H

#include "chip_fields.h"
#include "hal/reg.h"

/*
 * Interrupt-safe (L9): the flags byte after a load and after each Aksv, one whole-byte write: the
 * Aksv flag written 1 (cleared), the other write-1-to-clear flags written 0 (kept), key memory
 * access automatic (spec/hdcp/README.md H7), slave-hit interrupt and TMDS watchdog off as the
 * receiver init left them. A void expression.
 */
#define hdcp_flags_ack()          \
	reg_wr(HDCP_RX_FLAGS_REG, \
	       HDCP_RX_FLAGS_WR_AKSV_FLAG_CLEAR | HDCP_RX_FLAGS_HDCP_KEY_ACCESS_MODE_AUTO)

/* Interrupt-safe (L9): the source wrote Aksv and the Aksv interrupt is enabled. Two direct reads */
#define hdcp_aksv_pending() \
	(reg_frd(HDCP_RX_FLAGS_WR_AKSV_FLAG) != 0u && reg_frd(HDCP_RX_IRQ_EN_IRQ_AKSV_EN) != 0u)

/*
 * Interrupt-safe (L9): acknowledge the Aksv flag (one whole-byte write, never a read-modify-write
 * of the W1C flags), then key ready with the authentication mode: the hardware computes
 * Km, Ks, M0 and R0 (H8). The enable stays 1. A void expression.
 */
#define hdcp_aksv_ack_ready()         \
	(hdcp_flags_ack(),            \
	 reg_wr(HDCP_RX_KEY_CTRL_REG, \
		HDCP_RX_KEY_CTRL_HDCP_KEY_RDY_ON | HDCP_RX_KEY_CTRL_AUTHST_MODE_SEL_ON))

#endif /* SILMA_IP_HDCP_HDCP_IRQ_H */
