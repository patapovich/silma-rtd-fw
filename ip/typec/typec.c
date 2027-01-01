// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Port driver of the USB-C video port (DP build only, code bank 5): the port as a USB PD sink.
 * Register meanings are the register database's (P65 / P66 / P7F rows of the spec, blocks
 * TYPEC-PD, TYPEC-CC, TYPEC-ADC); the set-up values are the factory boot's, the attach
 * writes the reference build's (until the USB-C cable batch on the bench), the sink-only arm,
 * the polled flags and the detach order Silma's own. The attach state machine of the CC
 * logic finds the source and the CC pin; this driver adds VBUS from the converter, sets the PD
 * block up for that pin and runs lib/pd: received messages and transmit results go in, the
 * messages and hard resets it asks for go out, one transmit at a time (the block takes no start
 * while one runs). No interrupt: every enable of the three blocks stays off and the flags are
 * read by the main loop, each of its passes.
 */
#include "ip/typec/typec.h"
#include "chip_fields.h"
#include "chip/chip.h" /* the USB-C port step tables */
#include "hal/reg.h"
#include "lib/pd.h"
#include "ip/dp_rx/dp_caps.h" /* dprx_lanes_offer() */
#include "ip/typec/typec_pd.h"
#include "ip/typec/typec_trim.h"
#include "pd_cfg.h" /* the board's port description, board_pd_cfg */

/* field switches */
#define FIELD_OFF 0u
#define FIELD_ON  1u

/*
 * VBUS: channel 0 against two levels, present above 3.8 V (typec_vbus_on, in the chip's own
 * converter scale) and then gone below 3.7 V, the factory firmware's levels, and two results in a
 * row on the other side of the level in use: one bad result and a voltage that crawls over a level
 * change nothing. The 10-bit result is split over two registers: bits 9:2 and 1:0; every level fits
 * 8 bits, a code above them counts as FF.
 */
#define VBUS_SAMPLES 2u
#define VBUS_GAP_MV  100ul
#define VBUS_GAP     VBUS_NOM_CODE(VBUS_GAP_MV) /* 0.1 V in codes */
#define VBUS_LO_BITS TYPEC_ADC_CH0_LO_ADC_A0_DATA_WIDTH
#define VBUS_CODE_M  0xFFu                         /* the top of a byte */
#define VBUS_HI_MAX  (VBUS_CODE_M >> VBUS_LO_BITS) /* vbus-split */

/*
 * Timeouts: a transmit with its retries ends within a few ms (about 1 ms per
 * try and the acknowledgment wait); the guard ends a transmit whose result never shows as failed.
 * After a hard reset the source removes VBUS and brings it back within about 2 s (
 * safe 0 V, recovery and turn-on times), so 3 s leave a margin; after the wait the port counts as
 * detached.
 */
#define TX_GUARD_MS 25u
#define HR_VBUS_MS  3000u

/*
 * The state machine stood this long as the source: armed again. Silma's own step and time (the
 * factory firmware stays attached and sources VBUS)
 */
#define SRC_REARM_MS 90u

/*
 * VBUS up this long with nothing attached: armed as a sink only. An ordinary attach is over by
 * then: the source switches VBUS on after it has seen the sink, and the attach debounce is 110 ms.
 */
#define VBUS_SINK_MS 500u

/*
 * USB PD counts as talking this long after an attach or a message: the steps of a source up to its
 * DP Configure follow each other within some 10 ms, its first capabilities the attach within about
 * 200 ms
 */
#define TALK_MS 1000u

/* detached: what the port waits for, or how it is armed (this module's codes) */
#define WAIT_NONE  0u /* dual role, nothing seen */
#define WAIT_SRC   1u /* dual role, attached as the source since t0 */
#define WAIT_VBUS  2u /* dual role, VBUS without an attach since t0 */
#define ARMED_SINK 3u /* sink only, until VBUS goes or the port attaches */

/* transmit in flight (this module's codes) */
#define TX_IDLE 0u
#define TX_MSG  1u
#define TX_HARD 2u

