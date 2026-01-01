// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the 0x35 / 0x37 share of svc/svc_ddcci.c (spec/ddcci/README.md "Silma's share rule"
 * and "EDID read") over a fake slave and a 1 ms clock: the windows of an idle share, the EDID read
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
#define X_HDMI_HR   0x1000u
static volatile uint8_t st_blk[256];

#include "svc/svc_ddcci.c"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PERIOD        200u /* ms: one window per this time */
#define EDID_TO_DDC   14u  /* ms from the end of ddcutil's EDID read to its first 0x37 transfer */
#define DDC_TRIES     3u   /* ms: all its tries */

struct svc_in_timing svc_in;
uint8_t XDATA dbgslave_ci_sub;
uint8_t XDATA dbgslave_ci_buf[DBGSLAVE_CI_DEPTH];

static uint16_t now;
static int timer;      /* ms to the service's event */
static bool ci;        /* the slave answers at 0x37 */
static bool edid;      /* the chip's EDID read flag */
static bool open35;    /* a 0x35 command is open: the switch is refused */
static uint8_t polled; /* the next return of dbgslave_ci_poll() */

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
}

#if SILMA_DEBUG
uint8_t svc_set_cut_poll(void)
{
	return SET_ARM_STEPS; /* the bench has taken the read arm */
}
#endif

static uint8_t store[SV_COUNT]; /* the settings store */
static unsigned int set_puts;

uint8_t svc_set_get(uint8_t index)
{
	return store[index];
}

uint8_t svc_set_put(uint8_t index, uint8_t value, uint8_t src)
{
	EXPECT(src == SV_SRC_DDC, "source %u", src);
	set_puts++;
	if (value > sv_max[index])
		return E_ARG;
	store[index] = value;
	return E_OK;
}

/* one millisecond; @traffic: a 0x35 transfer in it */
static void ms1(bool traffic)
{
	now++;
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
	svc_ddcci_run(EV_START);
}

static void idle_share(void)
{
	unsigned int i;
	unsigned int in_ci = 0u;

	boot(0u);
	for (i = 0u; i < 10u * PERIOD; i++) {
		ms1(false);
		in_ci += ci ? 1u : 0u;
	}
	EXPECT(in_ci >= 480u && in_ci <= 560u, "an idle share is in CI %u of 2000 ms", in_ci);
}

/* ddcutil: one EDID read, then 3 ms of tries, at every phase of the idle share */
static void ddcutil(void)
{
	unsigned int at;
	unsigned int i;
	unsigned int hit = 0u;

	for (at = 1u; at <= 2u * PERIOD; at++) {
		boot((uint16_t)(0xFF00u + at)); /* the 16-bit clock wraps in some of them */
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
	boot(0u);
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
	static const uint16_t bad[] = { 0x00u, 0x03u, 0x06u, 0x0Bu, 0xFFu, 0x0102u };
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
	/* a continuous value is still clamped to its maximum */
	ddcci.req.vcp = 0x12u;
	ddcci.req.value = 300u;
	set_vcp();
	EXPECT(store[SV_CONTRAST] == 100u && set_puts != 0u, "contrast 300: %u",
	       store[SV_CONTRAST]);
}

/*
 * VCP 0x62 and 0x8D (spec/ddcci/vcp.tsv image = audio): an image with the audio output reads and
 * sets Volume and Audio mute and lists the codes; another image answers unsupported, ignores a Set
 * and does not list them. A volume above 100 is never taken as 100
 */
static void audio_codes(void)
{
	static const char caps[] = SV_CAPS;
	bool listed = !!strstr(caps, " 62 8D(02 01) ");
	unsigned int v;

	boot(0u);
	EXPECT(listed == (SILMA_AUDIO_OUT != 0), "capabilities %s", caps);
	EXPECT(strstr(caps, " 14(02 05 04 08 01) ") && strstr(caps, " D6 DF)"), "capabilities %s",
	       caps);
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

int main(void)
{
	colour_preset();
	audio_codes();
	idle_share();
	ddcutil();
	request_after();
	dbg_first();
	open_write();
	counters();
	return expect_summary("svc_ddcci");
}
