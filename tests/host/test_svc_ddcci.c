// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the 0x35 / 0x37 share of svc/svc_ddcci.c (spec/ddcci/README.md "Silma's share rule",
 * "No 0x35 host" and "EDID read") over a fake slave and a 1 ms clock: the windows of an idle share
 * with a 0x35 host in sight and without one, the EDID read
 * that opens CI for a host that tries for 3 ms only (ddcutil), the quiet time after it, and the
 * 0x35 traffic and open commands that put the switch off, a host write that never ends.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

/* as in test_svc_set.c: the SDCC objects of kernel/kshared.h, the state block with host padding */
#define SILMA_KERNEL_KSHARED_H
#define __at(a)
#define X_DDCCI_SVC 0x0000u
#define X_CALIB_SVC 0x1000u
static volatile uint8_t st_blk[256];

#include "svc/svc_ddcci.c"
#include "svc/svc_vcp.c"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PERIOD        200u /* ms: one window per this time */
#define EDID_TO_DDC   14u  /* ms from the end of ddcutil's EDID read to its first 0x37 transfer */
#define DDC_TRIES     3u   /* ms: all its tries */

struct svc_in_timing svc_in;
uint8_t XDATA dbgslave_ci_sub;
uint8_t XDATA dbgslave_ci_buf[DBGSLAVE_CI_DEPTH];

static uint16_t now;
static uint8_t in_st;  /* what the receiver service says of the input: MCCS_TIMING_* bits */
static int timer;      /* ms to the service's event */
static bool ci;        /* the slave answers at 0x37 */
static bool edid;      /* the chip's EDID read flag */
static bool open35;    /* a 0x35 command is open: the switch is refused */
static uint8_t polled; /* the next return of dbgslave_ci_poll() */
static bool scl;       /* the chip's SCL activity flag of the DDC */

bool dbgslave_bus_seen(void)
{
	bool was = scl;

	scl = false;
	return was;
}

uint8_t svc_hdmi_ddcci_state(void)
{
	return in_st;
}

uint16_t k_now16(void)
{
	return now;
}

void k_timer_start(uint8_t id, uint16_t ms)
{
	EXPECT(id == TMR_DDCCI, "timer %u", id);
	timer = ms;
}

uint8_t dbgslave_to_ci(void)
{
	if (open35)
		return E_BUSY;
	ci = true;
	return E_OK;
}

void dbgslave_to_dbg(void)
{
	ci = false;
}

bool dbgslave_edid_read(void)
{
	bool was = edid;

	edid = false;
	return was;
}

#if HDMI2_IMAGE
bool XDATA dbgslave_ci_far;
static unsigned int far_open;  /* ms the request at the second connector still takes */
static unsigned int far_reply; /* answers given there */
static bool first_only;        /* the switch to the second connector is off */

bool dbgslave_ci_far_busy(void)
{
	return dbgslave_ci_far && far_open != 0u;
}

void dbgslave_ci_first(bool on)
{
	first_only = on;
}

#ifdef SILMA_UPD
static bool session;            /* an update session is armed */
static bool upd_takes;          /* the message is the updater's */
static unsigned int upd_serves; /* messages offered to it */

void svc_upd_start(void)
{
}

void svc_upd_tick(void)
{
}

bool svc_upd_hold(void)
{
	return session;
}

bool svc_upd_serve(uint8_t n)
{
	(void)n;
	upd_serves++;
	return upd_takes;
}
#endif

#define FAR_MS()                    \
	do {                        \
		if (far_open != 0u) \
			far_open--; \
	} while (0)
#else
#define FAR_MS() ((void)0)
#endif

uint8_t dbgslave_ci_poll(void)
{
	uint8_t n = polled;

	EXPECT(ci, "%s", "the slave is polled at 0x37 only");
	polled = 0u;
	return n;
}

void dbgslave_ci_reply(const uint8_t XDATA *buf, uint8_t n)
{
	(void)buf;
	(void)n;
#if HDMI2_IMAGE
	far_reply += dbgslave_ci_far;
#endif
}

#if SILMA_DEBUG
uint8_t svc_set_cut_poll(void)
{
	return SET_ARM_STEPS; /* the bench has taken the read arm */
}
#endif

#if SILMA_CALIB
/* the calibration table (its own test: test_svc_calib.c) */
static uint8_t cal_ret = SVC_CALIB_NOT_MINE; /* the next return of svc_calib_serve() */
static unsigned int cal_serves;
static unsigned int cal_commits;
static unsigned int cal_ticks;
static uint8_t cal_table;

uint8_t svc_calib_table(void)
{
	return cal_table;
}

void svc_calib_start(void)
{
}

void svc_calib_tick(void)
{
	cal_ticks++;
}

uint8_t svc_calib_serve(void)
{
	cal_serves++;
	return cal_ret;
}

void svc_calib_commit(void)
{
	cal_commits++;
}
#endif

static uint8_t store[SV_COUNT]; /* the settings store */
static bool store_busy;         /* the log is not read yet */
static unsigned int set_puts;
static unsigned int user_writes; /* values the store took from the user colours on */

uint8_t svc_set_get(uint8_t index)
{
	return store[index];
}

uint8_t svc_set_put(uint8_t index, uint8_t value, uint8_t src)
{
	EXPECT(src == SV_SRC_DDC, "source %u", src);
	set_puts++;
	if (store_busy)
		return E_BUSY;
	if (value > sv_max[index] || value < sv_min[index])
		return E_ARG;
	user_writes += index >= SV_COLOUR_TEMP;
	if (SV_IS_USER(index))
		svc_vcp_user(store, index, value); /* as svc/svc_set.c */
	else
		store[index] = value;
	return E_OK;
}

#if HDMI2_IMAGE
/* svc/svc_hdmi.c: the connector in use and the select in force, which the service asks for */
uint8_t XDATA svc_hdmi_named;
uint8_t XDATA svc_hdmi_sel;
#define named     svc_hdmi_named
#define selected  svc_hdmi_sel
#define NO_SELECT 0xFFu

void k_post(uint8_t svc, uint8_t ev)
{
	EXPECT(svc == SVC_HDMI && ev == EV_RX_PORT, "event %u to service %u", ev, svc);
}
#elif !SILMA_HDMI_ONLY
static uint8_t named;         /* the input in use */
static unsigned int selected; /* the select asked for, NO_SELECT = none */
#define NO_SELECT 0x100u

uint8_t svc_input_named(void)
{
	return named;
}

void svc_input_select(uint8_t sel)
{
	selected = sel;
}
#endif

/* one millisecond; @traffic: a 0x35 transfer in it, answered or not */
static void ms1(bool traffic)
{
	now++;
	FAR_MS();
	scl |= traffic;
	if (traffic && !ci)
		st_blk[ST_INT1 + 1u]++;
	if (--timer == 0)
		svc_ddcci_run(EV_TIMER);
}

