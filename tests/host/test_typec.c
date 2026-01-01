// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the USB-C port driver ip/typec/typec.c with fake neighbours: a register array for
 * the CC logic, the PD block and the VBUS converter (every write logged), the chip's step table
 * players, the message layer (ip/typec/typec_pd.h) and the sink policy (lib/pd.h) as recorders
 * with scripted answers.
 * Cases: the set-up's own writes are the spec's non-table rows of seq/typec_setup.tsv in
 * file order (read from the spec at run time, the table ranges from seq/tables_dp.tsv);
 * nothing attached; attach on CC2 (the attach table with the pin, the spec's last attach writes,
 * the id counters, the policy); VBUS at the present level exactly is no VBUS; one transmit at a
 * time (no received message and no poll while one runs, its result reported once); the transmit
 * guard; a received Soft_Reset restarts the id counters before the policy sees it; the sink may
 * start a message only at the source's 3 A level at revision 3.0, always at 2.0, with the retry
 * count of 2.0; a received hard reset waits for VBUS to go and come back, and sets the blocks up
 * again when the state machine left the attached state; no VBUS within the wait: detached, VBUS
 * that never went counts as back; messages left in the FIFOs are dropped; a hard reset the policy
 * asks for after a failed transmit ends in the same wait, also when its result never shows; detach
 * when the state machine leaves the attached state. The fake converter keeps its result until the
 * valid flag is written 1, as the chip does: a cable plugged in or pulled
 * out after the first result is seen, no result is taken without its flag.
 *
 * The driver is included here with the register accesses redirected: reads go to fake_rd(),
 * every write to fake_wr() (REG8() is an rvalue here, so a write the redirection missed does not
 * compile).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hal/reg.h"
#include "tests/host/expect.h"

static uint8_t fake_rd(uint16_t a);
static void fake_wr(uint16_t a, uint8_t v);

