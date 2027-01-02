// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Receiver MAC (seq/rx_mac_init.tsv, seq/rx_mac_verify.tsv). Only writer of
 * the HDMIRX_* and HDCP_RX_* registers. Runs of plain registers are step tables
 * (seq/tables.tsv rx_hdmi14, rx_irq_off, rx_porch, generated into
 * chip/rl6492/seq_tables.c); the indexed registers behind the MAC port (0x02C9 index, 0x02CA data)
 * have no table form and are written here by name (fields.h <R>_INDEX), as are W1C flags and the
 * board and run-time values.
 */
#include "board.h"
#include "chip/chip.h"
#include "chip_fields.h"
#include "chip_seq.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/mac.h"
#include "lib/colour_image.h" /* SILMA_HDR_IN */
#include "ip/hdmi_rx/mac_port.h"
#include "ip/hdmi_rx/port3.h" /* RX_PORT3, RX_BANKED: this file is also compiled for port D3 */
#include "lib/seq.h"
#include "lib/video_timing.h"

#ifndef MAC_IRQ_ACK /* mac_port3.c has its own */
#define MAC_IRQ_ACK() hdmirx_mac_irq_ack()
#endif

/* one-bit fields (masks cleared or set whole: REG_FIELDS_OFF / REG_FIELDS_ON of hal/reg.h) */
#define MAC_OFF 0u
#define MAC_ON  1u

/*
 * packet types caught in the two reserved packet slots (codes fixed by the standards
 * named; which two packets alpha catches)
 */
#define PKT_TYPE_AVI 0x82u /* CTA-861: AVI InfoFrame */
#define PKT_TYPE_GCP 0x03u /* HDMI 1.4b: general control packet */

/* the 1024-cycle lane counter is polled every 5 us, CHIP_TMDS_LANE_TRIES times at most */
#define LANE_POLL_US 5u

/* the TMDS data lanes, the clock lane and the lane enables of HDMIRX_INPUT_CTRL */
#define INPUT_LANES                                                                               \
	(HDMIRX_INPUT_CTRL_ECC_MASK | HDMIRX_INPUT_CTRL_ERIP_MASK | HDMIRX_INPUT_CTRL_EGIP_MASK | \
	 HDMIRX_INPUT_CTRL_EBIP_MASK)
#define VIDEO_OUTS                                                                        \
	(HDMIRX_OUT_EN_R_OUT_MASK | HDMIRX_OUT_EN_G_OUT_MASK | HDMIRX_OUT_EN_B_OUT_MASK | \
	 HDMIRX_OUT_EN_CLK_OUT_MASK)

/* lane counter divider, audio N/CTS, code MSB and restart bits */
#define LANE_CNT_CTRL                                                                      \
	(HDMIRX_P_CLKMEAS_CTRL_RMCLK_DIV_MASK | HDMIRX_P_CLKMEAS_CTRL_AUDIO_NCTS_EN_MASK | \
	 HDMIRX_P_CLKMEAS_CTRL_S1_CODE_MSB_MASK | HDMIRX_P_CLKMEAS_CTRL_RM_MASK)

/* W1C seen flags of HDMIRX_VIDEO_SEEN cleared, its writable bits 2:0 kept */
#define SEEN_CLEAR(bits)                                                                  \
	reg_wr(HDMIRX_VIDEO_SEEN_REG,                                                     \
	       (uint8_t)(reg_rd(HDMIRX_VIDEO_SEEN_REG) & HDMIRX_VIDEO_SEEN_R_SEEN_KEEP) | \
		       HDMIRX_VIDEO_SEEN_FIXED | (bits))

#ifndef HDMIRX_PORT3_COPY /* port3.c has the one of the tables of port D3 */
static struct {
	struct seq_ctx seq;
} XDATA mac;
#endif

/**
 * hdmirx_port_rd() - read a register behind the MAC port (ip/hdmi_rx only: PORT_RD())
 * @index: port index of the register
 *
 * Context: main (index port).
 * Return: the register byte.
 */
uint8_t hdmirx_port_rd(uint8_t index)
{
	reg_wr(HDMIRX_PORT_ADDR_REG, index);
	return reg_rd(HDMIRX_PORT_DATA_REG);
}

/**
 * hdmirx_port_wr() - write a register behind the MAC port (ip/hdmi_rx only: PORT_WR())
 * @index: port index of the register
 * @v: the byte
 *
 * Context: main (index port).
 */
void hdmirx_port_wr(uint8_t index, uint8_t v)
{
	reg_wr(HDMIRX_PORT_ADDR_REG, index);
	reg_wr(HDMIRX_PORT_DATA_REG, v);
}

/**
 * hdmirx_port_upd() - change fields of a register behind the MAC port (ip/hdmi_rx only: PORT_UPD())
 * @index: port index of the register
 * @keep: the bits kept as read
 * @v: the new bits, 0 inside @keep
 *
 * Context: main (index port).
 */
void hdmirx_port_upd(uint8_t index, uint8_t keep, uint8_t v)
{
	hdmirx_port_wr(index, (uint8_t)(hdmirx_port_rd(index) & keep) | v);
}

/*
 * packet watchdogs and packet variation detects off, packet slots, detection
 * (seq/rx_mac_init.tsv steps 6-21)
 */
