// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * USB Power Delivery message layer of the USB-C video port (DP build only, code bank 5): struct
 * pd_msg of lib/pd.h to and from the chip's PD block. Register meanings are the register
 * database's (P65 rows of the spec, block TYPEC-PD); which flag ends a transmit, how a receive FIFO
 * is freed and the byte order of a data object in the FIFOs are the reference build's (until
 * the USB-C cable batch on the bench), the order of the header fields is the USB PD header's
 *. No interrupt: the port driver polls.
 */
#include "ip/typec/typec_pd.h"
#include "chip_fields.h"
#include "hal/reg.h"

/* a data object of a message is 32 bits */
#define OBJ_BYTES 4u
/*
 * numbers in memory: the compiler (SDCC, mcs51) and the host tests keep a 16- or 32-bit number
 * least significant byte first (byte access, so the 8051 needs no 32-bit shift and no
 * spill into internal RAM); byte k of a data object, of the header
 */
#define OBJ_B0 0u
#define OBJ_B1 1u
#define OBJ_B2 (OBJ_B1 + OBJ_B1)
#define OBJ_B3 (OBJ_BYTES - OBJ_B1)
#define HDR_LO 0u
#define HDR_HI 1u
/* fields of the message header's high byte (6.2.1.1) */
#define HI_SH      8u
#define NOBJ_SH_HI (PD_HDR_NOBJ_SH - HI_SH)
#define ID_HI      ((PD_HDR_ID_M << PD_HDR_ID_SH) >> HI_SH)
#define EXT_HI     (PD_HDR_EXTENDED >> HI_SH)
#define PROLE_HI   (PD_HDR_PROLE >> HI_SH)

/* the first transmit header byte while it is built */
static uint8_t XDATA tx_h;
/*
 * the receive FIFO register being read and the header's high byte: in XDATA, read again at each
 * use (volatile), so the compiler keeps no copy in internal RAM
 */
static volatile uint16_t XDATA rx_reg;
static volatile uint8_t XDATA rx_hi;
static volatile uint8_t XDATA rx_lo;

/*
 * receive FIFO n's registers are FIFO 0's plus n strides (the P65 rows, block TYPEC-PD); three
 * FIFOs (the factory boot frees FIFO 0, 1 and 2)
 */
#define RX_STRIDE (TYPEC_PD_RX1_HDR_HI_REG - TYPEC_PD_RX0_HDR_HI_REG)
#define RX_FIFOS  3u
/* the address of a FIFO's first data byte */
#define FIFO_START 0u

/* field switches */
#define FIELD_OFF 0u
#define FIELD_ON  1u

/* the address offset of receive FIFO n from FIFO 0 */
static uint8_t fifo_off(uint8_t n)
{
	if (n == 0u)
		return 0u;
	if (n == 1u)
		return RX_STRIDE;
	return RX_STRIDE + RX_STRIDE;
}

/* the holds-a-message flag of receive FIFO n */
static uint8_t fifo_used_mask(uint8_t n)
{
	if (n == 0u)
		return TYPEC_PD_RX_FIFO_USED_RX_FIFO0_USED_MASK;
	if (n == 1u)
		return TYPEC_PD_RX_FIFO_USED_RX_FIFO1_USED_MASK;
	return TYPEC_PD_RX_FIFO_USED_RX_FIFO2_USED_MASK;
}

/*
 * free receive FIFO n: write 1 to its overflow and holds-a-message flags, 0 to the other FIFOs'
 * (P65.42: the factory boot frees each FIFO this way)
 */
static void fifo_free(uint8_t n)
{
	if (n == 0u)
		reg_wr_byte(TYPEC_PD_RX_FIFO_USED,
			    TYPEC_PD_RX_FIFO_USED_RX_FIFO0_OVERFLOW_CLEAR |
				    TYPEC_PD_RX_FIFO_USED_RX_FIFO0_USED_CLEAR);
	else if (n == 1u)
		reg_wr_byte(TYPEC_PD_RX_FIFO_USED,
			    TYPEC_PD_RX_FIFO_USED_RX_FIFO1_OVERFLOW_CLEAR |
				    TYPEC_PD_RX_FIFO_USED_RX_FIFO1_USED_CLEAR);
	else
		reg_wr_byte(TYPEC_PD_RX_FIFO_USED,
			    TYPEC_PD_RX_FIFO_USED_RX_FIFO2_OVERFLOW_CLEAR |
				    TYPEC_PD_RX_FIFO_USED_RX_FIFO2_USED_CLEAR);
}

