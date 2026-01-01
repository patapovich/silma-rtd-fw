// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * USB Power Delivery sink policy and DisplayPort Alt Mode UFP_D answers (USB-PD revision 3.0
 * chapters 6 and 8, the sink policy engine; 1.0b, the UFP_D side). Written for Silma
 * from the two standards; no other port driver's code.
 *
 * Choices (on USB-PD and, design:pd-sink):
 * - The sink asks for the first source object (safe 5 V, always a fixed 5 V supply) with the
 *   board's current; capability mismatch when the source offers less. The monitor has its own
 *   supply: "no USB suspend" and "unconstrained power" are set, USB communication is not.
 * - Own revision: the board description's (3.0 or 2.0), lowered to the source's (the revision of
 * its Source_Capabilities); the structured VDM version goes with it (2.0 / 1.0). A message the sink
 *   does not take: Not Supported in 3.0, Reject in 2.0. Role swaps: Reject.
 * - Timers in the middle of the standard's ranges: wait for capabilities 465 ms (310-620),
 *   sender response 27 ms (24-30), power supply transition 500 ms (450-550), request again after
 *   Wait 100 ms. Without capabilities: a hard reset, two more (nHardResetCount), then the port
 *   stops asking and only takes Source_Capabilities when a source sends them on its own.
 * - A failed transmission (no CRC acknowledgment after the retries) starts a soft reset; a
 *   failed soft reset a hard reset. A message out of place during a power transition: hard
 *   reset; elsewhere in a contract: soft reset.
 * - A message that the source's own message displaced is no failure: the source's message is
 *   served and no reset starts. An Attention, a VDM answer and a Request go out again after it
 * (the factory firmware repeats its Attention but not its answer, and a Linux
 *   source gives DP up when an answer does not come within 30 ms); other answers are dropped, the
 *   source asks again when it needs them. Displaced more than three times in a row: a failure.
 * - Identity: product type Alternate Mode Adapter with modal operation, no USB device; one
 *   standard id (DisplayPort) with one mode: UFP_D on a receptacle, DP signalling, the board's pin
 *   assignments. A Soft_Reset keeps the entered mode; a hard reset and a detach leave it.
 * - HPD counts as low until DP Configure plus the board's hold time, also in a DP Status answer: no
 *   lane carries DP before, and the source gets time to switch its side. Leaving the configuration
 *   (back to USB, Exit Mode) is low again.
 * - Attention goes out when the configured mode's HPD level differs from the level the source was
 *   last told (in a DP Status answer or an Attention), or for an HPD interrupt.
 */
#include "lib/pd.h"

#define ID_NONE U8_MAX /* no message id seen since the last reset */

/* timers (USB-PD table "Time values"), ms */
#define T_SINK_WAIT_CAP   465u
#define T_SENDER_RESPONSE 27u
#define T_PS_TRANSITION   500u
#define T_SINK_REQUEST    100u
#define HARD_RESETS_MAX   2u /* nHardResetCount: hard resets after the first */
#define DISPLACED_MAX     3u /* messages displaced in a row before it counts as a failure */

/* fixed supply object fields (source and sink capabilities, request) */
#define PDO_TYPE_SH       30u
#define PDO_TYPE_FIXED    0u
#define PDO_V_SH          10u
#define PDO_FIELD_M       0x3FFul /* 10-bit voltage / current fields */
#define PDO_V_5V          100u    /* 50 mV steps */
#define PDO_MA_STEP       10u
#define PDO_UNCONSTRAINED 0x08000000ul /* sink capabilities bit 27 (bit 28: higher capability) */
#define RDO_POS_SH        28u
#define RDO_MISMATCH      0x04000000ul
#define RDO_NO_SUSPEND    0x01000000ul
#define RDO_OP_SH         10u

/* objects of an answer: its header with one more, and the identity (6.4.4.3) */
#define VDM_N_ONE   2u
#define VDM_N_IDENT 5u