static void mac_init_packets(void)
{
	/* no AVI-change watchdog */
	PORT_UPD(HDMIRX_P_PKT_WDG, HDMIRX_P_PKT_WDG_VWDPVSB_MASK, REG_FIELDS_OFF);
	PORT_WR(HDMIRX_P_PKT_VAR0, REG_FIELDS_OFF); /* variation detects, byte 0 */
	/* variation detect 8 */
	PORT_UPD(HDMIRX_P_PKT_VAR1, HDMIRX_P_PKT_VAR1_PVSEF8_MASK, REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_WDG0, HDMIRX_P_WDG0_ASMFE_MASK, REG_FIELDS_OFF); /* audio watchdog off */
	/* deep-colour phase found automatically */
	reg_upd(HDMIRX_DEEP_PHASE_REG,
		HDMIRX_DEEP_PHASE_DPC_CLK_SOURCE_MASK | HDMIRX_DEEP_PHASE_DPC_AUTO_MASK,
		reg_fval(HDMIRX_DEEP_PHASE_DPC_AUTO, MAC_ON));
	/* data-island BCH error correction on, its flag cleared in DVI */
	PORT_UPD(HDMIRX_P_BCH,
		 HDMIRX_P_BCH_BCH_FLAG_CLR_DVI_MASK | HDMIRX_P_BCH_BCHE_MASK |
			 HDMIRX_P_BCH_BCHES_MASK | HDMIRX_P_BCH_BCHES2_MASK,
		 HDMIRX_P_BCH_BCH_FLAG_CLR_DVI_MASK | HDMIRX_P_BCH_BCHE_MASK |
			 HDMIRX_P_BCH_BCHES_MASK | HDMIRX_P_BCH_BCHES2_MASK);
	/* DVI audio clock mode; video watchdog mode */
	PORT_UPD(HDMIRX_P_DETECT, HDMIRX_P_DETECT_DVI_ACLK_MODE_MASK,
		 reg_fval(HDMIRX_P_DETECT_DVI_ACLK_MODE, MAC_ON));
	PORT_UPD(HDMIRX_P_WDG1, HDMIRX_P_WDG1_VWDMOD_MASK, reg_fval(HDMIRX_P_WDG1_VWDMOD, MAC_ON));
	/* AVI InfoFrame into slot 0, general control packet into slot 1 */
	PORT_WR(HDMIRX_P_SLOT0_TYPE, reg_fval(HDMIRX_P_SLOT0_TYPE_PT0, PKT_TYPE_AVI));
	PORT_WR(HDMIRX_P_SLOT1_TYPE, reg_fval(HDMIRX_P_SLOT1_TYPE_PT1, PKT_TYPE_GCP));
	/* the remaining packet variation detects off */
	PORT_WR(HDMIRX_P_PKT_VAR1, REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_PKT_VAR2,
		 HDMIRX_P_PKT_VAR2_PVSEF22_MASK | HDMIRX_P_PKT_VAR2_PVSEF21_MASK |
			 HDMIRX_P_PKT_VAR2_PVSEF20_MASK | HDMIRX_P_PKT_VAR2_PVSEF19_MASK,
		 REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_PKT_VAR_FLAGS,
		 HDMIRX_P_PKT_VAR_FLAGS_CHG_GMT_CGSN_MASK |
			 HDMIRX_P_PKT_VAR_FLAGS_CHG_GMT_PSC_MASK |
			 HDMIRX_P_PKT_VAR_FLAGS_CHG_GMT_NOCMT_MASK,
		 REG_FIELDS_OFF);
	PORT_WR(HDMIRX_P_PKT_VAR3, REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_PKT_VAR4,
		 HDMIRX_P_PKT_VAR4_CHG_GMT_CGSN_EN_MASK | HDMIRX_P_PKT_VAR4_CHG_GMT_PSC_EN_MASK |
			 HDMIRX_P_PKT_VAR4_CHG_GMT_NOCMT_EN_MASK,
		 REG_FIELDS_OFF);
}

/* HDCP and MAC interrupt enables off (seq/rx_mac_init.tsv steps 45-51) */
static void mac_init_irq_off(void)
{
	/* HDCP interrupts off, status-channel feedback on */
	reg_wr_byte(HDCP_RX_IRQ_EN, reg_fval(HDCP_RX_IRQ_EN_HDCP_CBUS_FEEDBACK_EN, MAC_ON));
	/* BCH error interrupt off */
	PORT_UPD(HDMIRX_P_BCH, HDMIRX_P_BCH_BCH_IRQ_MASK, REG_FIELDS_OFF);
	/* HDMI / DVI change interrupt off */
	PORT_UPD(HDMIRX_P_CSC_AUTO, HDMIRX_P_CSC_AUTO_HDIRQ_MASK, REG_FIELDS_OFF);
	PORT_WR(HDMIRX_P_IRQ_CTRL, HDMIRX_P_IRQ_CTRL_PENDING_CLEAR); /* pending flag cleared */
	PORT_UPD(HDMIRX_P_AUDIO_DET,
		 HDMIRX_P_AUDIO_DET_IRQ_BY_FREQCHANGE_MASK | HDMIRX_P_AUDIO_DET_IRQ_BY_NOAUDIO_MASK,
		 REG_FIELDS_OFF); /* audio detect interrupts off */
	/* reserved-packet interrupt off */
	PORT_UPD(HDMIRX_P_BED_CTRL, HDMIRX_P_BED_CTRL_HMDI_RSVIRQ_EN_MASK, REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_BED_IRQ,
		 HDMIRX_P_BED_IRQ_DATA_ERR_IRQ_EN_MASK | HDMIRX_P_BED_IRQ_ACC_ERR_IRQ_EN_MASK |
			 HDMIRX_P_BED_IRQ_DATA_ERR_WD_EN_MASK | HDMIRX_P_BED_IRQ_ACC_ERR_WD_EN_MASK,
		 REG_FIELDS_OFF); /* bit-error-detect interrupts and watchdogs off */
}

/**
 * hdmirx_mac_init() - set the MAC up as an HDMI 1.4 receiver with every interrupt off
 * @port: receiver port of the connector (BOARD_HDMI_PORT); this board has port D1 only, the
 *        HPD-sense pin select of the step table is the D1 value
 *
 * See seq/rx_mac_init.tsv. Video out off, packet watchdogs and variation detects off,
 * error correction on, AVI and general control packets into slots 0 / 1, HDMI 1.4 only, receive
 * path HDMI, MAC on, four lanes in, board lane swap, DVI fallback and automatic HDMI / DVI
 * detection, then every interrupt enable of the block off and HDCP decryption off. Call after
 * hdmirx_phy_init().
 *
 * Context: main.
 */