static void run(unsigned int ms)
{
	while (ms-- != 0u)
		ms1(false);
}

static void boot(uint16_t at)
{
	now = at;
	ci = false;
	edid = false;
	open35 = false;
	polled = 0u;
	scl = false;
	svc_ddcci_run(EV_START);
}

/*
 * a 0x35 host with a try every @step ms, until the slave answers it: the ms it took, 1001 = the
 * bench client has given up
 */
static unsigned int client35(unsigned int step)
{
	unsigned int t;

	for (t = 0u; t <= 1000u; t++) {
		bool hit = !ci;

		ms1(t % step == 0u);
		if (hit && t % step == 0u)
			return t;
	}
	return t;
}

/* a 0x35 transfer, then the share with a 0x35 host in sight */
static void boot_bench(uint16_t at)
{
	boot(at);
	run(12u);
	ms1(true);
}

static void idle_share(void)
{
	unsigned int i;
	unsigned int in_ci = 0u;

	boot_bench(0u);
	for (i = 0u; i < 10u * PERIOD; i++) {
		ms1(false);
		in_ci += ci ? 1u : 0u;
	}
	EXPECT(in_ci >= 480u && in_ci <= 560u, "an idle share is in CI %u of 2000 ms", in_ci);
}

/* no 0x35 host in sight and none that knocks: 0x37 always answers */
static void no_bench(void)
{
	unsigned int i;
	unsigned int in_ci = 0u;

	boot(0xFFF0u);
	run(50u);
	EXPECT(ci, "%s", "0x37 answers 50 ms after a boot");
	for (i = 0u; i < 100000u; i++) {
		/* one transfer to another address a second (HDCP), then one every 30 ms */
		ms1(i < 50000u ? i % 1000u == 7u : i % 30u == 0u);
		/* and a DDC/CI request now and then: its first clocks may come before its flag */
		if (i % 1709u == 0u)
			scl = true;
		if (i % 1709u == 5u)
			polled = DBGSLAVE_CI_READ;
		in_ci += ci ? 1u : 0u;
	}
	EXPECT(in_ci == 100000u, "0x37 answers %u of 100000 ms", in_ci);
	/*
	 * a write still open at any poll of a turn, a late one too, is served and has the quiet
	 * time (bl-358 2026-12-24: a request past 500 ms of the turn was cut)
	 */
	for (i = 10u; i < 780u; i++) {
		boot(0u);
		while (!ci)
			ms1(false);
		run(i);
		polled = DBGSLAVE_CI_AGAIN;
		run(8u);
		EXPECT(ci, "a write open %u ms into the turn is cut", i);
		polled = DBGSLAVE_CI_READ;
		run(480u);
		EXPECT(ci, "the request %u ms into the turn has no quiet time", i);
	}
	/* the end of a DDC/CI write cut by the switch enters INT1 once: no 0x35 host */
	boot(0u);
	run(1000u);
	for (i = 0u; ci && i < 1000u; i++)
		ms1(i % 10u == 0u);
	EXPECT(!ci, "%s", "a knock opens a look");
	ms1(true);
	run(60u);
	EXPECT(ci && ddcci.bench == 0u, "%s", "one INT1 entry at the switch is no 0x35 host");
	/* one 0x35 transfer in a look brings the 0x35 host's times back, for about 10 s */
	run(1000u);
	for (i = 0u; ci && i < 1000u; i++)
		ms1(i % 10u == 0u);
	run(16u);
	ms1(true);
	run(100u);
	EXPECT(!ci, "%s", "0x35 loses the slave 100 ms after its transfer");
	in_ci = 0u;
	for (i = 0u; i < 9000u; i++) {
		ms1(false);
		in_ci += ci ? 1u : 0u;
	}
	EXPECT(in_ci <= 2600u, "0x37 has %u of the 9000 ms after a 0x35 transfer", in_ci);
	run(3000u);
	in_ci = 0u;
	for (i = 0u; i < 5000u; i++) {
		ms1(false);
		in_ci += ci ? 1u : 0u;
	}
	EXPECT(in_ci == 5000u, "0x37 answers %u of 5000 ms after the 0x35 host left", in_ci);
}

/* the knock of a 0x35 host (rule "No 0x35 host"): how long it waits, and who else gets a look */
static void knock(void)
{
	unsigned int i;
	unsigned int t;
	unsigned int max = 0u;
	unsigned int in_ci = 0u;

	/* after silence, at every phase, with tries 2 to 15 ms apart */
	for (i = 0u; i < 28u * 14u; i++) {
		boot((uint16_t)(0xFC00u + i));
		run(1000u + i / 14u);
		t = client35(2u + i % 14u);
		if (t > max)
			max = t;
	}
	EXPECT(max <= 75u, "a 0x35 host waits %u ms", max);
	/* right after a DDC/CI request: the quiet time, not longer */
	for (i = 0u; i < 600u; i++) {
		boot(0u);
		run(1000u);
		polled = DBGSLAVE_CI_READ;
		run(1u + i);
		t = client35(10u);
		EXPECT(t + i <= 500u + 75u + (i > 500u ? i - 500u : 0u),
		       "a 0x35 host %u ms after a request waits %u ms", i, t);
		EXPECT(t + i >= 490u, "a 0x35 host %u ms after a request cuts its quiet time", i);
	}
	/* a host at another address that never stops: 0x37 has the slave as with a fixed look */
	boot(0u);
	run(1000u);
	for (i = 0u; i < 20000u; i++) {
		scl = true;
		ms1(false);
		in_ci += ci ? 1u : 0u;
	}
	EXPECT(in_ci >= 19000u && in_ci < 20000u, "other traffic: 0x37 answers %u of 20000 ms",
	       in_ci);
	/* and a 0x35 host beside it is answered within the bench client's time */
	for (i = 0u; i < 900u; i++) {
		boot(0u);
		for (t = 0u; t < 1500u + i; t++) {
			scl = true;
			ms1(false);
		}
		t = client35(10u);
		EXPECT(t <= 900u, "a 0x35 host beside other traffic waits %u ms", t);
	}
	/* a write whose STOP never comes: 0x35 is not locked out */
	boot(0u);
	run(1000u);
	for (i = 0u; ci && i < 1000u; i++) {
		polled = DBGSLAVE_CI_AGAIN;
		ms1(false);
	}
	polled = 0u;
	EXPECT(!ci && i <= 540u, "a write that never ends keeps 0x37 for %u ms", i);
}

