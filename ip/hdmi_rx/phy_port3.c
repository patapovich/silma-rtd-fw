// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The receiver PHY of the second HDMI connector: ip/hdmi_rx/phy_rl6432.c with the registers and the
 * step tables of port D3 (ip/hdmi_rx/port3.h, seq/rx_phy_port3.tsv), every verb BANKED. The PHY of
 * that port has another layout, all of it on page 7C. Only writer of the RXPHY_PORT3_* registers,
 * but for the clock detector's input (chip/rl6432/chip.c).
 */
#define HDMIRX_PORT3_COPY

#include "chip/chip.h"
#include "chip_fields.h"
#include "chip_rxphy.h"
#include "chip_seq.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/phy.h"
#include "ip/hdmi_rx/port3.h"
#include "lib/seq.h"
#include "rxphy_port3_rows.h"

#define rxphy_rows rxphy_port3_rows

/* the registers phy_rl6432.c names itself */
#undef RXPHY_TERM_REG
#undef RXPHY_TERM_EN_MASK
#undef RXPHY_TERM_EN_ALL_ON
#undef RXPHY_TERM_EN_OFF
#define RXPHY_TERM_REG       RXPHY_PORT3_TERM_REG
#define RXPHY_TERM_EN_MASK   RXPHY_PORT3_TERM_EN_MASK
#define RXPHY_TERM_EN_ALL_ON RXPHY_PORT3_TERM_EN_ALL_ON
#define RXPHY_TERM_EN_OFF    RXPHY_PORT3_TERM_EN_OFF

#undef RXPHY_OFS_L0_REG
#undef RXPHY_OFS_L1_REG
#undef RXPHY_OFS_L2_REG
#undef RXPHY_OFS_L0_OFS_MASK
#define RXPHY_OFS_L0_REG      RXPHY_PORT3_OFS_L0_REG
#define RXPHY_OFS_L1_REG      RXPHY_PORT3_OFS_L1_REG
#define RXPHY_OFS_L2_REG      RXPHY_PORT3_OFS_L2_REG
#define RXPHY_OFS_L0_OFS_MASK RXPHY_PORT3_OFS_L0_OFS_MASK

#undef RXPHY_VCO_BAND_L0_REG
#undef RXPHY_VCO_BAND_L1_REG
#undef RXPHY_VCO_BAND_L2_REG
#undef RXPHY_VCO_BAND_L0_BAND_REG
#undef RXPHY_VCO_BAND_L0_BAND_MASK
#undef RXPHY_VCO_BAND_L0_BAND_SHIFT
#undef RXPHY_VCO_BAND_L1_BAND_MASK
#undef RXPHY_VCO_BAND_L2_BAND_MASK
#define RXPHY_VCO_BAND_L0_REG        RXPHY_PORT3_VCO_BAND_L0_REG
#define RXPHY_VCO_BAND_L1_REG        RXPHY_PORT3_VCO_BAND_L1_REG
#define RXPHY_VCO_BAND_L2_REG        RXPHY_PORT3_VCO_BAND_L2_REG
#define RXPHY_VCO_BAND_L0_BAND_REG   RXPHY_PORT3_VCO_BAND_L0_BAND_REG
#define RXPHY_VCO_BAND_L0_BAND_MASK  RXPHY_PORT3_VCO_BAND_L0_BAND_MASK
#define RXPHY_VCO_BAND_L0_BAND_SHIFT RXPHY_PORT3_VCO_BAND_L0_BAND_SHIFT
#define RXPHY_VCO_BAND_L1_BAND_MASK  RXPHY_PORT3_VCO_BAND_L1_BAND_MASK
#define RXPHY_VCO_BAND_L2_BAND_MASK  RXPHY_PORT3_VCO_BAND_L2_BAND_MASK