void hdmirx_mac_init(uint8_t port) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_init(port);
		return;
	}
	(void)port;
	(void)REG_CONST_CHECK(reg_fval(HDMIRX_CLKMEAS_CTRL_CLKV_MEAS_SEL, HDMIRX_LANE_CLOCK) !=
			      HDMIRX_CLKMEAS_CTRL_CLKV_MEAS_SEL_CLOCK);
	(void)REG_CONST_CHECK(HDMIRX_SEEN_BLUE != HDMIRX_VIDEO_SEEN_B_SEEN_MASK);
	(void)REG_CONST_CHECK(HDMIRX_SEEN_GREEN != HDMIRX_VIDEO_SEEN_G_SEEN_MASK);
	(void)REG_CONST_CHECK(HDMIRX_SEEN_RED != HDMIRX_VIDEO_SEEN_R_SEEN_MASK);
	(void)REG_CONST_CHECK(HDMIRX_SEEN_HSYNC != HDMIRX_VIDEO_SEEN_H_SEEN_MASK);
	(void)REG_CONST_CHECK(HDMIRX_SEEN_VSYNC != HDMIRX_VIDEO_SEEN_V_SEEN_MASK);
	/* video outputs towards the capture off */
	reg_upd(HDMIRX_OUT_EN_REG, HDMIRX_OUT_EN_AOE_MASK | VIDEO_OUTS, REG_FIELDS_OFF);
	/* audio / HDCP sync selections at their first choice; port index not incremented */
	reg_upd(HDMIRX_AUDIO_SYNC_SEL_REG,
		HDMIRX_AUDIO_SYNC_SEL_HS_WIDTH_SEL_MASK | HDMIRX_AUDIO_SYNC_SEL_HDCP_VS_SEL_MASK,
		REG_FIELDS_OFF);
	reg_fwr(HDMIRX_PORT_AUTOINC_AAIF, MAC_OFF);
	mac_init_packets();
	/* status-channel slave off by its enable bit alone (never-write rule M1B.SCDC.ADDR) */
	reg_fwr(HDMIRX_SCDC_SLAVE_EN, MAC_OFF);
	/* HDMI 1.4 only, receive path HDMI, MAC on, four lanes in */
	(void)seq_play(seq_rx_hdmi14, &mac.seq);
	/* lane swaps of the board */
	reg_upd(HDMIRX_INPUT_CTRL_REG,
		HDMIRX_INPUT_CTRL_SWAP_BR_MASK | HDMIRX_INPUT_CTRL_SWAP_PN_MASK,
		reg_fval(HDMIRX_INPUT_CTRL_SWAP_BR, BOARD_HDMI_SWAP_BR) |
			reg_fval(HDMIRX_INPUT_CTRL_SWAP_PN, BOARD_HDMI_SWAP_PN));
	reg_fwr(HDMIRX_CLKMEAS_CTRL_AUTO_MODE, MAC_ON); /* DVI while no packets come */
	/*
	 * the H / V sync invert bits are not written here: hdmirx_mac_sync_invert() sets them
	 * before every measure_start() (seq/rx_mac_init.tsv step 32 note)
	 */
	/* packets not ignored, detection by packets */
	PORT_UPD(HDMIRX_P_DETECT, HDMIRX_P_DETECT_PACKET_IGNORE_MASK | HDMIRX_P_DETECT_CABS_MASK,
		 reg_fval(HDMIRX_P_DETECT_CABS, MAC_ON));
	/*
	 * error correction: 1+8-cycle debouncing plus DE masking of the sync transitions
	 * (P02.B7.nl; value, meaning, effect per level not measured:
	 * BL-144)
	 */
	reg_fwr_name(HDMIRX_ERR_CORR_NL, HDMIRX_ERR_CORR_NL_DEBOUNCE_SYNC_MASK);
	/* automatic HDMI / DVI */
	PORT_UPD(HDMIRX_P_DETECT, HDMIRX_P_DETECT_MODE_MASK, REG_FIELDS_OFF);
	(void)seq_play(seq_rx_irq_off, &mac.seq); /* every other interrupt enable off */
	/* HDCP event flags cleared by one whole-byte write, the register is never read */
	reg_wr_byte(HDCP_RX_FLAGS, HDCP_RX_FLAGS_WR_AKSV_FLAG_CLEAR |
					   HDCP_RX_FLAGS_RD_RI_FLAG_CLEAR |
					   HDCP_RX_FLAGS_RD_BKSV_FLAG_CLEAR |
					   HDCP_RX_FLAGS_HIT_I2C_SLAVE_FLAG_CLEAR);
	mac_init_irq_off();
}

/**
 * hdmirx_mac_input_restart() - restart the lane inputs after the PHY lock
 *
 * See seq/rx_mac_verify.tsv. Lanes off and on at the PHY-to-MAC interface, channel FIFO
 * reset then enabled, the data-seen flags of the three lanes cleared.
 *
 * Context: main.
 */
void hdmirx_mac_input_restart(void) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_input_restart();
		return;
	}
	reg_upd(HDMIRX_INPUT_CTRL_REG, HDMIRX_INPUT_CTRL_ICCAF_MASK | INPUT_LANES, REG_FIELDS_OFF);
	reg_upd(HDMIRX_INPUT_CTRL_REG, INPUT_LANES, REG_FIELDS_ON);
	reg_fwr(HDMIRX_LANE_FIFO_RESET, MAC_ON);
	reg_upd(HDMIRX_LANE_FIFO_REG, HDMIRX_LANE_FIFO_ENABLE_MASK | HDMIRX_LANE_FIFO_RESET_MASK,
		reg_fval(HDMIRX_LANE_FIFO_ENABLE, MAC_ON));
	SEEN_CLEAR(HDMIRX_VIDEO_SEEN_R_SEEN_CLEAR | HDMIRX_VIDEO_SEEN_G_SEEN_CLEAR |
		   HDMIRX_VIDEO_SEEN_B_SEEN_CLEAR);
}

/**
 * hdmirx_mac_lane_count() - count one lane clock over 1024 reference cycles
 * @lane: HDMIRX_LANE_CLOCK, _RED, _GREEN or _BLUE
 * @rate_100khz: TMDS clock (tmds_rate_100khz()); from CHIP_TMDS_LANE_DIV_100KHZ the counter
 *               input is halved
 *
 * See seq/rx_mac_verify.tsv. Divider, lane select and start, poll every 5 us,
 * CHIP_TMDS_LANE_TRIES times at most, 11-bit count.
 *
 * Context: main.
 * Return: the count, 0 when the counter did not finish.
 */
