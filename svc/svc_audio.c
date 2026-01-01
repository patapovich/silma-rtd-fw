// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Audio service (design:audio): DAC start timers, play gate, mute / unmute order. The order is the
 * one of spec/audio/README.md O3 / O4 (from the reference code and the stock binary; no
 * trace holds an unmute): on unmute the volume ramps up first and the amp is released last; on
 * mute the amp is muted first and the volume ramps down after. Power saving mutes the same way and
 * powers the DAC down only after the ramp (O5), so the jack output does not pop either. The amp is
 * released only on a board that allows it (BOARD_AUDIO_AMP_RELEASE); every other path leaves it
 * muted.
 */
#include "lib/audio.h"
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
} XDATA aud_svc;

static void aud_enter(uint8_t s, uint16_t now_ms)
{
	aud_svc.state = s;
	aud_svc.t0_ms = now_ms;
}

/* the unsigned 16-bit difference keeps the timers right across the wrap of now_ms */
static bool aud_after(uint16_t now_ms, uint16_t ms)
{
	return (uint16_t)(now_ms - aud_svc.t0_ms) >= ms;
}

static void aud_target(uint16_t t)
{
	aud_svc.target = t;
	audio_dvc_target(t);
}

/* gate of O2: user mute off, samples arriving, picture active (DAC ready = the state itself) */
static bool aud_gate(const struct audio_view *v)
{
	return !v->user_mute && v->stream_ok && v->picture;
}

/* mute (O4): the amp first, then the volume target 0; the ramp down ends in RAMP_DOWN */
static void aud_mute(uint16_t now_ms)
{
	board_amp_mute(true);
	aud_target(0u);
	aud_enter(AUD_ST_RAMP_DOWN, now_ms);
}

/* the DAC down through depop (O5); the amp is muted and the volume is 0 already */
static void aud_dac_off(uint16_t now_ms)
{
	board_amp_mute(true);
	audio_fifo_watch(false);
	audio_dac_stage(AUD_DAC_OFF);
	aud_enter(AUD_ST_OFF, now_ms);
}

/**
 * svc_audio_init() - reset state: DAC off, amp muted, volume 0
 */
void svc_audio_init(void)
{
	board_amp_mute(true);
	aud_target(0u);
	aud_svc.state = AUD_ST_OFF;
	aud_svc.t0_ms = 0u;
	aud_svc.vol = 0u;
	aud_svc.ramp_faults = 0u;
}

/* DAC start stages (A16): each stage after its time; power gone: straight down (volume is 0) */
static void aud_step_dac(const struct audio_view *v, uint16_t now_ms)
{
	if (!v->power) {
		if (aud_svc.state != AUD_ST_OFF)
			aud_dac_off(now_ms);
		return;
	}
	switch (aud_svc.state) {
	case AUD_ST_OFF:
		audio_dac_stage(AUD_DAC_INIT);
		aud_enter(AUD_ST_DAC_INIT, now_ms);
		break;
	case AUD_ST_DAC_INIT:
		if (aud_after(now_ms, AUD_DAC_CHARGE_MS)) {
			audio_dac_stage(AUD_DAC_CHARGE);
			aud_enter(AUD_ST_DAC_CHG, now_ms);
		}
		break;
	case AUD_ST_DAC_CHG:
		if (aud_after(now_ms, AUD_DAC_DEPOP_MS)) {
			audio_dac_stage(AUD_DAC_DEPOP);
			aud_enter(AUD_ST_DAC_DEPOP, now_ms);
		}
		break;
	case AUD_ST_DAC_DEPOP:
		if (aud_after(now_ms, AUD_DAC_NORMAL_MS)) {
			audio_dac_stage(AUD_DAC_NORMAL);
			aud_enter(AUD_ST_WAIT, now_ms);
		}
		break;
	default: /* not a state: back to the safe state */
		aud_target(0u);
		aud_dac_off(now_ms);
		break;
	}
}

/**
 * svc_audio_step() - one step of the service
 * @v: what the service sees now
 * @now_ms: time in ms (wraps; every timed state is far below 65 s)
 */
void svc_audio_step(const struct audio_view *v, uint16_t now_ms)
{
	switch (aud_svc.state) {
	case AUD_ST_WAIT:
		if (!v->power) {
			aud_dac_off(now_ms);
		} else if (aud_gate(v)) {
			/* unmute (O3): watchdog on, volume ramp up; the amp waits for the ramp */
			audio_fifo_watch(true);
			aud_svc.vol = v->vol;
			aud_target(audio_vol_target(v->vol));
			aud_enter(AUD_ST_RAMP_UP, now_ms);
		}
		break;
	case AUD_ST_RAMP_UP:
		if (!v->power || !aud_gate(v)) {
			aud_mute(now_ms);
		} else if (v->vol != aud_svc.vol) {
			/* a new volume during the ramp: a new target, the ramp time starts again */
			aud_svc.vol = v->vol;
			aud_target(audio_vol_target(v->vol));
			aud_svc.t0_ms = now_ms;
		} else if (audio_dvc_done(aud_svc.target)) {
			/* the amp last, and only where the board allows it (S2) */
			if (BOARD_AUDIO_AMP_RELEASE)
				board_amp_mute(false);
			aud_enter(AUD_ST_PLAY, now_ms);
		} else if (aud_after(now_ms, AUD_RAMP_UP_MAX_MS)) {
			if (aud_svc.ramp_faults < AUD_COUNT_MAX)
				aud_svc.ramp_faults++;
			aud_mute(now_ms);
		}
		break;
	case AUD_ST_PLAY:
		if (!v->power || !aud_gate(v)) {
			aud_mute(now_ms);
		} else if (v->vol != aud_svc.vol) {
			aud_svc.vol = v->vol;
			aud_target(audio_vol_target(v->vol));
		}
		break;
	case AUD_ST_RAMP_DOWN:
		/* the ramp runs to its end even when the gate opens again (O4) */
		if (audio_dvc_done(aud_svc.target) || aud_after(now_ms, AUD_RAMP_DOWN_MAX_MS)) {
			if (!v->power) {
				aud_dac_off(now_ms);
			} else {
				audio_fifo_watch(false);
				aud_enter(AUD_ST_WAIT, now_ms);
			}
		}
		break;
	default:
		aud_step_dac(v, now_ms);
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