/**
 * struct typec_port - the port driver
 * @st: TYPEC_*
 * @tx: TX_* in flight
 * @vbus_gone: in TYPEC_HARD_RESET: VBUS was gone since its start
 * @fsm_left: in TYPEC_HARD_RESET: the state machine left the attached state
 * @rev: the revision the retry count was set for (PD_REV_*)
 * @fsm: the state machine register of this pass
 * @vbus_hi: the last VBUS result, bits 9:2
 * @vbus_lo: the last VBUS result, bits 1:0
 * @lvl: the CC level register of this pass (the source's Rp)
 * @now: the millisecond clock of this pass
 * @t0: start of the running transmit (TX_MSG), of the hard reset wait, or (detached) of what
 *      @wait names
 * @talk: USB PD talks: an attach, a message or a hard reset since @t_talk (TALK_MS)
 * @wait: detached: WAIT_* or ARMED_SINK
 * @vbus_up: VBUS counts as present
 * @vbus_n: results in a row that say the other
 * @rx: the message being handed in
 * @lanes: the pin assignment the combo PHY's lanes are set for (PD_PIN_*), 0 = not set
 *
 * All in XDATA: the DP image's internal RAM is full.
 */
static struct typec_port {
	uint8_t st;
	uint8_t tx;
	uint8_t vbus_gone;
	uint8_t fsm_left;
	uint8_t rev;
	uint8_t fsm;
	uint8_t vbus_hi;
	uint8_t vbus_lo;
	uint8_t lvl;
	uint16_t now;
	uint16_t t0;
	uint16_t t_talk;
	uint8_t talk;
	struct pd_msg rx;
	uint8_t lanes;
	uint8_t pin; /* the configured pin assignment (PD_PIN_*) */
	uint8_t wait;
	uint8_t vbus_up;
	uint8_t vbus_n;
} XDATA tc;

/*
 * The flag clears of the set-up (seq/typec_setup.tsv, the W1C writes between the step table
 * and the arm): every flag of the PD block written 1 with its interrupt enable 0, the three
 * receive FIFOs freed, in the factory boot's order. The self test error count is cleared whole
 * (the factory writes 1 to its lowest bit only).
 */
static void flags_clear(void)
{
	reg_wr(TYPEC_PD_BIST_ERR_HI_REG, TYPEC_PD_BIST_ERR_HI_W1C_MASK);
	reg_wr(TYPEC_PD_BIST_ERR_LO_REG, TYPEC_PD_BIST_ERR_LO_W1C_MASK);
	reg_wr(TYPEC_PD_TX_PHY_IRQ_REG, TYPEC_PD_TX_PHY_IRQ_W1C_MASK);
	reg_wr(TYPEC_PD_TX_RESULT_REG, TYPEC_PD_TX_RESULT_W1C_MASK);
	reg_wr(TYPEC_PD_RX_PHY_ERR_REG, TYPEC_PD_RX_PHY_ERR_W1C_MASK);
	reg_wr(TYPEC_PD_RX_STATUS_REG, TYPEC_PD_RX_STATUS_W1C_MASK);
	/* receive FIFO 0: message, error, header, message class and command flags, then freed */
	reg_wr(TYPEC_PD_RX0_MSG_IRQ_REG, TYPEC_PD_RX0_MSG_IRQ_W1C_MASK);
	reg_wr(TYPEC_PD_RX0_ERR_IRQ_REG, TYPEC_PD_RX0_ERR_IRQ_W1C_MASK);
	reg_wr(TYPEC_PD_RX0_HDR_ERR_REG, TYPEC_PD_RX0_HDR_ERR_W1C_MASK);
	reg_wr(TYPEC_PD_RX0_KIND_IRQ_REG, TYPEC_PD_RX0_KIND_IRQ_W1C_MASK);
	reg_wr(TYPEC_PD_RX0_CMD_IRQ_REG, TYPEC_PD_RX0_CMD_IRQ_W1C_MASK);
	reg_wr_byte(TYPEC_PD_RX_FIFO_USED, TYPEC_PD_RX_FIFO_USED_RX_FIFO0_OVERFLOW_CLEAR |
						   TYPEC_PD_RX_FIFO_USED_RX_FIFO0_USED_CLEAR);
	/* receive FIFO 1 */
	reg_wr(TYPEC_PD_RX1_MSG_IRQ_REG, TYPEC_PD_RX1_MSG_IRQ_W1C_MASK);
	reg_wr(TYPEC_PD_RX1_ERR_IRQ_REG, TYPEC_PD_RX1_ERR_IRQ_W1C_MASK);
	reg_wr(TYPEC_PD_RX1_HDR_ERR_REG, TYPEC_PD_RX1_HDR_ERR_W1C_MASK);
	reg_wr(TYPEC_PD_RX1_KIND_IRQ_REG, TYPEC_PD_RX1_KIND_IRQ_W1C_MASK);
	reg_wr(TYPEC_PD_RX1_CMD_IRQ_REG, TYPEC_PD_RX1_CMD_IRQ_W1C_MASK);
	reg_wr_byte(TYPEC_PD_RX_FIFO_USED, TYPEC_PD_RX_FIFO_USED_RX_FIFO1_OVERFLOW_CLEAR |
						   TYPEC_PD_RX_FIFO_USED_RX_FIFO1_USED_CLEAR);
	/* receive FIFO 2 */
	reg_wr(TYPEC_PD_RX2_MSG_IRQ_REG, TYPEC_PD_RX2_MSG_IRQ_W1C_MASK);
	reg_wr(TYPEC_PD_RX2_ERR_IRQ_REG, TYPEC_PD_RX2_ERR_IRQ_W1C_MASK);
	reg_wr(TYPEC_PD_RX2_HDR_ERR_REG, TYPEC_PD_RX2_HDR_ERR_W1C_MASK);
	reg_wr(TYPEC_PD_RX2_KIND_IRQ_REG, TYPEC_PD_RX2_KIND_IRQ_W1C_MASK);
	reg_wr(TYPEC_PD_RX2_CMD_IRQ_REG, TYPEC_PD_RX2_CMD_IRQ_W1C_MASK);
	reg_wr_byte(TYPEC_PD_RX_FIFO_USED, TYPEC_PD_RX_FIFO_USED_RX_FIFO2_OVERFLOW_CLEAR |
						   TYPEC_PD_RX_FIFO_USED_RX_FIFO2_USED_CLEAR);
}

