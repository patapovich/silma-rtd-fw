// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB build only (spec/video/lab_tmds_crc.md, spec/video/lab_tcrc.tsv): the receiver service's
 * TMDS CRC-48 command C5 3D t. INT1 has checked t and that no LAB request is pending
 * (kernel/int1_lab.h); here the main loop starts the receiver MAC's CRC while the receiver is
 * locked, polls its done flag once per pass of the locked look, copies the result into the export
 * block DB40-DB4F and stops the CRC. The firmware takes no decision from the block. HICODE (not
 * banked; Makefile LAB_HICODE_SRCS, moved out of the main area 2026-12-17): its callers are the
 * receiver service (HICODE) and svc_lab (main area); no bank code may call it.
 */
#include "ip/hdmi_rx/tmds_crc.h"
#include "kernel/dbg_cmd.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "svc/lab_tcrc.h"
#include "svc/svc_hdmi_lab.h"

STATIC_ASSERT(LAB_TCRC_CRC_LEN == HDMIRX_TCRC_LEN, "the export CRC field holds the six port reads");
STATIC_ASSERT(LAB_TCRC_DONE + sizeof(uint16_t) <= LAB_TCRC_SIZE,
	      "the export fields lie inside the block");
STATIC_ASSERT(LAB_TCRC_WAIT_MAX < LAB_TCRC_WAIT_NONE, "a wait inside the bound fits the byte");

static volatile uint8_t XDATA __at(X_LAB_TCRC) tcrc_blk[LAB_TCRC_SIZE];

static struct {
	uint8_t run; /* 1 while a calculation runs (the export state may say refused meanwhile) */
	uint8_t t;   /* crcts of the running calculation */
	uint16_t t0; /* k_now16() of the start */
} XDATA tcrc;

/**
 * svc_hdmi_tcrc_init() - clear the export block and write its tag
 *
 * Context: main, once at boot (svc_lab_blk_init(), before the debug slave connects), LAB builds.
 */
void svc_hdmi_tcrc_init(void)
{
	uint8_t i;

	for (i = 0u; i < LAB_TCRC_SIZE; i++)
		tcrc_blk[i] = 0u;
	tcrc_blk[LAB_TCRC_TAG] = LAB_TCRC_TAG_HI;
	tcrc_blk[LAB_TCRC_TAG + 1u] = LAB_TCRC_TAG_LO;
}

/* the end of a calculation: stop, export the register after the stop and the state */
static void tcrc_end(uint8_t st)
{
	tcrc.run = 0u;
	tcrc_blk[LAB_TCRC_A4] = hdmirx_tcrc_stop(tcrc.t);
	tcrc_blk[LAB_TCRC_STATE] = st;
}

/**
 * svc_hdmi_tcrc_cmd() - take a C5 3D the INT1 handler posted (EV_LAB)
 * @locked: the receiver is in RXS_LOCKED (the TMDS clock and the MAC clock run)
 *
 * Does nothing for any other LAB code (svc_hdmi_lab_cmd() runs those and frees k_lab_req after
 * this). Refused while one runs (state ST_REFUSED, the running one goes on); not locked: state
 * ST_UNAVAIL, no register written; else the start (verb rx_tmds_crc_start), state ST_RUN.
 * Context: main loop (receiver service), LAB builds.
 */
void svc_hdmi_tcrc_cmd(bool locked)
{
	uint8_t i;

	if (k_lab_req != DBG_CMD_LAB_TMDS_CRC)
		return;
	tcrc_blk[LAB_TCRC_SEQ]++;
	if (tcrc.run != 0u) {
		tcrc_blk[LAB_TCRC_STATE] = LAB_TCRC_ST_REFUSED;
		return;
	}
	tcrc_blk[LAB_TCRC_T] = k_lab_arg1;
	tcrc_blk[LAB_TCRC_WAIT] = LAB_TCRC_WAIT_NONE;
	for (i = 0u; i < LAB_TCRC_CRC_LEN; i++)
		tcrc_blk[(uint8_t)(LAB_TCRC_CRC + i)] = 0u;
	if (!locked) {
		tcrc_blk[LAB_TCRC_STATE] = LAB_TCRC_ST_UNAVAIL;
		return;
	}
	tcrc.t = k_lab_arg1;
	hdmirx_tcrc_start(tcrc.t);
	tcrc.t0 = k_now16();
	tcrc.run = 1u;
	tcrc_blk[LAB_TCRC_STATE] = LAB_TCRC_ST_RUN;
}

/**
 * svc_hdmi_tcrc_tick() - one poll of a running calculation (verb rx_tmds_crc_read)
 *
 * Done flag set: the six result bytes, the unstable flag, the wait, the done count, the stop,
 * state ST_DONE. No done flag within LAB_TCRC_WAIT_MAX ms: the stop, state ST_TIMEOUT. No-op
 * when none runs.
 * Context: main loop, every pass of the RXS_LOCKED / RXS_GLITCH look, LAB builds.
 */
void svc_hdmi_tcrc_tick(void)
{
	uint16_t dt;

	if (tcrc.run == 0u)
		return;
	dt = (uint16_t)(k_now16() - tcrc.t0);
	if (hdmirx_tcrc_done() != 0u) {
		tcrc_blk[LAB_TCRC_A2] = hdmirx_tcrc_read(&tcrc_blk[LAB_TCRC_CRC]);
		/* the look may come late: the wait byte saturates */
		tcrc_blk[LAB_TCRC_WAIT] = dt > LAB_TCRC_WAIT_MAX ? LAB_TCRC_WAIT_NONE : LO8(dt);
		/* the 16-bit big-endian count one up in place: low byte, carry into the high byte
		 */
		if (++tcrc_blk[LAB_TCRC_DONE + 1u] == 0u)
			tcrc_blk[LAB_TCRC_DONE]++;
		tcrc_end(LAB_TCRC_ST_DONE);
	} else if (dt >= LAB_TCRC_WAIT_MAX) {
		tcrc_end(LAB_TCRC_ST_TIMEOUT);
	}
}

/**
 * svc_hdmi_tcrc_drop() - the input was lost or left the range: stop a running calculation
 *
 * Verb rx_tmds_crc_stop, state ST_DROPPED. No-op when none runs.
 * Context: main loop, the receiver loss and out-of-range paths, LAB builds.
 */
void svc_hdmi_tcrc_drop(void)
{
	if (tcrc.run != 0u)
		tcrc_end(LAB_TCRC_ST_DROPPED);
}
