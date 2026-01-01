// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/pd: the USB PD sink and DP Alt Mode UFP_D answers against the message
 * sequence of a laptop that is a PD source and a DP Alt Mode DFP_D. The source's messages are the
 * ones of the emulator's scripted laptop (a USB PD 3.0 source with one 5 V 3 A object, discovery,
 * Enter Mode, DP Status Update, DP Configure for pin assignment C), header and objects as numbers.
 * Cases: the whole contract + mode entry with the exact answers, HPD by Attention, a Soft_Reset
 * from the source, a revision 2.0 source, repeats, refusals, the timers (capabilities, Accept,
 * power ready, Wait), failed transmissions, hard resets, NAKs, Exit Mode and detach; the board's
 * own description (revision 2.0, HPD a hold time after DP Configure) with the same 3.0 source.
 */
#include <stdio.h>
#include <string.h>
#include "tests/host/expect.h"
#include "lib/pd.h"

#define SNK_MA 500u
#define VID    0x1234u
#define PID    0x5678u
#define BCD    0x0100u

static uint16_t now;

static const struct pd_cfg cfg = {
	.snk_ma = SNK_MA,
	.vid = VID,
	.pid = PID,
	.bcd = BCD,
	.hpd_ms = 0u,
	.ama = 0u,
	.rev = PD_REV_30,
	.pins = PD_PIN_C | PD_PIN_D | PD_PIN_E,
};

/* as the board's: revision 2.0, the adapter object, the hold time */
#define HOLD_MS 135u
#define AMA     0x09u
static const struct pd_cfg cfg20 = {
	.snk_ma = SNK_MA,
	.vid = VID,
	.pid = PID,
	.bcd = BCD,
	.hpd_ms = HOLD_MS,
	.ama = AMA,
	.rev = PD_REV_20,
	.pins = PD_PIN_C | PD_PIN_D | PD_PIN_E,
};

static uint8_t rx(uint16_t hdr, uint32_t o0, uint32_t o1)
{
	struct pd_msg m;

	memset(&m, 0, sizeof(m));
	m.hdr = hdr;
	m.obj[0] = o0;
	m.obj[1] = o1;
	return pd_sink_rx(&m, now);
}

static const struct pd_msg *out(void)
{
	return pd_sink_out();
}

static unsigned int nobj(void)
{
	return (out()->hdr >> PD_HDR_NOBJ_SH) & PD_HDR_NOBJ_M;
}

/* the CRC acknowledgment of the last message came back */
static void sent(void)
{
	EXPECT(pd_sink_tx_done(PD_TX_OK, now) == PD_ACT_NONE, "tx ok: no further action");
}

/* the source's messages of the scripted laptop (PD 3.0, source, DFP), by id */
#define CAPS_HDR(id)  ((uint16_t)(0x11A1u | ((id) << PD_HDR_ID_SH)))
#define ACCEPT(id)    ((uint16_t)(0x01A3u | ((id) << PD_HDR_ID_SH)))
#define READY_HDR(id) ((uint16_t)(0x01A6u | ((id) << PD_HDR_ID_SH)))
#define CTRL(t, id)   ((uint16_t)(0x01A0u | (t) | ((id) << PD_HDR_ID_SH)))
#define VDM1(id)      ((uint16_t)(0x116Fu | ((id) << PD_HDR_ID_SH)))
#define VDM2(id)      ((uint16_t)(0x216Fu | ((id) << PD_HDR_ID_SH)))
#define PDO_5V_3A     0x0601912Cul
#define DISC_ID_REQ   0xFF008001ul
#define SVIDS_REQ     0xFF008002ul
#define MODES_REQ     0xFF018003ul
#define ENTER_REQ     0xFF018104ul
#define EXIT_REQ      0xFF018105ul
#define STATUS_REQ    0xFF018110ul
#define CONFIG_REQ    0xFF018111ul
#define DFP_D_CONN    0x00000001ul
#define CONFIG_PIN_C  0x00000406ul
#define CONFIG_PIN_D  0x00000806ul
#define CONFIG_PIN_A  0x00000106ul
#define CONFIG_USB    0x00000000ul

/* contract: caps -> Request -> Accept -> power ready; returns the next source id */
static unsigned int contract(uint16_t caps_hdr)
{
	unsigned int id = (caps_hdr >> PD_HDR_ID_SH) & PD_HDR_ID_M;

	EXPECT(rx(caps_hdr, PDO_5V_3A, 0u) == PD_ACT_SEND, "caps -> send");
	EXPECT((out()->hdr & PD_HDR_TYPE_M) == PD_DATA_REQUEST && nobj() == 1u, "a Request");
	sent();
	EXPECT(pd_sink_state() == PD_ST_WAIT_ACC, "wait for Accept");
	now += 3u;
	EXPECT(rx(ACCEPT((id + 1u) & PD_HDR_ID_M), 0u, 0u) == PD_ACT_NONE, "Accept");
	EXPECT(pd_sink_state() == PD_ST_WAIT_RDY, "wait for power ready");
	now += 30u;
	EXPECT(rx(READY_HDR((id + 2u) & PD_HDR_ID_M), 0u, 0u) == PD_ACT_NONE, "power ready");
	EXPECT(pd_sink_state() == PD_ST_READY, "contract");
	return (id + 3u) & PD_HDR_ID_M;
}