/* identity answer (6.4.4.3.1) */
#define IDH_MODAL    0x04000000ul /* bit 26 modal operation */
#define IDH_TYPE_SH  27u
#define IDH_TYPE_AMA 5u
#define PROD_PID_SH  16u

/* DP mode (capabilities) VDO */
#define DPM_UFP_D      0x01u /* bits 1:0 port capability */
#define DPM_SIG_DP     0x04u /* bits 5:2 signalling: DP (mode and configure VDO) */
#define DPC_SIG_M      0x3Cu
#define DPC_OLD_PIN_SH 16u          /* bits 23:16: the pin assignment, from old sources */
#define DPC_NO_VDO     0xFFFFFFFFul /* a configure request without its object: gets NAK */
#define DPM_RECEPTACLE 0x40u
#define DPM_UFP_PIN_SH 16u /* a receptacle lists its UFP_D pins in bits 23:16 */
#define SVIDS_SH       16u
#define MODE_FIRST     1u /* object position of the one mode */
#define MODE_EXIT_ALL  7u
#define VDM_VER_20     1u       /* structured VDM version 2.0 (with revision 3.0) */
#define VDM_VER_ALL_M  0x7800ul /* bits 14:11: major and minor version */

/* the hold of the HPD level after DP Configure (this module's codes) */
#define HOLD_OFF 0u /* not configured, or over */
#define HOLD_NEW 1u /* configured, its time starts with the next poll (the answer is out then) */
#define HOLD_RUN 2u /* running since pd.t_hold */

static struct {
	struct pd_cfg cfg;
	uint8_t st;    /* PD_ST_* */
	uint8_t rev;   /* PD_REV_* */
	uint8_t tx_id; /* the id of the next message sent */
	uint8_t rx_id; /* the id of the last message taken, ID_NONE */
	uint8_t hard_resets;
	uint8_t displaced; /* messages displaced in a row */
	uint32_t src0;     /* the first object of the last Source_Capabilities */
	uint32_t vreq;     /* the VDM header being answered (kept here, not in internal RAM) */
	uint32_t vobj;     /* the object after it */
	bool vdm;          /* the message in flight is a VDM answer */
	bool vdm_again;    /* that answer was displaced: once more at the next poll */
	bool contract;     /* an explicit contract was made since the attach / hard reset */
	bool tx_wait;      /* a PD_ACT_SEND waits for pd_sink_tx_done() */
	bool sr_answer;    /* the message in flight is the Accept of a received Soft_Reset */
	bool att;      /* the message in flight carries the DP status: an Attention, an answer */
	bool att_irq;  /* that status carried an HPD interrupt */
	bool att_told; /* the level the source knew before that status */
	bool timer_on;
	bool request_again; /* the timer is the wait after a Wait answer */
	uint16_t t0;
	uint16_t t_len;
	uint8_t dp;    /* PD_DP_* */
	uint8_t pin;   /* the configured pin assignment */
	bool hpd;      /* the level the DP input reports */
	bool hpd_told; /* the level the source was last told */
	bool irq;      /* an HPD interrupt not told yet */
	uint8_t hold;  /* HOLD_* */
	uint16_t t_hold;
	struct pd_msg out;
} pd;

static void timer_start(uint16_t now, uint16_t len)
{
	pd.timer_on = true;
	pd.t0 = now;
	pd.t_len = len;
}

/* bytes, not bool, for the helpers' answers: a bool temporary takes a bit of internal RAM */
static uint8_t timer_due(uint16_t now)
{
	if (!pd.timer_on)
		return 0u;
	return (uint16_t)(now - pd.t0) >= pd.t_len ? 1u : 0u;
}