#undef REG8
#define REG8(a) fake_rd((uint16_t)(a))
#undef reg_wr
#define reg_wr(a, v) fake_wr((uint16_t)(a), (uint8_t)(v))
#undef reg_clear
#define reg_clear(F)                                                                           \
	((void)F##_W1C_OK,                                                                     \
	 fake_wr(F##_REG,                                                                      \
		 (uint8_t)((F##_KEEP ? (uint8_t)(fake_rd(F##_REG) & F##_KEEP) : (uint8_t)0u) | \
			   F##_FIXED | F##_CLEAR)))

#include "ip/typec/typec.c"

const struct pd_cfg
	CODE board_pd_cfg = { 500u, 0u, 0u, 0u, 135u, 0x09u, PD_REV_20, PD_PIN_C | PD_PIN_E };

/* the fake register space and its write log */
#define LOG_MAX 256
static uint8_t mem[0x10000];
static uint16_t log_a[LOG_MAX];
static uint8_t log_v[LOG_MAX];
static int log_n;

/* the VBUS converter: the voltage of now as a code, held results, flag clears by the driver */
#define A_ADC_VALID TYPEC_ADC_VALID_REG
#define A_VBUS_HI   TYPEC_ADC_CH0_HI_REG
#define A_VBUS_LO   TYPEC_ADC_CH0_LO_REG
#define CH0_VALID   0x01u
static struct {
	unsigned int live;
	int clears;
	bool stopped; /* no new conversion */
} adc;

/* a conversion ends: its result is taken only when the channel's flag is clear */
static void adc_convert(void)
{
	if (adc.stopped || (mem[A_ADC_VALID] & CH0_VALID) != 0u)
		return;
	mem[A_VBUS_HI] = (uint8_t)(adc.live >> 2);
	mem[A_VBUS_LO] = (uint8_t)(adc.live & 3u);
	mem[A_ADC_VALID] |= CH0_VALID;
}

static uint8_t fake_rd(uint16_t a)
{
	return mem[a];
}

static void fake_wr(uint16_t a, uint8_t v)
{
	if (a == A_ADC_VALID) { /* write 1 to clear; not in the write log */
		EXPECT(v == CH0_VALID, "ADC flags: channel 0's alone is cleared (%02X)", v);
		mem[a] &= (uint8_t)~v;
		adc.clears++;
		return;
	}
	mem[a] = v;
	if (a >= TYPEC_ADC_CH0_ON_HI_REG && a <= TYPEC_ADC_CH0_OFF_LO_REG)
		return; /* the converter's comparators: compare_is(), not in the write log */
	if (log_n < LOG_MAX) {
		log_a[log_n] = a;
		log_v[log_n] = v;
	}
	log_n++;
}

/* both levels of the converter's comparators of channel 0 stand at this code */
static bool compare_is(unsigned int code)
{
	return mem[TYPEC_ADC_CH0_ON_HI_REG] == code >> 2 &&
	       mem[TYPEC_ADC_CH0_ON_LO_REG] == (code & 3u) &&
	       mem[TYPEC_ADC_CH0_OFF_HI_REG] == code >> 2 &&
	       mem[TYPEC_ADC_CH0_OFF_LO_REG] == (code & 3u);
}

/* the recorders */
static struct {
	int setup, trim, attach, detach, attach_cc1;
	int ids_reset, restart, tx, tx_hard, init, p_attach, p_detach, p_rx, p_hr_rx, p_vbus_back,
		p_poll;
	int p_tx_done, p_tx_ok;
	uint8_t tx_last;   /* the last result handed in */
	int ids_before_rx; /* the id reset count when the last message was handed in */
	bool may;          /* may_start of the last poll */
	uint8_t tx_res;    /* the next typec_pd_tx_result() */
	bool rx_ready;     /* typec_pd_rx() has a message */
	uint16_t rx_hdr;
	bool hr_rx;                         /* typec_pd_rx_hard_reset() */
	uint8_t act_poll, act_rx, act_done; /* the policy's answers */
	uint8_t rev;
	struct pd_msg out;
	uint8_t dp;    /* pd_sink_dp() */
	int lanes;     /* chip_dp_lanes() calls */
	int lanes_cc1; /* its orientation argument */
	int lanes_e;   /* its pin assignment argument */
	int offer;     /* dprx_lanes_offer() calls */
	uint8_t pin;   /* the configured pin assignment */
	bool rx_wait;  /* the receive PHY's power group is not up yet */
} f;

void chip_typec_setup(void) BANKED
{
	f.setup++;
}

uint8_t XDATA typec_vbus_on;

void typec_trim(void)
{
	typec_vbus_on = 161u;
	EXPECT(f.setup == f.trim + 1 && log_n == 0,
	       "trims: after the step table, before the flag clears and the arm");
	f.trim++;
}

void chip_typec_attach(uint8_t cc1) BANKED
{
	f.attach++;
	f.attach_cc1 = cc1;
}

void chip_typec_detach(void) BANKED
{
	f.detach++;
}

bool typec_pd_rx(struct pd_msg XDATA *m)
{
	if (!f.rx_ready)
		return false;
	f.rx_ready = false;
	m->hdr = f.rx_hdr;
	return true;
}

bool typec_pd_rx_hard_reset(void)
{
	bool r = f.hr_rx;

	f.hr_rx = false;
	return r;
}

void typec_pd_tx(const struct pd_msg XDATA *m)
{
	(void)m;
	f.tx++;
}

void typec_pd_tx_hard_reset(void)
{
	f.tx_hard++;
}

uint8_t typec_pd_tx_result(void)
{
	uint8_t r = f.tx_res;

	if (r != TYPEC_TX_BUSY)
		f.tx_res = TYPEC_TX_BUSY;
	return r;
}

void typec_pd_ids_reset(void)
{
	f.ids_reset++;
}

void typec_pd_restart(void)
{
	f.restart++;
}

void pd_sink_init(const struct pd_cfg CODE *cfg)
{
	(void)cfg;
	f.init++;
}

void pd_sink_attach(uint16_t now)
{
	(void)now;
	f.p_attach++;
}

void pd_sink_detach(void)
{
	f.p_detach++;
}

uint8_t pd_sink_rx(const struct pd_msg XDATA *m, uint16_t now)
{
	(void)m;
	(void)now;
	f.p_rx++;
	f.ids_before_rx = f.ids_reset;
	return f.act_rx;
}

uint8_t pd_sink_tx_done(uint8_t res, uint16_t now)
{
	(void)now;
	f.p_tx_done++;
	f.p_tx_ok += res == PD_TX_OK ? 1 : 0;
	f.tx_last = res;
	return f.act_done;
}

void pd_sink_hard_reset_rx(void)
{
	f.p_hr_rx++;
}

void pd_sink_vbus_back(uint16_t now)
{
	(void)now;
	f.p_vbus_back++;
}

uint8_t pd_sink_poll(uint16_t now, bool may_start)
{
	(void)now;
	f.p_poll++;
	f.may = may_start;
	return f.act_poll;
}

const struct pd_msg XDATA *pd_sink_out(void)
{
	return &f.out;
}

uint8_t pd_sink_rev(void)
{
	return f.rev;
}

uint8_t pd_sink_dp(uint8_t XDATA *pin)
{
	if (pin)
		*pin = f.pin;
	return f.dp;
}

bool chip_dp_rx_ready(void)
{
	return !f.rx_wait;
}

void chip_dp_lanes(uint8_t cc1, uint8_t pin) BANKED
{
	f.lanes++;
	f.lanes_cc1 = cc1;
	f.lanes_e = pin;
}

/* it reads what chip_dp_lanes() wrote, so it comes after it */
void dprx_lanes_offer(void) BANKED
{
	f.offer++;
	EXPECT(f.offer == f.lanes, "the lane count is offered after the lanes are set: %d, %d",
	       f.offer, f.lanes);
}

/* register addresses of the port (the P66 / P7F rows of the spec) */
#define A_FSM   TYPEC_CC_FSM_STATE_REG
#define A_LEVEL TYPEC_CC_LEVEL_REG
#define ST_SNK  0x03u /* attached sink, CC2 */
#define ST_NONE 0x01u /* unattached */
#define ST_SRC  0x06u /* attached source (the dual role with try-sink against a partner's Rd) */

/* the arm of the attach state machine, as the set-up wrote it (spec steps 124-134) */
#define ARM_N 11
static uint16_t arm_a[ARM_N];
static uint8_t arm_v[ARM_N];
#define CC1_BIT 0x80u

static uint16_t now;

/* the code of the converter from now on; the next pass() counts it twice (two results in a row) */
static bool vbus_new;
static void vbus(unsigned int code)
{
	vbus_new = adc.live != code;
	adc.live = code;
}

/* a pass of the main loop, milliseconds after the one before: a conversion fits in between */
static void pass_one(void)
{
	adc_convert();
	typec_pass(now);
}

/* the same; after a change of VBUS two of them, so the change counts */
static void pass(void)
{
	if (vbus_new) {
		vbus_new = false;
		pass_one();
	}
	pass_one();
}

/* the spec rows: a step range list "2-88,93-95,100" holds step s */
static bool in_ranges(const char *r, int s)
{
	while (*r) {
		char *e;
		long a = strtol(r, &e, 10), b = a;

		if (*e == '-')
			b = strtol(e + 1, &e, 10);
		if (s >= a && s <= b)
			return true;
		r = (*e == ',') ? e + 1 : e;
		if (e == r && *e != '\0' && *e != ',')
			break;
	}
	return false;
}

/* the steps of table t in seq/tables_dp.tsv */
static void table_steps(const char *t, char *out, size_t n)
{
	char ln[1024];
	FILE *fp = fopen("spec/chip/rl6492/seq/tables_dp.tsv", "r");

	out[0] = '\0';
	if (!fp)
		return;
	while (fgets(ln, sizeof(ln), fp)) {
		const char *name = strtok(ln, "\t"), *file = strtok(NULL, "\t"),
			   *steps = strtok(NULL, "\t");

		if (name && file && steps && strcmp(name, t) == 0) {
			snprintf(out, n, "%s", steps);
			break;
		}
	}
	fclose(fp);
}

static void test_setup(void)
{
	char ln[4096], steps[256];
	FILE *fp;
	int k = 0, bad = 0, rows = 0;

	memset(mem, 0, sizeof(mem));
	log_n = 0;
	typec_setup();
	EXPECT(f.setup == 1 && f.trim == 1 && f.init == 1,
	       "set-up: the table, the trims and the policy's set-up once");
	EXPECT(typec_state() == TYPEC_DETACHED, "set-up: detached");
	EXPECT(compare_is(161u), "set-up: the comparators at the present level");
	table_steps("typec_setup", steps, sizeof(steps));
	EXPECT(steps[0] != '\0', "set-up: table typec_setup in seq/tables_dp.tsv");
	fp = fopen("spec/chip/rl6492/seq/typec_setup.tsv", "r");
	EXPECT(fp, "set-up: seq/typec_setup.tsv readable (run from the tree root)");
	if (!fp)
		return;
	while (fgets(ln, sizeof(ln), fp)) {
		const char *step = strtok(ln, "\t"), *op = strtok(NULL, "\t"),
			   *tgt = strtok(NULL, "\t");
		const char *mask = strtok(NULL, "\t"), *val = strtok(NULL, "\t");
		const char *x;
		char *end_a, *end_v;
		unsigned int a, v;

		(void)mask;
		if (!step || !op || !tgt || !val || strcmp(op, "W") != 0)
			continue;
		if (in_ranges(steps, atoi(step)))
			continue;
		x = strchr(tgt, ':');
		if (!x)
			continue;
		a = (unsigned int)strtoul(x + 1, &end_a, 16);
		v = (unsigned int)strtoul(val, &end_v, 16);
		if (end_a == x + 1 || end_v == val)
			continue;
		rows++;
		if (k >= log_n || log_a[k] != a || log_v[k] != v) {
			printf("  set-up write %d: spec step %s %04X=%02X, driver %04X=%02X\n", k,
			       step, a, v, k < log_n ? log_a[k] : 0u, k < log_n ? log_v[k] : 0u);
			bad++;
		}
		k++;
	}
	fclose(fp);
	EXPECT(rows > 30 && bad == 0 && k == log_n,
	       "set-up: the driver's writes are the spec's C rows in order (%d rows, %d writes)",
	       rows, log_n);
	/* the arm: the last writes of the set-up (spec steps 124-134) */
	if (log_n >= ARM_N && log_n <= LOG_MAX) {
		memcpy(arm_a, &log_a[log_n - ARM_N], sizeof(arm_a));
		memcpy(arm_v, &log_v[log_n - ARM_N], sizeof(arm_v));
	}
	EXPECT(arm_a[0] == 0x6630u && arm_v[0] == 0x00u && arm_a[ARM_N - 1] == 0x6630u &&
		       arm_v[ARM_N - 1] == 0xEAu,
	       "set-up: the arm stops the state machine first and connects it last");
}

/* the state machine attached as the source: armed again after 90 ms, nothing else */
static void test_source_rearm(void)
{
	int a = f.attach;
	int bad = 0;
	int k;

	mem[A_FSM] = ST_NONE;
	vbus(0u);
	pass();
	log_n = 0;
	mem[A_FSM] = ST_SRC;
	pass();
	now = (uint16_t)(now + 89u);
	pass();
	EXPECT(log_n == 0 && typec_state() == TYPEC_DETACHED,
	       "source: no write for 89 ms (%d writes)", log_n);
	now = (uint16_t)(now + 1u);
	pass();
	for (k = 0; k < ARM_N; k++)
		if (k >= log_n || log_a[k] != arm_a[k] || log_v[k] != arm_v[k])
			bad++;
	EXPECT(log_n == ARM_N && bad == 0 && f.attach == a && typec_state() == TYPEC_DETACHED,
	       "source for 90 ms: armed again as at the set-up (%d writes, %d differ)", log_n, bad);
	/* the register still reads the source state (a fake): the next pass starts a new wait */
	log_n = 0;
	now = (uint16_t)(now + 1u);
	pass();
	now = (uint16_t)(now + 89u);
	pass();
	EXPECT(log_n == 0, "source again: the next arm waits its own 90 ms");
	now = (uint16_t)(now + 1u);
	pass();
	EXPECT(log_n == ARM_N, "source again: armed again");
	/* left the source state before the time: no arm */
	log_n = 0;
	pass();
	mem[A_FSM] = ST_NONE;
	now = (uint16_t)(now + 50u);
	pass();
	mem[A_FSM] = ST_SRC;
	now = (uint16_t)(now + 50u);
	pass();
	EXPECT(log_n == 0, "source, left, source again within 90 ms: no arm");
	/* across the millisecond clock's wrap */
	now = 65500u;
	mem[A_FSM] = ST_NONE;
	pass();
	mem[A_FSM] = ST_SRC;
	pass();
	log_n = 0;
	now = (uint16_t)(now + 90u);
	pass();
	EXPECT(log_n == ARM_N, "source across the clock wrap: armed after 90 ms");
	mem[A_FSM] = ST_NONE;
	pass();
	now = 1000u;
}

/* the arm in the log's first writes; role: the role byte it must have */
static bool armed(uint8_t role)
{
	int k;

	if (log_n != ARM_N)
		return false;
	for (k = 0; k < ARM_N; k++)
		if (log_a[k] != arm_a[k] ||
		    log_v[k] != (arm_a[k] == TYPEC_CC_FSM_CFG_REG ? role : arm_v[k]))
			return false;
	return true;
}

#define ROLE_DUAL 0xE8u
#define ROLE_SINK 0xA0u

/* VBUS up with no attach: sink only after 500 ms, dual role again when VBUS goes */
static void test_vbus_sink(void)
{
	mem[A_FSM] = ST_NONE;
	vbus(0u);
	pass();
	log_n = 0;
	vbus(214u);
	pass();
	now = (uint16_t)(now + 499u);
	mem[A_FSM] = 0x04u; /* the toggle goes on */
	pass();
	EXPECT(log_n == 0, "VBUS without an attach: no write for 499 ms (%d writes)", log_n);
	now = (uint16_t)(now + 1u);
	pass();
	EXPECT(armed(ROLE_SINK), "VBUS without an attach for 500 ms: armed as a sink only");
	log_n = 0;
	now = (uint16_t)(now + 5000u);
	pass();
	EXPECT(log_n == 0 && typec_state() == TYPEC_DETACHED, "sink only: stays while VBUS is up");
	vbus(0u);
	pass();
	EXPECT(armed(ROLE_DUAL), "sink only, VBUS gone: dual role again");
	log_n = 0;
	pass();
	EXPECT(log_n == 0, "VBUS gone: armed once");
	/* VBUS that goes before the time */
	vbus(214u);
	pass();
	now = (uint16_t)(now + 400u);
	pass();
	vbus(0u);
	pass();
	vbus(214u);
	now = (uint16_t)(now + 200u);
	pass();
	EXPECT(log_n == 0, "VBUS up twice, each under 500 ms: no arm");
	/* the source state in between restarts the wait */
	now = (uint16_t)(now + 400u);
	mem[A_FSM] = ST_SRC;
	pass();
	mem[A_FSM] = ST_NONE;
	pass();
	now = (uint16_t)(now + 400u);
	pass();
	EXPECT(log_n == 0, "the source state restarts the wait for VBUS");
	/* attached from the sink arm, then detached: the arm of the set-up */
	now = (uint16_t)(now + 100u);
	pass();
	EXPECT(armed(ROLE_SINK), "armed as a sink only again");
	mem[A_FSM] = ST_SNK;
	pass();
	EXPECT(typec_state() == TYPEC_ATTACHED, "attached from the sink only arm");
	log_n = 0;
	mem[A_FSM] = ST_NONE;
	vbus(0u);
	pass();
	EXPECT(typec_state() == TYPEC_DETACHED && armed(ROLE_DUAL),
	       "detached: armed again as at the set-up (%d writes)", log_n);
	log_n = 0;
	pass();
	EXPECT(log_n == 0, "detached: armed once");
	f.attach = 0;
	f.detach = 0;
	f.p_attach = 0;
	f.p_detach = 0;
	f.ids_reset = 0;
}

static void attach_cc2(void)
{
	mem[A_FSM] = ST_SNK;
	vbus(213u);
	f.rev = PD_REV_30;
	f.act_poll = PD_ACT_NONE;
	pass();
}

static void test_attach(void)
{
	int ids;

	mem[A_FSM] = ST_NONE;
	vbus(0u);
	pass();
	EXPECT(f.attach == 0 && typec_state() == TYPEC_DETACHED, "nothing attached: no attach");
	mem[A_FSM] = ST_SNK;
	pass();
	EXPECT(f.attach == 0, "attached without VBUS: no attach");
	vbus(161u);
	pass();
	EXPECT(f.attach == 0, "VBUS at the present level exactly: no attach");
	log_n = 0;
	ids = f.ids_reset;
	vbus(162u);
	pass();
	EXPECT(f.attach == 1 && f.attach_cc1 == 0, "attach on CC2: the attach table with CC2");
	EXPECT(log_n == 3 && log_a[0] == 0x6543u && log_v[0] == 0x88u && log_a[1] == 0x6634u &&
		       log_v[1] == 0x00u && log_a[2] == 0x65ECu && log_v[2] == 0x10u,
	       "attach: flags cleared with interrupts off, VBUS detection kept, 2 retries");
	EXPECT(f.ids_reset == ids + 1 && f.p_attach == 1 && typec_state() == TYPEC_ATTACHED,
	       "attach: id counters restarted, the policy attached");
	vbus(157u);
	pass();
	pass();
	EXPECT(f.detach == 0, "VBUS down to the gone level exactly: still attached");
	vbus(156u);
	pass();
	EXPECT(f.detach == 1 && f.p_detach == 1 && typec_state() == TYPEC_DETACHED,
	       "VBUS below the gone level: detached");
	mem[A_FSM] = ST_SNK | CC1_BIT;
	vbus(213u);
	pass();
	EXPECT(f.attach == 2 && f.attach_cc1 == 1, "attach on CC1: the attach table with CC1");
	mem[A_FSM] = ST_NONE;
	pass();
	EXPECT(f.detach == 2 && typec_state() == TYPEC_DETACHED, "state machine left: detached");
}

static void test_transmit(void)
{
	int rx, polls;

	attach_cc2();
	f.act_poll = PD_ACT_SEND;
	pass();
	EXPECT(f.tx == 1, "poll asks to send: one transmit");
	f.act_poll = PD_ACT_NONE;
	f.rx_ready = true;
	f.rx_hdr = 0x1161u;
	rx = f.p_rx;
	polls = f.p_poll;
	f.tx_res = TYPEC_TX_BUSY;
	now += 2u;
	pass();
	EXPECT(f.p_rx == rx && f.p_poll == polls && f.tx == 1,
	       "transmit running: no message taken, no poll, no second start");
	f.tx_res = TYPEC_TX_OK;
	now += 1u;
	pass();
	EXPECT(f.p_tx_done == 1 && f.p_tx_ok == 1, "result acknowledged: reported once as sent");
	EXPECT(f.p_rx == rx + 1, "then the waiting message is handed in");
	/* the guard */
	f.act_rx = PD_ACT_SEND;
	f.rx_ready = true;
	pass();
	f.act_rx = PD_ACT_NONE;
	EXPECT(f.tx == 2, "the answer to a message goes out");
	now += TX_GUARD_MS - 1u;
	pass();
	EXPECT(f.p_tx_done == 1, "no result before the guard: still waiting");
	now += 1u;
	pass();
	EXPECT(f.p_tx_done == 2 && f.p_tx_ok == 1 && f.tx_last == PD_TX_LOST,
	       "guard ran out: reported as not acknowledged");
	/* displaced by the source's message: reported, and the same pass hands the message in */
	f.act_poll = PD_ACT_SEND;
	pass();
	f.act_poll = PD_ACT_NONE;
	f.tx_res = TYPEC_TX_DISPLACED;
	f.rx_ready = true;
	rx = f.p_rx;
	pass();
	EXPECT(f.p_tx_done == 3 && f.tx_last == PD_TX_DISPLACED && f.p_rx == rx + 1,
	       "displaced: told apart from lost, the source's message follows");
	/* a received Soft_Reset */
	f.rx_ready = true;
	f.rx_hdr = PD_CTRL_SOFT_RESET;
	rx = f.ids_reset;
	pass();
	EXPECT(f.ids_before_rx == rx + 1, "Soft_Reset: id counters restarted before the policy");
	/* a Soft_Reset sent */
	f.out.hdr = PD_CTRL_SOFT_RESET;
	f.act_poll = PD_ACT_SEND;
	rx = f.ids_reset;
	pass();
	f.act_poll = PD_ACT_NONE;
	EXPECT(f.ids_reset == rx + 1, "Soft_Reset sent: id counters restarted");
	f.out.hdr = 0u;
	f.tx_res = TYPEC_TX_OK;
	pass();
}

/* typec_talks(): an attach, a message, a hard reset, and a second after the last of them */
static void test_talks(void)
{
	mem[A_FSM] = ST_NONE;
	pass();
	EXPECT(typec_talks() == 0u, "nothing attached: quiet");
	attach_cc2();
	EXPECT(typec_talks() == 1u, "attached: the source's first message is due");
	now += TALK_MS - 1u;
	pass();
	EXPECT(typec_talks() == 1u, "a second not over");
	f.rx_ready = true;
	f.rx_hdr = 0x1161u;
	pass();
	now += TALK_MS - 1u;
	pass();
	EXPECT(typec_talks() == 1u, "a message: a second from there");
	now += 1u;
	pass();
	EXPECT(typec_talks() == 0u, "then quiet");
	f.rx_ready = true;
	pass();
	EXPECT(typec_talks() == 1u, "the next message");
	mem[A_FSM] = ST_NONE;
	pass();
	EXPECT(typec_talks() == 0u, "detached: quiet at once");
	attach_cc2();
	now += TALK_MS;
	pass();
	f.hr_rx = true;
	pass();
	now += 2u * TALK_MS;
	pass();
	EXPECT(typec_state() == TYPEC_HARD_RESET && typec_talks() == 1u,
	       "the whole wait after a hard reset counts");
	mem[A_FSM] = ST_NONE;
	vbus(0u);
	now += HR_VBUS_MS;
	pass();
	pass();
}

static void test_may_start(void)
{
	attach_cc2();
	mem[A_LEVEL] = 0x0Fu; /* CC2 at the 3 A code */
	pass();
	EXPECT(f.may, "revision 3.0, CC2 at the 3 A level: may start");
	mem[A_LEVEL] = 0xF7u; /* only CC1 at 3 A */
	pass();
	EXPECT(!f.may, "revision 3.0, CC2 at 1.5 A: may not start");
	mem[A_LEVEL] = 0x71u; /* CC2 at the default level, CC1 at 1.5 A */
	pass();
	EXPECT(f.may, "revision 3.0, CC2 at the default level: may start");
	mem[A_LEVEL] = 0x03u; /* the default level over the second comparator */
	pass();
	EXPECT(f.may, "revision 3.0, CC2 at the default level, code 3: may start");
	log_n = 0;
	f.rev = PD_REV_20;
	pass();
	EXPECT(f.may, "revision 2.0: may start");
	EXPECT(log_n == 1 && log_a[0] == 0x65ECu && log_v[0] == 0x18u,
	       "revision 2.0: three retries written once");
	pass();
	EXPECT(log_n == 1, "retry count not written again");
	mem[A_FSM] = ST_NONE; /* detach, then attach on CC1 at revision 3.0 */
	vbus(0u);
	pass();
	mem[A_FSM] = ST_SNK | CC1_BIT;
	vbus(213u);
	f.rev = PD_REV_30;
	mem[A_LEVEL] = 0x70u; /* CC1 at 1.5 A */
	pass();
	pass();
	EXPECT(!f.may, "revision 3.0, CC1 at 1.5 A: may not start");
	mem[A_LEVEL] = 0x07u; /* CC1 open (code 0), CC2 at 1.5 A */
	pass();
	EXPECT(f.may, "revision 3.0, CC1 at code 0: may start");
	mem[A_FSM] = ST_NONE; /* back to the state the next test starts from: CC2, revision 2.0 */
	vbus(0u);
	pass();
	attach_cc2();
	f.rev = PD_REV_20;
	pass();
}

static void test_hard_reset(void)
{
	int a;
	int d;
	int rx;

	attach_cc2();
	f.hr_rx = true;
	pass();
	EXPECT(f.p_hr_rx == 1 && typec_state() == TYPEC_HARD_RESET, "hard reset seen: waiting");
	EXPECT(f.restart == 1, "the PD block starts over");
	pass();
	EXPECT(f.p_vbus_back == 0, "VBUS still up: not back yet");
	vbus(0u);
	now += 300u;
	pass();
	vbus(213u);
	a = f.attach;
	now += 700u;
	pass();
	EXPECT(f.p_vbus_back == 1 && f.attach == a && typec_state() == TYPEC_ATTACHED,
	       "VBUS gone and back, still attached: the policy goes on, no new set-up");
	f.hr_rx = true;
	pass();
	vbus(0u);
	mem[A_FSM] = ST_NONE;
	pass();
	mem[A_FSM] = ST_SNK;
	vbus(213u);
	pass();
	EXPECT(f.p_vbus_back == 2 && f.attach == a + 1,
	       "state machine left in the gap: set up again");
	f.hr_rx = true;
	pass();
	vbus(0u);
	a = f.detach;
	now += HR_VBUS_MS - 1u;
	pass();
	EXPECT(f.detach == a, "no VBUS yet: still waiting");
	now += 1u;
	pass();
	EXPECT(f.detach == a + 1 && typec_state() == TYPEC_DETACHED,
	       "no VBUS within the wait: detached");
	d = f.detach;
	/* the policy's own hard reset, after the transmit in flight */
	vbus(213u);
	pass();
	f.act_poll = PD_ACT_SEND;
	pass();
	f.act_poll = PD_ACT_NONE;
	f.act_done = PD_ACT_HARD_RESET;
	f.tx_res = TYPEC_TX_FAIL;
	a = f.p_hr_rx;
	pass();
	f.act_done = PD_ACT_NONE;
	EXPECT(f.tx_hard == 1, "hard reset asked after a failed transmit: signalling started");
	f.tx_res = TYPEC_TX_HARD_RESET;
	pass();
	EXPECT(typec_state() == TYPEC_HARD_RESET && f.p_hr_rx == a,
	       "hard reset sent: waiting for VBUS, not reported as received");
	/* the source ignores it: VBUS never goes; a message left from before is dropped */
	f.rx_ready = true;
	a = f.p_rx;
	now += HR_VBUS_MS - 1u;
	pass();
	EXPECT(typec_state() == TYPEC_HARD_RESET && f.p_vbus_back == 2,
	       "VBUS steady: still waiting");
	now += 1u;
	pass();
	EXPECT(typec_state() == TYPEC_ATTACHED && f.p_vbus_back == 3 && f.detach == d,
	       "VBUS steady to the end of the wait: counted as back, not detached");
	EXPECT(!f.rx_ready && f.p_rx == a, "the message from before the hard reset dropped");
	/* the source keeps VBUS and starts over: its capabilities end the wait, nothing else does
	 */
	f.hr_rx = true;
	f.rx_ready = true; /* from before the hard reset */
	f.rx_hdr = 0x11A1u;
	a = f.p_rx;
	pass();
	EXPECT(typec_state() == TYPEC_HARD_RESET && !f.rx_ready && f.p_rx == a,
	       "capabilities from before the hard reset dropped");
	now += 700u;
	f.rx_ready = true;
	f.rx_hdr = 0x116Fu; /* not capabilities */
	pass();
	EXPECT(typec_state() == TYPEC_HARD_RESET && !f.rx_ready && f.p_rx == a,
	       "another message: still waiting");
	f.rx_ready = true;
	f.rx_hdr = 0x11A1u;
	f.act_rx = PD_ACT_SEND;
	rx = f.tx;
	pass();
	f.act_rx = PD_ACT_NONE;
	EXPECT(typec_state() == TYPEC_ATTACHED && f.p_vbus_back == 4 && f.p_rx == a + 1 &&
		       f.tx == rx + 1,
	       "capabilities with VBUS up: back, handed in, the Request goes out in that pass");
	f.tx_res = TYPEC_TX_OK;
	pass();
	/* a hard reset whose result never shows */
	f.act_poll = PD_ACT_HARD_RESET;
	pass();
	f.act_poll = PD_ACT_NONE;
	EXPECT(f.tx_hard == 2, "hard reset asked by the poll: signalling started");
	now += TX_GUARD_MS - 1u;
	pass();
	EXPECT(typec_state() == TYPEC_ATTACHED, "no result before the guard: still sending");
	now += 1u;
	pass();
	EXPECT(typec_state() == TYPEC_HARD_RESET,
	       "guard ran out: counted as sent, waiting for VBUS");
}

/* the combo PHY's lanes: once per DP Alt Mode configuration, by the connected pin */
static void test_lanes(void)
{
	/* out of the hard reset wait of the test before: its end without VBUS is a detach */
	mem[A_FSM] = ST_NONE;
	vbus(0u);
	now += 3001u;
	pass();
	EXPECT(typec_state() == TYPEC_DETACHED, "lanes: starts detached");
	f.dp = PD_DP_OFF;
	f.lanes = 0;
	f.offer = 0;
	attach_cc2();
	pass();
	EXPECT(f.lanes == 0, "lanes: nothing configured, nothing written");
	f.dp = PD_DP_ENTERED;
	pass();
	EXPECT(f.lanes == 0, "lanes: mode entered but not configured, nothing written");
	f.dp = PD_DP_CONFIGURED;
	f.pin = PD_PIN_C;
	f.rx_wait = true;
	pass();
	EXPECT(f.lanes == 0, "lanes: the receive PHY is not powered yet, nothing written");
	f.rx_wait = false;
	pass();
	EXPECT(f.lanes == 1 && f.lanes_cc1 == 0 && f.lanes_e == CHIP_DP_PIN_C && f.offer == 1,
	       "lanes: configured on CC2, the flipped setting, pin assignment C");
	pass();
	pass();
	EXPECT(f.lanes == 1, "lanes: written once per configuration");
	f.dp = PD_DP_OFF;
	pass();
	f.dp = PD_DP_CONFIGURED;
	f.pin = PD_PIN_E;
	pass();
	EXPECT(f.lanes == 2 && f.lanes_e == CHIP_DP_PIN_E,
	       "lanes: a new configuration writes them again, pin assignment E");
	/* a second DP Configure with another assignment, the mode configured all the time */
	f.pin = PD_PIN_D;
	pass();
	pass();
	EXPECT(f.lanes == 3 && f.lanes_e == CHIP_DP_PIN_D && f.offer == 3,
	       "lanes: another pin assignment while configured writes them once more, D");
	/* the source's hard reset while configured: the mode ends, VBUS goes and comes back */
	f.hr_rx = true;
	f.dp = PD_DP_OFF;
	pass();
	EXPECT(typec_state() == TYPEC_HARD_RESET, "lanes: hard reset seen");
	vbus(0u);
	pass();
	vbus(213u);
	pass();
	EXPECT(typec_state() == TYPEC_ATTACHED, "lanes: VBUS back after the hard reset");
	pass();
	f.dp = PD_DP_CONFIGURED;
	pass();
	EXPECT(f.lanes == 4 && f.lanes_cc1 == 0,
	       "lanes: configured again after the hard reset, written again");
	f.dp = PD_DP_OFF;
	mem[A_FSM] = ST_NONE;
	pass();
	mem[A_FSM] = ST_SNK | CC1_BIT;
	pass();
	f.dp = PD_DP_CONFIGURED;
	pass();
	EXPECT(f.lanes == 5 && f.lanes_cc1 == 1, "lanes: replugged on CC1, the normal setting");
	mem[A_FSM] = ST_NONE;
	pass();
	pass();
	EXPECT(f.lanes == 5, "lanes: detached, nothing written");
	f.dp = PD_DP_OFF;
}

/* the converter's held results */
static void test_adc_hold(void)
{
	int a = f.attach;
	int d;
	int n;

	mem[A_FSM] = ST_NONE;
	vbus(0u);
	pass();
	pass();
	EXPECT(typec_state() == TYPEC_DETACHED, "held result: starts detached, port empty");
	/* plugged in right after a conversion: one pass sees the old result, the next the new */
	adc_convert();
	mem[A_FSM] = ST_SNK;
	vbus(213u);
	pass();
	EXPECT(f.attach == a, "held result: the pass after the plug still sees 0 V");
	pass();
	EXPECT(f.attach == a + 1 && typec_state() == TYPEC_ATTACHED,
	       "held result: a late plug attaches one pass later");
	/* no new result: the last one stays, its flag is not cleared again */
	adc.stopped = true;
	n = adc.clears;
	d = f.detach;
	mem[A_VBUS_HI] = 0u;
	mem[A_VBUS_LO] = 0u;
	pass();
	pass();
	EXPECT(adc.clears == n && f.detach == d && typec_state() == TYPEC_ATTACHED,
	       "flag not set: result registers not taken, no clear");
	adc.stopped = false;
	vbus(0u);
	pass();
	EXPECT(adc.clears == n + 2 && f.detach == d + 1 && typec_state() == TYPEC_DETACHED,
	       "VBUS gone with the state machine still attached: detached");
}

/* two levels, two results in a row, the chip's own levels */
static void test_vbus_levels(void)
{
	int i, d;

	mem[A_FSM] = ST_NONE;
	vbus(0u);
	pass();
	mem[A_FSM] = ST_SNK;
	for (i = 0; i < 6; i++) { /* every second result only: never two in a row */
		adc.live = (i & 1) != 0 ? 0u : 213u;
		pass_one();
		EXPECT(typec_state() == TYPEC_DETACHED, "one result of VBUS alone: no attach");
	}
	adc.live = 1023u; /* above a byte: still present */
	pass_one();
	EXPECT(typec_state() == TYPEC_DETACHED, "the first result above the level: no attach");
	adc.stopped = true;
	pass_one();
	pass_one();
	EXPECT(typec_state() == TYPEC_DETACHED, "the same result seen again does not count");
	adc.stopped = false;
	pass_one();
	EXPECT(typec_state() == TYPEC_ATTACHED, "the second result in a row: attached");
	d = f.detach;
	for (i = 0; i < 6; i++) {
		adc.live = (i & 1) != 0 ? 213u : 0u;
		pass_one();
	}
	EXPECT(f.detach == d, "single results below the level: no detach");
	for (i = 0; i < 20; i++) { /* between the levels */
		adc.live = 157u + (unsigned int)(i % 5);
		pass_one();
	}
	EXPECT(f.detach == d, "VBUS between the two levels: no detach");
	adc.live = 0u;
	pass_one();
	EXPECT(f.detach == d, "the first result of no VBUS: no detach");
	pass_one();
	EXPECT(f.detach == d + 1, "the second one: detached");
	/* the levels are the ones typec_trim() left */
	typec_vbus_on = 180u;
	vbus(180u);
	pass();
	EXPECT(typec_state() == TYPEC_DETACHED, "another chip's level exactly: no attach");
	vbus(181u);
	pass();
	EXPECT(typec_state() == TYPEC_ATTACHED, "another chip's level passed: attached");
	EXPECT(compare_is(176u), "attached: the comparators at the gone level");
	vbus(175u);
	pass();
	EXPECT(typec_state() == TYPEC_DETACHED, "below another chip's gone level: detached");
	EXPECT(compare_is(180u), "detached: the comparators at the present level again");
	typec_vbus_on = 161u;
}

int main(void)
{
	now = 1000u;
	test_setup();
	test_source_rearm();
	test_vbus_sink();
	test_attach();
	test_transmit();
	test_may_start();
	test_hard_reset();
	test_lanes();
	test_adc_hold();
	test_talks();
	test_vbus_levels();
	return expect_summary("test_typec");
}