/*
 * The arm of the attach state machine (seq/typec_setup.tsv, the last writes): stopped, CC
 * detection off, the role and the first state set, detection on, reset with its flags cleared,
 * then connecting. Dual role with try-sink, the factory boot's value (the reference
 * build toggles 01 / 04 with it on an empty port); Silma never sources VBUS: only
 * the attached-sink state counts as attached. The done and detach interrupts are off (polled).
 * No wait between the writes: no false level came on the board. The level change
 * flags do go up once at a start with no level there: nothing may act on them alone.
 * None of this runs unless the set-up table's first write took the CC block out of reset
 *. With ARMED_SINK set the role is sink only: the port shows its Rd all the
 * time (detached_pass()).
 */
static void fsm_arm(void)
{
	reg_wr_byte(TYPEC_CC_FSM_CTRL, reg_fval(TYPEC_CC_FSM_CTRL_HW_CONNECT_EN, FIELD_OFF));
	reg_wr_byte(TYPEC_CC_DET, reg_fval(TYPEC_CC_DET_TPC_CC1_DET_EN, FIELD_OFF) |
					  reg_fval(TYPEC_CC_DET_TPC_CC2_DET_EN, FIELD_OFF));
	reg_wr_byte(TYPEC_BMC_LINE, reg_fval(TYPEC_BMC_LINE_BMC_RX_EN, FIELD_OFF) |
					    reg_fval(TYPEC_BMC_LINE_BMC_TX_EN, FIELD_OFF) |
					    TYPEC_BMC_LINE_CC_BMC_RX_TH_SEL_MASK |
					    reg_fval(TYPEC_BMC_LINE_BMC_TX_CTRL_MODE, FIELD_ON));
	reg_wr(TYPEC_CC_LEVEL_IRQ_REG, TYPEC_CC_LEVEL_IRQ_W1C_MASK);
	if (tc.wait == ARMED_SINK)
		reg_wr_byte(TYPEC_CC_FSM_CFG, reg_fval(TYPEC_CC_FSM_CFG_TPC_VERSION_SEL, FIELD_ON) |
						      TYPEC_CC_FSM_CFG_HW_PWR_ROLE_MODE_SINK);
	else
		reg_wr_byte(TYPEC_CC_FSM_CFG,
			    reg_fval(TYPEC_CC_FSM_CFG_TPC_VERSION_SEL, FIELD_ON) |
				    TYPEC_CC_FSM_CFG_HW_PWR_ROLE_MODE_DUAL |
				    reg_fval(TYPEC_CC_FSM_CFG_HW_TRY_SNK_DFP_EN, FIELD_ON));
	reg_wr_byte(TYPEC_CC_FSM_INIT, TYPEC_CC_FSM_INIT_HW_INIT_ST_UNATTACHED_SNK);
	reg_wr_byte(TYPEC_CC_DET, reg_fval(TYPEC_CC_DET_TPC_CC1_DET_EN, FIELD_ON) |
					  reg_fval(TYPEC_CC_DET_TPC_CC2_DET_EN, FIELD_ON) |
					  reg_fval(TYPEC_CC_DET_TPC_CC1_CHANNEL_EN, FIELD_ON) |
					  reg_fval(TYPEC_CC_DET_TPC_CC2_CHANNEL_EN, FIELD_ON));
	reg_wr_byte(TYPEC_CC_FSM_CTRL,
		    reg_fval(TYPEC_CC_FSM_CTRL_TPC_CC_MODE_SEL, FIELD_ON) |
			    reg_fval(TYPEC_CC_FSM_CTRL_HW_MODE_FSM_RST, FIELD_ON) |
			    TYPEC_CC_FSM_CTRL_W1C_MASK);
	reg_wr_byte(TYPEC_CC_FSM_VBUS, reg_fval(TYPEC_CC_FSM_VBUS_VBUS_DET_DIS, FIELD_OFF));
	reg_wr_byte(TYPEC_CC_LEVEL_DIG, reg_fval(TYPEC_CC_LEVEL_DIG_DET_RESISTOR_EN, FIELD_ON));
	reg_wr_byte(TYPEC_CC_FSM_CTRL,
		    reg_fval(TYPEC_CC_FSM_CTRL_TPC_CC_MODE_SEL, FIELD_ON) |
			    reg_fval(TYPEC_CC_FSM_CTRL_HW_MODE_FSM_RST, FIELD_ON) |
			    reg_fval(TYPEC_CC_FSM_CTRL_HW_CONNECT_EN, FIELD_ON) |
			    TYPEC_CC_FSM_CTRL_W1C_MASK);
}