/* everything a hard reset or a detach clears; the hard reset count stays */
static void protocol_reset(void)
{
	pd.rev = pd.cfg.rev;
	pd.tx_id = 0u;
	pd.rx_id = ID_NONE;
	pd.contract = false;
	pd.tx_wait = false;
	pd.sr_answer = false;
	pd.att = false;
	pd.timer_on = false;
	pd.request_again = false;
	pd.vdm_again = false;
	pd.dp = PD_DP_OFF;
	pd.pin = 0u;
	pd.hpd_told = false;
	pd.irq = false;
	pd.hold = HOLD_OFF;
	pd.displaced = 0u;
}

void pd_sink_init(const struct pd_cfg CODE *cfg)
{
	/* field by field: a struct copy calls the library copy, which takes internal RAM */
	pd.cfg.snk_ma = cfg->snk_ma;
	pd.cfg.vid = cfg->vid;
	pd.cfg.pid = cfg->pid;
	pd.cfg.bcd = cfg->bcd;
	pd.cfg.hpd_ms = cfg->hpd_ms;
	pd.cfg.ama = cfg->ama;
	pd.cfg.rev = cfg->rev;
	pd.cfg.pins = cfg->pins;
	pd.hpd = false;
	pd.hard_resets = 0u;
	protocol_reset();
	pd.st = PD_ST_DETACHED;
}

void pd_sink_attach(uint16_t now)
{
	pd.hard_resets = 0u;
	protocol_reset();
	pd.st = PD_ST_WAIT_CAPS;
	timer_start(now, T_SINK_WAIT_CAP);
}

void pd_sink_detach(void)
{
	pd.hard_resets = 0u;
	protocol_reset();
	pd.st = PD_ST_DETACHED;
}

void pd_sink_hard_reset_rx(void)
{
	protocol_reset();
	pd.st = PD_ST_HARD_RESET;
}

void pd_sink_vbus_back(uint16_t now)
{
	if (pd.st != PD_ST_HARD_RESET)
		return;
	pd.st = PD_ST_WAIT_CAPS;
	timer_start(now, T_SINK_WAIT_CAP);
}

static uint8_t hard_reset(void)
{
	pd.hard_resets++;
	protocol_reset();
	pd.st = PD_ST_HARD_RESET;
	return PD_ACT_HARD_RESET;
}

static uint8_t msg_type(uint16_t hdr)
{
	return (uint8_t)(hdr & PD_HDR_TYPE_M);
}

static uint8_t msg_nobj(uint16_t hdr)
{
	return (uint8_t)((hdr >> PD_HDR_NOBJ_SH) & PD_HDR_NOBJ_M);
}

/* the header of a message the sink sends: sink, UFP, the revision in use, the next id */
static uint8_t send(uint8_t type, uint8_t nobj)
{
	pd.out.hdr = (uint16_t)(type | ((uint16_t)pd.rev << PD_HDR_REV_SH) |
				((uint16_t)pd.tx_id << PD_HDR_ID_SH) |
				((uint16_t)nobj << PD_HDR_NOBJ_SH));
	pd.tx_wait = true;
	pd.sr_answer = false;
	pd.att = false;
	pd.vdm = false;
	return PD_ACT_SEND;
}

static uint8_t send_soft_reset(void)
{
	pd.tx_id = 0u;
	pd.rx_id = ID_NONE;
	pd.st = PD_ST_SOFT_RESET;
	pd.timer_on = false;
	pd.request_again = false;
	pd.vdm_again = false;
	return send(PD_CTRL_SOFT_RESET, 0u);
}

/* the answer to a message the sink does not take */
static uint8_t send_refusal(void)
{
	return send(pd.rev == PD_REV_30 ? PD_CTRL_NOT_SUPPORTED : PD_CTRL_REJECT, 0u);
}

/* Request for the first source object: 5 V at the board's current, less if offered less */
static uint8_t send_request(uint32_t src0)
{
	uint16_t want = (uint16_t)(pd.cfg.snk_ma / PDO_MA_STEP);
	uint16_t offer = (uint16_t)(src0 & PDO_FIELD_M);
	uint32_t rdo = ((uint32_t)MODE_FIRST << RDO_POS_SH) | RDO_NO_SUSPEND;

	if (offer < want) {
		want = offer;
		rdo |= RDO_MISMATCH;
	}
	rdo |= ((uint32_t)want << RDO_OP_SH) | want;
	pd.out.obj[0] = rdo;
	pd.st = PD_ST_WAIT_ACC;
	pd.timer_on = false;
	pd.request_again = false;
	return send(PD_DATA_REQUEST, 1u);
}