#undef RXPHY_VCO_FOUND_L0_REG
#undef RXPHY_VCO_FOUND_L1_REG
#undef RXPHY_VCO_FOUND_L2_REG
#undef RXPHY_VCO_FOUND_L0_BAND_MASK
#undef RXPHY_VCO_FOUND_L1_BAND_MASK
#undef RXPHY_VCO_FOUND_L2_BAND_MASK
#define RXPHY_VCO_FOUND_L0_REG       RXPHY_PORT3_VCO_FOUND_L0_REG
#define RXPHY_VCO_FOUND_L1_REG       RXPHY_PORT3_VCO_FOUND_L1_REG
#define RXPHY_VCO_FOUND_L2_REG       RXPHY_PORT3_VCO_FOUND_L2_REG
#define RXPHY_VCO_FOUND_L0_BAND_MASK RXPHY_PORT3_VCO_FOUND_L0_BAND_MASK
#define RXPHY_VCO_FOUND_L1_BAND_MASK RXPHY_PORT3_VCO_FOUND_L1_BAND_MASK
#define RXPHY_VCO_FOUND_L2_BAND_MASK RXPHY_PORT3_VCO_FOUND_L2_BAND_MASK

/*
 * the step tables: played in HICODE, which starts each one itself. Through a plain function: a
 * BANKED verb cannot end with a BANKED call (docs/banking.md)
 */
static uint8_t rx3_table(uint8_t n, const uint8_t XDATA *params)
{
	return hdmirx3_seq(n, params);
}

#undef seq_start
#undef seq_play
#define seq_start(...)              ((void)0)
#define seq_play(table, ...)        rx3_table(RX3_##table, (const uint8_t XDATA *)0)
#define seq_run(table, params, ...) rx3_table(RX3_##table, params)
#define RX3_seq_rx_phy_init         RX3_SEQ_PHY_INIT
#define RX3_seq_rx_way_cmu          RX3_SEQ_WAY_CMU
#define RX3_seq_rx_way_ana          RX3_SEQ_WAY_ANA
#define RX3_seq_rx_lock             RX3_SEQ_LOCK
#define RX3_seq_rx_ofscal           RX3_SEQ_OFSCAL
#define RX3_seq_rx_fld              RX3_SEQ_FLD
#define RX3_seq_rx_fld_ana          RX3_SEQ_FLD_ANA
#define RX3_seq_rx_cmu_on           RX3_SEQ_CMU_ON
#define RX3_seq_rx_eq_on            RX3_SEQ_EQ_ON
#define RX3_seq_rx_adapt            RX3_SEQ_ADAPT
#define RX3_seq_rx_ana_open         RX3_SEQ_ANA_OPEN
#define RX3_seq_rx_ana_servo        RX3_SEQ_ANA_SERVO
#define RX3_seq_rx_ana_wide         RX3_SEQ_ANA_WIDE
#define RX3_seq_rx_ana_close        RX3_SEQ_ANA_CLOSE
#define RX3_seq_rx_ana_loop         RX3_SEQ_ANA_LOOP
#define RX3_seq_rx_data_on          RX3_SEQ_DATA_ON

#define hdmirx_phy_init       hdmirx3_phy_init
#define hdmirx_phy_term       hdmirx3_phy_term
#define hdmirx_phy_lock_begin hdmirx3_phy_lock_begin
#define hdmirx_phy_lock_step  hdmirx3_phy_lock_step
#define hdmirx_phy_on_analog  hdmirx3_phy_on_analog
#define hdmirx_phy_cdr_path   hdmirx3_phy_cdr_path
#define hdmirx_phy_error      hdmirx3_phy_error

/* one name for one function in the link map and in the gates */
#define rxphy          rxphy3
#define rxphy_from     rxphy3_from
#define rxphy_adapt    rxphy3_adapt
#define rxphy_servo    rxphy3_servo
#define rxphy_ana_open rxphy3_ana_open
#define rxphy_next     rxphy3_next

#include "ip/hdmi_rx/phy_rl6432.c"
