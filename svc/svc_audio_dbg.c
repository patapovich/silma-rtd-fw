// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The audio debug command C5 48 o v (spec/audio/README.md S8, spec/debug_cmds.tsv AUDIO): the
 * receiver's audio registers for the bench, and the EDID with audio for as long as the image runs.
 * Nothing here opens an audio output or touches the amplifier mute. DEBUG images without LAB and
 * DP only; the INT1 handler has refused an operation above AUDIO_MAX.
 */
#include "board.h"
#include "chip/chip.h"
#include "ip/ddc/ddc.h"
#include "ip/dbgslave/dbgslave.h"
#include "ip/hdmi_rx/mac_audio.h"
#include "kernel/dbg_cmd.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/edid_feat.h"
#include "svc/svc.h"
#include "svc/svc_hdmi_hr.h"

/* hot-plug low before it rises: as the receiver's start (svc/svc_hdmi.c RX_HPD_LOW_MS) */
#define AUD_HPD_LOW_MS 200u /* over the 100 ms */

/* result codes of the window */
#define AUD_RES_FAIL    0u /* the EDID did not read back, it is not served */
#define AUD_RES_DONE    1u
#define AUD_RES_NOT_NOW 2u /* receiver without power, or hot-plug not raised yet: nothing done */

/* the receiver service has raised the hot-plug line after its init (HR block, svc/svc_hdmi_hr.h) */
#define HR_FLAGS_NOW (*(volatile uint8_t XDATA *)(X_HDMI_HR + HR_FLAGS))

/*
 * the window the bench reads (its address from the image symbols; spec/audio/README.md
 * "Debug window"): sequence, last operation, its result, then the look and the packet store bytes.
 * In fixed XDATA (kernel/kshared.h), outside the linker area, which the DEBUG images of layout L1b
 * fill. Nothing clears it: the bench waits for the sequence byte to step, whatever it was.
 */
#define AUD_WIN_SEQ   0u
#define AUD_WIN_OP    1u
#define AUD_WIN_RES   2u
#define AUD_WIN_LOOK  3u
#define AUD_WIN_STORE (AUD_WIN_LOOK + RXAUD_LOOK_LEN)
#define AUD_WIN_LEN   (AUD_WIN_STORE + RXAUD_STORE_LEN)
STATIC_ASSERT(AUD_WIN_LEN == AUDIO_DBG_LEN, "svc_audio_win (kernel/xram_abs.c) holds the window");

static uint8_t XDATA aud_hpd_low; /* 1 = this command holds the hot-plug line low */

static uint8_t aud_run(uint8_t op, uint8_t v)
{
	if (!chip_pwr_is_up(CHIP_PWR_HDMI_RX))
		return AUD_RES_NOT_NOW;
	switch (op) {
	case DBG_AUDIO_DET:
		hdmirx_audio_detect(v);
		break;
	case DBG_AUDIO_LOOK:
		hdmirx_audio_read(&svc_audio_win[AUD_WIN_LOOK]);
		break;
	case DBG_AUDIO_STORE:
		hdmirx_audio_store(&svc_audio_win[AUD_WIN_STORE], v);
		break;
	default: /* DBG_AUDIO_EDID: the source reads the new bytes after the hot-plug pulse */
		if ((HR_FLAGS_NOW & HRF_HPD) == 0u)
			return AUD_RES_NOT_NOW;
		board_hdmi_hpd(false);
		aud_hpd_low = 1u;
		k_timer_start(TMR_DBG, AUD_HPD_LOW_MS);
		return ddc_edid_features(v) != 0u ? AUD_RES_DONE : AUD_RES_FAIL;
	}
	return AUD_RES_DONE;
}

/**
 * svc_audio_dbg() - run one audio debug operation
 * @op: DBG_AUDIO_* operation
 * @v: its argument
 *
 * Context: main (svc/svc_dbg.c), DEBUG images without LAB and DP.
 */
void svc_audio_dbg(uint8_t op, uint8_t v)
{
	svc_audio_win[AUD_WIN_RES] = aud_run(op, v);
	svc_audio_win[AUD_WIN_OP] = op;
	svc_audio_win[AUD_WIN_SEQ]++;
}

/**
 * svc_audio_dbg_hpd() - raise the hot-plug line that DBG_AUDIO_EDID pulled low
 *
 * Called at the end of the debug timer. A C5 05 pause that came while the line was low has set the
 * timer to its own time: one end serves both, the line stays low for the pause (at least 100 ms).
 * The other way round (C5 48 taken by the slave just before the pause parks it) the slave's address
 * tells that its connect is still due.
 *
 * Context: main (svc/svc_dbg.c).
 * Return: 1 when the timer was for the hot-plug line only, 0 when a parked slave waits for it
 */
uint8_t svc_audio_dbg_hpd(void)
{
	if (aud_hpd_low == 0u)
		return 0u;
	aud_hpd_low = 0u;
	board_hdmi_hpd(true);
	return dbgslave_parked() ? 0u : 1u;
}