static uint8_t on_source_caps(const struct pd_msg XDATA *m)
{
	uint8_t rev = (uint8_t)((m->hdr >> PD_HDR_REV_SH) & PD_HDR_REV_M);
	uint32_t src0 = m->obj[0];

	if (msg_nobj(m->hdr) == 0u || (uint8_t)(src0 >> PDO_TYPE_SH) != PDO_TYPE_FIXED)
		return PD_ACT_NONE;
	/* the lower of the two ends; a revision 1.0 source is answered in 2.0 */
	if (rev < PD_REV_20)
		rev = PD_REV_20;
	pd.rev = rev < pd.cfg.rev ? rev : pd.cfg.rev;
	pd.src0 = src0;
	return send_request(src0);
}

static uint32_t sink_pdo(void)
{
	return PDO_UNCONSTRAINED | ((uint32_t)PDO_V_5V << PDO_V_SH) |
	       (uint32_t)(pd.cfg.snk_ma / PDO_MA_STEP);
}

/*
 * the DP status the source reads: UFP_D connected, enabled once entered, HPD and HPD interrupt
 * once configured and past the hold time (an interrupt of before waits for its Attention)
 */
static uint32_t dp_status(void)
{
	uint32_t st = PD_DPS_UFP_D;

	/* what it takes back when the message does not get there */
	pd.att_told = pd.hpd_told;
	pd.att_irq = false;
	pd.hpd_told = false;
	if (pd.dp != PD_DP_OFF)
		st |= PD_DPS_ENABLED;
	if (pd.dp == PD_DP_CONFIGURED && pd.hold == HOLD_OFF && pd.hpd) {
		st |= PD_DPS_HPD;
		if (pd.irq) {
			st |= PD_DPS_IRQ;
			pd.att_irq = true;
		}
		pd.irq = false;
		pd.hpd_told = true;
	}
	return st;
}

/* the DP configuration ends (Exit Mode, back to USB): HPD is low for the source from here */
static void dp_leave(uint8_t dp)
{
	pd.dp = dp;
	pd.pin = 0u;
	pd.hold = HOLD_OFF;
	pd.hpd_told = false;
}

/* one bit of the board's pins */
static uint8_t pin_ok(uint8_t pin)
{
	if (pin == 0u || (pin & (uint8_t)(pin - 1u)) != 0u)
		return 0u;
	return (pin & pd.cfg.pins) == pin ? 1u : 0u;
}

/*
 * The signalling field of a DP Configure asks for DP: 1, or 0, which Linux sends from 6.7 on where
 * its kernel runs the port (it gives DP up at a NAK). 2 and up are the
 * signalling rates of newer standards, which the mode of this sink does not offer.
 */
static uint8_t sig_ok(uint8_t vdo)
{
	return (vdo & DPC_SIG_M) <= DPM_SIG_DP ? 1u : 0u;
}

/*
 * The structured VDM header of an answer to pd.vreq: the request's id, position and command; the
 * version is the lower of the request's and the sink's (the minor version bits stay 0).
 */
static uint8_t vdm_answer(uint8_t ct, uint8_t nobj)
{
	uint8_t ver = (uint8_t)((pd.vreq >> PD_VDM_VER_SH) & PD_VDM_VER_M);
	uint8_t own = pd.rev == PD_REV_30 ? VDM_VER_20 : 0u;

	if (ver > own)
		ver = own;
	pd.out.obj[0] = (pd.vreq & ~(((uint32_t)PD_VDM_CT_M << PD_VDM_CT_SH) | VDM_VER_ALL_M)) |
			((uint32_t)ct << PD_VDM_CT_SH) | ((uint32_t)ver << PD_VDM_VER_SH);
	(void)send(PD_DATA_VDM, nobj);
	pd.vdm = true;
	return PD_ACT_SEND;
}

