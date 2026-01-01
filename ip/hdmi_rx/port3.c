// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The second HDMI connector of a board (ip/hdmi_rx/port3.h): the switch of the receiver's verbs and
 * what the copies in the code bank need from HICODE, the step tables of port D3 and the way there
 * from a BANKED verb.
 */
#include "chip/chip.h"
#include "chip_seq.h"
#include "ip/hdmi_rx/port3.h"
#include "lib/colour_image.h" /* SILMA_HDR_IN */
#include "lib/seq.h"
#include "seq_tables_hdmi2.h"

/* phy_rl6432.c fills the slots by the names of the first port's tables, the generated rows too */
#define SAME_SLOT(table, p) (SEQ_RX3_##table##_##p - SEQ_RX_##table##_##p == 0)
STATIC_ASSERT(SAME_SLOT(LOCK, NPARAMS) && SAME_SLOT(LOCK, P_KP) && SAME_SLOT(LOCK, P_REF_DIV) &&
		      SAME_SLOT(LOCK, P_CDR_DIV) && SAME_SLOT(LOCK, P_PREDIV) &&
		      SAME_SLOT(LOCK, P_DIVN) && SAME_SLOT(LOCK, P_RATE_DIV) &&
		      SAME_SLOT(LOCK, P_CDR_RATE) && SAME_SLOT(LOCK, P_MODE),
	      "the slots of the lock are the same on both ports");
STATIC_ASSERT(SAME_SLOT(LOCK, P_TAP1_LIMIT) && SAME_SLOT(LOCK, P_LE_INIT) &&
		      SAME_SLOT(LOCK, P_TAP1_INIT) && SAME_SLOT(LOCK, P_DELAY) &&
		      SAME_SLOT(LOCK, P_LOAD) && SAME_SLOT(LOCK, P_LOOP) &&
		      SAME_SLOT(LOCK, P_REF_DIV_HI) && SAME_SLOT(LOCK, P_TOP),
	      "the slots of the lock are the same on both ports");
STATIC_ASSERT(SAME_SLOT(ANA_SERVO, P_SERVO_L0) && SAME_SLOT(ANA_SERVO, P_SERVO_L1) &&
		      SAME_SLOT(ANA_SERVO, P_SERVO_L2),
	      "the slots of the servo are the same on both ports");

__bit hdmirx_on_port3;

static struct seq_ctx XDATA rx3_ctx;

void hdmirx_port_select(uint8_t second)
{
	hdmirx_on_port3 = second != 0u;
}

uint8_t hdmirx3_seq(uint8_t n, const uint8_t XDATA *params) BANKED
{
	seq_start(&rx3_ctx);
	switch (n) {
	case RX3_SEQ_PHY_INIT:
		return seq_run(seq_rx3_phy_init, params, &rx3_ctx);
	case RX3_SEQ_WAY_CMU:
		return seq_run(seq_rx3_way_cmu, params, &rx3_ctx);
	case RX3_SEQ_WAY_ANA:
		return seq_run(seq_rx3_way_ana, params, &rx3_ctx);
	case RX3_SEQ_LOCK:
		return seq_run(seq_rx3_lock, params, &rx3_ctx);
	case RX3_SEQ_OFSCAL:
		return seq_run(seq_rx3_ofscal, params, &rx3_ctx);
	case RX3_SEQ_FLD:
		return seq_run(seq_rx3_fld, params, &rx3_ctx);
	case RX3_SEQ_FLD_ANA:
		return seq_run(seq_rx3_fld_ana, params, &rx3_ctx);
	case RX3_SEQ_CMU_ON:
		return seq_run(seq_rx3_cmu_on, params, &rx3_ctx);
	case RX3_SEQ_EQ_ON:
		return seq_run(seq_rx3_eq_on, params, &rx3_ctx);
	case RX3_SEQ_ADAPT:
		return seq_run(seq_rx3_adapt, params, &rx3_ctx);
	case RX3_SEQ_ANA_OPEN:
		return seq_run(seq_rx3_ana_open, params, &rx3_ctx);
	case RX3_SEQ_ANA_SERVO:
		return seq_run(seq_rx3_ana_servo, params, &rx3_ctx);
	case RX3_SEQ_ANA_WIDE:
		return seq_run(seq_rx3_ana_wide, params, &rx3_ctx);
	case RX3_SEQ_ANA_CLOSE:
		return seq_run(seq_rx3_ana_close, params, &rx3_ctx);
	case RX3_SEQ_ANA_LOOP:
		return seq_run(seq_rx3_ana_loop, params, &rx3_ctx);
	case RX3_SEQ_DATA_ON:
		return seq_run(seq_rx3_data_on, params, &rx3_ctx);
	case RX3_SEQ_HDMI14:
		return seq_run(seq_rx3_hdmi14, params, &rx3_ctx);
	case RX3_SEQ_IRQ_OFF:
		return seq_run(seq_rx3_irq_off, params, &rx3_ctx);
	default: /* RX3_SEQ_PORCH */
		return seq_run(seq_rx3_porch, params, &rx3_ctx);
	}
}

bool hdmirx3_mac_hdmi_flag_hi(void)
{
	return hdmirx3_mac_hdmi_flag();
}

bool hdmirx3_mac_avi_hi(uint8_t XDATA *pb5)
{
	return hdmirx3_mac_avi(pb5);
}

uint8_t hdmirx3_mac_packet_watch_hi(void)
{
	return hdmirx3_mac_packet_watch();
}

#if SILMA_HDR_IN
uint8_t hdmirx3_mac_hdr_hi(void)
{
	return hdmirx3_mac_hdr();
}
#endif
