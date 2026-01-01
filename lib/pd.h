/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * USB Power Delivery sink policy with the DisplayPort Alternate Mode answers of a UFP_D (the
 * monitor end of a USB-C video cable): Silma's own state machine from the USB Power Delivery 3.0
 * specification and the VESA DisplayPort Alt Mode 1.0b standard.
 * Pure: the caller (the USB-C driver) hands in received messages, transmit results, the attach
 * state and the time; the module answers with at most one action per call (a message to send or
 * a hard reset). Messages are struct pd_msg (header + data objects as numbers): the wire byte
 * order is the driver's business.
 *
 * The port is a sink and an upstream-facing port only: it asks for 5 V from the first source
 * object, refuses power and data role swaps, and answers the discovery of a source that wants to
 * show video: Discover Identity, Discover SVIDs, Discover Modes, Enter / Exit Mode, DP Status
 * Update and DP Configure. HPD reads low until a while after DP Configure, then Attention tells the
 * level and each change of it. It starts no discovery of its own and asks the source for nothing
 * beyond the contract.
 */
#ifndef SILMA_LIB_PD_H
#define SILMA_LIB_PD_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

#define PD_OBJ_MAX 7u /* data objects in one message (6.2.1.1.2) */

/* message header fields (6.2.1.1) */
#define PD_HDR_TYPE_M   0x1Fu
#define PD_HDR_DROLE    0x0020u /* port data role: 1 = DFP */
#define PD_HDR_REV_SH   6u
#define PD_HDR_REV_M    0x3u
#define PD_HDR_PROLE    0x0100u /* port power role: 1 = source */
#define PD_HDR_ID_SH    9u
#define PD_HDR_ID_M     0x7u
#define PD_HDR_NOBJ_SH  12u
#define PD_HDR_NOBJ_M   0x7u
#define PD_HDR_EXTENDED 0x8000u

/* specification revision codes of the header */
#define PD_REV_20 1u
#define PD_REV_30 2u

/* control messages (no data object) */
#define PD_CTRL_GOODCRC       1u
#define PD_CTRL_GOTO_MIN      2u
#define PD_CTRL_ACCEPT        3u
#define PD_CTRL_REJECT        4u
#define PD_CTRL_PING          5u
#define PD_CTRL_PS_RDY        6u
#define PD_CTRL_GET_SRC_CAP   7u
#define PD_CTRL_GET_SNK_CAP   8u
#define PD_CTRL_DR_SWAP       9u
#define PD_CTRL_PR_SWAP       10u
#define PD_CTRL_VCONN_SWAP    11u
#define PD_CTRL_WAIT          12u
#define PD_CTRL_SOFT_RESET    13u
#define PD_CTRL_NOT_SUPPORTED 16u

/* data messages */
#define PD_DATA_SRC_CAP 1u
#define PD_DATA_REQUEST 2u
#define PD_DATA_SNK_CAP 4u
#define PD_DATA_VDM     15u

/* structured VDM header (6.4.4.2) */
#define PD_VDM_STRUCTURED 0x8000u /* in the low half of the object */
#define PD_VDM_VER_SH     13u
#define PD_VDM_VER_M      0x3u
#define PD_VDM_POS_SH     8u
#define PD_VDM_POS_M      0x7u
#define PD_VDM_CT_SH      6u
#define PD_VDM_CT_M       0x3u
#define PD_VDM_CMD_M      0x1Fu
#define PD_VDM_CT_REQ     0u
#define PD_VDM_CT_ACK     1u
#define PD_VDM_CT_NAK     2u
#define PD_VDM_DISC_ID    1u
#define PD_VDM_DISC_SVIDS 2u
#define PD_VDM_DISC_MODES 3u
#define PD_VDM_ENTER      4u
#define PD_VDM_EXIT       5u
#define PD_VDM_ATTENTION  6u
#define PD_VDM_DP_STATUS  16u /* DP Status Update */
#define PD_VDM_DP_CONFIG  17u /* DP Configure */

#define PD_SID_STD 0xFF00u /* the standard id of the discovery commands */
#define PD_SID_DP  0xFF01u /* the DisplayPort standard id */

