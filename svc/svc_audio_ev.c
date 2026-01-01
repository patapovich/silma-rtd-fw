// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The kernel side of the audio service (spec/audio/README.md S9, S10): its timer event asks the
 * display, the panel and the receiver what the output needs to know, runs one step
 * (svc/svc_audio_run.c, code bank 7) and drives the hot-plug line as the step says. HICODE: a code
 * bank cannot call these queries and the hot-plug verb. Every image with the audio output; its
 * DEBUG images without LAB ask the receiver's part for the debug command too (svc/svc_audio_dbg.c).
 */
#include "board.h"
#include "chip/chip.h"
#include "kernel/k.h"
#include "lib/records.h"
#include "svc/svc.h"
#include "svc/svc_audio.h"

/* the receiver's part of the AUD_SEE_* bits */
static uint8_t aud_see_input(void)
{
	uint8_t see = 0u;

	if (chip_pwr_is_up(CHIP_PWR_HDMI_RX))
		see |= AUD_SEE_RX;
	if (board_hdmi_hpd_up())
		see |= AUD_SEE_HPD;
	return see;
}

#if SILMA_DEBUG && !SILMA_LAB
/**
 * svc_audio_see_input() - whether the receiver has power and the hot-plug line is raised
 *
 * Context: main (svc/svc_audio_dbg.c in code bank 7). BANKED, in HICODE.
 * Return: AUD_SEE_RX and AUD_SEE_HPD bits.
 */
uint8_t svc_audio_see_input(void) BANKED
{
	return aud_see_input();
}
#endif

void svc_audio_ev(uint8_t ev) BANKED
{
	uint8_t see;

	if (ev != EV_TIMER)
		return;
	see = aud_see_input();
	if (svc_disp_running() && svc_panel_bl_lit())
		see |= AUD_SEE_PICTURE;
	see = svc_audio_tick(see);
	if ((see & AUD_DO_HPD_LOW) != 0u)
		board_hdmi_hpd(false);
	else if ((see & AUD_DO_HPD_HIGH) != 0u)
		board_hdmi_hpd(true);
}