uint16_t hdmirx_mac_lane_count(uint8_t lane, uint16_t rate_100khz) RX_BANKED
{
	uint8_t n;

	if (RX_PORT3)
		return hdmirx3_mac_lane_count(lane, rate_100khz);
	/* divider by rate, audio N/CTS, code MSB and restart bits 0 */
	if (rate_100khz >= CHIP_TMDS_LANE_DIV_100KHZ)
		PORT_UPD(HDMIRX_P_CLKMEAS_CTRL, LANE_CNT_CTRL,
			 HDMIRX_P_CLKMEAS_CTRL_RMCLK_DIV_FROM_300M);
	else
		PORT_UPD(HDMIRX_P_CLKMEAS_CTRL, LANE_CNT_CTRL,
			 HDMIRX_P_CLKMEAS_CTRL_RMCLK_DIV_BELOW_300M);
	/* lane select, start */
	reg_upd(HDMIRX_CLKMEAS_CTRL_REG,
		HDMIRX_CLKMEAS_CTRL_CLKV_MEAS_SEL_MASK | HDMIRX_CLKMEAS_CTRL_CLKC_MEAS_SEL_MASK,
		reg_fval_rt(HDMIRX_CLKMEAS_CTRL_CLKV_MEAS_SEL, lane) |
			HDMIRX_CLKMEAS_CTRL_CLKC_MEAS_SEL_START);
	/* restart the measurement; the bit reads 0 when the count is ready */
	PORT_UPD(HDMIRX_P_CLKMEAS_CTRL, HDMIRX_P_CLKMEAS_CTRL_RM_MASK,
		 reg_fval(HDMIRX_P_CLKMEAS_CTRL_RM, MAC_ON));
	for (n = 0u; n < CHIP_TMDS_LANE_TRIES; n++) {
		hal_delay_us(LANE_POLL_US);
		if (!(PORT_RD(HDMIRX_P_CLKMEAS_CTRL) & HDMIRX_P_CLKMEAS_CTRL_RM_MASK))
			return ((uint16_t)(PORT_RD(HDMIRX_P_CLKMEAS_CTRL) &
					   HDMIRX_P_CLKMEAS_CTRL_NT_MASK)
				<< 8) |
			       PORT_RD(HDMIRX_P_CLKMEAS_L);
	}
	return 0u;
}

/**
 * hdmirx_mac_detect_restart() - restart HDMI / DVI detection and clear the packet flags
 *
 * See seq/rx_mac_verify.tsv. The DVI mode bit back to 0 when the last source was DVI (key
 * P02.AF.dvi, a every source is polled from the bit's reset value, so an HDMI source after
 * a DVI one does not run in DVI encryption mode until its flag comes; on an HDMI-only path the
 * bit is never written here, as in the stock firmware); sync and data seen
 * flags, packet memory (pulse), general control and AVI received flags, packet-input flag; then
 * the MAC interrupt pending flag.
 *
 * Context: main.
 */
void hdmirx_mac_detect_restart(void) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_detect_restart();
		return;
	}
	if (reg_frd(HDMIRX_MODE_CTRL_DVI))
		reg_fwr(HDMIRX_MODE_CTRL_DVI, MAC_OFF);
	SEEN_CLEAR(HDMIRX_VIDEO_SEEN_R_SEEN_CLEAR | HDMIRX_VIDEO_SEEN_G_SEEN_CLEAR |
		   HDMIRX_VIDEO_SEEN_B_SEEN_CLEAR | HDMIRX_VIDEO_SEEN_H_SEEN_CLEAR |
		   HDMIRX_VIDEO_SEEN_V_SEEN_CLEAR);
	reg_fwr(HDMIRX_CLKMEAS_CTRL_PKT_CLEAR_DVI, MAC_ON);
	reg_fwr(HDMIRX_CLKMEAS_CTRL_PKT_CLEAR_DVI, MAC_OFF);
	reg_wr_byte(HDMIRX_PKT_SEEN, HDMIRX_PKT_SEEN_PIS_GCP);
	reg_wr_byte(HDMIRX_PKT_SEEN, HDMIRX_PKT_SEEN_PIS_AVI);
	PORT_UPD(HDMIRX_P_DETECT, HDMIRX_P_DETECT_PIS2_MASK | HDMIRX_P_DETECT_PIS3_MASK,
		 HDMIRX_P_DETECT_PIS2_CLEAR);
	MAC_IRQ_ACK();
}

/**
 * hdmirx_mac_irq_ack() - clear the MAC interrupt pending flag
 *
 * The flag comes up when the source switches its display off although the interrupt enables of the
 * MAC are 0, and INT0 comes back until it is cleared. See
 * seq/rx_mac_verify.tsv.
 *
 * Context: main (index port), after hdmirx_mac_init().
 */
void hdmirx_mac_irq_ack(void) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_irq_ack();
		return;
	}
	PORT_UPD(HDMIRX_P_IRQ_CTRL, HDMIRX_P_IRQ_CTRL_PENDING_MASK,
		 HDMIRX_P_IRQ_CTRL_PENDING_CLEAR);
}

/**
 * hdmirx_mac_signal() - which kind of signal the source sends
 * @final: the service's last call (130 ms without the HDMI flag): the source is DVI
 *
 * See seq/rx_mac_verify.tsv. The HDMI flag; the DVI / HDMI mode bit is written once, from
 * the result (key P02.AF.dvi): 0 when the flag is up, 1 on the final call without it. While the
 * flag may still come the bit is left alone: from the reset value 0 an HDMI source is not put in
 * DVI mode while the service polls (the stock firmware writes only 0 on an HDMI source,
 *). A 1 left by a DVI source is cleared by hdmirx_mac_detect_restart.
 *
 * Context: main.
 * Return: HDMIRX_SIGNAL_HDMI, HDMIRX_SIGNAL_DVI (final call only) or HDMIRX_SIGNAL_NONE (no
 * HDMI flag yet, not final).
 */
uint8_t hdmirx_mac_signal(bool final) RX_BANKED
{
	if (RX_PORT3)
		return hdmirx3_mac_signal(final);
	if (reg_frd(HDMIRX_STATUS_HDMI)) {
		reg_fwr(HDMIRX_MODE_CTRL_DVI, MAC_OFF);
		return HDMIRX_SIGNAL_HDMI;
	}
	if (!final)
		return HDMIRX_SIGNAL_NONE;
	reg_fwr(HDMIRX_MODE_CTRL_DVI, MAC_ON);
	return HDMIRX_SIGNAL_DVI;
}

/**
 * hdmirx_mac_hdmi_flag() - the HDMI flag alone, read only (the DVI look of the packet watch)
 *
 * See seq/rx_pkt_watch.tsv step 13: a DVI input has no packets, so its look reads the flag
 * and clears nothing (key P02.CB). The flag rises while the DVI mode bit is
 * set too. Context: main.
 * Return: true while the HDMI flag is up.
 */
bool hdmirx_mac_hdmi_flag(void) BANKED
{
	if (RX_PORT3)
		return hdmirx3_mac_hdmi_flag_hi();
	return reg_frd(HDMIRX_STATUS_HDMI) != 0u;
}

/**
 * hdmirx_mac_sync_seen() - which lanes and syncs carried data since the last restart
 *
 * See seq/rx_mac_verify.tsv. Context: main.
 * Return: HDMIRX_SEEN_* bits (all five = 0xF8 on a good input; no syncs = DE only).
 */
uint8_t hdmirx_mac_sync_seen(void) RX_BANKED
{
	if (RX_PORT3)
		return hdmirx3_mac_sync_seen();
	return reg_rd(HDMIRX_VIDEO_SEEN_REG) & (HDMIRX_SEEN_DATA | HDMIRX_SEEN_SYNCS);
}