/* DP Status VDO bits (DisplayPort status) */
#define PD_DPS_UFP_D   0x02u  /* bits 1:0 = 10: a UFP_D is connected */
#define PD_DPS_ENABLED 0x08u  /* the adapter is enabled (in DP mode) */
#define PD_DPS_HPD     0x80u  /* HPD level high */
#define PD_DPS_IRQ     0x100u /* an HPD interrupt (short HPD pulse) */

/* DP Configure VDO */
#define PD_DPC_SEL_M     0x3u /* bits 1:0: the configuration */
#define PD_DPC_SEL_USB   0u   /* back to USB: DP off */
#define PD_DPC_SEL_UFP_D 2u   /* this port as UFP_D */
#define PD_DPC_PIN_SH    8u   /* bits 15:8: the pin assignment chosen (one bit) */

/* DP mode VDO pin assignment bits (A, B and F are deprecated in 1.0b) */
#define PD_PIN_C 0x04u /* four DP lanes */
#define PD_PIN_D 0x08u /* two DP lanes + USB 3 */
#define PD_PIN_E 0x10u /* four DP lanes, DP connector side */

/**
 * struct pd_msg - one message: header and data objects
 * @hdr: the 16-bit message header
 * @obj: the data objects, PD_HDR_NOBJ of @hdr of them
 */
struct pd_msg {
	uint16_t hdr;
	uint32_t obj[PD_OBJ_MAX];
};

/**
 * struct pd_cfg - what the board says about the port (board description)
 * @snk_ma: the operating current the sink asks for at 5 V, in mA (10 mA steps)
 * @vid: the USB vendor id the identity answer carries (0 = none assigned)
 * @pid: the product id of the identity answer
 * @bcd: the device release number of the identity answer
 * @hpd_ms: time from DP Configure to the first Attention with HPD high, in ms
 * @ama: the adapter object of the identity answer, bits 7:0 (bit 3 = needs VBUS, bits
 *       2:0 = the USB speeds; the higher bits are 0)
 * @rev: the highest specification revision the port speaks, PD_REV_*
 * @pins: the UFP_D pin assignments the receptacle offers, PD_PIN_*
 */
struct pd_cfg {
	uint16_t snk_ma;
	uint16_t vid;
	uint16_t pid;
	uint16_t bcd;
	uint16_t hpd_ms;
	uint8_t ama;
	uint8_t rev;
	uint8_t pins;
};

/* actions of a call */
#define PD_ACT_NONE 0u /* nothing to do */
#define PD_ACT_SEND 1u /* send pd_sink_out(); report the result with pd_sink_tx_done() */
#define PD_ACT_HARD_RESET \
	2u /* send hard reset signalling, then wait for VBUS: pd_sink_vbus_back() */

/* results of a PD_ACT_SEND, pd_sink_tx_done() */
#define PD_TX_LOST      0u /* no CRC acknowledgment after the retries */
#define PD_TX_OK        1u /* acknowledged */
#define PD_TX_DISPLACED 2u /* not sent: a message of the source came first */

/* policy states, pd_sink_state() */
#define PD_ST_DETACHED   0u /* no attach, or no power delivery */
#define PD_ST_WAIT_CAPS  1u /* attached, waiting for Source_Capabilities */
#define PD_ST_WAIT_ACC   2u /* Request sent, waiting for Accept */
#define PD_ST_WAIT_RDY   3u /* Accept seen, waiting for power ready */
#define PD_ST_READY      4u /* explicit contract */
#define PD_ST_HARD_RESET 5u /* hard reset sent or seen, waiting for VBUS */
#define PD_ST_GIVEN_UP   6u /* no answer after the hard resets: USB-C current, caps still taken */
#define PD_ST_SOFT_RESET 7u /* Soft_Reset sent, waiting for Accept */

/* DP Alt Mode states, pd_sink_dp() */
#define PD_DP_OFF        0u /* not entered */
#define PD_DP_ENTERED    1u /* Enter Mode accepted */
#define PD_DP_CONFIGURED 2u /* DP Configure as UFP_D accepted: the DP lanes carry video */

