/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Peek allowlist check of the INT1 handler (kernel/isr_exint1.c, its only includer on the target,
 * after its scratch statics; tests/host/test_int1_peek.c on the host). Plain C99 inline as
 * kernel/int1_dbg.h: SDCC inlines it into the handler and emits no body, so the handler makes no
 * call (its rule: no calls, no runtime helpers, no generic pointers).
 *
 * Uses the includer's scratch: s_a, s_n, s_inc, s_err (the parsed range), s_g (the gates in force),
 * s_e, s_j, s_p (scratch), s_hit (the entry of the last accepted range, or 0 before the first); its
 * BURST_E_REFUSED; U16 (port/compiler.h); and from the generated dbg_tables.h peek_tab with
 * PEEK_ENTRIES, PEEK_ENTRY_SIZE and the entry byte offsets PEEK_FIRST_HI .. PEEK_GATES.
 */
#ifndef SILMA_KERNEL_INT1_PEEK_H
#define SILMA_KERNEL_INT1_PEEK_H

#include <stdint.h>

/* the range s_a..s_e lies inside the entry at p and the entry's gates are all open (s_g) */
#define PEEK_IN_ENTRY(p)                                       \
	(s_a >= U16((p)[PEEK_FIRST_HI], (p)[PEEK_FIRST_LO]) && \
	 s_e <= U16((p)[PEEK_LAST_HI], (p)[PEEK_LAST_LO]) &&   \
	 ((p)[PEEK_GATES] & (uint8_t)~s_g) == 0u)

/**
 * int1_peek_check() - check the parsed range against the peek allowlist
 *
 * Leaves s_err as it is when it is not 0, else sets it to 0 (allowed) or BURST_E_REFUSED. The
 * entry of the last accepted range is tried first (BL-157: a host that polls one block pays one
 * entry, not the scan to it); only a miss scans the whole table. It accepts exactly the ranges the
 * full scan accepts: the first try is one entry of the same table with the same gates, and a
 * miss goes on with the full scan.
 * Context: INT1 handler only.
 */
inline void int1_peek_check(void)
{
	/*
	 * 2. the peek allowlist (generated peek_tab): the whole range
	 * inside one entry; a range that wraps past FFFF never is. Before
	 * the hold: a refused address is never read.
	 */
	if (s_err == 0u) {
		s_e = s_a;
		if (s_inc != 0u)
			s_e = (uint16_t)(s_a + (uint16_t)(s_n - 1u));
		s_err = BURST_E_REFUSED;
		if (s_e >= s_a) {
			/*
			 * try 0 is the last hit (entry 0 before the first),
			 * tries 1 .. PEEK_ENTRIES the table in order: one
			 * compare site keeps the handler small (main area)
			 */
			s_p = s_hit;
			if (s_p == 0)
				s_p = peek_tab;
			for (s_j = 0u; s_j <= PEEK_ENTRIES; s_j++) {
				if (PEEK_IN_ENTRY(s_p)) {
					s_err = 0u;
					s_hit = s_p;
					break;
				}
				if (s_j == 0u)
					s_p = peek_tab;
				else
					s_p += PEEK_ENTRY_SIZE;
			}
		}
	}
}

#endif /* SILMA_KERNEL_INT1_PEEK_H */