/**
 * hdmirx_mac_field_clear() - clear the even / odd field latches of the stream
 *
 * Write 1 to the toggle and the error latch (key P02.CA[50] bits 6 and 5, write-1-clear;
 * spec/video/interlace.md D2-D3, reference build clears both before its field check),
 * the other bits kept. The pixel repetition taken out by hand goes to 0: while the chip follows the
 * AVI InfoFrame the field reads as the factor of the packet, and written back that factor would
 * come into force when the packets end (hdmirx_mac_avi_none). Context: main.
 */
void hdmirx_mac_field_clear(void) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_field_clear();
		return;
	}
	PORT_UPD(HDMIRX_P_VIDEO_CTRL,
		 HDMIRX_P_VIDEO_CTRL_EOT_MASK | HDMIRX_P_VIDEO_CTRL_SE_MASK |
			 HDMIRX_P_VIDEO_CTRL_DSC_MASK,
		 HDMIRX_P_VIDEO_CTRL_EOT_CLEAR | HDMIRX_P_VIDEO_CTRL_SE_CLEAR);
}

/**
 * hdmirx_mac_field_toggled() - did the stream's field parity toggle since the clear
 *
 * spec/video/interlace.md D3: interlaced = the toggle latch set and the error
 * latch clear, read two input V syncs or more after hdmirx_mac_field_clear(); valid for a stream
 * with HS and VS (hdmirx_mac_sync_seen()). Context: main.
 *
 * Return: true when the latches say interlaced.
 */
bool hdmirx_mac_field_toggled(void) RX_BANKED
{
	uint8_t v;

	if (RX_PORT3)
		return hdmirx3_mac_field_toggled();
	v = PORT_RD(HDMIRX_P_VIDEO_CTRL);
	/* if / return, not a compare return (SDCC IRAM spill temporaries) */
	if (REG_VTEST(HDMIRX_P_VIDEO_CTRL_EOT, v) == 0u ||
	    REG_VTEST(HDMIRX_P_VIDEO_CTRL_SE, v) != 0u)
		return false;
	return true;
}

/**
 * hdmirx_mac_avi() - data bytes 1-5 of the last AVI InfoFrame
 * @pb5: HDMIRX_AVI_BYTES bytes out
 *
 * See seq/rx_mac_verify.tsv. Received flag; colour space and pixel repetition follow
 * the packet; the bytes from the packet memory (index 0x02CD, data 0x02CE).
 *
 * Context: main.
 * Return: false when no AVI InfoFrame was received since hdmirx_mac_detect_restart().
 */
bool hdmirx_mac_avi(uint8_t XDATA *pb5) BANKED
{
	uint8_t i;

	if (RX_PORT3)
		return hdmirx3_mac_avi_hi(pb5);
	if (!(reg_rd(HDMIRX_PKT_SEEN_REG) & HDMIRX_PKT_SEEN_PIS_AVI))
		return false;
	PORT_UPD(HDMIRX_P_CSC_AUTO, HDMIRX_P_CSC_AUTO_CSAM_MASK | HDMIRX_P_CSC_AUTO_PRDSAM_MASK,
		 HDMIRX_P_CSC_AUTO_CSAM_MASK | HDMIRX_P_CSC_AUTO_PRDSAM_MASK);
	(void)REG_CONST_CHECK(HDMIRX_AVI_BYTE1_PORT_ADDR != HDMIRX_PKT_DATA_REG);
	for (i = 0u; i < HDMIRX_AVI_BYTES; i++) {
		reg_wr(HDMIRX_PKT_ADDR_REG, HDMIRX_AVI_BYTE1_INDEX + i);
		pb5[i] = reg_rd(HDMIRX_PKT_DATA_REG);
	}
	return true;
}

/**
 * hdmirx_mac_avi_none() - the input sends no AVI InfoFrame: RGB, every pixel once
 * @pb5: HDMIRX_AVI_BYTES bytes out, all 0
 *
 * See seq/rx_mac_verify.tsv. Colour space and pixel repetition by hand, so an AVI of the last
 * source counts no more: RGB is written here (the field reads as the packet says until then), and
 * the repetition by hand is 0 always (hdmirx_mac_field_clear()). hdmirx_mac_avi() gives both back
 * to the packet when one comes.
 *
 * Context: main.
 */
void hdmirx_mac_avi_none(uint8_t XDATA *pb5) RX_BANKED
{
	uint8_t i;

	if (RX_PORT3) {
		hdmirx3_mac_avi_none(pb5);
		return;
	}
	for (i = 0u; i < HDMIRX_AVI_BYTES; i++)
		pb5[i] = 0u;
	PORT_UPD(HDMIRX_P_CSC_AUTO,
		 HDMIRX_P_CSC_AUTO_CSAM_MASK | HDMIRX_P_CSC_AUTO_CSC_MASK |
			 HDMIRX_P_CSC_AUTO_PRDSAM_MASK,
		 REG_FIELDS_OFF);
}

/* the byte with the pixel repetition is the last one that is read */
#define AVI_REPEAT_AT (HDMIRX_AVI_BYTES - 1u)

/**
 * hdmirx_mac_avi_repeat() - data byte 5 of the last AVI InfoFrame, the one with the pixel
 * repetition
 *
 * The receiver takes repeated pixels out by the AVI of the moment, so a timing measured again
 * without a new look at the format needs the factor of the same moment.
 *
 * Context: main.
 * Return: the byte; HDMIRX_AVI_NO_BYTE when no AVI InfoFrame was received since the last clear.
 */
uint8_t hdmirx_mac_avi_repeat(void) RX_BANKED
{
	if (RX_PORT3)
		return hdmirx3_mac_avi_repeat();
	if (!(reg_rd(HDMIRX_PKT_SEEN_REG) & HDMIRX_PKT_SEEN_PIS_AVI))
		return HDMIRX_AVI_NO_BYTE;
	reg_wr(HDMIRX_PKT_ADDR_REG, HDMIRX_AVI_BYTE1_INDEX + AVI_REPEAT_AT);
	return reg_rd(HDMIRX_PKT_DATA_REG);
}

/**
 * hdmirx_mac_colour_depth() - bits per component from the general control packet
 *
 * See seq/rx_mac_verify.tsv. Context: main.
 * Return: HDMIRX_BPC_8 .. _16 (bits per component); HDMIRX_BPC_UNKNOWN = no packet or a reserved
 * code.
 */