/* ddcutil: one EDID read, then 3 ms of tries, at every phase of the idle share */
static void ddcutil(void)
{
	unsigned int at;
	unsigned int i;
	unsigned int hit = 0u;

	for (at = 1u; at <= 2u * PERIOD; at++) {
		boot_bench((uint16_t)(0xFF00u + at)); /* the 16-bit clock wraps in some of them */
		run(at);
		edid = true;
		run(EDID_TO_DDC);
		for (i = 0u; i < DDC_TRIES; i++) {
			EXPECT(ci, "EDID read at %u ms: 0x37 silent %u ms after it", at,
			       EDID_TO_DDC + i);
			ms1(false);
		}
		hit += ci ? 1u : 0u;
		/* no request came: back to 0x35 at the quiet time */
		run(500u - EDID_TO_DDC - DDC_TRIES - 10u);
		EXPECT(ci, "EDID read at %u ms: the quiet time is cut", at);
		run(25u);
		EXPECT(!ci, "EDID read at %u ms: 0x37 stays after the quiet time", at);
	}
	EXPECT(hit == 2u * PERIOD, "%u of %u runs meet 0x37", hit, 2u * PERIOD);
}

/* a request in the EDID turn moves the quiet time, as in every CI turn */
static void request_after(void)
{
	boot_bench(0u);
	run(20u);
	edid = true;
	run(300u);
	polled = DBGSLAVE_CI_READ;
	run(400u);
	EXPECT(ci, "%s", "a read at 300 ms holds 0x37 past 500 ms");
	run(120u);
	EXPECT(!ci, "%s", "0x35 is back 500 ms after the read");
}

static void dbg_first(void)
{
	unsigned int i;

	/* 0x35 traffic keeps the slave, the EDID read waits for the first free tick */
	boot(0u);
	for (i = 0u; i < 400u; i++) {
		if (i == 100u)
			edid = true;
		ms1(true);
		EXPECT(!ci, "0x35 traffic is cut at %u ms", i);
	}
	run(12u);
	EXPECT(ci, "%s", "the EDID read still opens 0x37 after the 0x35 traffic");
	/* an open 0x35 command refuses the switch; it is tried again */
	boot(0u);
	run(20u);
	open35 = true;
	edid = true;
	run(50u);
	EXPECT(!ci, "%s", "an open 0x35 command keeps the slave");
	open35 = false;
	run(6u);
	EXPECT(ci, "%s", "the switch comes when the command is done");
}

/*
 * a host write whose STOP does not come: polled every DBGSLAVE_CI_AGAIN_MS, it holds 0x37 past the
 * window and to the quiet time plus the grace time, not longer; one that ends in time is served
 */
static void open_write(void)
{
	unsigned int i;

	boot(0u);
	run(20u);
	edid = true;
	run(12u);
	EXPECT(ci, "%s", "the EDID read opens 0x37");
	for (i = 0u; i < 480u; i++) {
		polled = DBGSLAVE_CI_AGAIN;
		ms1(false);
	}
	EXPECT(ci, "%s", "an open write is cut before the quiet time");
	EXPECT(timer <= (int)DBGSLAVE_CI_AGAIN_MS, "an open write is polled again in %d ms", timer);
	for (i = 0u; i < 60u; i++) {
		if (ci)
			polled = DBGSLAVE_CI_AGAIN;
		ms1(false);
	}
	EXPECT(!ci, "%s", "a write that never ends keeps 0x37 past the grace time");
	polled = 0u;
	/* no EDID read: the first byte of a write in an idle window is enough to hold the turn */
	boot(0u);
	while (!ci)
		ms1(false);
	polled = DBGSLAVE_CI_AGAIN;
	run(100u);
	EXPECT(ci, "%s", "a write that began in the window is cut at its end");
}

/* the counters of the status block stop at their maximum, the mode clock at its cap */
static void counters(void)
{
	unsigned int i;

	boot(0u);
	open35 = true;
	ddcci.busy = UINT16_MAX - 1u;
	run(70000u); /* longer than the 16-bit clock */
	EXPECT(!ci && ddcci.busy == UINT16_MAX, "%u refused switches counted", ddcci.busy);
	EXPECT(ddcci.ms <= DDCCI_MS_CAP, "the mode clock reads %u ms", ddcci.ms);
	open35 = false;
	ddcci.windows = UINT16_MAX;
	for (i = 0u; i < 12u && !ci; i++)
		ms1(false);
	EXPECT(ci && ddcci.windows == UINT16_MAX, "%s", "the switch comes, its count stays");
}

/*
 * VCP 0x14 (spec/ddcci/vcp.tsv codes): the MCCS code of the stored preset and back; a code of no
 * preset changes nothing, also one that is a stored value or has the low byte of a code
 */
static void colour_preset(void)
{
	static const uint8_t code[] = { 0x02u, 0x05u, 0x04u, 0x08u, 0x01u };
	static const uint16_t bad[] = { 0x00u, 0x03u, 0x06u, 0x0Cu, 0xFFu, 0x0102u, 0x010Bu };
	unsigned int i;

	boot(0u);
	for (i = 0u; i < ARRAY_SIZE(code); i++) {
		ddcci.req.vcp = 0x14u;
		ddcci.req.value = code[i];
		set_vcp();
		EXPECT(store[SV_COLOUR] == i, "Set 0x14 %02X: preset %u, want %u", code[i],
		       store[SV_COLOUR], i);
		(void)get_vcp();
		EXPECT(ddcci.out[3] == 0u && ddcci.out[4] == 0x14u && ddcci.out[8] == 0u &&
			       ddcci.out[9] == code[i],
		       "Get 0x14 of preset %u: %02X", i, ddcci.out[9]);
	}
	for (i = 0u; i < ARRAY_SIZE(bad); i++) {
		store[SV_COLOUR] = 1u;
		ddcci.req.value = bad[i];
		set_vcp();
		EXPECT(store[SV_COLOUR] == 1u, "Set 0x14 %04X: preset %u, want no change", bad[i],
		       store[SV_COLOUR]);
	}
	/* 0B, the user colours: only in the images that have them */
	ddcci.req.value = 0x0Bu;
	set_vcp();
	(void)get_vcp();
	EXPECT(store[SV_COLOUR] == (SILMA_COLOUR_USER ? 5u : 1u) &&
		       ddcci.out[9] == (SILMA_COLOUR_USER ? 0x0Bu : 0x05u),
	       "Set 0x14 0B: preset %u, Get %02X", store[SV_COLOUR], ddcci.out[9]);
	store[SV_COLOUR] = 1u;
#if SILMA_CALIB
	/* 0C, the calibration table: only while there is one (without: in the list above) */
	cal_table = 2u;
	ddcci.req.value = 0x0Cu;
	set_vcp();
	(void)get_vcp();
	EXPECT(store[SV_COLOUR] == 6u && ddcci.out[9] == 0x0Cu, "Set 0x14 0C: preset %u, Get %02X",
	       store[SV_COLOUR], ddcci.out[9]);
	cal_table = 0u;
	store[SV_COLOUR] = 1u;
#endif
	/* a continuous value is still clamped to its maximum */
	ddcci.req.vcp = 0x12u;
	ddcci.req.value = 300u;
	set_vcp();
	EXPECT(store[SV_CONTRAST] == 100u && set_puts != 0u, "contrast 300: %u",
	       store[SV_CONTRAST]);
}

