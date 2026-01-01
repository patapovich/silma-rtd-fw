// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The audio output of an image that plays (spec/audio/README.md S9): every AUD_STEP_MS it brings
 * the receiver's audio path up, judges the stream, tells the service (svc/svc_audio.c) what it sees
 * and keeps a log of the service's states. Started and stopped by the setting Audio
 * (svc/svc_audio_set.c) or the debug command C5 48, so an image that gets neither leaves every
 * audio register at its boot value. The speaker amplifier stays muted (board/<board>/audio_out.c).
 * In a DP image the receive path says which receiver feeds the audio unit (A2): the verbs of both
 * have one form. Main context, code bank 7; every image but LAB (lib/audio_image.h).
 */
#include "ip/audio/audio.h"
#include "ip/dp_rx/dp_audio.h"
#include "ip/hdmi_rx/mac_audio.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/audio_play.h"
#include "lib/records.h"
#include "svc/svc_audio.h"

/* belief: ms of tracking before its slower code and before the stream counts */
#define AUD_TRACK_MS 100u

/* aud_on (software codes) */
#define AUD_SW_OFF  0u
#define AUD_SW_ON   1u
#define AUD_SW_STOP 2u /* on the way down: the service has no power view, its ramp still runs */

/* run.rx: steps of the receiver's audio path; 0-3 = hdmirx_audio_pll steps */
#define AUD_RX_PLL_TOP 3u
#define AUD_RX_SETUP   4u
#define AUD_RX_RUN     5u
#define AUD_RX_DARK    6u /* panel without power, DAC down: the audio path is off as well */

/* step while dark: the DAC start after a wake takes 700 ms, so nobody waits for it */
#define AUD_DARK_STEP_MS 100u

/* run.track */
#define AUD_TRACK_OFF    0u
#define AUD_TRACK_NEW    1u
#define AUD_TRACK_STEADY 2u
#define AUD_TRACK_END    3u /* the stream went; off after the ramp down, which needs the clock */

#define AUD_GEN_CODE 3u /* the generator runs at the 48 kHz clock: rate code 3 (A4) */

#define AUD_LOG_N 16u /* last states in the log, a power of two */

/* run.src: 0 = the HDMI receiver, 1 = the DP receiver (dprx_audio_path()) */
#define AUD_SRC_HDMI 0u

/* the DP receiver plays; an image with one input has no other receiver */
#if SILMA_DP
#define AUD_DP_PLAYS (run.src != AUD_SRC_HDMI)
#else
#define AUD_DP_PLAYS 0
#endif

/* AUD_RX(hdmi, dp): the verb of the receiver that plays */
#define AUD_RX(hdmi, dp) (AUD_DP_PLAYS ? (dp) : (hdmi))

/* the bench reads this block (spec/audio/README.md "Run block"): the order is part of it */
static struct {
	uint8_t rx;       /* AUD_RX_*, 0-3 PLL steps */
	uint8_t gen;      /* 1 = the generator plays, AUD_GEN_LINE_IN = the line-in */
	uint8_t gen_want; /* asked by C5 48; taken while nothing plays */
	uint8_t code;     /* rate code of the last poll */
	uint8_t track;    /* AUD_TRACK_* */
	uint8_t closed;   /* 1 = output gate closed: not LPCM, or an old gain still in use */
	uint8_t looks;    /* counts in sum */
	uint8_t faults;   /* FIFO flags seen while the tracking was steady, saturates */
	uint16_t sum;
	uint16_t t_track; /* start of the tracking */
	uint16_t gain;    /* volume read-back of the last step */
	uint8_t peak;     /* channels above the threshold since it was set: bit 1 L, bit 0 R */
	uint8_t restarts; /* set-ups of the receiver's audio path, saturates */
	uint8_t log_n;    /* states logged since the start, wraps */
	uint8_t log_st[AUD_LOG_N];
	uint8_t log_t_h[AUD_LOG_N]; /* time of the state, ms */
	uint8_t log_t_l[AUD_LOG_N];
	uint8_t src; /* AUD_SRC_*: the receiver that plays */
} XDATA __at(X_AUDIO_RUN) run;
STATIC_ASSERT(sizeof(run) <= AUDIO_RUN_LEN, "kernel/kshared.h keeps the room of the run block");
STATIC_ASSERT(PS_VCC_ON < PS_VIDEO && PS_VIDEO < PS_LIT && PS_LIT < PS_RETRAIN,
	      "the panel states between its power and a retrain are one range");