/*
 * The converter's own comparators of channel 0, on and off level (bits 9:2, then 1:0), which the
 * attach state machine may look at (its VBUS detection is on): as the factory firmware keeps them,
 * both at the level in use.
 */
static void vbus_compare(uint8_t code)
{
	uint8_t hi = code >> VBUS_LO_BITS;
	uint8_t lo = code & TYPEC_ADC_CH0_LO_ADC_A0_DATA_MASK;

	reg_wr(TYPEC_ADC_CH0_ON_HI_REG, hi);
	reg_wr(TYPEC_ADC_CH0_ON_LO_REG, lo);
	reg_wr(TYPEC_ADC_CH0_OFF_HI_REG, hi);
	reg_wr(TYPEC_ADC_CH0_OFF_LO_REG, lo);
}

void typec_setup(void) BANKED
{
	/*
	 * seq/typec_setup.tsv: the step table, then the chip's own trims over its fixed ones
	 * (seq/typec_trim.tsv), the flag clears, the arm
	 */
	chip_typec_setup();
	typec_trim();
	vbus_compare(typec_vbus_on);
	flags_clear();
	tc.wait = WAIT_NONE;
	tc.vbus_up = 0u;
	tc.vbus_n = 0u;
	fsm_arm();
	pd_sink_init(&board_pd_cfg);
	tc.tx = TX_IDLE;
	tc.st = TYPEC_DETACHED;
}

uint8_t typec_state(void) BANKED
{
	return tc.st;
}

uint8_t typec_talks(void) BANKED
{
	return tc.talk;
}

/* the retry count without acknowledgment for the revision in use: 3 at 2.0, 2 at 3.0 */
static void retries_set(void)
{
	tc.rev = pd_sink_rev();
	if (tc.rev == PD_REV_20)
		reg_wr_byte(TYPEC_PD_TX_RETRIES, TYPEC_PD_TX_RETRIES_TX_CRC_RETRY_CNT_MAX_THREE);
	else
		reg_wr_byte(TYPEC_PD_TX_RETRIES, TYPEC_PD_TX_RETRIES_TX_CRC_RETRY_CNT_MAX_TWO);
}

/*
 * The tests below return 0 or 1 as a byte, not as a bool: a bool result takes a bit of internal
 * RAM, which the DP image does not have to spare.
 */