/*
 * VCP 0x60 (spec/ddcci/README.md "Input"): an image with HDMI as its one input lists it and
 * answers 11, whatever a host sets; an image with a second input (0F the DP receiver, 01 the analog
 * one) answers the input in use, and a Set of a code of its list asks for that select, nothing else
 * does
 */
#if SILMA_HDMI_ONLY
static void input_code(void)
{
	static const char caps[] = SV_CAPS;
	unsigned int v;

	boot(0u);
	EXPECT(!!strstr(caps, " 60(11) "), "capabilities %s", caps);
	for (v = 0u; v <= 0x111u; v++) {
		set_puts = 0u;
		ddcci.req.vcp = 0x60u;
		ddcci.req.value = (uint16_t)v;
		set_vcp();
		/* the store refuses what is above its maximum; only 11 is a value it holds */
		EXPECT(store[SV_INPUT] == 0u, "Set 0x60 %u: input %u", v, store[SV_INPUT]);
		(void)get_vcp();
		EXPECT(ddcci.out[4] == 0x60u && ddcci.out[3] == 0u && ddcci.out[8] == 0u &&
			       ddcci.out[9] == 0x11u,
		       "Get 0x60 after %u: rc %u, %02X", v, ddcci.out[3], ddcci.out[9]);
	}
}
#else
#if SILMA_THREE_IN
#define INPUT_CAPS " 60(11 0F 01) "
static const uint8_t codes[] = { 0x11u, 0x0Fu, 0x01u };
static const uint8_t selects[] = { SVC_INPUT_HDMI, SVC_INPUT_DP, SVC_INPUT_VGA };
#elif SILMA_VGA_IN
#define INPUT_CAPS " 60(11 01) "
static const uint8_t codes[] = { 0x11u, 0x01u };
static const uint8_t selects[] = { SVC_INPUT_HDMI, SVC_INPUT_VGA };
#elif HDMI2_IMAGE
#define INPUT_CAPS " 60(11 12) "
static const uint8_t codes[] = { 0x11u, 0x12u };
static const uint8_t selects[] = { SVC_INPUT_HDMI, SVC_INPUT_DP };
#else
#define INPUT_CAPS " 60(11 0F) "
static const uint8_t codes[] = { 0x11u, 0x0Fu };
static const uint8_t selects[] = { SVC_INPUT_HDMI, SVC_INPUT_DP };
#endif
#define INPUTS ((unsigned int)ARRAY_LEN(codes))

static void input_code(void)
{
	static const char caps[] = SV_CAPS;
	unsigned int v;
	unsigned int i;
	unsigned int want;

	boot(0u);
	EXPECT(!!strstr(caps, INPUT_CAPS), "capabilities %s", caps);
	set_puts = 0u;
	for (v = 0u; v <= 0xFFFFu; v++) {
		selected = NO_SELECT;
		ddcci.req.vcp = 0x60u;
		ddcci.req.value = (uint16_t)v;
		set_vcp();
		want = NO_SELECT;
		for (i = 0u; i < INPUTS; i++)
			if (v == codes[i])
				want = selects[i];
		EXPECT(selected == want, "Set 0x60 %04X: select %u", v, selected);
	}
	EXPECT(set_puts == 0u, "%s", "the store holds no input select");
	for (v = 0u; v < INPUTS; v++) {
		named = (uint8_t)v; /* SVC_NAMED_* is the place in the list */
		ddcci.req.vcp = 0x60u;
		(void)get_vcp();
		EXPECT(ddcci.out[4] == 0x60u && ddcci.out[3] == 0u && ddcci.out[7] == INPUTS - 1u &&
			       ddcci.out[8] == 0u && ddcci.out[9] == codes[v],
		       "Get 0x60, input %u in use: rc %u, %02X", v, ddcci.out[3], ddcci.out[9]);
	}
}
#endif

/*
 * VCP 0x62 and 0x8D (spec/ddcci/vcp.tsv image = audio): an image with the audio output reads and
 * sets Volume and Audio mute and lists the codes; another image answers unsupported, ignores a Set
 * and does not list them. A volume above 100 is never taken as 100
 */
static void audio_codes(void)
{
	static const char caps[] = SV_CAPS;
	bool listed = strstr(caps, " 62 ") && strstr(caps, " 8D(02 01) ");
	unsigned int v;

	boot(0u);
	EXPECT(listed == (SILMA_AUDIO_OUT != 0), "capabilities %s", caps);
	EXPECT(strstr(caps, SILMA_CALIB ? "08 0B 0C 10 12 14(02 05 04 08 01 0B 0C) 16 18 1A " :
			    SILMA_COLOUR_USER ? "08 0B 0C 10 12 14(02 05 04 08 01 0B) 16 18 1A " :
						"10 12 14(02 05 04 08 01) ") &&
		       !!strstr(caps, " 6C 6E 70 ") == (SILMA_COLOUR_USER != 0) &&
		       strstr(caps, " D6 DF)"),
	       "capabilities %s", caps);
	EXPECT(strstr(caps, SILMA_VGA_IN       ? "vcp(0E 1E 1F 20 30 3E 08 " :
			    SILMA_STATUS_CODES ? "vcp(E0 E1 E2 E3 E4 E5 E6 E7 E8 " :
			    SILMA_COLOUR_USER  ? "vcp(08 " :
						 "vcp(10 "),
	       "the codes of this image alone come first: %s", caps);
	store[SV_VOLUME] = 50u;
	store[SV_AUDIO_MUTE] = 0u;
	set_puts = 0u;
	for (v = 0u; v <= 300u; v++) {
		uint8_t was = store[SV_VOLUME];

		ddcci.req.vcp = 0x62u;
		ddcci.req.value = (uint16_t)v;
		set_vcp();
		EXPECT(store[SV_VOLUME] == (SILMA_AUDIO_OUT && v <= 100u ? v : was),
		       "Set 0x62 %u: volume %u", v, store[SV_VOLUME]);
		(void)get_vcp();
		EXPECT(ddcci.out[3] == (SILMA_AUDIO_OUT ? 0u : 1u) &&
			       (!SILMA_AUDIO_OUT ||
				(ddcci.out[7] == 100u && ddcci.out[9] == store[SV_VOLUME])),
		       "Get 0x62: rc %u, max %u, %u", ddcci.out[3], ddcci.out[7], ddcci.out[9]);
	}
	for (v = 0u; v <= 0x102u; v++) {
		uint8_t want = v == 1u ? 1u : v == 2u ? 0u : store[SV_AUDIO_MUTE];

		ddcci.req.vcp = 0x8Du;
		ddcci.req.value = (uint16_t)v;
		set_vcp();
		EXPECT(store[SV_AUDIO_MUTE] == (SILMA_AUDIO_OUT ? want : 0u),
		       "Set 0x8D %u: mute %u", v, store[SV_AUDIO_MUTE]);
		(void)get_vcp();
		EXPECT(ddcci.out[3] == (SILMA_AUDIO_OUT ? 0u : 1u) &&
			       (!SILMA_AUDIO_OUT ||
				ddcci.out[9] == (store[SV_AUDIO_MUTE] != 0u ? 1u : 2u)),
		       "Get 0x8D: rc %u, %u", ddcci.out[3], ddcci.out[9]);
		store[SV_AUDIO_MUTE] = (uint8_t)(SILMA_AUDIO_OUT ? v & 1u : 0u);
	}
	EXPECT(SILMA_AUDIO_OUT || set_puts == 0u, "%u values set without an audio output",
	       set_puts);
}

