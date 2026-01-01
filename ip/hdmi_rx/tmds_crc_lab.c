// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB build only (seq/rx_tmds_crc.tsv, spec/video/lab_tmds_crc.md): the TMDS CRC-48 of the
 * receiver MAC. The factory firmware never arms it, so every value here is a
 * choice on the register database's field names; what the CRC covers is an open fact
 * (OF-TMDSCRC). The receiver service calls these from the main loop only, while the receiver is
 * locked. HICODE (Makefile): the LAB main area has no room for it; its callers run in main context
 * with bank 0 mapped.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/tmds_crc.h"

/* the start and the stop write the seen flags 7:3 as 0: write-1-clear, so they keep their state */
#define TCRC_SEEN(crcts) reg_fval_rt(HDMIRX_VIDEO_SEEN_CRCTS, crcts)

/**
 * hdmirx_tcrc_start() - start one CRC-48 calculation
 * @crcts: the crcts field value (0-3, checked by the INT1 handler)
 *
 * See seq/rx_tmds_crc.tsv, verb rx_tmds_crc_start. Clears the unstable flag of an earlier
 * calculation, then writes crcc 0 and 1 so that the start is a rising edge (the register
 * database names the start double-buffered). The receiver's own seen-flag clear keeps bits 2:0
 * as read (ip/hdmi_rx/mac.c), so a frame-period wait does not stop the calculation.
 * Context: main, LAB builds.
 */
void hdmirx_tcrc_start(uint8_t crcts) BANKED
{
	reg_clear(HDMIRX_CRC_CTRL_CRC_NONSTABLE);
	reg_wr(HDMIRX_VIDEO_SEEN_REG, TCRC_SEEN(crcts));
	reg_wr(HDMIRX_VIDEO_SEEN_REG, TCRC_SEEN(crcts) | HDMIRX_VIDEO_SEEN_CRCC_MASK);
}

/**
 * hdmirx_tcrc_done() - the CRC-48 result is ready
 *
 * One read, no wait: the caller polls once per pass of its locked look (verb rx_tmds_crc_read).
 * Context: main, LAB builds.
 * Return: non-zero when the done flag is set (a byte, not a bool: a bool result costs a bit of
 * the internal RAM, which LAB images have no more of).
 */
uint8_t hdmirx_tcrc_done(void) BANKED
{
	return reg_ftest(HDMIRX_CRC_DONE_CRC_DONE);
}

/**
 * hdmirx_tcrc_read() - read the result after the done flag
 * @out: HDMIRX_TCRC_LEN bytes, filled MSB first
 *
 * The output port gives one result byte per read, so it is read exactly HDMIRX_TCRC_LEN times
 * here and nowhere else (a read with a side effect: no peek row reaches page 02).
 * Context: main, LAB builds, after hdmirx_tcrc_done() said true.
 * Return: the unstable flag register read after the result (crc_nonstable: the stream changed
 * while the CRC ran).
 */
uint8_t hdmirx_tcrc_read(volatile uint8_t XDATA *out) BANKED
{
	uint8_t i;

	for (i = 0u; i < HDMIRX_TCRC_LEN; i++)
		out[i] = reg_rd(HDMIRX_CRC_OUT_REG);
	return reg_rd(HDMIRX_CRC_CTRL_REG);
}

/**
 * hdmirx_tcrc_stop() - stop the calculation
 * @crcts: the crcts field value of the start (kept until the next start)
 *
 * Verb rx_tmds_crc_stop: crcc 0. After a result, after a timeout and on every receiver loss
 * while a calculation runs.
 * Context: main, LAB builds.
 * Return: the register read after the stop (bits 2:0 = crcts, crcc 0).
 */
uint8_t hdmirx_tcrc_stop(uint8_t crcts) BANKED
{
	reg_wr(HDMIRX_VIDEO_SEEN_REG, TCRC_SEEN(crcts));
	return reg_rd(HDMIRX_VIDEO_SEEN_REG);
}