#if BOARD_AUDIO_LINE_IN
#define aud_linein_off() audio_linein(0u)
#define aud_linein_not()                        \
	do {                                    \
		if (run.gen != AUD_GEN_LINE_IN) \
			audio_linein(0u);       \
	} while (0)
#define aud_own_clock()                           \
	do {                                      \
		if (run.gen == AUD_GEN_LINE_IN) { \
			hdmirx_audio_linein();    \
			audio_linein(1u);         \
		} else {                          \
			hdmirx_audio_gen();       \
		}                                 \
	} while (0)
#else /* no line-in: the generator is the one source beside the receivers */
#define aud_linein_off() ((void)0)
#define aud_linein_not() ((void)0)
#define aud_own_clock()  hdmirx_audio_gen()
#endif

static uint8_t XDATA aud_on; /* AUD_SW_*; in the linker area: cleared at boot */

static void aud_count(uint8_t XDATA *n)
{
	if (*n != U8_MAX)
		(*n)++;
}

/* DAC clock range and ramp window of a rate: only while nothing plays */
static void aud_rate(uint8_t code)
{
	audio_out_range(audio_play_range(code));
	audio_dvc_window(audio_play_window(code));
}

static void aud_untrack(void)
{
	if (run.track != AUD_TRACK_OFF)
		run.track = AUD_TRACK_END;
}

/* the service arms and disarms the watchdog of the receiver that plays */
void audio_fifo_watch(uint8_t on)
{
	AUD_RX(hdmirx_audio_watch(on), dprx_audio_watch(on));
}

static void aud_track_on(void)
{
	AUD_RX(hdmirx_audio_track(1u), dprx_audio_track(1u));
	run.t_track = aud_view.now_ms;
	run.track = AUD_TRACK_NEW;
}

/* the sum of the counts is full: start the tracking of a rate that fits, end a wrong one */
static void aud_judge(void)
{
	if (!audio_play_rate_fits(run.code, run.sum)) {
		aud_untrack();
	} else if (run.track == AUD_TRACK_OFF) {
		aud_rate(run.code);
		aud_track_on();
	}
	run.looks = 0u;
	run.sum = 0u;
}

/*
 * the output gate of the samples: closed for a stream that is not LPCM, and while nothing may play
 * as long as the gain in use is not 0: it is the last one, or full scale after a reset, and no ramp
 * runs without samples. Behind the closed gate the volume block takes the target 0 at once. A
 * stream that turns out not to be LPCM is cut here, so the amplifier is muted before it (O4).
 */
static void aud_out_gate(uint8_t raw)
{
	uint8_t old = run.gain != 0u ? 1u : 0u;
	uint8_t open;

	run.closed = raw;
	if (old != 0u && svc_audio_state() <= AUD_ST_WAIT)
		run.closed = 1u;
	open = run.closed == 0u ? 1u : 0u;
	if (raw != 0u && svc_audio_state() == AUD_ST_PLAY)
		board_amp_mute(true);
	AUD_RX(hdmirx_audio_gate(open), dprx_audio_gate(open));
	audio_dvc_direct(run.closed & old);
}

/* one poll of a stream (O2); sets aud_view.stream_ok when its samples may play */
static void aud_stream(void)
{
	if (run.track == AUD_TRACK_END && svc_audio_state() <= AUD_ST_WAIT) {
		AUD_RX(hdmirx_audio_track(0u), dprx_audio_track(0u));
		run.track = AUD_TRACK_OFF;
	}
	if (rxaud.code != run.code) {
		run.code = rxaud.code;
		aud_untrack();
		run.looks = 0u;
		run.sum = 0u;
	} else {
		run.sum += U16(rxaud.count_h, rxaud.count_l);
		run.looks++;
		if (run.looks == AUDIO_LOOKS)
			aud_judge();
	}
	if (run.track == AUD_TRACK_NEW) {
		if ((uint16_t)(aud_view.now_ms - run.t_track) < AUD_TRACK_MS)
			return;
		AUD_RX(hdmirx_audio_steady(), dprx_audio_steady());
		/* flags of the start: the next poll shows new ones */
		AUD_RX(hdmirx_audio_fifo_clear(), dprx_audio_fifo_clear());
		run.track = AUD_TRACK_STEADY;
	} else if (run.track == AUD_TRACK_STEADY) {
		if ((rxaud.status & RXAUD_FIFO) != 0u) {
			aud_count(&run.faults);
			aud_track_on();
		} else if ((rxaud.status & (RXAUD_AVMUTE | RXAUD_RAW)) == 0u) {
			aud_view.stream_ok = 1u;
		}
	}
}