/* discovery + Enter + Status + Configure pin C as the scripted laptop does it */
static unsigned int enter_dp(unsigned int id)
{
	uint8_t pin = 0xFFu;

#define NEXT_ID(k) ((id + (k)) & PD_HDR_ID_M)
	EXPECT(rx(VDM1(NEXT_ID(0u)), DISC_ID_REQ, 0u) == PD_ACT_SEND, "identity answered");
	sent();
	EXPECT(rx(VDM1(NEXT_ID(1u)), SVIDS_REQ, 0u) == PD_ACT_SEND, "SVIDs answered");
	sent();
	EXPECT(rx(VDM1(NEXT_ID(2u)), MODES_REQ, 0u) == PD_ACT_SEND, "modes answered");
	sent();
	EXPECT(rx(VDM1(NEXT_ID(3u)), ENTER_REQ, 0u) == PD_ACT_SEND, "enter answered");
	sent();
	EXPECT(rx(VDM2(NEXT_ID(4u)), STATUS_REQ, DFP_D_CONN) == PD_ACT_SEND, "status answered");
	sent();
	EXPECT(rx(VDM2(NEXT_ID(5u)), CONFIG_REQ, CONFIG_PIN_C) == PD_ACT_SEND,
	       "configure answered");
#undef NEXT_ID
	EXPECT(out()->obj[0] == 0xFF018151ul, "configure ACK %08lX", (unsigned long)out()->obj[0]);
	sent();
	EXPECT(pd_sink_dp(&pin) == PD_DP_CONFIGURED && pin == PD_PIN_C, "configured, pin C");
	return (id + 6u) & PD_HDR_ID_M;
}

static void start(void)
{
	now = 2120u;
	pd_sink_init(&cfg);
	pd_sink_hpd(false, false);
	EXPECT(pd_sink_state() == PD_ST_DETACHED, "detached after init");
	pd_sink_attach(now);
	EXPECT(pd_sink_state() == PD_ST_WAIT_CAPS, "waiting for capabilities");
	now += 150u;
}

/* the laptop's sequence, exact answers */
static void replay(void)
{
	start();
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "caps -> Request");
	/* revision 3.0 (the source's), sink, UFP, id 0, one object */
	EXPECT(out()->hdr == 0x1082u, "Request header %04X", out()->hdr);
	/* object 1, no USB suspend, 500 mA operating and maximum */
	EXPECT(out()->obj[0] == 0x1100C832ul, "Request %08lX", (unsigned long)out()->obj[0]);
	EXPECT(pd_sink_rev() == PD_REV_30, "revision 3.0");
	sent();
	now += 3u;
	EXPECT(rx(ACCEPT(1u), 0u, 0u) == PD_ACT_NONE, "Accept");
	now += 30u;
	EXPECT(rx(READY_HDR(2u), 0u, 0u) == PD_ACT_NONE, "power ready");
	EXPECT(pd_sink_state() == PD_ST_READY, "explicit contract");
	now += 40u;

	EXPECT(rx(VDM1(3u), DISC_ID_REQ, 0u) == PD_ACT_SEND, "Discover Identity");
	EXPECT(out()->hdr == 0x528Fu, "identity header %04X", out()->hdr);
	EXPECT(out()->obj[0] == 0xFF008041ul && out()->obj[1] == (0x2C000000ul | VID) &&
		       out()->obj[2] == 0u && out()->obj[3] == ((uint32_t)PID << 16 | BCD) &&
		       out()->obj[4] == 0u,
	       "identity %08lX %08lX %08lX %08lX %08lX", (unsigned long)out()->obj[0],
	       (unsigned long)out()->obj[1], (unsigned long)out()->obj[2],
	       (unsigned long)out()->obj[3], (unsigned long)out()->obj[4]);
	sent();
	EXPECT(rx(VDM1(4u), SVIDS_REQ, 0u) == PD_ACT_SEND, "Discover SVIDs");
	EXPECT(nobj() == 2u && out()->obj[0] == 0xFF008042ul && out()->obj[1] == 0xFF010000ul,
	       "SVIDs %08lX", (unsigned long)out()->obj[1]);
	sent();
	EXPECT(rx(VDM1(5u), MODES_REQ, 0u) == PD_ACT_SEND, "Discover Modes");
	/* UFP_D, DP signalling, receptacle, UFP_D pins C + D + E */
	EXPECT(out()->obj[0] == 0xFF018043ul && out()->obj[1] == 0x001C0045ul, "mode %08lX",
	       (unsigned long)out()->obj[1]);
	sent();
	EXPECT(rx(VDM2(6u), STATUS_REQ, DFP_D_CONN) == PD_ACT_SEND, "status before enter");
	EXPECT((out()->obj[0] & 0xC0u) == 0x80u, "status before enter: NAK");
	sent();
	EXPECT(rx(VDM1(7u), ENTER_REQ, 0u) == PD_ACT_SEND, "Enter Mode");
	EXPECT(out()->obj[0] == 0xFF018144ul && nobj() == 1u, "enter ACK");
	EXPECT(pd_sink_dp(0) == PD_DP_ENTERED, "entered");
	sent();
	EXPECT(rx(VDM2(0u), STATUS_REQ, DFP_D_CONN) == PD_ACT_SEND, "DP Status Update");
	EXPECT(out()->obj[0] == 0xFF018150ul && out()->obj[1] == 0x0000000Aul, "status ACK %08lX",
	       (unsigned long)out()->obj[1]);
	sent();
	/* nothing to tell while not configured */
	pd_sink_hpd(true, false);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "no Attention before configure");
	EXPECT(rx(VDM2(1u), CONFIG_REQ, CONFIG_PIN_C) == PD_ACT_SEND, "DP Configure");
	EXPECT(out()->obj[0] == 0xFF018151ul && nobj() == 1u, "configure ACK");
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "no Attention while a send waits");
	sent();
	/* HPD rose after the status answer: Attention with the new level */
	EXPECT(pd_sink_poll(now, false) == PD_ACT_NONE, "no Attention without SinkTxOk");
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND, "Attention");
	/* the sink's ids so far: Request 0, answers 1-7: Attention id 0 */
	EXPECT(out()->hdr == 0x208Fu && out()->obj[0] == 0xFF01A106ul &&
		       out()->obj[1] == 0x0000008Aul,
	       "Attention %04X %08lX %08lX", out()->hdr, (unsigned long)out()->obj[0],
	       (unsigned long)out()->obj[1]);
	sent();
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "told once");
	/* an HPD interrupt */
	pd_sink_hpd(true, true);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && out()->obj[1] == 0x0000018Aul,
	       "HPD interrupt %08lX", (unsigned long)out()->obj[1]);
	sent();
	/* HPD low */
	pd_sink_hpd(false, false);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && out()->obj[1] == 0x0000000Aul,
	       "HPD low %08lX", (unsigned long)out()->obj[1]);
	sent();
	/* the message id wrapped from 7 to 0 */
	EXPECT(((out()->hdr >> PD_HDR_ID_SH) & PD_HDR_ID_M) == 2u, "id %u",
	       (out()->hdr >> PD_HDR_ID_SH) & PD_HDR_ID_M);
	/*
	 * Get_Sink_Cap: fixed supply (bits 31:30 = 0), unconstrained power (bit 27; bit 28 is
	 * "higher capability" and stays 0), 5 V in 50 mV steps (bits 19:10), 500 mA in 10 mA steps
	 */
	EXPECT(rx(CTRL(PD_CTRL_GET_SNK_CAP, 2u), 0u, 0u) == PD_ACT_SEND &&
		       (out()->hdr & PD_HDR_TYPE_M) == PD_DATA_SNK_CAP &&
		       out()->obj[0] == ((1ul << 27) | (5000ul / 50ul << 10) | SNK_MA / 10u),
	       "sink caps %08lX", (unsigned long)out()->obj[0]);
	sent();
	/* a repeated id in a contract is dropped; Not Supported from the source is not answered */
	EXPECT(rx(CTRL(PD_CTRL_GET_SNK_CAP, 2u), 0u, 0u) == PD_ACT_NONE, "repeat dropped");
	EXPECT(rx(CTRL(PD_CTRL_NOT_SUPPORTED, 3u), 0u, 0u) == PD_ACT_NONE,
	       "Not Supported not answered");
	/* the minor version bits of a request are not copied */
	EXPECT(rx(VDM1(4u), 0xFF009801ul, 0u) == PD_ACT_SEND && out()->obj[0] == 0xFF008041ul,
	       "minor version cleared %08lX", (unsigned long)out()->obj[0]);
	sent();
	/* DP Configure without its VDO */
	EXPECT(rx(VDM1(5u), CONFIG_REQ, 0u) == PD_ACT_SEND && out()->obj[0] == 0xFF018191ul &&
		       pd_sink_dp(0) == PD_DP_CONFIGURED,
	       "configure without VDO -> NAK, mode kept");
	sent();
	/* signalling 2 and up: the faster rates, which the mode of this sink does not offer */
	EXPECT(rx(VDM2(6u), CONFIG_REQ, 0x0000040Aul) == PD_ACT_SEND &&
		       out()->obj[0] == 0xFF018191ul,
	       "configure with signalling 2 -> NAK");
	sent();
	EXPECT(rx(VDM2(7u), CONFIG_REQ, 0x00000422ul) == PD_ACT_SEND &&
		       out()->obj[0] == 0xFF018191ul && pd_sink_dp(0) == PD_DP_CONFIGURED,
	       "configure with signalling 8 -> NAK, mode kept");
	sent();
}