/* attached as sink: the state machine's state code */
static uint8_t fsm_attached(void)
{
	if ((uint8_t)(tc.fsm & TYPEC_CC_FSM_STATE_HW_FSM_ST_MASK) ==
	    TYPEC_CC_FSM_STATE_HW_FSM_ST_ATTACHED_SNK)
		return 1u;
	return 0u;
}

/* attached as source: the state machine's state code */
static uint8_t fsm_source(void)
{
	if ((uint8_t)(tc.fsm & TYPEC_CC_FSM_STATE_HW_FSM_ST_MASK) ==
	    TYPEC_CC_FSM_STATE_HW_FSM_ST_ATTACHED_SRC)
		return 1u;
	return 0u;
}

/* the connection is on CC1 */
static uint8_t pin_cc1(void)
{
	if ((uint8_t)(tc.fsm & TYPEC_CC_FSM_STATE_HW_CC_PORT_SEL_MASK) ==
	    TYPEC_CC_FSM_STATE_HW_CC_PORT_SEL_CC_PIN1)
		return 1u;
	return 0u;
}

/*
 * The sink may start a message: at revision 2.0 always; at 3.0 unless the source's Rp on the
 * connected pin is the 1.5 A level, which a source shows while it runs its own exchange
 * (USB-PD collision avoidance: 1.5 A holds the sink back, 3 A lets it start). Any other
 * level lets the sink start: a source that keeps the default level would otherwise never get
 * the HPD message (emu2 run m4-8f), and a collision only costs a retry. The level codes: one
 * bit per comparator, 1.5 A = 7 and 3 A = F (F
 * from a source; open fact OF-TC-2).
 */
static uint8_t may_start(void)
{
	tc.lvl = reg_rd(TYPEC_CC_LEVEL_REG);
	if (tc.rev == PD_REV_20)
		return 1u;
	if (pin_cc1() != 0u) {
		if ((uint8_t)(tc.lvl & TYPEC_CC_LEVEL_CC1_DET_R_VTH_MASK) ==
		    TYPEC_CC_LEVEL_CC1_DET_R_VTH_RP_MEDIUM)
			return 0u;
		return 1u;
	}
	if ((uint8_t)(tc.lvl & TYPEC_CC_LEVEL_CC2_DET_R_VTH_MASK) ==
	    TYPEC_CC_LEVEL_CC2_DET_R_VTH_RP_MEDIUM)
		return 0u;
	return 1u;
}

/*
 * attach (seq/typec_attach.tsv): the connected pin's detection, channel and line, the PD
 * block for SOP messages and hard reset with the header fields it expects, its message id resets
 * and then every reset of the block released (the set-up leaves its two global resets released,
 * OF-M4-18; a hard reset runs it again: the state machines go back to reset and are released
 * once more), the received and hard reset flags cleared
 * (interrupts off), VBUS detection kept, the retry count of revision 3.0; then both message id
 * counters restart
 */
/*
 * drop what the receive FIFOs still hold: messages of before a hard reset or a detach belong to
 * no policy state of now (at most one per FIFO)
 */
static void rx_drain(void)
{
	(void)typec_pd_rx(&tc.rx);
	(void)typec_pd_rx(&tc.rx);
	(void)typec_pd_rx(&tc.rx);
}

static void attach_blocks(void)
{
	chip_typec_attach(pin_cc1() ? FIELD_ON : FIELD_OFF);
	rx_drain();
	reg_wr_byte(TYPEC_PD_RX_STATUS, TYPEC_PD_RX_STATUS_RX_MSG_RCV_DONE_IRQ_CLEAR |
						TYPEC_PD_RX_STATUS_RX_RCV_HARDRESET_IRQ_CLEAR);
	reg_wr_byte(TYPEC_CC_FSM_VBUS, reg_fval(TYPEC_CC_FSM_VBUS_VBUS_DET_DIS, FIELD_OFF));
	reg_wr_byte(TYPEC_PD_TX_RETRIES, TYPEC_PD_TX_RETRIES_TX_CRC_RETRY_CNT_MAX_TWO);
	tc.rev = PD_REV_30;
	typec_pd_ids_reset();
	tc.tx = TX_IDLE;
	tc.lanes = 0u; /* a new attach (maybe flipped) sets the lanes again at its configuration */
}