/* Get VCP: the value, -1 for an unsupported code; the maximum in *max */
static int get(uint8_t vcp, unsigned int *max)
{
	ddcci.req.vcp = vcp;
	(void)get_vcp();
	*max = ddcci.out[6] * 256u + ddcci.out[7];
	EXPECT((ddcci.out[8] == 0u || vcp == 0x72u) && ddcci.out[4] == vcp, "Get %02X", vcp);
	return ddcci.out[3] != 0u ? -1 : ddcci.out[8] * 256 + ddcci.out[9];
}

static void set(uint8_t vcp, uint16_t v)
{
	ddcci.req.vcp = vcp;
	ddcci.req.value = v;
	set_vcp();
}

/*
 * VCP 0x16 / 0x18 / 0x1A, 0x6C / 0x6E / 0x70, 0x0B / 0x0C and 0x08 (spec/ddcci/README.md "User
 * colours")
 */
static void user_colours(void)
{
#if SILMA_COLOUR_USER
	/* a value of 0x72 and the choice after it; 4 = not taken */
	static const uint16_t gamma_case[11][2] = {
		{ 0x6400u, 1u }, { 0x7800u, 2u }, { 0x8C00u, 3u }, { 0x0005u, 0u },
		{ 0x1205u, 0u }, { 0x0004u, 0u }, { 0x0104u, 4u }, { 0x6500u, 4u },
		{ 0x0000u, 4u }, { 0x6401u, 4u }, { 0x00FFu, 4u },
	};
#endif
	static const uint8_t code[6] = { 0x16u, 0x18u, 0x1Au, 0x6Cu, 0x6Eu, 0x70u };
	unsigned int i, max, p;

	store_busy = false;
	memcpy(store, sv_default, sizeof(store));
#if SILMA_COLOUR_USER
	/* gains of the presets: 255 less the part the preset takes (test_contrast.c) */
	static const uint8_t gain[5][3] = {
		{ 255u, 255u, 255u }, { 255u, 249u, 233u }, { 255u, 228u, 186u },
		{ 225u, 240u, 255u }, { 255u, 255u, 255u },
	};
	static const uint8_t temp[5] = { 45u, 35u, 20u, 63u, 35u };
	/* 5000, 9300, 6500 and 4000 K, the last by hand */
	static const uint8_t at[4] = { 20u, 63u, 35u, 10u };
	static const uint8_t cut[4][3] = {
		{ 0u, 27u, 69u }, { 30u, 15u, 0u }, { 0u, 6u, 22u }, { 0u, 48u, 110u }
	};

	for (p = 0u; p < 5u; p++) {
		store[SV_COLOUR] = (uint8_t)p;
		for (i = 0u; i < 6u; i++)
			EXPECT(get(code[i], &max) == (i < 3u ? (int)gain[p][i] : 128) &&
				       max == (i < 3u ? 255u : 254u),
			       "preset %u code %02X: %u of %u", p, code[i], ddcci.out[9], max);
		EXPECT(get(0x0Cu, &max) == temp[p] && max == 70u, "preset %u: temperature %u", p,
		       ddcci.out[9]);
	}
	EXPECT(get(0x0Bu, &max) == 100 && get(0x08u, &max) == -1, "%s",
	       "100 K a step; the restore cannot be read");
	/* one value changed: the others stay as the preset had them */
	for (p = 0u; p < 5u; p++) {
		store[SV_COLOUR] = (uint8_t)p;
		user_writes = 0u;
		set(0x18u, 100u);
		EXPECT(store[SV_COLOUR] == 5u && user_writes == 1u, "%s",
		       "a gain: the user colours");
		EXPECT(get(0x16u, &max) == gain[p][0] && get(0x18u, &max) == 100 &&
			       get(0x1Au, &max) == gain[p][2] && get(0x6Cu, &max) == 128 &&
			       get(0x0Cu, &max) == temp[p],
		       "preset %u: green changed alone", p);
	}
#if SILMA_CALIB
	/* so from the calibration table, as from Native */
	store[SV_COLOUR] = 6u;
	EXPECT(get(0x18u, &max) == 255 && get(0x0Cu, &max) == temp[0], "%s", "calibrated: no gain");
	set(0x18u, 100u);
	EXPECT(store[SV_COLOUR] == 5u && get(0x16u, &max) == 255 && get(0x18u, &max) == 100 &&
		       get(0x1Au, &max) == 255,
	       "%s", "calibrated: green changed alone");
#endif
	for (i = 0u; i < 6u; i++)
		for (p = 0u; p <= 300u; p++) {
			set(code[i], (uint16_t)p);
			EXPECT(get(code[i], &max) == (p > max ? (int)max : (int)p) &&
				       store[SV_GAIN_RED + i] == ddcci.out[9],
			       "code %02X value %u: %u", code[i], p, ddcci.out[9]);
		}
	/* the temperature: the gains follow, the black levels stay; 3000 to 3900 K count as 4000 K
	 */
	set(0x6Eu, 140u);
	for (p = 0u; p <= 80u; p++) {
		unsigned int want = p < 10u ? 10u : p > 70u ? 70u : p;

		set(0x0Cu, (uint16_t)p);
		EXPECT(get(0x0Cu, &max) == (int)want && get(0x6Eu, &max) == 140,
		       "temperature %u: %u", p, ddcci.out[9]);
		for (i = 0u; i < 4u; i++)
			if (want == at[i])
				EXPECT(store[SV_GAIN_RED] == 255u - cut[i][0] &&
					       store[SV_GAIN_GREEN] == 255u - cut[i][1] &&
					       store[SV_GAIN_BLUE] == 255u - cut[i][2],
				       "temperature %u: gains %u %u %u", p, store[SV_GAIN_RED],
				       store[SV_GAIN_GREEN], store[SV_GAIN_BLUE]);
	}
	/* the gamma: exact MCCS values only, whatever the preset, which stays */
	p = store[SV_COLOUR];
	EXPECT(get(0x72u, &max) == 0x0005 && max == 0u, "%s", "native: no gamma correction");
	for (i = 0u; i < 11u; i++) {
		store[SV_GAMMA] = 4u;
		EXPECT(get(0x72u, &max) == 0x7800, "%s", "the sRGB law reads as 2.2");
		user_writes = 0u;
		set(0x72u, gamma_case[i][0]);
		EXPECT(store[SV_GAMMA] == gamma_case[i][1] &&
			       user_writes == (gamma_case[i][1] != 4u) && store[SV_COLOUR] == p,
		       "gamma %04X: choice %u, %u writes", gamma_case[i][0], store[SV_GAMMA],
		       user_writes);
		if (gamma_case[i][1] != 4u && gamma_case[i][1] != 0u)
			EXPECT(get(0x72u, &max) == gamma_case[i][0], "%s", "reads back");
	}
	/* saturation and hue: 0 .. 100, 50 at first, whatever the preset, which stays */
	for (i = 0x8Au; i <= 0x90u; i += 6u) {
		unsigned int v, want;

		EXPECT(get((uint8_t)i, &max) == 50 && max == 100u, "%02X: the middle", i);
		for (v = 0u; v < 300u; v += 25u) {
			want = v > 100u ? 100u : v;
			user_writes = 0u;
			set((uint8_t)i, (uint16_t)v);
			EXPECT(get((uint8_t)i, &max) == (int)want && user_writes == 1u &&
				       store[SV_COLOUR] == p,
			       "%02X = %u", i, v);
		}
	}
	EXPECT(store[SV_SATURATION] == 100u && store[SV_HUE] == 100u, "%s", "both set");
	/* another preset and back by 0x14: the user colours are kept */
	set(0x14u, 0x08u);
	EXPECT(get(0x16u, &max) == 225, "%s", "Cool shows its own gains");
	set(0x14u, 0x0Bu);
	EXPECT(get(0x0Cu, &max) == 70 && get(0x6Eu, &max) == 140, "%s", "0B: the kept values");
	set(0x08u, 0u);
	EXPECT(store[SV_COLOUR] == 5u, "%s", "restore with 0: nothing");
	store[SV_GAMMA] = 3u;
	store[SV_INPUT_RANGE] = 2u;
	set(0x08u, 1u);
	EXPECT(store[SV_INPUT_RANGE] == 2u, "%s", "restore: the input range is no colour value");
	store[SV_INPUT_RANGE] = sv_default[SV_INPUT_RANGE];
	EXPECT(!memcmp(store, sv_default, sizeof(store)), "%s", "restore: every other default");
	EXPECT(store[SV_COLOUR] == sv_default[SV_COLOUR] && get(0x6Eu, &max) == 128, "%s",
	       "restore: the default preset");
	set(0x14u, 0x0Bu);
	for (i = 0u; i < 6u; i++)
		EXPECT(get(code[i], &max) == (i < 3u ? 255 : 128), "%s", "restored values");
	/* a store that is not loaded takes nothing, a read-only code neither */
	store[SV_COLOUR] = 2u;
	store_busy = true;
	user_writes = 0u;
	set(0x16u, 10u);
	EXPECT(user_writes == 0u && get(0x16u, &max) == 255, "%s", "store not loaded");
	store_busy = false;
	set(0x0Bu, 50u);
	set(0x99u, 50u);
	EXPECT(store[SV_COLOUR] == 2u && user_writes == 0u && get(0x99u, &max) == -1, "%s",
	       "other codes change nothing");
#else
	set_puts = 0u;
	for (i = 0u; i < 6u; i++) {
		set(code[i], 10u);
		EXPECT(get(code[i], &max) == -1 && max == 0u, "code %02X", code[i]);
	}
	for (p = 0x08u; p <= 0x0Cu; p++)
		set((uint8_t)p, 1u);
	set(0x72u, 0x6400u);
	EXPECT(set_puts == 0u && get(0x0Cu, &max) == -1 && get(0x72u, &max) == -1, "%s",
	       "an image without the user colours");
#endif
}