/* one DP Configure of an entered mode: the answer and the pin assignment taken (0 = refused) */
static void config_case(uint32_t vdo, uint8_t want)
{
	unsigned int id;
	uint8_t pin = 0xFFu;
	uint8_t dp;

	start();
	id = enter_dp(contract(CAPS_HDR(0u)));
	/* back to USB: entered, not configured */
	EXPECT(rx(VDM2(id), CONFIG_REQ, 0ul) == PD_ACT_SEND, "back to USB");
	sent();
	EXPECT(rx(VDM2((id + 1u) & PD_HDR_ID_M), CONFIG_REQ, vdo) == PD_ACT_SEND, "answered");
	EXPECT(out()->obj[0] == (want != 0u ? 0xFF018151ul : 0xFF018191ul), "%08lX: answer %08lX",
	       (unsigned long)vdo, (unsigned long)out()->obj[0]);
	sent();
	dp = pd_sink_dp(&pin);
	EXPECT(dp == (want != 0u ? PD_DP_CONFIGURED : PD_DP_ENTERED) && pin == want,
	       "%08lX: state %u, pin %02X", (unsigned long)vdo, dp, pin);
}

/*
 * The forms of DP Configure in the field: signalling 1, or 0 as Linux from 6.7 on sends it when its
 * kernel runs the port; the pin assignment in bits 15:8, or in bits 23:16 as old sources send it.
 */
static void configure_forms(void)
{
	config_case(0x00000406ul, PD_PIN_C);
	config_case(0x00000402ul, PD_PIN_C);
	config_case(0x00000802ul, PD_PIN_D);
	config_case(0x0000040Aul, 0u);
	config_case(0x00000412ul, 0u);
	config_case(0x0000043Eul, 0u);
	config_case(0x00040006ul, PD_PIN_C);
	config_case(0x00040002ul, PD_PIN_C);
	config_case(0x00100406ul, PD_PIN_C); /* bits 15:8 count when they are set */
	config_case(0x00040106ul, 0u);       /* a pin assignment the board does not offer */
	config_case(0x000C0006ul, 0u);       /* two at once */
	config_case(0x00000006ul, 0u);
	config_case(0x00000405ul, 0u); /* this port as DFP_D */
}