/*
 * the FIFO to read: the oldest message. The block names the FIFO that took the last message
 * (P65.40); with two FIFOs in use, the other one holds the older message. With all three in use
 * the oldest is taken to be the one after the last in the FIFO order (the order in which
 * the block fills its FIFOs is not known, bench with the cable batch; the sink answers every
 * message before the source sends the next, so at most one is waiting in normal traffic).
 */
static uint8_t fifo_pick(uint8_t used)
{
	uint8_t last = reg_frd(TYPEC_PD_RX_FIFO_SEL_RX_HW_PROC_FIFO);
	uint8_t n;

	if (used ==
	    (TYPEC_PD_RX_FIFO_USED_RX_FIFO0_USED_MASK | TYPEC_PD_RX_FIFO_USED_RX_FIFO1_USED_MASK |
	     TYPEC_PD_RX_FIFO_USED_RX_FIFO2_USED_MASK)) {
		n = (uint8_t)(last + 1u);
		return n < RX_FIFOS ? n : 0u;
	}
	for (n = 0u; n < RX_FIFOS; n++) {
		if (n != last && (used & fifo_used_mask(n)) != 0u)
			return n;
	}
	return last;
}

/* one data object from the data port rx_reg into its bytes b (wire order) */
static void rx_obj(uint8_t XDATA *b)
{
	b[OBJ_B3] = reg_rd(rx_reg);
	b[OBJ_B2] = reg_rd(rx_reg);
	b[OBJ_B1] = reg_rd(rx_reg);
	b[OBJ_B0] = reg_rd(rx_reg);
}

/*
 * header and data objects of the FIFO at offset off; false when the length does not match. Each
 * register address goes through rx_reg in XDATA (no spill of the offset into internal RAM).
 */
static bool rx_read(struct pd_msg XDATA *m, uint8_t off)
{
	uint8_t XDATA *b;
	uint8_t nobj;
	uint8_t i;

	rx_reg = TYPEC_PD_RX0_HDR_HI_REG + off;
	rx_hi = reg_rd(rx_reg);
	rx_reg = TYPEC_PD_RX0_HDR_LO_REG + off;
	rx_lo = reg_rd(rx_reg);
	b = (uint8_t XDATA *)&m->hdr;
	b[HDR_LO] = rx_lo;
	b[HDR_HI] = rx_hi;
	/* FIFO n's header fields lie as FIFO 0's */
	nobj = REG_VGET(TYPEC_PD_RX0_HDR_HI_RX_FIFO0_NOD, rx_hi);
	rx_reg = TYPEC_PD_RX0_LEN_REG + off;
	if ((uint8_t)(reg_rd(rx_reg) & TYPEC_PD_RX0_LEN_RX_FIFO0_DO_LEN_MASK) !=
	    (uint8_t)(nobj * OBJ_BYTES))
		return false;
	/* the data port counts up from the address written (P65.59) */
	rx_reg = TYPEC_PD_RX0_ADDR_REG + off;
	reg_wr(rx_reg, reg_fval(TYPEC_PD_RX0_ADDR_RX_FIFO0_DO_BUF_ADDR, FIFO_START));
	rx_reg = TYPEC_PD_RX0_DATA_REG + off;
	b = (uint8_t XDATA *)m->obj;
	for (i = 0u; i < nobj; i++) {
		rx_obj(b);
		b += OBJ_BYTES;
	}
	return true;
}