/* one object from two 16-bit halves (own function: no 32-bit temporary in internal RAM) */
static uint32_t halves(uint16_t hi, uint16_t lo)
{
	return ((uint32_t)hi << PROD_PID_SH) | lo;
}

static uint8_t on_vdm_std(uint8_t cmd)
{
	if (cmd == PD_VDM_DISC_ID) {
		pd.out.obj[1] = IDH_MODAL | ((uint32_t)IDH_TYPE_AMA << IDH_TYPE_SH) | pd.cfg.vid;
		pd.out.obj[2] = 0u; /* no USB-IF test id */
		pd.out.obj[3] = halves(pd.cfg.pid, pd.cfg.bcd);
		pd.out.obj[4] = pd.cfg.ama;
		return vdm_answer(PD_VDM_CT_ACK, VDM_N_IDENT);
	}
	if (cmd == PD_VDM_DISC_SVIDS) {
		pd.out.obj[1] = (uint32_t)PD_SID_DP << SVIDS_SH; /* the second slot 0 ends the list
								  */
		return vdm_answer(PD_VDM_CT_ACK, VDM_N_ONE);
	}
	return vdm_answer(PD_VDM_CT_NAK, 1u);
}

static uint8_t on_vdm_dp(uint8_t cmd, uint8_t pos, uint32_t vdo)
{
	if (cmd == PD_VDM_DISC_MODES) {
		pd.out.obj[1] = DPM_UFP_D | DPM_SIG_DP | DPM_RECEPTACLE |
				((uint32_t)pd.cfg.pins << DPM_UFP_PIN_SH);
		return vdm_answer(PD_VDM_CT_ACK, VDM_N_ONE);
	}
	if (cmd == PD_VDM_ENTER && pos == MODE_FIRST) {
		if (pd.dp == PD_DP_OFF)
			pd.dp = PD_DP_ENTERED;
		return vdm_answer(PD_VDM_CT_ACK, 1u);
	}
	if (cmd == PD_VDM_EXIT && (pos == MODE_FIRST || pos == MODE_EXIT_ALL) &&
	    pd.dp != PD_DP_OFF) {
		dp_leave(PD_DP_OFF);
		return vdm_answer(PD_VDM_CT_ACK, 1u);
	}
	if (cmd == PD_VDM_DP_STATUS && pd.dp != PD_DP_OFF) {
		pd.out.obj[1] = dp_status();
		(void)vdm_answer(PD_VDM_CT_ACK, VDM_N_ONE);
		pd.att = true;
		return PD_ACT_SEND;
	}
	if (cmd == PD_VDM_DP_CONFIG && pd.dp != PD_DP_OFF) {
		uint8_t sel = (uint8_t)(vdo & PD_DPC_SEL_M);
		uint8_t pin = (uint8_t)(vdo >> PD_DPC_PIN_SH);

		if (pin == 0u)
			pin = (uint8_t)(vdo >> DPC_OLD_PIN_SH);
		if (sel == PD_DPC_SEL_USB) {
			dp_leave(PD_DP_ENTERED);
			return vdm_answer(PD_VDM_CT_ACK, 1u);
		}
		if (sel == PD_DPC_SEL_UFP_D && sig_ok((uint8_t)vdo) != 0u && pin_ok(pin) != 0u) {
			if (pd.dp != PD_DP_CONFIGURED)
				pd.hold = HOLD_NEW;
			pd.dp = PD_DP_CONFIGURED;
			pd.pin = pin;
			return vdm_answer(PD_VDM_CT_ACK, 1u);
		}
	}
	return vdm_answer(PD_VDM_CT_NAK, 1u);
}