/*
 * pd_sink_hpd_told(): an Attention in flight counts as not told until its result, a lost one gives
 * the earlier level back (the DP receiver raises HPD after a retrain low only once it is 0)
 */
static void hpd_told(void)
{
	start();
	(void)enter_dp(contract(CAPS_HDR(0u)));
	EXPECT(pd_sink_hpd_told() == 0u, "%s", "nothing told yet");
	pd_sink_hpd(true, false);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && pd_sink_hpd_told() == 0u, "%s",
	       "high in flight: not told yet");
	sent();
	EXPECT(pd_sink_hpd_told() == 1u, "%s", "high told");
	pd_sink_hpd(false, false);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && pd_sink_hpd_told() == 1u, "%s",
	       "low in flight: the source still knows high");
	EXPECT(pd_sink_tx_done(PD_TX_LOST, now) == PD_ACT_SEND && pd_sink_hpd_told() == 1u, "%s",
	       "low lost (Soft_Reset sent): high again");

	start();
	(void)enter_dp(contract(CAPS_HDR(0u)));
	pd_sink_hpd(true, false);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND, "%s", "Attention high");
	sent();
	pd_sink_hpd(false, false);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND, "%s", "Attention low");
	sent();
	EXPECT(pd_sink_hpd_told() == 0u, "%s", "low went through: told");
}

/* a lost Attention: soft reset, and the HPD level is told again in the new contract */
static void attention_lost(void)
{
	unsigned int id;

	start();
	id = enter_dp(contract(CAPS_HDR(0u)));
	pd_sink_hpd(true, true);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && out()->obj[1] == 0x0000018Aul,
	       "Attention with IRQ");
	EXPECT(pd_sink_tx_done(PD_TX_LOST, now) == PD_ACT_SEND && out()->hdr == 0x008Du,
	       "lost: Soft_Reset");
	sent();
	EXPECT(rx(ACCEPT(0u), 0u, 0u) == PD_ACT_NONE && pd_sink_state() == PD_ST_WAIT_CAPS,
	       "soft reset done");
	EXPECT(rx(CAPS_HDR(1u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	sent();
	EXPECT(rx(ACCEPT(2u), 0u, 0u) == PD_ACT_NONE && rx(READY_HDR(3u), 0u, 0u) == PD_ACT_NONE,
	       "contract again");
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && out()->obj[1] == 0x0000018Aul,
	       "Attention again %08lX", (unsigned long)out()->obj[1]);
	sent();
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "told");
	(void)id;

	/* a lost Accept of the source's Soft_Reset: hard reset */
	EXPECT(rx(CTRL(PD_CTRL_SOFT_RESET, 0u), 0u, 0u) == PD_ACT_SEND, "Soft_Reset");
	EXPECT(pd_sink_tx_done(PD_TX_LOST, now) == PD_ACT_HARD_RESET, "Accept lost: hard reset");

	/* a Soft_Reset while the sink waits for Accept; an extended message outside a contract */
	pd_sink_vbus_back(now);
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	sent();
	EXPECT(rx(CTRL(PD_CTRL_SOFT_RESET, 0u), 0u, 0u) == PD_ACT_SEND &&
		       pd_sink_state() == PD_ST_WAIT_CAPS,
	       "Soft_Reset in the Accept wait");
	sent();
	EXPECT(rx((uint16_t)(0x91A1u | (1u << PD_HDR_ID_SH)), 0u, 0u) == PD_ACT_NONE,
	       "extended while waiting for caps: ignored");
}

/* the source restarts with Soft_Reset: Accept with id 0, the mode stays, a new contract */
static void soft_reset_rx(void)
{
	unsigned int id;
	uint8_t pin;

	start();
	id = contract(CAPS_HDR(0u));
	id = enter_dp(id);
	EXPECT(rx(CTRL(PD_CTRL_SOFT_RESET, 0u), 0u, 0u) == PD_ACT_SEND, "Soft_Reset");
	EXPECT(out()->hdr == 0x0083u, "Accept id 0 %04X", out()->hdr);
	sent();
	EXPECT(pd_sink_state() == PD_ST_WAIT_CAPS, "wait for capabilities");
	/* the source's next message has id 1; the sink's Request id 1 */
	EXPECT(rx(CAPS_HDR(1u), PDO_5V_3A, 0u) == PD_ACT_SEND &&
		       ((out()->hdr >> PD_HDR_ID_SH) & PD_HDR_ID_M) == 1u,
	       "Request id 1 %04X", out()->hdr);
	sent();
	EXPECT(rx(ACCEPT(2u), 0u, 0u) == PD_ACT_NONE && rx(READY_HDR(3u), 0u, 0u) == PD_ACT_NONE,
	       "new contract");
	EXPECT(pd_sink_state() == PD_ST_READY && pd_sink_dp(&pin) == PD_DP_CONFIGURED, "mode kept");
	(void)id;
}

/* a revision 2.0 source: answers in 2.0, Reject for what the sink does not take */
static void rev20(void)
{
	start();
	EXPECT(rx(0x1161u, PDO_5V_3A, 0u) == PD_ACT_SEND && out()->hdr == 0x1042u,
	       "2.0 Request %04X", out()->hdr);
	EXPECT(pd_sink_rev() == PD_REV_20, "revision 2.0");
	sent();
	EXPECT(rx(0x0363u, 0u, 0u) == PD_ACT_NONE && rx(0x0566u, 0u, 0u) == PD_ACT_NONE,
	       "2.0 contract");
	EXPECT(rx(0x0767u, 0u, 0u) == PD_ACT_SEND && out()->hdr == 0x0244u,
	       "Get_Source_Cap -> Reject %04X", out()->hdr);
	sent();
	EXPECT(rx(0x0969u, 0u, 0u) == PD_ACT_SEND && (out()->hdr & PD_HDR_TYPE_M) == PD_CTRL_REJECT,
	       "data role swap -> Reject");
	sent();
	/* an unstructured VDM is ignored in 2.0 */
	EXPECT(rx(0x1B6Fu, 0x12340000ul, 0u) == PD_ACT_NONE, "unstructured VDM ignored");
}