bool typec_pd_rx(struct pd_msg XDATA *m)
{
	uint8_t used = reg_rd(TYPEC_PD_RX_FIFO_USED_REG) &
		       (TYPEC_PD_RX_FIFO_USED_RX_FIFO0_USED_MASK |
			TYPEC_PD_RX_FIFO_USED_RX_FIFO1_USED_MASK |
			TYPEC_PD_RX_FIFO_USED_RX_FIFO2_USED_MASK);
	uint8_t n;
	bool ok;

	if (used == 0u)
		return false;
	reg_clear(TYPEC_PD_RX_STATUS_RX_MSG_RCV_DONE_IRQ);
	n = fifo_pick(used);
	ok = rx_read(m, fifo_off(n));
	fifo_free(n);
	return ok;
}

bool typec_pd_rx_hard_reset(void)
{
	if (reg_ftest(TYPEC_PD_RX_STATUS_RX_RCV_HARDRESET_IRQ) == 0u)
		return false;
	reg_clear(TYPEC_PD_RX_STATUS_RX_RCV_HARDRESET_IRQ);
	return true;
}

/* the transmit counter of start-of-packet messages held at 0, then let go (P65.E4) */
static void tx_id_reset(void)
{
	reg_fwr(TYPEC_PD_TX_ID_RST_TX_SOP_MID_RST_N, FIELD_OFF);
	reg_fwr(TYPEC_PD_TX_ID_RST_TX_SOP_MID_RST_N, FIELD_ON);
}

void typec_pd_ids_reset(void)
{
	tx_id_reset();
	/* the receive side's expected id likewise (P65.32) */
	reg_fwr(TYPEC_PD_RX_ID_RST_RX_SOP_MID_RST_N, FIELD_OFF);
	reg_fwr(TYPEC_PD_RX_ID_RST_RX_SOP_MID_RST_N, FIELD_ON);
}

/* the block's resets but the two state machines' released, as in the attach before its last step */
#define RESETS_REST                                          \
	(reg_fval(TYPEC_PD_RESETS_PD_HW_G_RST_N, FIELD_ON) | \
	 reg_fval(TYPEC_PD_RESETS_PD_G_RST_N, FIELD_ON) |    \
	 reg_fval(TYPEC_PD_RESETS_PD_TMR_RST_N, FIELD_ON) |  \
	 reg_fval(TYPEC_PD_RESETS_PD_CNTR_RST_N, FIELD_ON))

void typec_pd_restart(void)
{
	/* the values of the attach */
	reg_wr_byte(TYPEC_PD_RESETS, RESETS_REST);
	typec_pd_ids_reset();
	reg_wr_byte(TYPEC_PD_RESETS,
		    RESETS_REST | reg_fval(TYPEC_PD_RESETS_PD_PHY_STATE_RST_N, FIELD_ON) |
			    reg_fval(TYPEC_PD_RESETS_PD_FSM_RST_N, FIELD_ON));
}

/*
 * start the transmit set up in the packet register (P65.DA: start bit); every result flag
 * of the transmit before is cleared first, so a stale result bit cannot stand for this one
 * (P65.DC: the factory boot clears them all)
 */
static void send_start(void)
{
	reg_ack_rb(TYPEC_PD_TX_RESULT);
	reg_fwr(TYPEC_PD_TX_CTRL_TX_PRL_TRANSMIT_EN, FIELD_ON);
}

/* one data object's bytes b into the transmit FIFO (wire order) */
static void tx_obj(const uint8_t XDATA *b)
{
	reg_wr(TYPEC_PD_TX_DATA_REG, b[OBJ_B3]);
	reg_wr(TYPEC_PD_TX_DATA_REG, b[OBJ_B2]);
	reg_wr(TYPEC_PD_TX_DATA_REG, b[OBJ_B1]);
	reg_wr(TYPEC_PD_TX_DATA_REG, b[OBJ_B0]);
}

/*
 * the block's first header byte from the message header's two bytes: extended, object count,
 * power role (high byte), revision, data role (low byte); built step by step in XDATA (no spill
 * into internal RAM)
 */