/*
 * the answer to the request in pd.vreq and pd.vobj; the same one again when it was displaced (only
 * a repeated Exit Mode gets NAK, the mode is left by then)
 */
static uint8_t vdm_serve(void)
{
	uint8_t cmd = (uint8_t)(pd.vreq & PD_VDM_CMD_M);
	uint16_t sid = (uint16_t)(pd.vreq >> SVIDS_SH);

	if (sid == PD_SID_STD)
		return on_vdm_std(cmd);
	if (sid == PD_SID_DP)
		return on_vdm_dp(cmd, (uint8_t)((pd.vreq >> PD_VDM_POS_SH) & PD_VDM_POS_M),
				 pd.vobj);
	return vdm_answer(PD_VDM_CT_NAK, 1u);
}

/* a VDM in a contract: requests of the standard ids are answered, the rest NAK / ignored */
static uint8_t on_vdm(const struct pd_msg XDATA *m)
{
	uint8_t nobj = msg_nobj(m->hdr);
	uint8_t cmd;

	if (nobj == 0u)
		return PD_ACT_NONE;
	pd.vdm_again = false; /* the source went on */
	pd.vreq = m->obj[0];
	pd.vobj = nobj > 1u ? m->obj[1] : DPC_NO_VDO;
	if (((uint16_t)pd.vreq & PD_VDM_STRUCTURED) == 0u)
		return pd.rev == PD_REV_30 ? send_refusal() : PD_ACT_NONE;
	/* answers and Attention from the source: the sink asked nothing, nothing to do */
	cmd = (uint8_t)(pd.vreq & PD_VDM_CMD_M);
	if ((uint8_t)((pd.vreq >> PD_VDM_CT_SH) & PD_VDM_CT_M) != PD_VDM_CT_REQ ||
	    cmd == PD_VDM_ATTENTION)
		return PD_ACT_NONE;
	return vdm_serve();
}

/* messages in a contract */
static uint8_t on_ready(const struct pd_msg XDATA *m, uint8_t type, uint8_t data)
{
	if (data != 0u) {
		if (type == PD_DATA_SRC_CAP)
			return on_source_caps(m);
		if (type == PD_DATA_VDM)
			return on_vdm(m);
		return send_refusal();
	}
	switch (type) {
	case PD_CTRL_GET_SNK_CAP:
		pd.out.obj[0] = sink_pdo();
		return send(PD_DATA_SNK_CAP, 1u);
	case PD_CTRL_PING:
	case PD_CTRL_GOTO_MIN:
	case PD_CTRL_NOT_SUPPORTED: /* never answered: two ports would answer each other */
		return PD_ACT_NONE; /* nothing to lower: the sink draws its operating current */
	case PD_CTRL_DR_SWAP:
	case PD_CTRL_PR_SWAP:
	case PD_CTRL_VCONN_SWAP:
		return send(PD_CTRL_REJECT, 0u);
	case PD_CTRL_GOODCRC:
	case PD_CTRL_ACCEPT:
	case PD_CTRL_REJECT:
	case PD_CTRL_PS_RDY:
	case PD_CTRL_WAIT:
		return send_soft_reset(); /* out of place in a contract */
	default:
		return send_refusal();
	}
}

