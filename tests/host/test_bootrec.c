// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Host test of the boot record rules (spec/debug_slave.md, "crt0 rules"). */
#include <string.h>
#include "lib/bootrec_calc.h"
#include "tests/host/expect.h"

static const uint8_t id_a[4] = { 0x11, 0x22, 0x33, 0x44 };
static const uint8_t id_b[4] = { 0x11, 0x22, 0x33, 0x45 };
static const uint8_t snap[CRT0_SNAP_LEN] = { 0x80, 0x00, 1, 2, 3, 4, 0x81, 0x88, 0x04, 0x19 };

/* one reset: set the flags the previous boot left, seal, decide */
static uint8_t boot(uint8_t *r, uint8_t set_flags, const uint8_t *id)
{
	r[BR_FLAGS] |= set_flags;
	rec_seal(r);
	return bootrec_decide(r, id, snap);
}

int main(void)
{
	uint8_t r[REC_SIZE];
	int i;

	/* garbage: cold boot */
	memset(r, 0x5A, sizeof(r));
	EXPECT(bootrec_decide(r, id_a, snap) == 0, "cold boot is not safe");
	EXPECT(r[BR_MAGIC0] == 'S' && r[BR_MAGIC1] == 'B' && r[BR_VERSION] == 1, "magic/version");
	EXPECT(r[BR_COUNT] == 0 && r[BR_CAUSE] == CAUSE_COLD && r[BR_FLAGS] == 0,
	       "cold: count %u cause %u flags %u", r[BR_COUNT], r[BR_CAUSE], r[BR_FLAGS]);
	EXPECT(memcmp(r + BR_SNAPSHOT, snap, BR_SNAPSHOT_LEN) == 0, "snapshot copied");
	EXPECT(r[BR_DDC1_AT_RESET] == 0x19, "FF2E as crt0 found it: 0x%02X", r[BR_DDC1_AT_RESET]);
	EXPECT(rec_check(r) == r[BR_CHECK], "sealed");

	/*
	 * F1: warm boots of unknown cause (ISP halt restart, FFEE = 02 from the ISP host) never
	 * count
	 */
	for (i = 1; i <= 6; i++) {
		r[BR_UPTIME_NOW + 3] = (uint8_t)(10 * i);
		EXPECT(boot(r, 0, id_a) == 0, "warm %d not safe", i);
		EXPECT(r[BR_COUNT] == 0 && r[BR_CAUSE] == CAUSE_WARM, "warm %d: count %u cause %u",
		       i, r[BR_COUNT], r[BR_CAUSE]);
		EXPECT(r[BR_PREV_UPTIME + 3] == 10 * i && r[BR_UPTIME_NOW + 3] == 0,
		       "uptime moved");
	}
	/*
	 * a crash path that ran while the kicks were still written (MCU halted, e.g. a long ISP
	 * halt): cause 4, not counted
	 */
	EXPECT(boot(r, BRF_CRASHED | BRF_CRASH_HALT, id_a) == 0, "halt crash not safe");
	EXPECT(r[BR_CAUSE] == CAUSE_WDT_HALT && r[BR_COUNT] == 0, "halt crash: cause %u count %u",
	       r[BR_CAUSE], r[BR_COUNT]);
	EXPECT(!(r[BR_FLAGS] & (BRF_CRASHED | BRF_CRASH_HALT)), "crash flags cleared");

	/* three crash-path resets: counts 1, 2, 3, not safe; the fourth is safe */
	for (i = 1; i <= 3; i++) {
		EXPECT(boot(r, BRF_CRASHED, id_a) == 0, "crash %d not safe", i);
		EXPECT(r[BR_COUNT] == i && r[BR_CAUSE] == CAUSE_WDT_CRASH,
		       "crash %d: count %u cause %u", i, r[BR_COUNT], r[BR_CAUSE]);
		/* an ISP restart in between changes nothing */
		EXPECT(boot(r, 0, id_a) == 0 && r[BR_COUNT] == i,
		       "ISP restart after crash %d keeps count %u", i, r[BR_COUNT]);
	}
	EXPECT(boot(r, BRF_CRASHED, id_a) == 1, "fourth crash: safe");
	EXPECT(r[BR_COUNT] == 4 && (r[BR_FLAGS] & BRF_SAFE_NOW), "safe flag");
	/* safe mode is kept on further resets of any kind (boot_count not reset) */
	EXPECT(boot(r, 0, id_a) == 1 && r[BR_COUNT] == 4, "still safe after an ISP restart");
	EXPECT(boot(r, BRF_DELIBERATE, id_a) == 1 && r[BR_COUNT] == 5,
	       "still safe after a deliberate reset");

	/* C5 06 equivalent: count 0, flags 0 -> next boot normal */
	r[BR_COUNT] = 0;
	r[BR_FLAGS] = 0;
	EXPECT(boot(r, 0, id_a) == 0 && r[BR_COUNT] == 0, "cleared record");

	/* deliberate resets count; cause 2, flag cleared */
	EXPECT(boot(r, BRF_DELIBERATE, id_a) == 0, "deliberate not safe");
	EXPECT(r[BR_CAUSE] == CAUSE_DELIBERATE && r[BR_COUNT] == 1 &&
		       !(r[BR_FLAGS] & BRF_DELIBERATE),
	       "deliberate");
	/* deliberate wins over crash */
	boot(r, BRF_CRASHED | BRF_DELIBERATE, id_a);
	EXPECT(r[BR_CAUSE] == CAUSE_DELIBERATE && r[BR_COUNT] == 2, "deliberate before crash");
	EXPECT(!(r[BR_FLAGS] & (BRF_CRASHED | BRF_DELIBERATE)), "both flags cleared");

	/* next-boot-safe holds for one boot */
	r[BR_COUNT] = 0;
	EXPECT(boot(r, BRF_NEXT_SAFE, id_a) == 1, "next boot safe");
	EXPECT(!(r[BR_FLAGS] & BRF_NEXT_SAFE), "next-safe flag cleared at once");
	EXPECT(boot(r, 0, id_a) == 0, "only one boot");

	/* bad check byte -> cold */
	r[BR_COUNT] = (uint8_t)(r[BR_COUNT] + 5);
	EXPECT(bootrec_decide(r, id_a, snap) == 0 && r[BR_COUNT] == 0 && r[BR_CAUSE] == CAUSE_COLD,
	       "bad check: cold");

	/* other build id -> cold */
	r[BR_COUNT] = 2;
	EXPECT(boot(r, BRF_CRASHED, id_b) == 0 && r[BR_COUNT] == 0 && r[BR_CAUSE] == CAUSE_COLD,
	       "new build: cold");
	EXPECT(r[BR_BUILD_ID + 3] == 0x45, "build id stored");

	/* saturation at 255 */
	r[BR_COUNT] = 255;
	boot(r, BRF_CRASHED, id_b);
	EXPECT(r[BR_COUNT] == 255, "saturates");

	/*
	 * the uptime update writes five bytes of the record: equal to the full copy and seal, valid
	 * after every update and before it, and nothing else changes
	 */
	r[BR_COUNT] = 0;
	rec_seal(r);
	for (i = 0; i < 2000; i++) {
		uint32_t ms = (uint32_t)i * 1000003u;
		uint8_t t[4] = { (uint8_t)(ms >> 24), (uint8_t)(ms >> 16), (uint8_t)(ms >> 8),
				 (uint8_t)ms };
		uint8_t work[REC_SIZE];
		uint8_t full[REC_SIZE];

		memcpy(work, r, sizeof(work));
		memcpy(full, r, sizeof(full));
		rec_set_uptime(work, t);
		EXPECT(rec_check(r) == r[BR_CHECK], "update %d: old record valid until the store",
		       i);
		REC_UPTIME_STORE(r, work);
		memcpy(full + BR_UPTIME_NOW, t, sizeof(t));
		rec_seal(full);
		EXPECT(memcmp(r, full, sizeof(full)) == 0, "update %d: equal to the full seal", i);
		EXPECT(rec_check(r) == r[BR_CHECK], "update %d: check byte", i);
	}

	/* the store of the count and the flags: three bytes, equal to the full copy */
	for (i = 0; i < 256; i++) {
		uint8_t work[REC_SIZE];

		memcpy(work, r, sizeof(work));
		work[BR_COUNT] = (uint8_t)(i * 7);
		work[BR_FLAGS] = (uint8_t)i;
		rec_seal(work);
		REC_HEAD_STORE(r, work);
		EXPECT(memcmp(r, work, sizeof(work)) == 0 && rec_check(r) == r[BR_CHECK],
		       "head store %d", i);
	}
	r[BR_COUNT] = 0;
	r[BR_FLAGS] = 0;
	rec_seal(r);
	EXPECT(boot(r, 0, id_b) == 0 && r[BR_CAUSE] == CAUSE_WARM, "accepted by the next boot");

	return expect_summary("test_bootrec");
}
