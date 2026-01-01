/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The learner's part of the INT1 handler (kernel/isr_exint1.c through kernel/int1.h): take a
 * request of the host for the main loop. It writes no register and only the request's RAM.
 */
#ifndef SILMA_KERNEL_INT1_LEARN_H
#define SILMA_KERNEL_INT1_LEARN_H

#include "loader/learn.h"

/* XDATA statics for the same reason as the handler's own ones */
static uint8_t XDATA ln_i;
static uint8_t XDATA ln_n;
static uint8_t XDATA ln_sum;

/**
 * int1_dbg_cmd() - take a request LN_CMD, when its sum is right and the one before has ended
 * @g: the gates in force, not used
 *
 * Context: INT1 handler only; plain C99 inline as the hooks of kernel/int1_dbg.h.
 * Return: true when it was taken; the handler counts the others as refused.
 */
inline bool int1_dbg_cmd(uint8_t g)
{
	(void)g;
	if (d_cmd != LN_CMD || learn_rq_n != 0u || d_n < LN_ARGS_MIN || d_n > LN_ARGS_MAX)
		return false;
	ln_n = (uint8_t)(d_n - 1u);
	ln_sum = 0u;
	for (ln_i = 0u; ln_i < ln_n; ln_i++) {
		ln_sum = (uint8_t)(ln_sum + d_arg[ln_i]);
		learn_rq[ln_i] = d_arg[ln_i];
	}
	if (ln_sum != d_arg[ln_n])
		return false;
	learn_rq_n = ln_n;
	return true;
}

#endif /* SILMA_KERNEL_INT1_LEARN_H */