uint8_t hdmirx_mac_colour_depth(void) RX_BANKED
{
	if (RX_PORT3)
		return hdmirx3_mac_colour_depth();
	switch (reg_rd(HDMIRX_GCP_DEPTH_REG) & HDMIRX_GCP_DEPTH_DEPTH_MASK) {
	case HDMIRX_GCP_DEPTH_DEPTH_BPC8:
		return HDMIRX_BPC_8;
	case HDMIRX_GCP_DEPTH_DEPTH_BPC10:
		return HDMIRX_BPC_10;
	case HDMIRX_GCP_DEPTH_DEPTH_BPC12:
		return HDMIRX_BPC_12;
	case HDMIRX_GCP_DEPTH_DEPTH_BPC16:
		return HDMIRX_BPC_16;
	default:
		return HDMIRX_BPC_UNKNOWN;
	}
}

/**
 * hdmirx_mac_video_out() - switch the video towards the scaler
 * @on: true = porch black, deep-colour path, video clock and the R / G / B / clock outputs on;
 *      false = the four outputs off
 *
 * See seq/rx_mac_verify.tsv. Context: main.
 */
void hdmirx_mac_video_out(bool on) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_video_out(on);
		return;
	}
	if (!on) {
		reg_upd(HDMIRX_OUT_EN_REG, VIDEO_OUTS, REG_FIELDS_OFF); /* the four outputs off */
		return;
	}
	(void)seq_play(seq_rx_porch, &mac.seq); /* porch black */
	reg_fwr(HDMIRX_DEEP_CTRL_DPC_BYPASS_DIS, MAC_OFF);
	PORT_UPD(HDMIRX_P_AVMUTE_CTRL, HDMIRX_P_AVMUTE_CTRL_VE_MASK,
		 reg_fval(HDMIRX_P_AVMUTE_CTRL_VE, MAC_ON));
	PORT_UPD(HDMIRX_P_DEEP_SET0, HDMIRX_P_DEEP_SET0_DPC_EN_MASK,
		 reg_fval(HDMIRX_P_DEEP_SET0_DPC_EN, MAC_ON));
	reg_upd(HDMIRX_OUT_EN_REG, VIDEO_OUTS, REG_FIELDS_ON); /* the four outputs on */
}

/**
 * hdmirx_mac_porch_ycc() - black of a YCbCr input as the porch colour
 *
 * See seq/rx_mac_verify.tsv: after hdmirx_mac_video_out(true), which writes the RGB one.
 *
 * Context: main.
 */
void hdmirx_mac_porch_ycc(void) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_porch_ycc();
		return;
	}
	reg_wr_byte(HDMIRX_PORCH_R_H, HDMIRX_PORCH_R_H_TMDS_ROUT_H_YCC);
	reg_wr_byte(HDMIRX_PORCH_G_H, HDMIRX_PORCH_G_H_TMDS_GOUT_H_YCC);
	reg_wr_byte(HDMIRX_PORCH_B_H, HDMIRX_PORCH_B_H_TMDS_BOUT_H_YCC);
}

/**
 * hdmirx_mac_de_only() - generate the H / V sync towards the capture from DE
 * @on: 1 = made from DE, 0 = the source's own syncs (design:vrr)
 *
 * See seq/rx_mac_verify.tsv (key P02.A7.de_only,
 *): set once the input is accepted, before the measurement of the input.
 * With the bit clear the auto function reads the active start H 30 / V 1 and the capture took the
 * picture 39 px / 6 lines late; with it set it reads H 70 / V 7, the origin the capture window is
 * derived in (ip/measure/measure.c). The other bits of the register keep their value: the MAC init
 * and the input restart never clear it. The V sync made from DE stands right behind the last line
 * of the picture, so the lines from it to the next picture are the whole blank: with a V total
 * that varies the capture has to count from the source's own sync.
 *
 * Context: main.
 */
void hdmirx_mac_de_only(uint8_t on) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_de_only(on);
		return;
	}
	reg_upd(HDMIRX_INPUT_CTRL_REG, HDMIRX_INPUT_CTRL_DE_ONLY_MASK,
		reg_fval_rt(HDMIRX_INPUT_CTRL_DE_ONLY, on));
}

/* character-error detect and the valid flags of the three lanes on */
static void ced_on(void)
{
	reg_wr_byte(HDMIRX_CED_ENABLE,
		    HDMIRX_CED_ENABLE_ERR_DET_EN_CH0_ON | HDMIRX_CED_ENABLE_ERR_DET_EN_CH1_ON |
			    HDMIRX_CED_ENABLE_ERR_DET_EN_CH2_ON | HDMIRX_CED_ENABLE_VALID_CH0_ON |
			    HDMIRX_CED_ENABLE_VALID_CH1_ON | HDMIRX_CED_ENABLE_VALID_CH2_ON);
}

/**
 * hdmirx_mac_ced_start() - start the character-error detect of the three TMDS lanes
 * @rate_mhz: TMDS clock in MHz from the frequency detector (error-count bound)
 *
 * See seq/rx_mac_lq.tsv (bench order of the reference build link-quality steps): flags cleared,
 * bound high, bound low = TMDS MHz, counting on, update count. The CH0 clear is an acknowledge
 * read-back: it writes 1 exactly to the flags that read 1, the lock-transition bits and the
 * CED-update flag (P02.17 bit 6).
 *
 * Context: main, at RX_ACTIVE entry.
 */
void hdmirx_mac_ced_start(uint16_t rate_mhz) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_ced_start(rate_mhz);
		return;
	}
	reg_ack_rb(HDMIRX_CED_CH0);
	/* run-time bytes: the written fields hold no read-only bit (CH2 bit 4 stays 0) */
	reg_wr(HDMIRX_CED_CH2_REG,
	       HDMIRX_CED_CH2_ERR_CLK_1K_DIV_LQ_PROXY | HDMIRX_CED_CH2_CED_UPDATE_IE_CH2_OFF |
		       reg_fval_rt(HDMIRX_CED_CH2_ERR_CNT_BOUND, HI8(rate_mhz)));
	reg_wr(HDMIRX_CED_BOUND_L_REG, LO8(rate_mhz));
	ced_on();
	reg_wr_byte(HDMIRX_CED_CTRL,
		    HDMIRX_CED_CTRL_CED_UPDATE_NUM_LQ_PROXY | HDMIRX_CED_CTRL_LOCK_IE_CH2_OFF |
			    HDMIRX_CED_CTRL_LOCK_IE_CH1_OFF | HDMIRX_CED_CTRL_LOCK_IE_CH0_OFF);
}