/* one Discover / Enter / DP request of a 3.0 source and the sink's answer header and objects */
static void ask(uint16_t hdr, uint32_t o0, uint32_t o1, uint16_t ahdr, uint32_t a0, uint32_t a1)
{
	EXPECT(rx(hdr, o0, o1) == PD_ACT_SEND && out()->hdr == ahdr && out()->obj[0] == a0 &&
		       (nobj() < 2u || out()->obj[1] == a1),
	       "answer to %08lX: %04X %08lX %08lX", (unsigned long)o0, out()->hdr,
	       (unsigned long)out()->obj[0], (unsigned long)out()->obj[1]);
	sent();
}

/*
 * A sink of revision 2.0 with a 3.0 source (its capabilities and structured VDM version 2.0): every
 * answer is in 2.0 with VDM version 1.0, HPD is low in the DP Status answers although the receiver
 * is ready, and the hold time after DP Configure the Attention tells high.
 */
static void sink20(void)
{
	now = 2120u;
	pd_sink_init(&cfg20);
	pd_sink_hpd(true, false);
	pd_sink_attach(now);
	EXPECT(pd_sink_rev() == PD_REV_20, "own revision 2.0 from the attach on");
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND && out()->hdr == 0x1042u &&
		       out()->obj[0] == 0x1100C832ul,
	       "Request in 2.0 %04X", out()->hdr);
	sent();
	EXPECT(rx(0x0363u, 0u, 0u) == PD_ACT_NONE && rx(0x0566u, 0u, 0u) == PD_ACT_NONE &&
		       pd_sink_state() == PD_ST_READY,
	       "2.0 contract");
	EXPECT(rx(0x176Fu, 0xFF00A001ul, 0u) == PD_ACT_SEND && out()->hdr == 0x524Fu &&
		       out()->obj[0] == 0xFF008041ul && out()->obj[4] == AMA,
	       "identity in 2.0: VDM version 1.0, the adapter object");
	sent();
	ask(0x196Fu, 0xFF00A002ul, 0u, 0x244Fu, 0xFF008042ul, 0xFF010000ul);
	ask(0x1B6Fu, 0xFF01A003ul, 0u, 0x264Fu, 0xFF018043ul, 0x001C0045ul);
	ask(0x1D6Fu, 0xFF01A104ul, 0u, 0x184Fu, 0xFF018144ul, 0u);
	ask(0x2F6Fu, 0xFF01A110ul, DFP_D_CONN, 0x2A4Fu, 0xFF018150ul, 0x0000000Aul);
	EXPECT(pd_sink_hpd_told() == 0u, "HPD low in the DP Status answer");
	ask(0x216Fu, 0xFF01A111ul, CONFIG_PIN_C, 0x1C4Fu, 0xFF018151ul, 0u);

	/* the hold time: no Attention, a DP Status request still reads low, an interrupt waits */
	EXPECT(pd_sink_poll(now, false) == PD_ACT_NONE, "the hold time starts");
	now += HOLD_MS - 1u;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "held");
	pd_sink_hpd(true, true);
	ask(0x236Fu, 0xFF01A110ul, DFP_D_CONN, 0x2E4Fu, 0xFF018150ul, 0x0000000Aul);
	now += 1u;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && out()->hdr == 0x204Fu &&
		       out()->obj[0] == 0xFF018106ul && out()->obj[1] == 0x0000018Aul,
	       "Attention high %04X %08lX %08lX", out()->hdr, (unsigned long)out()->obj[0],
	       (unsigned long)out()->obj[1]);
	sent();
	EXPECT(pd_sink_hpd_told() == 1u && pd_sink_poll(now, true) == PD_ACT_NONE, "told once");
	/* DP Status when configured and told: high; a second DP Configure holds nothing */
	ask(0x256Fu, 0xFF01A110ul, DFP_D_CONN, 0x224Fu, 0xFF018150ul, 0x0000008Aul);
	ask(0x276Fu, 0xFF01A111ul, CONFIG_PIN_C, 0x144Fu, 0xFF018151ul, 0u);
	pd_sink_hpd(false, false);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && out()->obj[1] == 0x0000000Aul,
	       "low told at once");
	sent();
	pd_sink_hpd(true, false);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && out()->obj[1] == 0x0000008Aul,
	       "high again at once");
	sent();

	/* back to USB and configured again: low for the source, high again after the hold time */
	ask(0x296Fu, 0xFF01A111ul, CONFIG_USB, 0x1A4Fu, 0xFF018151ul, 0u);
	EXPECT(pd_sink_hpd_told() == 0u && pd_sink_poll(now, true) == PD_ACT_NONE, "USB: low");
	ask(0x2B6Fu, 0xFF01A110ul, DFP_D_CONN, 0x2C4Fu, 0xFF018150ul, 0x0000000Aul);
	ask(0x2D6Fu, 0xFF01A111ul, CONFIG_PIN_C, 0x1E4Fu, 0xFF018151ul, 0u);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "held again");
	now += HOLD_MS;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && out()->obj[1] == 0x0000008Aul,
	       "high after the second configuration");
	sent();
	/* what the sink does not take: Reject in 2.0 */
	EXPECT(rx(0x0F67u, 0u, 0u) == PD_ACT_SEND && (out()->hdr & PD_HDR_TYPE_M) == PD_CTRL_REJECT,
	       "Get_Source_Cap -> Reject");
	sent();
	/* a detach during the hold time ends it */
	pd_sink_detach();
	EXPECT(pd_sink_hpd_told() == 0u && pd_sink_rev() == PD_REV_20, "detached");
}