/* USB PD talks from now on for TALK_MS */
static void talk_start(void)
{
	tc.talk = 1u;
	tc.t_talk = tc.now;
}

static void attach(void)
{
	vbus_compare(typec_vbus_on - VBUS_GAP);
	attach_blocks();
	talk_start();
	pd_sink_attach(tc.now);
	tc.st = TYPEC_ATTACHED;
}

/*
 * detach (seq/typec_detach.tsv): the line and the PD block off, both pins detected again, the
 * AUX pair's pin pulls and P / N swap off; then the state machine armed again as at the set-up,
 * its done and detach flags cleared, as the factory firmware does after every detach
 */
static void detach(void)
{
	chip_typec_detach();
	vbus_compare(typec_vbus_on);
	pd_sink_detach();
	tc.tx = TX_IDLE;
	tc.st = TYPEC_DETACHED;
	tc.wait = WAIT_NONE;
	tc.talk = 0u;
	fsm_arm();
}

/*
 * a hard reset was sent or received: wait for VBUS to go and come back. The PD block starts over
 * (a retry may still run in it) and what it holds from before is dropped. The factory firmware
 * switches its transmitter and receiver off here until the next attach; Silma
 * leaves the receiver on and looks for the source's capabilities (hard_reset_pass()).
 */
static void hard_reset_wait(void)
{
	typec_pd_restart();
	rx_drain();
	tc.vbus_gone = 0u;
	tc.fsm_left = 0u;
	tc.t0 = tc.now;
	tc.st = TYPEC_HARD_RESET;
}

/* the kind of a message: its type, KIND_DATA with data objects, KIND_EXT when extended */
#define KIND_DATA 0x80u
#define KIND_EXT  0xFFu

static uint8_t msg_kind(const struct pd_msg XDATA *m)
{
	uint8_t k = (uint8_t)((uint8_t)m->hdr & PD_HDR_TYPE_M);

	if ((m->hdr & PD_HDR_EXTENDED) != 0u)
		return KIND_EXT;
	if ((uint8_t)((uint8_t)(m->hdr >> PD_HDR_NOBJ_SH) & PD_HDR_NOBJ_M) != 0u)
		k |= KIND_DATA;
	return k;
}

/*
 * start what lib/pd asked for. Every caller runs with no transmit in flight (a result is taken
 * first, and no message or poll is handed in while one runs), so the start is never lost.
 */
static void act(uint8_t a)
{
	const struct pd_msg XDATA *m;

	tc.t0 = tc.now;
	if (a == PD_ACT_SEND) {
		m = pd_sink_out();
		/* a Soft_Reset restarts both id counters; it goes out with id 0 */
		if (msg_kind(m) == PD_CTRL_SOFT_RESET)
			typec_pd_ids_reset();
		typec_pd_tx(m);
		tc.tx = TX_MSG;
	} else if (a == PD_ACT_HARD_RESET) {
		typec_pd_tx_hard_reset();
		tc.tx = TX_HARD;
	}
}

/*
 * the transmit in flight ended, or its guard ran out: then it counts as not acknowledged (a hard
 * reset as sent). Belief: after 25 ms the block has ended it too; were it still sending, the next
 * start would be lost and end at the next guard.
 */
static void tx_check(void)
{
	uint8_t r = typec_pd_tx_result();

	if (r == TYPEC_TX_BUSY) {
		if ((uint16_t)(tc.now - tc.t0) < TX_GUARD_MS)
			return;
		r = TYPEC_TX_FAIL;
	}
	if (tc.tx == TX_HARD) {
		/*
		 * lib/pd already waits for VBUS; sent or not, the port waits too (a failed
		 * signalling ends in the same wait and, without VBUS back, in a detach)
		 */
		tc.tx = TX_IDLE;
		hard_reset_wait();
		return;
	}
	tc.tx = TX_IDLE;
	if (r == TYPEC_TX_OK)
		act(pd_sink_tx_done(PD_TX_OK, tc.now));
	else if (r == TYPEC_TX_DISPLACED)
		act(pd_sink_tx_done(PD_TX_DISPLACED, tc.now));
	else
		act(pd_sink_tx_done(PD_TX_LOST, tc.now));
}