/*
 * the timing report (07) carries the source's sync signs, as the OSD polarity row: the measured
 * timing of an HDMI input has the DE-made syncs, both positive
 */
static void timing_signs(void)
{
	static const uint8_t want[] = { 0u, MCCS_TIMING_HSYNC_POS, MCCS_TIMING_VSYNC_POS,
					MCCS_TIMING_HSYNC_POS | MCCS_TIMING_VSYNC_POS };
	uint8_t src;
	uint8_t made;

	boot(0u);
	memset(&svc_in, 0, sizeof(svc_in));
	svc_in.t.h_total = 2200u;
	svc_in.t.v_total = 1125u;
	svc_in.t.pixel_khz = 148500u;
	for (src = 0u; src < ARRAY_SIZE(want); src++) {
		for (made = 0u; made < ARRAY_SIZE(want); made++) {
			svc_in.src_polarity = src; /* VIDEO_HSYNC_POSITIVE 1, VSYNC 2 */
			svc_in.t.polarity = made;
			(void)timing();
			EXPECT(ddcci.out[3] == want[src],
			       "source signs %u, measured %u: status %02X, want %02X", src, made,
			       ddcci.out[3], want[src]);
		}
	}
	EXPECT(ddcci.h == 6750u && ddcci.v == 6000u, "1080p60: %u, %u", ddcci.h, ddcci.v);
}

/*
 * the timing report without a picture: no rates of a source that is gone (svc_in keeps its last
 * timing, run 20261226T122642); a refused input is out of range, with the rates it has
 */
static void timing_none(void)
{
	static const uint8_t want[][2] = {
		/* state of the input, status byte (the signs come with the rates) */
		{ 0u, MCCS_TIMING_HSYNC_POS },
		{ MCCS_TIMING_UNSTABLE, MCCS_TIMING_UNSTABLE },
		{ MCCS_TIMING_OUT_OF_RANGE, MCCS_TIMING_OUT_OF_RANGE | MCCS_TIMING_HSYNC_POS },
		{ MCCS_TIMING_OUT_OF_RANGE | MCCS_TIMING_UNSTABLE,
		  MCCS_TIMING_OUT_OF_RANGE | MCCS_TIMING_UNSTABLE },
	};
	uint8_t i;

	boot(0u);
	memset(&svc_in, 0, sizeof(svc_in));
	svc_in.t.h_total = 2200u;
	svc_in.t.v_total = 1125u;
	svc_in.t.pixel_khz = 148500u;
	svc_in.src_polarity = VIDEO_HSYNC_POSITIVE;
	for (i = 0u; i < ARRAY_SIZE(want); i++) {
		bool rates = (want[i][0] & MCCS_TIMING_UNSTABLE) == 0u;

		in_st = want[i][0];
		(void)timing();
		EXPECT(ddcci.out[3] == want[i][1] && ddcci.h == (rates ? 6750u : 0u) &&
			       ddcci.v == (rates ? 6000u : 0u),
		       "state %02X: status %02X, %u, %u", in_st, ddcci.out[3], ddcci.h, ddcci.v);
	}
	in_st = 0u;
}