/**
 * hdmirx_mac_ced_rearm() - clear the CH0 flag and start the character-error counting again
 *
 * See seq/rx_mac_lq.tsv. The flag is sticky: a new start of the counting alone leaves it up
 *, so it takes the same written 1 as in hdmirx_mac_ced_start. The caller
 * reads the flag back and limits the tries to LQ_PROXY_REARM_MAX.
 *
 * Context: main.
 */
void hdmirx_mac_ced_rearm(void) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_ced_rearm();
		return;
	}
	hdmirx_mac_ced_stop();
	reg_ack_rb(HDMIRX_CED_CH0);
	ced_on();
}

/**
 * hdmirx_mac_ced_stop() - character-error counting off
 *
 * See seq/rx_mac_lq.tsv (reference build input loss step). Context: main, on input loss.
 */
void hdmirx_mac_ced_stop(void) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_ced_stop();
		return;
	}
	reg_wr_byte(HDMIRX_CED_ENABLE,
		    HDMIRX_CED_ENABLE_ERR_DET_EN_CH0_OFF | HDMIRX_CED_ENABLE_ERR_DET_EN_CH1_OFF |
			    HDMIRX_CED_ENABLE_ERR_DET_EN_CH2_OFF | HDMIRX_CED_ENABLE_VALID_CH0_OFF |
			    HDMIRX_CED_ENABLE_VALID_CH1_OFF | HDMIRX_CED_ENABLE_VALID_CH2_OFF);
}

/**
 * hdmirx_mac_ced_flags() - the CED-update flags of the three lanes, one proxy sample
 *
 * See seq/rx_mac_lq.tsv. CH0 is the link-quality proxy sample (0 of
 * 1920 samples set on a clean link); CH1 and CH2 are logged only. A flag stays up until a 1 is
 * written to it.
 *
 * Context: main, once per LQ_POLL_MS.
 * Return: HDMIRX_CED_FLAG_CH0 / _CH1 / _CH2 bits.
 */
uint8_t hdmirx_mac_ced_flags(void) RX_BANKED
{
	uint8_t flags = 0u;

	if (RX_PORT3)
		return hdmirx3_mac_ced_flags();
	if (reg_ftest(HDMIRX_CED_CH0_CED_UPDATE_CH0))
		flags |= HDMIRX_CED_FLAG_CH0;
	if (reg_ftest(HDMIRX_CED_CH1_CED_UPDATE_CH1))
		flags |= HDMIRX_CED_FLAG_CH1;
	if (reg_ftest(HDMIRX_CED_CH2_CED_UPDATE_CH2))
		flags |= HDMIRX_CED_FLAG_CH2;
	return flags;
}

/**
 * hdmirx_mac_bed_start() - bit-error detect of video and data-island periods on
 *
 * See seq/rx_mac_lq.tsv (reference build link-quality step). The count runs over periods of two
 * input frames, the longest that ends between two samples LQ_POLL_MS apart also at 24 Hz (a clean
 * link reads 0, a disturbed one counts and follows the period length).
 *
 * Context: main, at RX_ACTIVE entry.
 */
void hdmirx_mac_bed_start(void) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_bed_start();
		return;
	}
	PORT_UPD(HDMIRX_P_BED_CTRL, HDMIRX_P_BED_CTRL_BED_CNT_PERIOD_MASK,
		 HDMIRX_P_BED_CTRL_BED_CNT_PERIOD_X2);
	PORT_UPD(HDMIRX_P_BED_MODE,
		 HDMIRX_P_BED_MODE_BED_EN_MASK | HDMIRX_P_BED_MODE_BED_CNT_TYPE_MASK,
		 HDMIRX_P_BED_MODE_BED_EN_ON | HDMIRX_P_BED_MODE_BED_CNT_TYPE_FRAME);
}

/**
 * hdmirx_mac_bed_errors() - bit-error count and error lines of the last counting period
 * @lines: error lines out (HDMIRX_P_BED_LINES acc_err_cnt)
 *
 * See seq/rx_mac_lq.tsv. Both result bytes hold their value until a write of the read enable
 * loads them again; the bit clears itself before the next read of it, so nothing waits here
 *. Context: main, once per LQ_POLL_MS. Return: the error count of video and
 * data-island periods.
 */
uint8_t hdmirx_mac_bed_errors(uint8_t XDATA *lines) RX_BANKED
{
	uint8_t count;

	if (RX_PORT3)
		return hdmirx3_mac_bed_errors(lines);
	PORT_UPD(HDMIRX_P_BED_MODE, HDMIRX_P_BED_MODE_BED_DBUF_RD_EN_MASK,
		 HDMIRX_P_BED_MODE_BED_DBUF_RD_EN_ON);
	count = PORT_RD(HDMIRX_P_BED_COUNT);
	*lines = PORT_RD(HDMIRX_P_BED_LINES) & HDMIRX_P_BED_LINES_ACC_ERR_CNT_MASK;
	return count;
}

/**
 * hdmirx_mac_clock_present() - TMDS clock at the input (clock-stable gate of the glitch class)
 *
 * See seq/rx_mac_lq.tsv. P02.B6 no_clk_in reads PRESENT with a clock and
 * ABSENT with the source output off; the CDR ready bits stay set without a
 * clock, so only no_clk_in is tested. Context: main. Return: true while the input clock is present.
 */
bool hdmirx_mac_clock_present(void) RX_BANKED
{
	if (RX_PORT3)
		return hdmirx3_mac_clock_present();
	return reg_ftest(HDMIRX_CLK_STATUS_NO_CLK_IN) == HDMIRX_CLK_STATUS_NO_CLK_IN_PRESENT;
}

/**
 * hdmirx_mac_sync_invert() - set the H / V sync invert bits towards the capture
 * @h: true = invert the H sync
 * @v: true = invert the V sync
 *
 * The reference build timing measure step (key P02.AF.hs_inv / P02.AF.vs_inv) writes
 * both bits 0; the bit layout is belief (regs.tsv note: disputed). The service calls it before
 * measure_start() with RX_SYNC_INVERT_H / _V (0 / 0, as reference build for every sign pair,
 *), or with the bits that turn the source's own low-going syncs (design:vrr); it
 * is the only writer of the two bits, as reference build writes them only there. Context: main.
 */