/* refusals in 3.0, repeats, NAKs */
static void refusals(void)
{
	unsigned int id;

	start();
	id = contract(CAPS_HDR(0u));
	EXPECT(rx(CTRL(PD_CTRL_GET_SRC_CAP, id), 0u, 0u) == PD_ACT_SEND &&
		       (out()->hdr & PD_HDR_TYPE_M) == PD_CTRL_NOT_SUPPORTED,
	       "Get_Source_Cap -> Not Supported");
	sent();
	EXPECT(rx(CTRL(PD_CTRL_GET_SRC_CAP, id), 0u, 0u) == PD_ACT_NONE, "repeat id ignored");
	id++;
	EXPECT(rx(CTRL(PD_CTRL_PR_SWAP, id), 0u, 0u) == PD_ACT_SEND &&
		       (out()->hdr & PD_HDR_TYPE_M) == PD_CTRL_REJECT,
	       "power role swap -> Reject");
	sent();
	id++;
	EXPECT(rx(CTRL(PD_CTRL_PING, id), 0u, 0u) == PD_ACT_NONE, "Ping");
	id++;
	EXPECT(rx(VDM1(id), 0x12340000ul, 0u) == PD_ACT_SEND &&
		       (out()->hdr & PD_HDR_TYPE_M) == PD_CTRL_NOT_SUPPORTED,
	       "unstructured VDM -> Not Supported");
	sent();
	id++;
	EXPECT(rx(VDM1(id), 0x12348003ul, 0u) == PD_ACT_SEND && out()->obj[0] == 0x12348083ul,
	       "modes of another id -> NAK %08lX", (unsigned long)out()->obj[0]);
	sent();
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx(VDM1(id), 0xFF018204ul, 0u) == PD_ACT_SEND && out()->obj[0] == 0xFF018284ul,
	       "enter position 2 -> NAK");
	sent();
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx(VDM1(id), ENTER_REQ, 0u) == PD_ACT_SEND, "enter");
	sent();
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx(VDM2(id), CONFIG_REQ, CONFIG_PIN_A) == PD_ACT_SEND &&
		       out()->obj[0] == 0xFF018191ul && pd_sink_dp(0) == PD_DP_ENTERED,
	       "pin A not offered -> NAK");
	sent();
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx(VDM2(id), CONFIG_REQ, 0x00000C06ul) == PD_ACT_SEND &&
		       out()->obj[0] == 0xFF018191ul,
	       "two pins -> NAK");
	sent();
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx(VDM2(id), CONFIG_REQ, CONFIG_PIN_D) == PD_ACT_SEND &&
		       out()->obj[0] == 0xFF018151ul && pd_sink_dp(0) == PD_DP_CONFIGURED,
	       "pin D");
	sent();
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx(VDM2(id), CONFIG_REQ, 0x00001006ul) == PD_ACT_SEND &&
		       out()->obj[0] == 0xFF018151ul && pd_sink_dp(0) == PD_DP_CONFIGURED,
	       "pin E");
	sent();
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx(VDM2(id), CONFIG_REQ, CONFIG_USB) == PD_ACT_SEND &&
		       out()->obj[0] == 0xFF018151ul && pd_sink_dp(0) == PD_DP_ENTERED,
	       "back to USB");
	sent();
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx(VDM1(id), EXIT_REQ, 0u) == PD_ACT_SEND && out()->obj[0] == 0xFF018145ul &&
		       pd_sink_dp(0) == PD_DP_OFF,
	       "exit");
	sent();
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx(VDM1(id), EXIT_REQ, 0u) == PD_ACT_SEND && out()->obj[0] == 0xFF018185ul,
	       "exit when not entered -> NAK");
	sent();
	/* an extended message in 3.0 */
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx((uint16_t)(0x91A1u | (id << PD_HDR_ID_SH)), 0u, 0u) == PD_ACT_SEND &&
		       (out()->hdr & PD_HDR_TYPE_M) == PD_CTRL_NOT_SUPPORTED,
	       "extended -> Not Supported");
	sent();
	/* an Accept out of place in a contract: soft reset */
	id = (id + 1u) & PD_HDR_ID_M;
	EXPECT(rx(ACCEPT(id), 0u, 0u) == PD_ACT_SEND && out()->hdr == 0x008Du &&
		       pd_sink_state() == PD_ST_SOFT_RESET,
	       "stray Accept -> Soft_Reset %04X", out()->hdr);
	sent();
	EXPECT(rx(ACCEPT(0u), 0u, 0u) == PD_ACT_NONE && pd_sink_state() == PD_ST_WAIT_CAPS,
	       "soft reset accepted (id 0 after the reset)");
}