/**
 * pd_sink_init() - set up the module, detached
 * @cfg: the port description in code memory (the board's generated constant), copied
 *
 * Context: any (pure).
 */
void pd_sink_init(const struct pd_cfg CODE *cfg);

/**
 * pd_sink_attach() - the port is attached as sink and VBUS is valid
 * @now: the caller's millisecond clock (wraps)
 *
 * Context: any (pure).
 */
void pd_sink_attach(uint16_t now);

/**
 * pd_sink_detach() - the source left (VBUS gone outside a hard reset)
 *
 * Context: any (pure).
 */
void pd_sink_detach(void);

/**
 * pd_sink_rx() - a message arrived (its CRC acknowledgment was sent by the port logic)
 * @m: the message, in XDATA (the image links no generic-pointer helper)
 * @now: the millisecond clock
 *
 * Context: any (pure).
 *
 * Return: PD_ACT_*.
 */
uint8_t pd_sink_rx(const struct pd_msg XDATA *m, uint16_t now);

/**
 * pd_sink_tx_done() - the result of the last PD_ACT_SEND
 * @res: PD_TX_*
 * @now: the millisecond clock
 *
 * The driver reports it before it hands in the next received message: after PD_TX_DISPLACED the
 * source's message that took the line comes next and is served as any other.
 *
 * Context: any (pure).
 *
 * Return: PD_ACT_*.
 */
uint8_t pd_sink_tx_done(uint8_t res, uint16_t now);

/**
 * pd_sink_hard_reset_rx() - the source sent hard reset signalling
 *
 * Context: any (pure).
 */
void pd_sink_hard_reset_rx(void);

/**
 * pd_sink_vbus_back() - VBUS is valid again after a hard reset
 * @now: the millisecond clock
 *
 * Context: any (pure).
 */
void pd_sink_vbus_back(uint16_t now);

/**
 * pd_sink_hpd() - the HPD level the DP input reports to the source
 * @high: the receiver is ready for a source
 * @irq: an HPD interrupt (with @high: the sink asks the source to read its status)
 *
 * Context: any (pure). An Attention goes out with the next pd_sink_poll() that may send, not before
 * the board's hold time after DP Configure (struct pd_cfg).
 */
void pd_sink_hpd(bool high, bool irq) BANKED;

/**
 * pd_sink_poll() - timers and queued Attention
 * @now: the millisecond clock
 * @may_start: the sink may start a message now (revision 3.0: the source's Rp says SinkTxOk;
 *             revision 2.0: always true)
 *
 * Context: any (pure).
 *
 * Return: PD_ACT_*.
 */
uint8_t pd_sink_poll(uint16_t now, bool may_start);

/**
 * pd_sink_out() - the message of the last PD_ACT_SEND
 *
 * Context: any (pure).
 *
 * Return: the message, valid until the next call of the module.
 */
const struct pd_msg XDATA *pd_sink_out(void);

/**
 * pd_sink_state() - the policy state
 *
 * Context: any (pure).
 *
 * Return: PD_ST_*.
 */
uint8_t pd_sink_state(void);

/**
 * pd_sink_dp() - the DP Alt Mode state
 * @pin: where to put the configured pin assignment (PD_PIN_*, 0 when not configured); may be
 *       NULL
 *
 * Context: any (pure).
 *
 * Return: PD_DP_*.
 */
uint8_t pd_sink_dp(uint8_t XDATA *pin) BANKED;

/**
 * pd_sink_rev() - the specification revision in use
 *
 * Context: any (pure).
 *
 * Return: PD_REV_20 or PD_REV_30.
 */
uint8_t pd_sink_rev(void);

/**
 * pd_sink_hpd_told() - the HPD level the source was last told
 *
 * In a DP Status answer (low until the hold time after DP Configure is over) or an Attention; a
 * mode that is left or not configured counts as low. While an Attention waits for its result the
 * source counts as knowing the level before it, and a lost Attention gives that level back (told
 * again later), so a low counts as told only once its Attention went through.
 * Context: any (pure).
 *
 * Return: 1 for high, 0 for low (also before any was told).
 */
uint8_t pd_sink_hpd_told(void) BANKED;

#endif /* SILMA_LIB_PD_H */
