/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * DP-build part of the INT1 handler: the input select C5 40 s (spec/debug_cmds.tsv INPUT_SEL,
 * spec/dp/README.md "Input select"). Included through kernel/int1.h by kernel/isr_exint1.c only,
 * in DP builds (make DEBUG=1 DP=1); the other builds do not compile it. Plain C99 inline: SDCC
 * inlines it into the handler and emits no body, so the handler makes no call (its rule: no
 * calls, no runtime helpers).
 */
#ifndef SILMA_KERNEL_INT1_DP_H
#define SILMA_KERNEL_INT1_DP_H

#include "kernel/dbg_cmd.h"

/**
 * int1_dp_test() - check the input select command (C5 40 s) in INT1
 * @b: the command code (first argument byte of C5)
 *
 * s = DBG_INPUT_AUTO, DBG_INPUT_HDMI or DBG_INPUT_DP; refused while an earlier select has not been
 * taken by the input service's pass (k_in_req not 0), so none replaces another. Writes no
 * register (rule M1A.ISR).
 * Context: INT1 handler only.
 * Return: true when the command may be handed to the input service.
 */
inline bool int1_dp_test(uint8_t b)
{
	return b == DBG_CMD_INPUT_SEL && d_n == DBG_CMD_INPUT_SEL_NARGS &&
	       d_arg[1] <= DBG_INPUT_DP && k_in_req == 0u;
}

/**
 * int1_dp_post() - hand an accepted input select to the input service
 * @b: the accepted test code
 *
 * Context: INT1 handler only, after the command was accepted.
 * Return: true when @b is the input select (posted here as k_in_req = s + 1), false for every
 * other code.
 */
inline bool int1_dp_post(uint8_t b)
{
	if (!DBG_CMD_TO_INPUT(b))
		return false;
	k_in_req = (uint8_t)(d_arg[1] + 1u);
	return true;
}

#endif /* SILMA_KERNEL_INT1_DP_H */
