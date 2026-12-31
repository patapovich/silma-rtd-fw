/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Part of the INT1 handler in DEBUG images with the frame memory (make FRAMEMEM=1): the path of the
 * picture C5 4F s and the HDMI connector C5 50 p (spec/debug_cmds.tsv FRAME_STORE, RX_PORT).
 * Included through kernel/int1.h only, in the place of the input select, which these images have
 * not. Plain C99 inline as kernel/int1_dp.h.
 */
#ifndef SILMA_KERNEL_INT1_MEM_H
#define SILMA_KERNEL_INT1_MEM_H

#include "kernel/dbg_cmd.h"
#include "kernel/kshared.h"
#include "lib/hdmi2_image.h"

STATIC_ASSERT(DBG_FRAME_STORE_TURN + 1u < K_MEM_REQ_PORT, "a path is not taken for a connector");

/**
 * int1_mem_test() - check the commands C5 4F s and C5 50 p in INT1
 * @b: the command code (first argument byte of C5)
 *
 * Refused while an earlier one waits, and C5 50 on a board with one HDMI connector. Writes no
 * register (rule M1A.ISR).
 * Context: INT1 handler only.
 * Return: true when the command may be handed to the memory's service.
 */
inline bool int1_mem_test(uint8_t b)
{
	if (k_mem_req != 0u)
		return false;
	if (HDMI2_IMAGE && b == DBG_CMD_RX_PORT)
		return d_n == DBG_CMD_RX_PORT_NARGS && d_arg[1] <= DBG_RX_PORT_SECOND;
	return b == DBG_CMD_FRAME_STORE && d_n == DBG_CMD_FRAME_STORE_NARGS &&
	       d_arg[1] <= DBG_FRAME_STORE_TURN;
}

/**
 * int1_mem_post() - hand an accepted command to the memory's service
 * @b: the accepted test code
 *
 * Context: INT1 handler only, after the command was accepted.
 * Return: true when @b is one of these commands (posted here as k_mem_req = s + 1 or
 * K_MEM_REQ_PORT + p).
 */
inline bool int1_mem_post(uint8_t b)
{
	if (!DBG_CMD_TO_MEM(b))
		return false;
	if (b == DBG_CMD_RX_PORT)
		k_mem_req = (uint8_t)(d_arg[1] + K_MEM_REQ_PORT);
	else
		k_mem_req = (uint8_t)(d_arg[1] + 1u);
	return true;
}

#endif /* SILMA_KERNEL_INT1_MEM_H */