/* the timers and hard resets */
static void timers(void)
{
	unsigned int i;

	/* no capabilities: three hard resets, then power delivery is given up */
	now = 0u;
	pd_sink_init(&cfg);
	pd_sink_attach(now);
	for (i = 0u; i < 3u; i++) {
		now += 464u;
		EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "caps wait %u: not yet", i);
		now += 1u;
		EXPECT(pd_sink_poll(now, true) == PD_ACT_HARD_RESET, "caps wait %u: hard reset", i);
		EXPECT(pd_sink_state() == PD_ST_HARD_RESET, "hard reset state");
		now += 700u;
		pd_sink_vbus_back(now);
	}
	now += 465u;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE && pd_sink_state() == PD_ST_GIVEN_UP,
	       "given up");
	EXPECT(rx(CTRL(PD_CTRL_PING, 0u), 0u, 0u) == PD_ACT_NONE, "given up: nothing else");
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND && pd_sink_state() == PD_ST_WAIT_ACC,
	       "given up: capabilities sent on its own still taken");
	pd_sink_detach();
	pd_sink_attach(now);
	EXPECT(pd_sink_state() == PD_ST_WAIT_CAPS, "a new attach starts again");

	/* no Accept within 27 ms of the Request's CRC acknowledgment: hard reset */
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	now += 5u;
	sent();
	now += 26u;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "Accept wait: not yet");
	now += 1u;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_HARD_RESET, "no Accept: hard reset");

	/* Accept but no power ready within 500 ms: hard reset */
	pd_sink_vbus_back(now);
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	sent();
	EXPECT(rx(ACCEPT(1u), 0u, 0u) == PD_ACT_NONE, "Accept");
	now += 499u;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "power ready wait: not yet");
	now += 1u;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_HARD_RESET, "no power ready: hard reset");

	/* a message out of place during the transition: hard reset */
	pd_sink_vbus_back(now);
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	sent();
	EXPECT(rx(ACCEPT(1u), 0u, 0u) == PD_ACT_NONE, "Accept");
	EXPECT(rx(CTRL(PD_CTRL_GET_SNK_CAP, 2u), 0u, 0u) == PD_ACT_HARD_RESET,
	       "stray message in the transition: hard reset");

	/* the source's hard reset clears the mode; VBUS back: wait for capabilities */
	pd_sink_vbus_back(now);
	(void)contract(CAPS_HDR(0u));
	(void)enter_dp(3u);
	pd_sink_hard_reset_rx();
	EXPECT(pd_sink_state() == PD_ST_HARD_RESET && pd_sink_dp(0) == PD_DP_OFF,
	       "hard reset from the source");
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_NONE, "nothing until VBUS is back");
	pd_sink_vbus_back(now);
	EXPECT(pd_sink_state() == PD_ST_WAIT_CAPS, "VBUS back");

	/* Wait to a new Request in a contract: the contract stays, the Request again after 100 ms
	 */
	(void)contract(CAPS_HDR(0u));
	EXPECT(rx(CAPS_HDR(3u), PDO_5V_3A, 0u) == PD_ACT_SEND, "new caps: Request");
	sent();
	EXPECT(rx(CTRL(PD_CTRL_WAIT, 4u), 0u, 0u) == PD_ACT_NONE && pd_sink_state() == PD_ST_READY,
	       "Wait: contract stays");
	now += 99u;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "request wait: not yet");
	now += 1u;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND &&
		       (out()->hdr & PD_HDR_TYPE_M) == PD_DATA_REQUEST,
	       "Request again");
	sent();
	EXPECT(rx(CTRL(PD_CTRL_REJECT, 5u), 0u, 0u) == PD_ACT_NONE &&
		       pd_sink_state() == PD_ST_READY,
	       "Reject: contract stays");

	/* a Reject with no contract: back to waiting for capabilities */
	pd_sink_detach();
	pd_sink_attach(now);
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	sent();
	EXPECT(rx(CTRL(PD_CTRL_REJECT, 1u), 0u, 0u) == PD_ACT_NONE &&
		       pd_sink_state() == PD_ST_WAIT_CAPS,
	       "Reject without contract");
}