void hdmirx_mac_sync_invert(bool h, bool v) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_mac_sync_invert(h, v);
		return;
	}
	/* P02.AF.hs_inv / vs_inv; bit layout belief */
	reg_upd(HDMIRX_MODE_CTRL_REG, HDMIRX_MODE_CTRL_VS_INV_MASK | HDMIRX_MODE_CTRL_HS_INV_MASK,
		reg_fval_rt(HDMIRX_MODE_CTRL_HS_INV, h ? MAC_ON : MAC_OFF) |
			reg_fval_rt(HDMIRX_MODE_CTRL_VS_INV, v ? MAC_ON : MAC_OFF));
}

/**
 * hdmirx_mac_sync_signs() - the source's H / V sync signs as the MAC sees them in the stream
 *
 * Keys P02.C0.ihsp / P02.C0.ivsp (read only): a bit of 1 = a low-going sync, 0 = a
 * high-going one; every pair of signs was read, also when the source turns them while locked
 *. With the DE-only sync generation on, the off-line measure sees the syncs
 * the MAC makes from DE, both positive, so this is the only reader of the
 * source's signs.
 * Context: main, with the link up.
 * Return: VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE (lib/video_timing.h).
 */
uint8_t hdmirx_mac_sync_signs(void) RX_BANKED
{
	uint8_t signs = 0u;

	if (RX_PORT3)
		return hdmirx3_mac_sync_signs();
	if (reg_frd(HDCP_RX_CTRL_IHSP) == MAC_OFF)
		signs |= VIDEO_HSYNC_POSITIVE;
	if (reg_frd(HDCP_RX_CTRL_IVSP) == MAC_OFF)
		signs |= VIDEO_VSYNC_POSITIVE;
	return signs;
}

/**
 * hdmirx_mac_packet_watch() - one look of the packet watch (seq/rx_pkt_watch.tsv)
 *
 * Reads the HDMI and AV mute flags and the packets seen since the last look, then clears the
 * seen flags for the next window. The packet watchdogs stay off. Read the AVI bytes
 * (hdmirx_mac_avi()) first: it needs the AVI seen flag of the window.
 * Context: main.
 * Return: HDMIRX_PKT_* bits.
 */
uint8_t hdmirx_mac_packet_watch(void) BANKED
{
	uint8_t seen;
	uint8_t bits;

	if (RX_PORT3)
		return hdmirx3_mac_packet_watch_hi();
	/* packets seen: P02.CC.pis */
	seen = reg_rd(HDMIRX_PKT_SEEN_REG);
	bits = 0u;
	if (seen & HDMIRX_PKT_SEEN_PIS_AVI)
		bits |= HDMIRX_PKT_AVI;
	if (seen & HDMIRX_PKT_SEEN_PIS_GCP)
		bits |= HDMIRX_PKT_GCP;
	/* P02.CB AV mute and HDMI flags */
	if (reg_ftest(HDMIRX_STATUS_AVMUTE) != 0u)
		bits |= HDMIRX_PKT_AVMUTE;
	if (reg_ftest(HDMIRX_STATUS_HDMI) != 0u)
		bits |= HDMIRX_PKT_HDMI;
	/* P02.CB.avmute_bg W1C */
	reg_wr_byte(HDMIRX_STATUS, HDMIRX_STATUS_AVMUTE_BG_CLEAR);
	/* P02.CC general control packet seen W1C */
	reg_wr_byte(HDMIRX_PKT_SEEN, HDMIRX_PKT_SEEN_PIS_GCP);
	/* P02.CC AVI seen W1C */
	reg_wr_byte(HDMIRX_PKT_SEEN, HDMIRX_PKT_SEEN_PIS_AVI);
	/* P02.CA[00].pis2 packet detect W1C, pis3 written 0 */
	PORT_UPD(HDMIRX_P_DETECT, HDMIRX_P_DETECT_PIS2_MASK | HDMIRX_P_DETECT_PIS3_MASK,
		 HDMIRX_P_DETECT_PIS2_CLEAR);
	return bits;
}

#if SILMA_HDR_IN
/* a byte of the packet memory */
static uint8_t mac_pkt(uint8_t at)
{
	reg_wr(HDMIRX_PKT_ADDR_REG, at);
	return reg_rd(HDMIRX_PKT_DATA_REG);
}

#define MAC_DRM(R) \
	mac_pkt((uint8_t)(R##_INDEX + REG_CONST_CHECK(R##_PORT_ADDR != HDMIRX_PKT_DATA_REG)))

#define MAC_DRM_CLEAR()                                                                  \
	PORT_UPD(HDMIRX_P_DETECT, HDMIRX_P_DETECT_PIS2_MASK | HDMIRX_P_DETECT_PIS3_MASK, \
		 HDMIRX_P_DETECT_PIS3_CLEAR)

/**
 * hdmirx_mac_hdr() - the transfer function of the DRM InfoFrame since the last call
 *
 * See seq/rx_pkt_watch.tsv steps 14-19. Packet slot 3 is asked to hold that InfoFrame when it
 * does not yet (the first call, a MAC reset); its packet comes later. The arrival flag is cleared
 * before the read: a packet that comes during it is seen by the next call too.
 *
 * Context: main.
 * Return: HDMIRX_HDR_*
 */
uint8_t hdmirx_mac_hdr(void) BANKED
{
	uint8_t eotf;

	if (RX_PORT3)
		return hdmirx3_mac_hdr_hi();
	if (PORT_RD(HDMIRX_P_SLOT3_TYPE) != HDMIRX_P_SLOT3_TYPE_PT3_DRM) {
		PORT_WR(HDMIRX_P_SLOT3_TYPE, HDMIRX_P_SLOT3_TYPE_PT3_DRM);
		MAC_DRM_CLEAR();
		return HDMIRX_HDR_NO_PACKET;
	}
	if ((PORT_RD(HDMIRX_P_DETECT) & HDMIRX_P_DETECT_PIS3_MASK) == 0u)
		return HDMIRX_HDR_NO_PACKET;
	MAC_DRM_CLEAR();
	if ((MAC_DRM(HDMIRX_DRM_STATUS) & HDMIRX_DRM_STATUS_ERRORS_MASK) != 0u ||
	    MAC_DRM(HDMIRX_DRM_VERSION) != HDMIRX_DRM_VERSION_BYTE_V1)
		return HDMIRX_HDR_NO_PACKET;
	eotf = MAC_DRM(HDMIRX_DRM_EOTF) & HDMIRX_DRM_EOTF_EOTF_MASK;
	if (eotf == HDMIRX_DRM_EOTF_EOTF_PQ)
		return HDMIRX_HDR_PQ;
	return eotf == HDMIRX_DRM_EOTF_EOTF_HLG ? HDMIRX_HDR_HLG : HDMIRX_HDR_SDR;
}
#endif