/* attached: results, received messages, timers */
static void attached_pass(void)
{
	if (!fsm_attached() || tc.vbus_up == 0u) {
		detach();
		return;
	}
	if (tc.tx != TX_IDLE) {
		tx_check();
		if (tc.tx != TX_IDLE || tc.st != TYPEC_ATTACHED)
			return;
	}
	/* a result is handed in before the next received message (lib/pd) */
	if (typec_pd_rx(&tc.rx)) {
		talk_start();
		if (msg_kind(&tc.rx) == PD_CTRL_SOFT_RESET)
			typec_pd_ids_reset();
		act(pd_sink_rx(&tc.rx, tc.now));
		if (tc.tx != TX_IDLE)
			return;
	}
	if (pd_sink_rev() != tc.rev)
		retries_set();
	if (may_start() != 0u)
		act(pd_sink_poll(tc.now, true));
	else
		act(pd_sink_poll(tc.now, false));
}

/*
 * waiting after a hard reset: VBUS gone and back with the state machine attached again ends it
 * (the blocks set up again when the state machine counted the gap as a detach). At the
 * end of the wait: VBUS that never went (a source without power delivery ignores the signalling)
 * counts as back, so lib/pd counts its hard resets up to giving up; no VBUS: detached.
 * A source that sends its capabilities with VBUS up has started over, whether the gap was seen or
 * not: the wait ends and they get their Request. The block acknowledges them by itself, so a source
 * left without the Request for 30 ms would send hard resets until it gives power delivery up
 * (shown in the emulator only, no such source was on the bench).
 */
static void hard_reset_pass(void)
{
	uint8_t caps = 0u;

	if (typec_pd_rx(&tc.rx) && msg_kind(&tc.rx) == (KIND_DATA | PD_DATA_SRC_CAP))
		caps = 1u;
	if (tc.vbus_up == 0u)
		tc.vbus_gone = 1u;
	if (!fsm_attached())
		tc.fsm_left = 1u;
	if (fsm_attached() && tc.vbus_up != 0u &&
	    (caps != 0u || tc.vbus_gone != 0u || (uint16_t)(tc.now - tc.t0) >= HR_VBUS_MS)) {
		if (tc.fsm_left != 0u) {
			attach_blocks();
			caps = 0u;
		}
		pd_sink_vbus_back(tc.now);
		tc.st = TYPEC_ATTACHED;
		if (caps != 0u)
			act(pd_sink_rx(&tc.rx, tc.now));
		return;
	}
	if ((uint16_t)(tc.now - tc.t0) >= HR_VBUS_MS)
		detach();
}

/*
 * the combo PHY's lanes follow DP Alt Mode: set once per configuration for the connected pin and
 * the pin assignment (a new DP Configure with another assignment sets them again),
 * the moment the source's DP Configure was accepted (before it is told HPD high, so its training
 * finds the lanes ready); a configuration that ends by a hard reset or Soft_Reset arms the next
 * one at the next pass, a detach at the next attach (attach_blocks()). The lanes keep their setting
 * while nothing is configured (the reference build puts its USB default back at a detach;
 * Silma has no USB path that would use it); the AUX pair's pin pulls and P / N swap set with them
 * stay until the detach or the next attach (the same source, the same orientation). A source
 * configured while the boot still brings the receive PHY's power group up has its lanes set once
 * that group is up: the same registers would not keep them before (belief), and the source hears
 * HPD high only then.
 */
static void lanes_pass(void)
{
	if (pd_sink_dp(&tc.pin) != PD_DP_CONFIGURED) {
		tc.lanes = 0u;
		return;
	}
	if (tc.lanes == tc.pin || !chip_dp_rx_ready())
		return;
	tc.lanes = tc.pin;
	if (tc.pin == PD_PIN_E)
		chip_dp_lanes(pin_cc1(), CHIP_DP_PIN_E);
	else if (tc.pin == PD_PIN_D)
		chip_dp_lanes(pin_cc1(), CHIP_DP_PIN_D);
	else
		chip_dp_lanes(pin_cc1(), CHIP_DP_PIN_C);
	/* the source reads the lane count once it is told HPD high */
	dprx_lanes_offer();
}

/*
 * VBUS of this pass. The converter keeps a channel's result until its valid flag is written 1
 * (P7F.02): the pair is read while the flag holds it still, then the flag is
 * cleared for the next conversion. Without a new result everything stays.
 */
