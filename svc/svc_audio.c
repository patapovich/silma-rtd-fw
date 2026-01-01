// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Audio service (design:audio): DAC start timers, play gate, mute / unmute order. The order is the
 * one of spec/audio/README.md O3 / O4 (the wait for the end of the ramp before
 * the amp is released is a, the factory firmware has none): on unmute the volume ramps up
 * first and the amp is released last; on mute the amp is muted first and the volume ramps down
 * after. Power saving mutes the same way and powers the DAC down only after the ramp (O5), so the
 * jack output does not pop either. The amp is released only on a board that allows it
 * (BOARD_AUDIO_AMP_RELEASE); every other path leaves it muted.
 */
#include "ip/audio/audio.h"
#include "kernel/kshared.h"
#include "lib/audio_play.h"
#include "svc/svc_audio.h"

/* saturating counter top */
#define AUD_COUNT_MAX 0xFFu

/* the one state of the service */
static struct {
	uint8_t state;       /* AUD_ST_* */
	uint16_t t0_ms;      /* start of the current timed state */
	uint8_t vol;         /* volume the DVC target was last set for */
	uint16_t target;     /* DVC target set last */
	uint8_t ramp_faults; /* ramps up that timed out */
} XDATA __at(X_AUDIO_SVC) aud_svc;
STATIC_ASSERT(SILMA_TARGET == 0 || sizeof(aud_svc) == AUDIO_SVC_LEN,
	      "kernel/kshared.h keeps the room of the state");

static void aud_enter(uint8_t s)
{
	aud_svc.state = s;
	aud_svc.t0_ms = aud_view.now_ms;
}

/* the unsigned 16-bit difference keeps the timers right across the wrap of now_ms */
static bool aud_after(uint16_t ms)
{
	return (uint16_t)(aud_view.now_ms - aud_svc.t0_ms) >= ms;
}

static void aud_target(uint16_t t)
{
	aud_svc.target = t;
	audio_dvc_target(t);
}

/* gate of O2: user mute off, samples arriving, picture active (DAC ready = the state itself) */
static bool aud_gate(void)
{
	return !aud_view.user_mute && aud_view.stream_ok && aud_view.picture;
}

/* mute (O4): the amp first, then target 0; the ramp ends in RAMP_DOWN */
static void aud_mute(void)
{
	audio_amp_mute(true);
	aud_target(0u);
	aud_enter(AUD_ST_RAMP_DOWN);
}

/* the DAC down through depop (O5); the amp is muted and the volume is 0 already */
static void aud_dac_off(void)
{
	audio_amp_mute(true);
	audio_fifo_watch(0u);
	audio_out_stage(AUD_OUT_OFF);
	aud_enter(AUD_ST_OFF);
}

/**
 * svc_audio_init() - reset state: DAC off, amp muted, volume 0
 */
void svc_audio_init(void)
{
	audio_amp_mute(true);
	aud_target(0u);
	aud_svc.state = AUD_ST_OFF;
	aud_svc.t0_ms = 0u;
	aud_svc.vol = 0u;
	aud_svc.ramp_faults = 0u;
}

/* DAC start stages (A16): each stage after its time; power gone: straight down (volume is 0) */
static void aud_step_dac(void)
{
	if (!aud_view.power) {
		if (aud_svc.state != AUD_ST_OFF)
			aud_dac_off();
		return;
	}
	/* no switch: SDCC makes a jump table of it that gate_xbank cannot prove in a code bank */
	if (aud_svc.state == AUD_ST_OFF) {
		audio_out_stage(AUD_OUT_INIT);
		aud_enter(AUD_ST_DAC_INIT);
	} else if (aud_svc.state == AUD_ST_DAC_INIT) {
		if (aud_after(AUD_DAC_CHARGE_MS)) {
			audio_out_stage(AUD_OUT_CHARGE);
			aud_enter(AUD_ST_DAC_CHG);
		}
	} else if (aud_svc.state == AUD_ST_DAC_CHG) {
		if (aud_after(AUD_DAC_DEPOP_MS)) {
			audio_out_stage(AUD_OUT_DEPOP);
			aud_enter(AUD_ST_DAC_DEPOP);
		}
	} else if (aud_svc.state == AUD_ST_DAC_DEPOP) {
		if (aud_after(AUD_DAC_NORMAL_MS)) {
			audio_out_stage(AUD_OUT_NORMAL);
			aud_enter(AUD_ST_WAIT);
		}
	} else { /* not a state: back to the safe state */
		aud_target(0u);
		aud_dac_off();
	}
}

/**
 * svc_audio_step() - one step of the service on what aud_view says now
 */
void svc_audio_step(void)
{
	switch (aud_svc.state) {
	case AUD_ST_WAIT:
		if (!aud_view.power) {
			aud_dac_off();
		} else if (aud_gate() && audio_dvc_done(0u)) {
			/*
			 * unmute (O3): watchdog on, volume ramp up; the amp waits for the ramp. Up
			 * from a gain of 0 only: no ramp runs without samples, and an old gain
			 * would start loud
			 */
			audio_fifo_watch(1u);
			aud_svc.vol = aud_view.vol;
			aud_target(audio_vol_target(aud_view.vol));
			aud_enter(AUD_ST_RAMP_UP);
		}
		break;
	case AUD_ST_RAMP_UP:
		if (!aud_view.power || !aud_gate()) {
			aud_mute();
		} else if (aud_view.vol != aud_svc.vol) {
			/* a new volume during the ramp: a new target, the ramp time starts again */
			aud_svc.vol = aud_view.vol;
			aud_target(audio_vol_target(aud_view.vol));
			aud_svc.t0_ms = aud_view.now_ms;
		} else if (audio_dvc_done(aud_svc.target)) {
			/* the amp last, and only where the board allows it (S2) */
			if (BOARD_AUDIO_AMP_RELEASE)
				audio_amp_mute(false);
			aud_enter(AUD_ST_PLAY);
		} else if (aud_after(AUD_RAMP_UP_MAX_MS)) {
			if (aud_svc.ramp_faults < AUD_COUNT_MAX)
				aud_svc.ramp_faults++;
			aud_mute();
		}
		break;
	case AUD_ST_PLAY:
		if (!aud_view.power || !aud_gate()) {
			aud_mute();
		} else if (aud_view.vol != aud_svc.vol) {
			aud_svc.vol = aud_view.vol;
			aud_target(audio_vol_target(aud_view.vol));
		}
		break;
	case AUD_ST_RAMP_DOWN:
		/* the ramp runs to its end even when the gate opens again (O4) */
		if (audio_dvc_done(aud_svc.target) || aud_after(AUD_RAMP_DOWN_MAX_MS)) {
			if (!aud_view.power) {
				aud_dac_off();
			} else {
				audio_fifo_watch(0u);
				aud_enter(AUD_ST_WAIT);
			}
		}
		break;
	default:
		aud_step_dac();
		break;
	}
}

/**
 * svc_audio_state() - state of the service
 *
 * Return: AUD_ST_*
 */
uint8_t svc_audio_state(void)
{
	return aud_svc.state;
}

/**
 * svc_audio_ramp_faults() - volume ramps up that did not finish in AUD_RAMP_UP_MAX_MS
 *
 * Return: the count since svc_audio_init(), saturating at 255
 */
uint8_t svc_audio_ramp_faults(void)
{
	return aud_svc.ramp_faults;
}