#if SILMA_CALIB
/* what goes to the calibration table: a whole table message, a save; nothing broken */
static void calib_messages(void)
{
	static const uint8_t save[] = { 0x81u, 0x0Cu, 0xB2u };
	static const uint8_t rd[] = { 0x84u, 0xE2u, 0x74u, 0u, 0u, 0x2Du };
	unsigned int drops;

	boot(0u);
	dbgslave_ci_sub = MCCS_HOST_SOURCE;
	drops = ddcci.drops;
	memcpy(dbgslave_ci_buf, save, sizeof(save));
	ddcci.n = sizeof(save);
	serve();
	EXPECT(cal_commits == 1u && cal_serves == 0u, "save: %u commits", cal_commits);
	memcpy(dbgslave_ci_buf, rd, sizeof(rd));
	ddcci.n = sizeof(rd);
	cal_ret = 12u;
	serve();
	EXPECT(cal_serves == 1u && ddcci.drops == drops, "table read: %u serves", cal_serves);
	cal_ret = SVC_CALIB_NOT_MINE;
	serve();
	EXPECT(cal_serves == 2u && ddcci.drops == drops + 1u, "%s", "a refused one is dropped");
	dbgslave_ci_buf[5] ^= 1u;
	serve();
	EXPECT(cal_serves == 2u && ddcci.drops == drops + 2u, "%s", "a bad checksum gets there");
	EXPECT(cal_ticks > 0u, "%s", "no tick");
}
#else
#define calib_messages() ((void)0)
#endif

/* a Set as the service gets it */
static void one(uint8_t vcp, uint16_t v)
{
	ddcci.req.op = MCCS_OP_SET_VCP;
	ddcci.req.vcp = vcp;
	ddcci.req.value = v;
	set_vcp();
}

#if SILMA_VGA_IN
/* the analog input's codes (svc/svc_vga.c has a test of its own): clock and phase */
static uint8_t analog[2] = { 50u, 31u }, analog_picture = 1u;

static int analog_code(uint8_t vcp)
{
	return vcp == VCP_CLOCK ? 0 : vcp == VCP_CLOCK_PHASE ? 1 : -1;
}

uint8_t svc_vga_max(uint8_t vcp)
{
	return analog_code(vcp) < 0 ? 0u : analog_code(vcp) != 0 ? 63u : 100u;
}

uint8_t svc_vga_get(uint8_t vcp)
{
	return analog_code(vcp) < 0 || !analog_picture ? SV_NONE : analog[analog_code(vcp)];
}

void svc_vga_put(uint8_t vcp, uint8_t v)
{
	analog[analog_code(vcp)] = v;
}

/* the codes are listed, a Set above the end is the end, a Get answers from the input */
static void analog_codes(void)
{
	static const char caps[] = SV_CAPS;

	boot(0u);
	EXPECT(!!strstr(caps, "vcp(0E 1E 1F 20 30 3E 08 "), "capabilities %s", caps);
	one(VCP_CLOCK, 54u);
	one(VCP_CLOCK_PHASE, 300u);
	EXPECT(analog[0] == 54u && analog[1] == 63u, "Set: %u %u", analog[0], analog[1]);
	ddcci.req.vcp = VCP_CLOCK_PHASE;
	EXPECT(get_vga() != 0u && ddcci.out[3] == 0u && ddcci.out[4] == 0x3Eu &&
		       ddcci.out[7] == 63u && ddcci.out[9] == 63u,
	       "Get: rc %u, max %u, %u", ddcci.out[3], ddcci.out[7], ddcci.out[9]);
	analog_picture = 0u;
	EXPECT(get_vga() == 0u, "no picture");
	(void)get_vcp();
	EXPECT(ddcci.out[3] == 1u, "then the code is not there: rc %u", ddcci.out[3]);
	analog_picture = 1u;
	ddcci.req.vcp = 0x10u;
	EXPECT(get_vga() == 0u, "another code goes its own way");
}
#endif

#if HDMI2_IMAGE
#define FAR_READ_MS 45u /* from the request to the read of its answer (DDC/CI 1.1: 40 and more) */
#define FAR_LAST_MS 50u /* a request with its answer */

static unsigned int far_at;   /* ms into the request; 0 = none */
static unsigned int far_nack; /* requests that met no answer at 0x37 */
static unsigned int far_cut;  /* requests that lost the slave before their answer was read */

/* a computer at the second connector that asks for the brightness every @period ms */
static void far_ms(unsigned int t, unsigned int period, bool traffic)
{
	static const uint8_t get10[] = { 0x82u, 0x01u, 0x10u, 0xACu };

	if (far_at == 0u && t % period == 0u) {
		if (ci) {
			far_at = 1u;
			far_open = FAR_LAST_MS;
			dbgslave_ci_far = true;
			polled = DBGSLAVE_CI_AGAIN;
		} else {
			far_nack++;
		}
	} else if (far_at != 0u) {
		far_cut += !ci;
		far_at++;
		if (far_at == 3u) {
			dbgslave_ci_sub = MCCS_HOST_SOURCE;
			memcpy(dbgslave_ci_buf, get10, sizeof(get10));
			polled = sizeof(get10);
		} else if (far_at == FAR_READ_MS) {
			polled = DBGSLAVE_CI_READ;
			far_open = 0u;
			far_at = 0u;
		}
	}
	ms1(traffic);
}

static void far_boot(void)
{
	boot(0u);
	far_at = 0u;
	far_open = 0u;
	far_nack = 0u;
	far_cut = 0u;
	far_reply = 0u;
	dbgslave_ci_far = false;
	polled = 0u;
}

/*
 * the host at the second connector (spec/ddcci/README.md "Second connector"): it is answered, and
 * a 0x35 host at the first one is not kept waiting by it, however often it asks
 */