static void vbus_read(void)
{
	uint8_t code = VBUS_CODE_M;
	uint8_t up = 0u;

	if (reg_ftest(TYPEC_ADC_VALID_ADC_OUTPUT_VALID_0) == 0u)
		return;
	tc.vbus_hi = reg_frd(TYPEC_ADC_CH0_HI_ADC_A0_DATA);
	tc.vbus_lo = reg_frd(TYPEC_ADC_CH0_LO_ADC_A0_DATA);
	reg_clear(TYPEC_ADC_VALID_ADC_OUTPUT_VALID_0);
	if (tc.vbus_hi <= VBUS_HI_MAX)
		code = (uint8_t)(tc.vbus_hi << VBUS_LO_BITS) | tc.vbus_lo;
	if (tc.vbus_up != 0u) {
		if (code >= (uint8_t)(typec_vbus_on - VBUS_GAP))
			up = 1u;
	} else if (code > typec_vbus_on) {
		up = 1u;
	}
	if (up == tc.vbus_up) {
		tc.vbus_n = 0u;
		return;
	}
	tc.vbus_n++;
	if (tc.vbus_n >= VBUS_SAMPLES) {
		tc.vbus_up = up;
		tc.vbus_n = 0u;
	}
}

/*
 * Detached and not attached as the sink with VBUS up. Two ways out of a wait that would not end:
 *
 * The state machine attached as the source: the dual role with try-sink ends there
 * against a partner that holds Rd, such as a dual-role laptop in its own try-sink state, which
 * then waits for VBUS. Silma never sources VBUS (the board's VBUS switch stays off), so neither
 * end would leave. The factory firmware switches VBUS on there and stays the source
 *. Silma, VBUS left off, arms the state machine again: the laptop's
 * try-sink wait ends, it presents Rp, and the new arm, starting as the unattached sink, attaches
 * as the sink (proven in emu2 only).
 *
 * VBUS up and no attach (a laptop's 5 V stayed on while the state machine went
 * on toggling, several plug-ins): the far end is a source, so the dual role has no use, and its
 * toggle shows Rd for 64 ms at a time, shorter than the 100 to 200 ms a source needs to see it
 * (the attach debounce of the USB-C standard). The port is armed as a sink only, Rd steady, until
 * VBUS goes. It did not make the bench laptop attach: no Rp came at all (
 * OF-M4-20). It stays as a for a source that does; the factory firmware does nothing there.
 */
static void detached_pass(void)
{
	if (fsm_source() != 0u) {
		if (tc.wait != WAIT_SRC) {
			tc.wait = WAIT_SRC;
			tc.t0 = tc.now;
		} else if ((uint16_t)(tc.now - tc.t0) >= SRC_REARM_MS) {
			tc.wait = WAIT_NONE;
			fsm_arm();
		}
		return;
	}
	if (tc.vbus_up == 0u) {
		if (tc.wait == ARMED_SINK) {
			tc.wait = WAIT_NONE;
			fsm_arm();
		}
		tc.wait = WAIT_NONE;
		return;
	}
	if (tc.wait == ARMED_SINK)
		return;
	if (tc.wait != WAIT_VBUS) {
		tc.wait = WAIT_VBUS;
		tc.t0 = tc.now;
	} else if ((uint16_t)(tc.now - tc.t0) >= VBUS_SINK_MS) {
		tc.wait = ARMED_SINK;
		fsm_arm();
	}
}

void typec_pass(uint16_t now) BANKED
{
	if (tc.st == TYPEC_OFF)
		return;
	tc.now = now;
	tc.fsm = reg_rd(TYPEC_CC_FSM_STATE_REG);
	vbus_read();
	if (tc.st == TYPEC_DETACHED) {
		if (fsm_attached() && tc.vbus_up != 0u)
			attach();
		else
			detached_pass();
		return;
	}
	/* the source's hard reset: any transmit is void, the policy waits for VBUS */
	if (typec_pd_rx_hard_reset()) {
		tc.tx = TX_IDLE;
		pd_sink_hard_reset_rx();
		hard_reset_wait();
		return;
	}
	/* no transmit runs while the port waits (the hard reset was the last one) */
	if (tc.st == TYPEC_HARD_RESET) {
		talk_start();
		hard_reset_pass();
		return;
	}
	if ((uint16_t)(tc.now - tc.t_talk) >= TALK_MS)
		tc.talk = 0u;
	attached_pass();
	if (tc.st == TYPEC_ATTACHED)
		lanes_pass();
}