static uint8_t tx_hdr_hi(const uint8_t XDATA *h)
{
	tx_h = REG_VPUT(TYPEC_PD_TX_HDR_HI_TX_FIFO_NOD, h[HDR_HI] >> NOBJ_SH_HI);
	tx_h |= REG_VPUT(TYPEC_PD_TX_HDR_HI_TX_FIFO_SPEC_VER, h[HDR_LO] >> PD_HDR_REV_SH);
	if ((h[HDR_HI] & EXT_HI) != 0u)
		tx_h |= reg_fval(TYPEC_PD_TX_HDR_HI_TX_FIFO_EXT, FIELD_ON);
	if ((h[HDR_HI] & PROLE_HI) != 0u)
		tx_h |= reg_fval(TYPEC_PD_TX_HDR_HI_TX_FIFO_PR, FIELD_ON);
	if ((h[HDR_LO] & PD_HDR_DROLE) != 0u)
		tx_h |= reg_fval(TYPEC_PD_TX_HDR_HI_TX_FIFO_DR, FIELD_ON);
	return tx_h;
}

void typec_pd_tx(const struct pd_msg XDATA *m)
{
	const uint8_t XDATA *b = (const uint8_t XDATA *)&m->hdr;
	uint8_t nobj = (uint8_t)((b[HDR_HI] >> NOBJ_SH_HI) & PD_HDR_NOBJ_M);
	uint8_t i;

	/*
	 * id 0: a new protocol start (attach, soft or hard reset) or the counter's wrap; the
	 * transmit counter only (at the wrap it is 0 already): the receive side's is the port
	 * driver's
	 */
	if ((b[HDR_HI] & ID_HI) == 0u)
		tx_id_reset();
	reg_wr_byte(TYPEC_PD_TX_CFG,
		    TYPEC_PD_TX_CFG_TX_TRANS_MODE_MESSAGE | TYPEC_PD_TX_CFG_TX_FIFO_SOP_SEL_SOP);
	reg_wr(TYPEC_PD_TX_HDR_HI_REG, tx_hdr_hi(b));
	reg_wr(TYPEC_PD_TX_HDR_LO_REG, REG_VPUT(TYPEC_PD_TX_HDR_LO_TX_FIFO_CMD, b[HDR_LO]));
	/* empty FIFO, data port counting up (P65.E8: the factory boot's set-up) */
	reg_wr_byte(TYPEC_PD_TX_FIFO_CTRL,
		    reg_fval(TYPEC_PD_TX_FIFO_CTRL_TX_FIFO_CLR, FIELD_ON) |
			    reg_fval(TYPEC_PD_TX_FIFO_CTRL_TX_FIFO_AUTO_INC, FIELD_ON));
	b = (const uint8_t XDATA *)m->obj;
	for (i = 0u; i < nobj; i++) {
		tx_obj(b);
		b += OBJ_BYTES;
	}
	send_start();
}

void typec_pd_tx_hard_reset(void)
{
	reg_wr_byte(TYPEC_PD_TX_CFG, TYPEC_PD_TX_CFG_TX_TRANS_MODE_SIGNAL |
					     TYPEC_PD_TX_CFG_TX_FIFO_SOP_SEL_HARD_RESET);
	send_start();
}

uint8_t typec_pd_tx_result(void)
{
	uint8_t r = reg_rd(TYPEC_PD_TX_RESULT_REG);

	if (REG_VTEST(TYPEC_PD_TX_RESULT_TX_PRL_TRANS_DONE_IRQ, r) == 0u)
		return TYPEC_TX_BUSY;
	reg_ack_rb(TYPEC_PD_TX_RESULT);
	if (REG_VTEST(TYPEC_PD_TX_RESULT_TX_CRC_SUCCESS_IRQ, r) != 0u)
		return TYPEC_TX_OK;
	if (REG_VTEST(TYPEC_PD_TX_RESULT_TX_HARDRST_SENT_IRQ, r) != 0u)
		return TYPEC_TX_HARD_RESET;
	/*
	 * the source's own message came first: the set-up has the block give a transmit up when a
	 * message comes in (tx_discard_op). It ends as discarded or as a conflict, both seen with
	 * a laptop.
	 */
	if (REG_VTEST(TYPEC_PD_TX_RESULT_TX_MSG_DISCARDED_IRQ, r) != 0u ||
	    REG_VTEST(TYPEC_PD_TX_RESULT_TX_MSG_CONFLICT_IRQ, r) != 0u)
		return TYPEC_TX_DISPLACED;
	return TYPEC_TX_FAIL;
}