uint8_t pd_sink_rx(const struct pd_msg XDATA *m, uint16_t now)
{
	uint8_t type = msg_type(m->hdr);
	uint8_t data = msg_nobj(m->hdr); /* objects: 0 = control message */
	uint8_t id = (uint8_t)((m->hdr >> PD_HDR_ID_SH) & PD_HDR_ID_M);

	if (pd.st == PD_ST_DETACHED || pd.st == PD_ST_HARD_RESET)
		return PD_ACT_NONE;
	/* given up: a source that sends its capabilities on its own still gets its Request */
	if (pd.st == PD_ST_GIVEN_UP)
		return data != 0u && type == PD_DATA_SRC_CAP ? on_source_caps(m) : PD_ACT_NONE;
	if (data == 0u && type == PD_CTRL_SOFT_RESET) {
		/* the source restarts the protocol: Accept with id 0, then its capabilities */
		pd.tx_id = 0u;
		pd.rx_id = ID_NONE;
		pd.timer_on = false;
		pd.request_again = false;
		pd.vdm_again = false;
		pd.st = PD_ST_WAIT_CAPS;
		send(PD_CTRL_ACCEPT, 0u);
		pd.sr_answer = true;
		return PD_ACT_SEND;
	}
	if (id == pd.rx_id)
		return PD_ACT_NONE; /* a repeat: the source missed the CRC acknowledgment */
	pd.rx_id = id;
	if ((m->hdr & PD_HDR_EXTENDED) != 0u)
		return pd.st == PD_ST_READY ? send_refusal() : PD_ACT_NONE;

	switch (pd.st) {
	case PD_ST_WAIT_CAPS:
		return data != 0u && type == PD_DATA_SRC_CAP ? on_source_caps(m) : PD_ACT_NONE;
	case PD_ST_WAIT_ACC:
		if (data == 0u && type == PD_CTRL_ACCEPT) {
			pd.st = PD_ST_WAIT_RDY;
			timer_start(now, T_PS_TRANSITION);
			return PD_ACT_NONE;
		}
		if (data == 0u && (type == PD_CTRL_REJECT || type == PD_CTRL_WAIT)) {
			/* the old contract stays; Wait: ask again later */
			pd.timer_on = false;
			if (!pd.contract) {
				pd.st = PD_ST_WAIT_CAPS;
				timer_start(now, T_SINK_WAIT_CAP);
			} else {
				pd.st = PD_ST_READY;
				if (type == PD_CTRL_WAIT) {
					pd.request_again = true;
					timer_start(now, T_SINK_REQUEST);
				}
			}
			return PD_ACT_NONE;
		}
		return send_soft_reset();
	case PD_ST_WAIT_RDY:
		if (data == 0u && type == PD_CTRL_PS_RDY) {
			pd.st = PD_ST_READY;
			pd.contract = true;
			pd.hard_resets = 0u;
			pd.timer_on = false;
			return PD_ACT_NONE;
		}
		return hard_reset();
	case PD_ST_SOFT_RESET:
		if (data == 0u && type == PD_CTRL_ACCEPT) {
			pd.st = PD_ST_WAIT_CAPS;
			timer_start(now, T_SINK_WAIT_CAP);
		}
		return PD_ACT_NONE;
	default:
		return on_ready(m, type, data);
	}
}

/* the source's message came before ours (the policy at the head of this file) */
static void displaced(void)
{
	if (pd.vdm)
		pd.vdm_again = true;
	if (pd.st == PD_ST_WAIT_ACC) {
		pd.st = pd.contract ? PD_ST_READY : PD_ST_WAIT_CAPS;
		pd.request_again = true; /* at the next poll: no timer runs */
	}
}

uint8_t pd_sink_tx_done(uint8_t res, uint16_t now)
{
	if (!pd.tx_wait)
		return PD_ACT_NONE;
	pd.tx_wait = false;
	/*
	 * also for a displaced message, which the block may not count: this count only says
	 * when the block's starts at 0 again, and too early is harmless, too late would repeat an
	 * id
	 */
	pd.tx_id = (uint8_t)((pd.tx_id + 1u) & PD_HDR_ID_M);
	if (res != PD_TX_OK) {
		/* a lost Soft_Reset or a lost Accept of the source's Soft_Reset: hard reset */
		if (pd.st == PD_ST_SOFT_RESET || pd.sr_answer)
			return hard_reset();
		if (pd.att) {
			pd.hpd_told = pd.att_told;
			if (pd.att_irq && pd.hpd)
				pd.irq = true;
		}
		if (res == PD_TX_DISPLACED && pd.displaced < DISPLACED_MAX) {
			pd.displaced++;
			displaced();
			return PD_ACT_NONE;
		}
		pd.displaced = 0u;
		return send_soft_reset();
	}
	pd.displaced = 0u;
	if (pd.st == PD_ST_WAIT_ACC || pd.st == PD_ST_SOFT_RESET)
		timer_start(now, T_SENDER_RESPONSE);
	else if (pd.st == PD_ST_WAIT_CAPS && pd.sr_answer)
		timer_start(now, T_SINK_WAIT_CAP);
	pd.sr_answer = false;
	return PD_ACT_NONE;
}