/* a new set-up of the receiver's audio path: PLL first */
static void aud_restart(void)
{
	run.rx = 0u;
	run.track = AUD_TRACK_OFF;
	run.code = 0u;
	run.closed = 1u;
	run.looks = 0u;
	run.sum = 0u;
}

/* the receiver's audio path and the audio PLL off */
static void aud_rx_stop(void)
{
	AUD_RX((void)0, dprx_audio_stop());
	hdmirx_audio_stop();
}

/* the receiver on the receive path becomes the one that plays; nothing plays now */
static void aud_source(void)
{
	AUD_RX((void)0, dprx_audio_stop());
	run.src = dprx_audio_path();
	hdmirx_audio_clk_src(run.src);
}

static void aud_setup(void)
{
	run.gen = run.gen_want;
	aud_linein_not();
	if (run.gen != 0u) {
		aud_rate(AUD_GEN_CODE); /* before its clock runs */
		aud_own_clock();
	} else {
		hdmirx_audio_play_init();
		AUD_RX((void)0, dprx_audio_init());
	}
	aud_count(&run.restarts);
	run.rx = AUD_RX_RUN;
}

/*
 * one poll of the receiver that plays, 0 = its set-up is gone. The audio PLL sits in the HDMI
 * receiver, whose set-up goes with its power: a DP stream asks for both.
 */
static uint8_t aud_poll(void)
{
	if (hdmirx_audio_poll() == 0u)
		return 0u;
	return AUD_RX(1u, dprx_audio_poll());
}

/* the receiver's side of a step; @power: AUD_SEE_RX = the receiver has power */
static void aud_receiver(uint8_t power)
{
	aud_view.stream_ok = 0u;
	if (aud_view.power == 0u && svc_audio_state() == AUD_ST_OFF) {
		/*
		 * power saving (O5): nothing plays before the panel has power again, so neither a
		 * source that goes on sending nor a look of the receiver service starts the PLL
		 */
		if (run.rx != AUD_RX_DARK) {
			if (power != 0u)
				aud_rx_stop();
			aud_linein_off();
		}
		run.rx = AUD_RX_DARK;
	} else if (power == 0u || run.rx == AUD_RX_DARK) {
		aud_restart();
	} else if (run.rx <= AUD_RX_PLL_TOP) {
		/* the PLL goes off only after the ramp down */
		if (run.rx != 0u || svc_audio_state() <= AUD_ST_WAIT) {
			if (run.rx == 0u) {
				/* an old gain may be left: nothing passes until the set-up */
				AUD_RX(hdmirx_audio_gate(0u), dprx_audio_gate(0u));
				aud_source();
			}
			hdmirx_audio_pll(run.rx);
			run.rx++;
		}
	} else if (run.rx == AUD_RX_SETUP) {
		aud_setup();
	} else if (run.gen != run.gen_want || run.src != dprx_audio_path()) {
		aud_restart();
	} else if (run.gen != 0u) {
		aud_out_gate(0u);
		aud_view.stream_ok = 1u;
	} else if (aud_poll() == 0u) {
		aud_restart();
	} else {
		aud_out_gate((rxaud.status & RXAUD_RAW) != 0u ? 1u : 0u);
		aud_stream();
	}
	/*
	 * the volume block is off behind a gate closed in this step and would take a target
	 * without a ramp: the service may start one from the next step on
	 */
	if (run.closed != 0u)
		aud_view.stream_ok = 0u;
}

static void aud_log(void)
{
	uint8_t s = svc_audio_state();
	uint8_t i = (uint8_t)((run.log_n - 1u) & (AUD_LOG_N - 1u));

	if (run.log_n != 0u && run.log_st[i] == s)
		return;
	i = run.log_n & (AUD_LOG_N - 1u);
	run.log_st[i] = s;
	run.log_t_h[i] = HI8(aud_view.now_ms);
	run.log_t_l[i] = LO8(aud_view.now_ms);
	run.log_n++;
}