static void far_connector(void)
{
	unsigned int i, t, in_ci, max = 0u;

	/* alone: every request is answered */
	far_boot();
	run(1000u);
	for (t = 0u; t < 20000u; t++)
		far_ms(t, 100u, false);
	EXPECT(far_reply == 200u && far_nack == 0u && far_cut == 0u,
	       "alone: %u answers, %u without, %u cut", far_reply, far_nack, far_cut);
	/* a 0x35 host comes, at every phase: the bench client's second is enough */
	for (i = 0u; i < 500u; i++) {
		far_boot();
		for (t = 0u; t < 1000u + i; t++)
			far_ms(t, 60u, false);
		for (in_ci = 0u; in_ci <= 1000u; in_ci++, t++) {
			if (!ci && in_ci % 10u == 0u)
				break;
			far_ms(t, 60u, in_ci % 10u == 0u);
		}
		if (in_ci > max)
			max = in_ci;
		EXPECT(far_cut == 0u, "%u requests are cut", far_cut);
	}
	EXPECT(max <= 200u, "a 0x35 host waits %u ms beside the second connector", max);
	/* a 0x35 host in sight that asks now and then: the turns stay short */
	far_boot();
	boot_bench(0u);
	in_ci = 0u;
	for (t = 0u; t < 9000u; t++) {
		far_ms(t, 60u, false);
		in_ci += ci ? 1u : 0u;
	}
	/* some 45 windows; a request of every 60 ms begins in most of them */
	EXPECT(in_ci <= 3900u && far_reply >= 30u && far_cut == 0u,
	       "0x37 has %u of 9000 ms, %u answers, %u cut", in_ci, far_reply, far_cut);
	/* the quiet time of a host at the first connector stands beside it */
	far_boot();
	run(1000u);
	polled = DBGSLAVE_CI_READ;
	run(6u);
	for (t = 1u; t < 480u; t++) {
		far_ms(t, 60u, t % 10u == 0u);
		EXPECT(ci, "the quiet time ends after %u ms", t);
	}
	dbgslave_ci_far = false;
}

#ifdef SILMA_UPD
/* an update message counts at the first connector only, and its session shuts the second one */
static void far_session(void)
{
	static const uint8_t msg[] = { 0x83u, 0xE2u, 0x55u, 0x01u, 0x0Au };
	unsigned int drops;

	far_boot();
	run(1000u);
	EXPECT(!first_only, "%s", "no session: both connectors are served");
	dbgslave_ci_sub = MCCS_HOST_SOURCE;
	memcpy(dbgslave_ci_buf, msg, sizeof(msg));
	drops = ddcci.drops;
	upd_serves = 0u;
	upd_takes = true;
	dbgslave_ci_far = true;
	polled = sizeof(msg);
	run(6u);
	EXPECT(upd_serves == 0u && ddcci.drops == drops + 1u && far_reply == 1u,
	       "second connector: %u offered, %u null messages", upd_serves, far_reply);
	dbgslave_ci_far = false;
	polled = sizeof(msg);
	run(6u);
	EXPECT(upd_serves == 1u && ddcci.drops == drops + 1u, "first one: %u offered", upd_serves);
	session = true;
	run(6u);
	EXPECT(first_only && ci, "%s", "a session: the first connector alone");
	session = false;
	run(6u);
	EXPECT(!first_only, "%s", "after it both again");
}
#else
#define far_session() ((void)0)
#endif
#endif

/*
 * a message between two ticks (EV_HOST, spec/ddcci/README.md "Fast messages"): served at once, the
 * tick stays where it was, and what counts ticks does not see it
 */
static void between_ticks(void)
{
	static const uint8_t set10[] = { 0x84u, 0x03u, 0x10u, 0x00u, 0x2Au, 0x82u };
	unsigned int i;
	int left;

	boot(0u);
	run(1000u);
	EXPECT(ci, "%s", "no 0x35 host: the slave is at 0x37");
	store[SV_BRIGHTNESS] = 100u;
	left = timer;
	dbgslave_ci_sub = MCCS_HOST_SOURCE;
	memcpy(dbgslave_ci_buf, set10, sizeof(set10));
	polled = sizeof(set10);
	svc_ddcci_run(EV_HOST);
	EXPECT(store[SV_BRIGHTNESS] == 42u && ddcci.reqs == 1u && timer == left,
	       "brightness %u, %u requests, %d ms to the tick", store[SV_BRIGHTNESS], ddcci.reqs,
	       timer);
	ddcci.held = 0u;
	for (i = 0u; i < 3u * DDCCI_KNOCK_TICKS; i++) {
		scl = true;
		svc_ddcci_run(EV_HOST);
	}
	EXPECT(ci && ddcci.knock == 0u, "a knock of %u without a tick", ddcci.knock);
	/* the turn ends at a tick, not with a message */
	ddcci.knock = DDCCI_KNOCK_TICKS;
	ddcci.still = 0u;
	ddcci.unused = 0u;
	ddcci.ms = DDCCI_ALONE_MS;
	svc_ddcci_run(EV_HOST);
	EXPECT(ci, "%s", "a message ended the turn");
	/* at 0x35 it is nobody's: the slave is not polled */
	boot_bench(0u);
	EXPECT(!ci, "%s", "a 0x35 host in sight");
	svc_ddcci_run(EV_HOST);
	EXPECT(!ci && ddcci.mode == SHARE_DBG, "%s", "the turn stays");
}

#if SILMA_STATUS_CODES
static uint8_t status_asked; /* the last code svc_mon_get() was asked for */

uint16_t svc_mon_get(uint8_t code)
{
	status_asked = code;
	return (uint16_t)(0xA500u + code);
}
#endif

/* E0 .. E8 are answered by svc/svc_mon.c, read only; an image without them has no such code */
static void status_codes(void)
{
	unsigned int c;

	boot(0u);
	set_puts = 0u;
	for (c = 0xDEu; c <= 0xEAu; c++) {
		bool ours = SILMA_STATUS_CODES != 0 && c >= 0xE0u && c <= 0xE8u;

		if (c == 0xDFu)
			continue; /* the version of MCCS */
		one((uint8_t)c, 1u);
		EXPECT(set_puts == 0u, "Set %02X", c);
		ddcci.req.op = MCCS_OP_GET_VCP;
		EXPECT(get_any() == 11u, "Get %02X: length", c);
		EXPECT(ddcci.out[3] == (ours ? 0u : 1u) && ddcci.out[4] == c, "Get %02X: rc %u", c,
		       ddcci.out[3]);
#if SILMA_STATUS_CODES
		if (ours)
			EXPECT(status_asked == c && ddcci.out[6] == 0xFFu &&
				       ddcci.out[7] == 0xFFu && ddcci.out[8] == 0xA5u &&
				       ddcci.out[9] == c,
			       "Get %02X: %02X%02X of %02X%02X", c, ddcci.out[8], ddcci.out[9],
			       ddcci.out[6], ddcci.out[7]);
#endif
	}
}

int main(void)
{
	status_codes();
#if HDMI2_IMAGE
	far_connector();
#endif
#if SILMA_VGA_IN
	analog_codes();
#endif
	timing_signs();
	timing_none();
	colour_preset();
	user_colours();
	input_code();
	audio_codes();
	idle_share();
	no_bench();
	knock();
	ddcutil();
	request_after();
	dbg_first();
	open_write();
	between_ticks();
	counters();
	calib_messages();
#if HDMI2_IMAGE
	far_session();
#endif
	return expect_summary("svc_ddcci");
}
