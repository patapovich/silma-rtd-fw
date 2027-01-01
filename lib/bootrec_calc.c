// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Boot record rules (spec/debug_slave.md, "crt0 rules", all). */
#include "lib/bootrec_calc.h"

uint8_t rec_check(const uint8_t XDATA *r)
{
	uint8_t c = REC_CHECK_SEED;
	uint8_t i;

	for (i = 0u; i < REC_SIZE - 1u; i++)
		c ^= r[i];
	return c;
}

void rec_seal(uint8_t XDATA *r)
{
	r[REC_SIZE - 1u] = rec_check(r);
}

void rec_set_uptime(uint8_t XDATA *r, const uint8_t XDATA *t)
{
	uint8_t i;

	for (i = 0u; i < BE32_LEN; i++)
		r[BR_UPTIME_NOW + i] = t[i];
	rec_seal(r);
}

static bool record_ok(const uint8_t XDATA *r, const uint8_t CODE *build_id)
{
	uint8_t i;

	if (r[BR_MAGIC0] != BR_MAGIC0_V || r[BR_MAGIC1] != BR_MAGIC1_V ||
	    r[BR_VERSION] != BR_VERSION_V) {
		return false;
	}
	if (r[BR_CHECK] != rec_check(r))
		return false;
	for (i = 0u; i < BE32_LEN; i++) {
		if (r[BR_BUILD_ID + i] != build_id[i]) {
			/* rule 2: another image wrote it: a reflashed image starts at 0 */
			return false;
		}
	}
	return true;
}

uint8_t bootrec_decide(uint8_t XDATA *r, const uint8_t CODE *build_id,
		       const uint8_t XDATA *snapshot)
{
	uint8_t i;
	uint8_t flags;
	uint8_t safe;

	if (!record_ok(r, build_id)) {
		/* rule 1: cold boot */
		for (i = 0u; i < REC_SIZE; i++)
			r[i] = 0u;
		r[BR_MAGIC0] = BR_MAGIC0_V;
		r[BR_MAGIC1] = BR_MAGIC1_V;
		r[BR_VERSION] = BR_VERSION_V;
		r[BR_CAUSE] = CAUSE_COLD;
		for (i = 0u; i < BE32_LEN; i++)
			r[BR_BUILD_ID + i] = build_id[i];
		flags = 0u;
	} else {
		/*
		 * rule 3: only crash-path and deliberate resets count; a warm boot of unknown cause
		 * (ISP halt restart, FFEE = 02 from the ISP host, hardware watchdog) and a crash
		 * path that ran after an MCU halt do not
		 */
		flags = r[BR_FLAGS];
		if ((flags & BRF_DELIBERATE) != 0u) {
			r[BR_CAUSE] = CAUSE_DELIBERATE;
		} else if ((flags & BRF_CRASHED) != 0u) {
			r[BR_CAUSE] = ((flags & BRF_CRASH_HALT) != 0u) ? CAUSE_WDT_HALT :
									 CAUSE_WDT_CRASH;
		} else {
			r[BR_CAUSE] = CAUSE_WARM;
		}
		if ((r[BR_CAUSE] == CAUSE_DELIBERATE || r[BR_CAUSE] == CAUSE_WDT_CRASH) &&
		    r[BR_COUNT] != U8_MAX) {
			r[BR_COUNT]++;
		}
		flags &= (uint8_t)(U8_MAX ^ (BRF_DELIBERATE | BRF_CRASHED | BRF_CRASH_HALT));
		for (i = 0u; i < BE32_LEN; i++) {
			r[BR_PREV_UPTIME + i] = r[BR_UPTIME_NOW + i];
			r[BR_UPTIME_NOW + i] = 0u;
		}
	}
	/* rule 4 */
	safe = 0u;
	if (r[BR_COUNT] >= BOOT_SAFE_COUNT || (flags & BRF_NEXT_SAFE) != 0u)
		safe = 1u;
	flags &= (uint8_t)(U8_MAX ^ BRF_NEXT_SAFE);
	if (safe)
		flags |= BRF_SAFE_NOW;
	else
		flags &= (uint8_t)(U8_MAX ^ BRF_SAFE_NOW);
	r[BR_FLAGS] = flags;
	for (i = 0u; i < BR_SNAPSHOT_LEN; i++)
		r[BR_SNAPSHOT + i] = snapshot[i];
	r[BR_DDC1_AT_RESET] = snapshot[BR_SNAPSHOT_LEN];
	rec_seal(r);
	return safe;
}