/**
 * svc_audio_tick() - one step of the served EDID and of the audio output
 * @see: AUD_SEE_* bits: what svc/svc_audio_ev.c sees
 *
 * Context: main (svc/svc_audio_ev.c); BANKED: code bank 7.
 * Return: AUD_DO_HPD_LOW, AUD_DO_HPD_HIGH: what the caller drives; the other bits mean nothing
 */
uint8_t svc_audio_tick(uint8_t see) BANKED
{
	uint8_t ps = k_pnl_state;
	uint8_t act = svc_audio_edid_step(see);

	if (aud_on == AUD_SW_OFF) {
		if ((act & AUD_DO_STEP) != 0u)
			k_timer_start(TMR_AUDIO, AUD_STEP_MS);
		return act;
	}
	aud_view.now_ms = k_now16();
	aud_view.picture = see & AUD_SEE_PICTURE;
	aud_view.power = (aud_on == AUD_SW_ON && ps >= PS_VCC_ON && ps <= PS_RETRAIN) ? 1u : 0u;
	aud_receiver(see & AUD_SEE_RX);
	svc_audio_step();
	run.gain = audio_dvc_gain();
	run.peak |= audio_peak_flags();
	aud_log();
	if (aud_on == AUD_SW_STOP && svc_audio_state() == AUD_ST_OFF) {
		audio_peak_set(0u);
		if ((see & AUD_SEE_RX) != 0u)
			aud_rx_stop();
		aud_linein_off();
		aud_on = AUD_SW_OFF;
	}
	if ((act & AUD_DO_STEP) != 0u || (aud_on != AUD_SW_OFF && run.rx != AUD_RX_DARK))
		k_timer_start(TMR_AUDIO, AUD_STEP_MS);
	else if (aud_on != AUD_SW_OFF)
		k_timer_start(TMR_AUDIO, AUD_DARK_STEP_MS);
	return act;
}

/**
 * svc_audio_out() - audio output on, or down again
 * @on: 0 = mute, DAC and audio PLL off; else on: volume 0, not muted, no generator
 *
 * Context: main; BANKED: code bank 7.
 */
void svc_audio_out(uint8_t on) BANKED
{
	if (on == 0u) {
		if (aud_on != AUD_SW_OFF)
			aud_on = AUD_SW_STOP;
		return;
	}
	if (aud_on != AUD_SW_ON) {
		aud_view.user_mute = 0u;
		aud_view.vol = 0u;
		run.gen_want = 0u;
	}
	if (aud_on == AUD_SW_OFF) {
		aud_view.now_ms = k_now16();
		run.gen = 0u;
		run.src = AUD_SRC_HDMI;
		run.faults = 0u;
		run.peak = 0u;
		run.restarts = 0u;
		run.log_n = 0u;
		aud_restart();
		svc_audio_init();
		audio_out_stage(AUD_OUT_OFF); /* a warm restart may have left it up */
		audio_dvc_init();
		aud_rate(AUD_GEN_CODE); /* the window of the first ramp down */
		k_timer_start(TMR_AUDIO, AUD_STEP_MS);
	}
	aud_on = AUD_SW_ON;
}

/**
 * svc_audio_vol() - volume and user mute
 * @v: 0-100; bit 7 set = muted
 *
 * Context: main; BANKED: code bank 7.
 * Return: 0 = the output is off, nothing done
 */
uint8_t svc_audio_vol(uint8_t v) BANKED
{
	if (aud_on != AUD_SW_ON)
		return 0u;
	aud_view.user_mute = (v & AUD_VOL_MUTE) != 0u ? 1u : 0u;
	aud_view.vol = v & (uint8_t)(U8_MAX ^ AUD_VOL_MUTE);
	return 1u;
}

/**
 * svc_audio_gen() - internal sine generator instead of the stream
 * @on: 0 = the stream
 *
 * Context: main; BANKED: code bank 7.
 * Return: 0 = the output is off, nothing done
 */
uint8_t svc_audio_gen(uint8_t on) BANKED
{
	if (aud_on != AUD_SW_ON)
		return 0u;
	run.gen_want = on;
	return 1u;
}

/**
 * svc_audio_peak() - peak detector with a new threshold, its result cleared
 * @level: threshold in 1/128 of full scale; 0 = off
 *
 * Context: main; BANKED: code bank 7.
 * Return: 0 = the output is off, nothing done
 */
uint8_t svc_audio_peak(uint8_t level) BANKED
{
	if (aud_on != AUD_SW_ON)
		return 0u;
	audio_peak_set(level);
	run.peak = 0u;
	return 1u;
}
