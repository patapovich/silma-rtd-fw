// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The audio debug command C5 48 o v (spec/audio/README.md S8, spec/debug_cmds.tsv AUDIO): the
 * receiver's audio registers for the bench, and the EDID with audio until the setting Audio
 * changes. AUDIO_OUT starts the audio output (svc/svc_audio_run.c), the operations above it set it,
 * AUDIO_SET changes the setting Audio as a key would; no operation releases the amplifier mute.
 * DEBUG images without LAB only; the INT1 handler has refused an operation above AUDIO_MAX.
 */
#include "board.h"
#include "chip/chip.h"
#include "ip/dp_rx/dp_audio.h"
#include "ip/hdmi_rx/mac_audio.h"
#include "kernel/dbg_cmd.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/records.h"
#include "lib/settings_values.h"
#include "svc/svc.h"
#include "svc/svc_audio.h"
#include "svc/svc_hdmi_hr.h"

/* result codes of the window */
#define AUD_RES_DONE 1u
/*
 * receiver without power, hot-plug not raised yet, no output, or the store refuses the
 * setting: nothing done
 */
#define AUD_RES_NOT_NOW 2u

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

/*
 * the look of the receiver on the receive path (A2): an image with one input has no other receiver
 */
#if SILMA_DP
STATIC_ASSERT(DPRX_AUDIO_LOOK_LEN == RXAUD_LOOK_LEN, "both looks fill the same window bytes");
static void aud_look(void)
{
	if (dprx_audio_look(&svc_audio_win[AUD_WIN_LOOK]) == 0u)
		hdmirx_audio_read(&svc_audio_win[AUD_WIN_LOOK]);
}
#else
#define aud_look() hdmirx_audio_read(&svc_audio_win[AUD_WIN_LOOK])
#endif

/* the operations of the output and the setting: they need no receiver power */
static uint8_t aud_output(uint8_t op, uint8_t v)
{
	uint8_t ok = 1u;

	if (op == DBG_AUDIO_OUT)
		svc_audio_out(v);
	else if (op == DBG_AUDIO_GEN)
		ok = svc_audio_gen(v);
	else if (op == DBG_AUDIO_VOL)
		ok = svc_audio_vol(v);
	else if (op == DBG_AUDIO_SET)
		ok = svc_set_put(SV_AUDIO, v, SV_SRC_KEY) == E_OK ? 1u : 0u;
	else
		ok = svc_audio_peak(v);
	return ok != 0u ? AUD_RES_DONE : AUD_RES_NOT_NOW;
}

static uint8_t aud_run(uint8_t op, uint8_t v)
{
	if (op >= DBG_AUDIO_OUT)
		return aud_output(op, v);
	if (!chip_pwr_is_up(CHIP_PWR_HDMI_RX))
		return AUD_RES_NOT_NOW;
	switch (op) {
	case DBG_AUDIO_DET:
		hdmirx_audio_detect(v);
		break;
	case DBG_AUDIO_LOOK:
		aud_look();
		break;
	case DBG_AUDIO_STORE:
		hdmirx_audio_store(&svc_audio_win[AUD_WIN_STORE], v);
		break;
	default: /* DBG_AUDIO_EDID: the source reads the new bytes after the hot-plug pulse */
		if ((HR_FLAGS_NOW & HRF_HPD) == 0u)
			return AUD_RES_NOT_NOW;
		svc_audio_edid(v);
		break;
	}
	return AUD_RES_DONE;
}

/**
 * svc_audio_dbg() - run one audio debug operation
 * @op: DBG_AUDIO_* operation
 * @v: its argument
 *
 * Context: main (svc/svc_dbg.c in code bank 7), DEBUG images without LAB; BANKED, in HICODE.
 */
void svc_audio_dbg(uint8_t op, uint8_t v) BANKED
{
	svc_audio_win[AUD_WIN_RES] = aud_run(op, v);
	svc_audio_win[AUD_WIN_OP] = op;
	svc_audio_win[AUD_WIN_SEQ]++;
}

/**
 * svc_audio_dbg_tick() - EV_AUDIO: a step of the served EDID and of the audio output
 *
 * Context: main (svc/svc_dbg.c in code bank 7); BANKED. The queries and the hot-plug line sit in
 * HICODE, the EDID and the output in code bank 7.
 */
void svc_audio_dbg_tick(void) BANKED
{
	uint8_t see = 0u;

	if (svc_disp_running() && svc_panel_bl_lit())
		see |= AUD_SEE_PICTURE;
	if (chip_pwr_is_up(CHIP_PWR_HDMI_RX))
		see |= AUD_SEE_RX;
	if ((HR_FLAGS_NOW & HRF_HPD) != 0u)
		see |= AUD_SEE_HPD;
	see = svc_audio_tick(see);
	if ((see & AUD_DO_HPD_LOW) != 0u)
		board_hdmi_hpd(false);
	else if ((see & AUD_DO_HPD_HIGH) != 0u)
		board_hdmi_hpd(true);
}