/* the source's message displaced ours: served, no reset, what has to be said is said again */
static void tx_displaced(void)
{
	unsigned int id;
	int i;

	start();
	id = enter_dp(contract(CAPS_HDR(0u)));
	pd_sink_hpd(true, true);
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && out()->obj[1] == 0x0000018Aul,
	       "Attention with IRQ");
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_NONE &&
		       pd_sink_state() == PD_ST_READY && pd_sink_hpd_told() == 0u,
	       "Attention displaced: still in the contract, nothing told");
	EXPECT(rx(CTRL(PD_CTRL_GET_SNK_CAP, id), 0u, 0u) == PD_ACT_SEND &&
		       (out()->hdr & PD_HDR_TYPE_M) == PD_DATA_SNK_CAP,
	       "the source's message is answered");
	sent();
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && out()->obj[1] == 0x0000018Aul,
	       "then the Attention again %08lX", (unsigned long)out()->obj[1]);
	sent();
	EXPECT(pd_sink_hpd_told() == 1u && pd_sink_poll(now, true) == PD_ACT_NONE, "told once");

	/* a VDM answer: after the source's message once more, the interrupt in it too */
	pd_sink_hpd(true, true);
	EXPECT(rx(VDM2((id + 1u) & PD_HDR_ID_M), STATUS_REQ, DFP_D_CONN) == PD_ACT_SEND &&
		       out()->obj[1] == 0x0000018Aul,
	       "status answer");
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_NONE, "displaced");
	EXPECT(rx(CTRL(PD_CTRL_GET_SNK_CAP, (id + 2u) & PD_HDR_ID_M), 0u, 0u) == PD_ACT_SEND,
	       "the source's message is answered");
	sent();
	EXPECT(pd_sink_poll(now, false) == PD_ACT_SEND && out()->obj[0] == 0xFF018150ul &&
		       out()->obj[1] == 0x0000018Aul,
	       "the status answer again %08lX %08lX", (unsigned long)out()->obj[0],
	       (unsigned long)out()->obj[1]);
	sent();
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "answered once");
	/* the source asks something else meanwhile: the old answer is dropped */
	EXPECT(rx(VDM1((id + 3u) & PD_HDR_ID_M), DISC_ID_REQ, 0u) == PD_ACT_SEND, "answer");
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_NONE, "displaced");
	EXPECT(rx(VDM1((id + 4u) & PD_HDR_ID_M), SVIDS_REQ, 0u) == PD_ACT_SEND &&
		       out()->obj[0] == 0xFF008042ul,
	       "a new request: its answer");
	sent();
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "the old answer dropped");
	/* any other answer is not repeated */
	EXPECT(rx(CTRL(PD_CTRL_GET_SNK_CAP, (id + 5u) & PD_HDR_ID_M), 0u, 0u) == PD_ACT_SEND,
	       "capabilities");
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_NONE &&
		       pd_sink_poll(now, true) == PD_ACT_NONE && pd_sink_state() == PD_ST_READY,
	       "displaced: dropped");

	/* the Request of new capabilities in a contract: sent again at the next poll */
	EXPECT(rx(CAPS_HDR((id + 6u) & PD_HDR_ID_M), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_NONE &&
		       pd_sink_state() == PD_ST_READY,
	       "Request displaced in a contract: the old one stands");
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND && pd_sink_state() == PD_ST_WAIT_ACC &&
		       (out()->hdr & PD_HDR_TYPE_M) == PD_DATA_REQUEST,
	       "Request again");

	/* without a contract the source waits for its first Request: the same, or an answer to new
	 * capabilities, or the source's Soft_Reset
	 */
	start();
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_NONE, "first Request displaced");
	EXPECT(rx(CTRL(PD_CTRL_GET_SNK_CAP, 1u), 0u, 0u) == PD_ACT_NONE, "not served without one");
	EXPECT(pd_sink_poll(now, false) == PD_ACT_SEND && pd_sink_state() == PD_ST_WAIT_ACC &&
		       (out()->hdr & PD_HDR_TYPE_M) == PD_DATA_REQUEST,
	       "Request again");
	start();
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_NONE, "displaced");
	(void)contract(CAPS_HDR(1u));
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "new capabilities: one Request");
	start();
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_NONE, "displaced");
	EXPECT(rx(CTRL(PD_CTRL_SOFT_RESET, 0u), 0u, 0u) == PD_ACT_SEND, "Soft_Reset");
	sent();
	EXPECT(pd_sink_poll(now, true) == PD_ACT_NONE, "the old Request dropped");

	/* again and again: the fourth time in a row is a failure */
	start();
	(void)enter_dp(contract(CAPS_HDR(0u)));
	pd_sink_hpd(true, false);
	for (i = 0; i < 3; i++) {
		EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND, "Attention %d", i);
		EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_NONE, "displaced %d", i);
	}
	EXPECT(pd_sink_poll(now, true) == PD_ACT_SEND, "Attention");
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_SEND && out()->hdr == 0x008Du,
	       "the fourth time: Soft_Reset");
	/* a displaced Soft_Reset, and a displaced Accept of the source's one */
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_HARD_RESET,
	       "Soft_Reset displaced: hard reset");
	start();
	(void)contract(CAPS_HDR(0u));
	EXPECT(rx(CTRL(PD_CTRL_SOFT_RESET, 0u), 0u, 0u) == PD_ACT_SEND, "Soft_Reset");
	EXPECT(pd_sink_tx_done(PD_TX_DISPLACED, now) == PD_ACT_HARD_RESET,
	       "its Accept displaced: hard reset");
}

/* failed transmissions: soft reset, then hard reset */
static void tx_fail(void)
{
	start();
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	EXPECT(pd_sink_tx_done(PD_TX_LOST, now) == PD_ACT_SEND && out()->hdr == 0x008Du,
	       "no CRC acknowledgment: Soft_Reset with id 0");
	EXPECT(pd_sink_tx_done(PD_TX_OK, now) == PD_ACT_NONE, "Soft_Reset sent");
	now += 27u;
	EXPECT(pd_sink_poll(now, true) == PD_ACT_HARD_RESET, "no Accept of the soft reset");

	pd_sink_vbus_back(now);
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_SEND, "Request");
	EXPECT(pd_sink_tx_done(PD_TX_LOST, now) == PD_ACT_SEND, "Soft_Reset");
	EXPECT(pd_sink_tx_done(PD_TX_LOST, now) == PD_ACT_HARD_RESET,
	       "Soft_Reset failed: hard reset");
	EXPECT(pd_sink_tx_done(PD_TX_OK, now) == PD_ACT_NONE, "no send waits");

	/* a smaller offer: capability mismatch, the offered current */
	pd_sink_vbus_back(now);
	EXPECT(rx(CAPS_HDR(0u), 0x0601901Eul, 0u) == PD_ACT_SEND && out()->obj[0] == 0x1500781Eul,
	       "300 mA offer: mismatch %08lX", (unsigned long)out()->obj[0]);
	/* a source object that is not a fixed supply is not taken */
	pd_sink_detach();
	pd_sink_attach(now);
	EXPECT(rx(CAPS_HDR(0u), 0xC0000000ul, 0u) == PD_ACT_NONE, "not a fixed supply");
	EXPECT(rx(0x01A1u | (1u << PD_HDR_ID_SH), 0u, 0u) == PD_ACT_NONE, "no object");
}

/* detach clears everything */
static void detach(void)
{
	uint8_t pin = 0xFFu;

	start();
	(void)enter_dp(contract(CAPS_HDR(0u)));
	pd_sink_hpd(true, false);
	pd_sink_detach();
	EXPECT(pd_sink_state() == PD_ST_DETACHED && pd_sink_dp(&pin) == PD_DP_OFF && pin == 0u,
	       "detached");
	EXPECT(rx(CAPS_HDR(0u), PDO_5V_3A, 0u) == PD_ACT_NONE && pd_sink_poll(now, true) == 0u,
	       "detached: no action");
}

int main(void)
{
	replay();
	soft_reset_rx();
	rev20();
	sink20();
	refusals();
	timers();
	tx_fail();
	tx_displaced();
	detach();
	configure_forms();
	hpd_told();
	attention_lost();
	return expect_summary("pd");
}