void pd_sink_hpd(bool high, bool irq) BANKED
{
	pd.hpd = high;
	if (high && irq)
		pd.irq = true;
	if (!high)
		pd.irq = false;
}

uint8_t pd_sink_poll(uint16_t now, bool may_start)
{
	if (timer_due(now) != 0u) {
		pd.timer_on = false;
		switch (pd.st) {
		case PD_ST_WAIT_CAPS:
			if (pd.hard_resets > HARD_RESETS_MAX) {
				protocol_reset();
				pd.st = PD_ST_GIVEN_UP;
				return PD_ACT_NONE;
			}
			return hard_reset();
		case PD_ST_WAIT_ACC:
		case PD_ST_WAIT_RDY:
		case PD_ST_SOFT_RESET:
			return hard_reset();
		default:
			break;
		}
	}
	if (pd.tx_wait)
		return PD_ACT_NONE;
	/* the source still waits for the first Request (26 ms at least) */
	if (pd.st == PD_ST_WAIT_CAPS && pd.request_again)
		return send_request(pd.src0);
	if (pd.st != PD_ST_READY)
		return PD_ACT_NONE;
	if (pd.hold == HOLD_NEW) {
		pd.hold = HOLD_RUN;
		pd.t_hold = now;
	}
	if (pd.hold == HOLD_RUN && (uint16_t)(now - pd.t_hold) >= pd.cfg.hpd_ms)
		pd.hold = HOLD_OFF;
	if (pd.vdm_again) { /* part of the source's own exchange: may always go */
		pd.vdm_again = false;
		return vdm_serve();
	}
	if (!may_start)
		return PD_ACT_NONE;
	if (pd.request_again && !pd.timer_on) {
		pd.request_again = false;
		return send_request(pd.src0);
	}
	if (pd.dp == PD_DP_CONFIGURED && pd.hold == HOLD_OFF && (pd.hpd != pd.hpd_told || pd.irq)) {
		pd.out.obj[0] =
			((uint32_t)PD_SID_DP << SVIDS_SH) | PD_VDM_STRUCTURED |
			((uint32_t)(pd.rev == PD_REV_30 ? VDM_VER_20 : 0u) << PD_VDM_VER_SH) |
			((uint32_t)MODE_FIRST << PD_VDM_POS_SH) | PD_VDM_ATTENTION;
		pd.out.obj[1] = dp_status();
		(void)send(PD_DATA_VDM, VDM_N_ONE);
		/* a lost Attention is told again after the soft reset, a displaced one at once */
		pd.att = true;
		return PD_ACT_SEND;
	}
	return PD_ACT_NONE;
}

const struct pd_msg XDATA *pd_sink_out(void)
{
	return &pd.out;
}

uint8_t pd_sink_state(void)
{
	return pd.st;
}

uint8_t pd_sink_dp(uint8_t XDATA *pin) BANKED
{
	if (pin != 0)
		*pin = pd.dp == PD_DP_CONFIGURED ? pd.pin : 0u;
	return pd.dp;
}

uint8_t pd_sink_rev(void)
{
	return pd.rev;
}

uint8_t pd_sink_hpd_told(void) BANKED
{
	/* an Attention in flight: the source knows the level before it until its result */
	if (pd.tx_wait && pd.att) {
		if (pd.att_told)
			return 1u;
		return 0u;
	}
	if (pd.hpd_told)
		return 1u;
	return 0u;
}
