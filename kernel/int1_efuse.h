/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * eFuse dump part of the INT1 handler: C5 4C t a (spec/debug_cmds.tsv EFUSE_DUMP,
 * spec/edp/efuse_dump.md, BL-159). Included through kernel/int1.h by kernel/isr_exint1.c only, in
 * DEBUG builds; release, LAB and DP builds do not compile it (no room: the LAB main area, the DP
 * XDATA).
 * Plain C99 inline as kernel/int1_dp.h: SDCC inlines it into the handler and emits no body.
 */
#ifndef SILMA_KERNEL_INT1_EFUSE_H
#define SILMA_KERNEL_INT1_EFUSE_H

#include "kernel/dbg_cmd.h"

/**
 * int1_efuse_test() - check the eFuse dump command (C5 4C t a) in INT1
 * @b: the command code (first argument byte of C5)
 *
 * t = DBG_EFUSE_TYPE0 or DBG_EFUSE_TYPE1, a = any start address; refused in safe mode. The
 * handler's common checks (hold, an earlier command not run yet) follow. Writes no register
 * (rule M1A.ISR).
 * Context: INT1 handler only.
 * Return: true when the command may be handed to the debug service.
 */
inline bool int1_efuse_test(uint8_t b)
{
	return b == DBG_CMD_EFUSE_DUMP && d_n == DBG_CMD_EFUSE_DUMP_NARGS &&
	       d_arg[1] <= DBG_EFUSE_TYPE1 && !k_safe;
}

/**
 * int1_efuse_post() - hand an accepted eFuse dump to the debug service
 * @b: the accepted test code
 *
 * Context: INT1 handler only, after the command was accepted.
 * Return: true when @b is the eFuse dump (posted here in k_dbg_req, as the debug service's
 * commands), false for every other code.
 */
inline bool int1_efuse_post(uint8_t b)
{
	if (!DBG_CMD_TO_EFUSE(b))
		return false;
	k_dbg_arg = d_arg[1];
	k_dbg_arg2 = d_arg[2];
	k_dbg_req = b;
	K_RAW_POST(K_RAW_DBG);
	return true;
}

#endif /* SILMA_KERNEL_INT1_EFUSE_H */
