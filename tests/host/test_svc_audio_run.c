// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the audio output of an image: svc/svc_audio_run.c with the real service
 * (svc/svc_audio.c) and the real math (lib/audio_play.c), over a fake receiver, volume block and
 * DAC. Proves: nothing happens before C5 48 04 01; the order of the start (amp muted, volume 0, PLL
 * steps before the set-up); a stream plays only with a rate that fits its count, 100 ms after the
 * tracking began, as LPCM, without AVMUTE, on a lit panel; the clock range and the ramp window
 * change only while nothing plays; a rate change, a FIFO flag, a non-LPCM stream and a receiver
 * without power mute and come back; a panel without power takes the DAC and then the audio PLL
 * down, and nothing touches a register until it is back; the generator starts after the ramp down;
 * the way down ends with the DAC and then the audio PLL off; the amplifier is never released; the
 * log keeps the order. With svc/svc_audio_set.c: the setting Audio brings the EDID with audio (a
 * hot-plug pulse of 200 ms, none before the receiver raised the line, none while the store writes)
 * and the output at the stored volume and mute, and takes both away.
 *
 * test_svc_audio_run_dp is the same file as a DP image: every case runs with each receiver on the
 * receive path, the verbs of the other one are not called, and a path that changes while audio
 * plays mutes first, stops the DP receiver's audio and starts the new one with its clock source.
 *
 * test_svc_audio_run_linein is the same file for a board with a line-in: it plays like the
 * generator, starts and ends behind a volume of 0 and is off whenever something else plays, in
 * power saving and with the output off.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

#define __at(a) /* placed by the linker on the target */
#define __bit   uint8_t
#define __interrupt(n)
#define __naked
#include "lib/audio_play.c"
#include "svc/svc_audio.c"
#include "svc/svc_audio_run.c"
#include "svc/svc_audio_set.c"

volatile uint8_t DATA k_pnl_state;
struct rxaud_state rxaud; /* kernel/xram_abs.c */
struct audio_view aud_view;

#define FLAG_AVMUTE RXAUD_AVMUTE
#define FLAG_RAW    RXAUD_RAW
#define FLAG_OVER   RXAUD_FIFO

static uint16_t now;
static uint16_t timer; /* ms until EV_AUDIO; 0 = stopped */
static bool rx_power;  /* the receiver's power group */
static bool rx_set;    /* its audio set-up is in place (lost with the power) */
static uint8_t s_code; /* what the source sends */
static uint16_t s_count;
static uint8_t s_flags; /* live flags */
static uint8_t s_fifo;  /* latched FIFO flags */
static uint8_t lit;
static uint16_t dvc_set, dvc_live;
static uint8_t dac, range, window;
static uint8_t pll; /* PLL steps done, bit per step; 0 = off */
static bool gen, tracking, watch, gate_open;
static uint16_t t_down; /* last ms of a ramp down */
static bool direct;     /* the gain follows the target at once */
static uint8_t peak_in;
static unsigned int calls;    /* register work of any verb */
static unsigned int loud_pll; /* PLL starts while the volume was open */
static uint16_t ramp;         /* volume steps of the block in 10 ms */
static uint16_t t_on;         /* the tracking began */

static bool dp_path;   /* the receive path is the DP receiver's */
static uint8_t clk_dp; /* the receiver that steers the audio PLL */
static bool dp_set;    /* the DP receiver's set-up is in place */

#if SILMA_DP
uint8_t dprx_audio_path(void)
{
	return dp_path ? 1u : 0u;
}
#endif

static bool audible(void)
{
	return dvc_live != 0u && gate_open && (gen || tracking);
}

void hdmirx_audio_clk_src(uint8_t dp)
{
	calls++;
	EXPECT(!audible(), "the clock source changes while it plays");
	EXPECT(!dp_set, "the DP receiver's audio still runs");
	clk_dp = dp;
}

void hdmirx_audio_pll(uint8_t step)
{
	calls++;
	EXPECT(clk_dp == (dp_path ? 1u : 0u) || step != 0u, "PLL started on the wrong source");
	EXPECT(rx_power, "PLL step without power");
	EXPECT(step == 0u || pll == (uint8_t)((1u << step) - 1u), "PLL step %u after %02X", step,
	       pll);
	EXPECT(!gate_open, "PLL step %u with the gate open", step);
	pll = step == 0u ? 1u : (uint8_t)(pll | (1u << step));
	rx_set = false;
	if (step == 0u && audible())
		loud_pll++;
}

void hdmirx_audio_play_init(void)
{
	calls++;
	EXPECT(pll == 0x0Fu, "set-up with the PLL at %02X", pll);
	gen = false;
	tracking = false;
	gate_open = false;
	rx_set = true;
}

void hdmirx_audio_gen(void)
{
	calls++;
	EXPECT(pll == 0x0Fu, "generator with the PLL at %02X", pll);
	EXPECT(!audible(), "the generator starts into an open volume");
	gen = true;
	gate_open = false;
	rx_set = true;
}

uint8_t hdmirx_audio_poll(void)
{
	EXPECT(rx_power, "poll without power");
	if (!rx_set)
		return 0u;
	rxaud.status = s_flags | s_fifo;
	rxaud.code = s_code;
	rxaud.count_h = HI8(s_count);
	rxaud.count_l = LO8(s_count);
	return 1u;
}

/* the verbs both receivers have */
static void rx_track(uint8_t on)
{
	calls++;
	tracking = on != 0u;
	t_on = now;
}

static void rx_steady(void)
{
	EXPECT(tracking, "steady code without tracking");
	EXPECT((uint16_t)(now - t_on) >= 100u, "steady after %u ms", (uint16_t)(now - t_on));
}

static void rx_watch(uint8_t on)
{
	watch = on != 0u;
	if (watch)
		s_fifo = 0u;
}

/* a verb of the receiver @dp: the one that was started, whatever the path says by now */
#define EXPECT_RX(dp) EXPECT(clk_dp == (dp), "%s: receiver %u plays", __func__, clk_dp)

void hdmirx_audio_track(uint8_t on)
{
	EXPECT_RX(0u);
	rx_track(on);
}

void hdmirx_audio_steady(void)
{
	EXPECT_RX(0u);
	rx_steady();
}

void hdmirx_audio_gate(uint8_t open)
{
	/* a start closes it first, before the clock source is written */
	if (open != 0u || dp_set)
		EXPECT_RX(0u);
	gate_open = open != 0u;
}

void hdmirx_audio_fifo_clear(void)
{
	EXPECT_RX(0u);
	s_fifo = 0u;
}

void hdmirx_audio_watch(uint8_t on)
{
	EXPECT_RX(0u);
	rx_watch(on);
}

#if SILMA_DP
void dprx_audio_init(void)
{
	EXPECT_RX(1u);
	EXPECT(rx_set, "DP set-up before the HDMI receiver's");
	dp_set = true;
}

uint8_t dprx_audio_poll(void)
{
	EXPECT_RX(1u);
	return dp_set ? 1u : 0u;
}

void dprx_audio_track(uint8_t on)
{
	EXPECT_RX(1u);
	rx_track(on);
}

void dprx_audio_steady(void)
{
	EXPECT_RX(1u);
	rx_steady();
}

void dprx_audio_gate(uint8_t open)
{
	EXPECT_RX(1u);
	gate_open = open != 0u;
}

void dprx_audio_fifo_clear(void)
{
	EXPECT_RX(1u);
	s_fifo = 0u;
}

void dprx_audio_watch(uint8_t on)
{
	EXPECT_RX(1u);
	rx_watch(on);
}

void dprx_audio_stop(void)
{
	EXPECT_RX(1u);
	EXPECT(!audible(), "the DP receiver's audio stops while it plays");
	dp_set = false;
	tracking = false;
	gate_open = false;
}

static unsigned int dp_edid_runs; /* copies for the USB-C input */

static bool dp_low; /* the USB-C source was told HPD low for the copy */

void svc_dp_replug(void)
{
	dp_low = true;
}

static uint8_t dp_edid_vary; /* the copy offers variable refresh */

void ddc_dp_edid(uint8_t vary)
{
	EXPECT(dp_low, "the EDID of the USB-C input changes without a new read");
	dp_low = false;
	dp_edid_vary = vary;
	dp_edid_runs++;
}
#endif

#if BOARD_AUDIO_LINE_IN
static bool linein, line_clk;

void audio_linein(uint8_t on)
{
	EXPECT(!audible() && dvc_set == 0u, "line-in %u with the volume open", on);
	EXPECT(on == 0u || dac != AUD_OUT_OFF, "line-in before the DAC has power");
	EXPECT(on == 0u || (line_clk && pll != 0u), "the converter before its clock");
	linein = on != 0u;
	if (on == 0u)
		line_clk = false;
}

void hdmirx_audio_linein(void)
{
	hdmirx_audio_gen();
	line_clk = true;
}
#endif

void hdmirx_audio_stop(void)
{
	EXPECT(dac == AUD_OUT_OFF, "PLL off before the DAC");
	pll = 0u;
	gen = false;
	tracking = false;
	rx_set = false;
}

void audio_out_stage(uint8_t stage)
{
	calls++;
	dac = stage;
}

void audio_out_range(uint8_t r)
{
	EXPECT(!audible(), "clock range changed while it plays");
	range = r;
}

void audio_dvc_init(void)
{
	EXPECT(dvc_set == 0u, "volume block started at target %u", dvc_set);
}

void audio_dvc_window(uint8_t samples)
{
	EXPECT(!audible(), "ramp window changed while it plays");
	window = samples;
}

void audio_dvc_direct(uint8_t on)
{
	direct = on != 0u;
	if (direct) {
		EXPECT(!gate_open, "gain %u set at once with the gate open", dvc_live);
		dvc_set = 0u;
		dvc_live = 0u;
	}
}

void audio_dvc_target(uint16_t target)
{
	calls++;
	EXPECT(target == 0u || !direct, "target %u without a ramp", target);
	EXPECT(target == 0u || dvc_set != 0u || dvc_live == 0u, "ramp up from gain %u", dvc_live);
	dvc_set = target;
}

uint16_t audio_dvc_gain(void)
{
	return dvc_live;
}

bool audio_dvc_done(uint16_t target)
{
	return dvc_live == target;
}

void audio_peak_set(uint8_t level)
{
	(void)level;
}

uint8_t audio_peak_flags(void)
{
	return audible() ? peak_in : 0u;
}

void audio_amp_mute(bool mute)
{
	EXPECT(mute, "amplifier released in state %u", svc_audio_state());
}

uint16_t k_now16(void)
{
	return now;
}

void k_timer_start(uint8_t id, uint16_t ms)
{
	EXPECT(id == TMR_AUDIO && ms != 0u, "timer %u, %u ms", id, ms);
	timer = ms;
}

static bool hpd;               /* the hot-plug line */
static bool hpd_raised;        /* the receiver service raised it after its init */
static uint16_t t_hpd;         /* last change of the line */
static uint8_t edid;           /* features of the served EDID */
static unsigned int edid_runs; /* copies written */
static uint8_t writing;        /* the store works on the flash */

static void hpd_drive(bool asserted)
{
	EXPECT(hpd_raised, "hot-plug driven before the receiver raised it");
	EXPECT(!asserted || (uint16_t)(now - t_hpd) >= 200u, "hot-plug low for %u ms",
	       (uint16_t)(now - t_hpd));
	hpd = asserted;
	t_hpd = now;
}

uint8_t ddc_edid_features(uint8_t feat)
{
	EXPECT(!hpd, "the EDID changes with the hot-plug line high");
	EXPECT(writing == 0u, "the EDID changes while the store writes");
	edid = feat;
	edid_runs++;
	return 1u;
}

uint8_t svc_set_writing(void)
{
	return writing;
}

/* the caller's side (svc/svc_audio_ev.c): it drives the hot-plug line */
static void tick(uint8_t seen)
{
	uint8_t act = svc_audio_tick(seen);

	EXPECT((act & (AUD_DO_HPD_LOW | AUD_DO_HPD_HIGH)) != (AUD_DO_HPD_LOW | AUD_DO_HPD_HIGH),
	       "both levels asked");
	if ((act & AUD_DO_HPD_LOW) != 0u)
		hpd_drive(false);
	if ((act & AUD_DO_HPD_HIGH) != 0u)
		hpd_drive(true);
}

static uint8_t see(void)
{
	return (uint8_t)((lit != 0u ? AUD_SEE_PICTURE : 0u) | (rx_power ? AUD_SEE_RX : 0u) |
			 (hpd_raised ? AUD_SEE_HPD : 0u));
}

/* ms of time: the volume block ramps by @ramp each 10 ms, the timer fires */
static void run_ms(unsigned int ms)
{
	while (ms-- != 0u) {
		now++;
		/* no samples, no ramp: the old gain stays */
		if (now % 10u == 0u && dvc_live != dvc_set && !direct && gate_open &&
		    (gen || tracking)) {
			int d = (int)dvc_set - (int)dvc_live;

			d = d > ramp ? ramp : d < -(int)ramp ? -(int)ramp : d;
			dvc_live = (uint16_t)(dvc_live + d);
		}
		if (timer != 0u && --timer == 0u)
			tick(see());
		if (svc_audio_state() == AUD_ST_RAMP_DOWN)
			t_down = now;
		/* a ramp down that did not end: the gate closes in the next step */
		EXPECT(!audible() || svc_audio_state() > AUD_ST_WAIT ||
			       (uint16_t)(now - t_down) <= 10u,
		       "gain %u heard in state %u", dvc_live, svc_audio_state());
	}
}

static void source(uint8_t code, uint16_t count, uint8_t flags)
{
	s_code = code;
	s_count = count;
	s_flags = flags;
}

static void fresh(void)
{
	memset(&run, 0xA5, sizeof(run)); /* not cleared at boot */
	memset(&aud_svc, 0xA5, sizeof(aud_svc));
	memset(&aud_view, 0xA5, sizeof(aud_view));
	aud_on = 0u;                          /* cleared at boot */
	memset(&aud_set, 0, sizeof(aud_set)); /* the same */
	hpd = true;
	hpd_raised = true;
	edid = 0u;
	edid_runs = 0u;
	writing = 0u;
	now = 65000u; /* every case crosses the wrap */
	timer = 0u;
	rx_power = true;
	rx_set = false;
	dp_set = false;
	clk_dp = 0u;
	source(3u, 96u, 0u);
	s_fifo = 0u;
	lit = 1u;
	k_pnl_state = PS_LIT;
	dvc_set = 0x3FFFu; /* the reset state of the block: full scale */
	dvc_live = 0x3FFFu;
	direct = false;
	dac = AUD_OUT_OFF;
	pll = 0u;
	range = U8_MAX;
	window = 0u;
	gen = false;
	tracking = false;
	watch = false;
	peak_in = 3u;
	calls = 0u;
	loud_pll = 0u;
	ramp = 2048u; /* an eighth of full scale */
}

#define EXPECT_ST(want)                                                             \
	EXPECT(svc_audio_state() == (want), "state %u, want %u", svc_audio_state(), \
	       (unsigned int)(want))

static void up_and_play(uint8_t vol)
{
	fresh();
	svc_audio_out(1u);
	EXPECT(svc_audio_vol(vol) == 1u, "volume refused");
	run_ms(1300u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(dvc_live == audio_vol_target(vol), "gain %u", dvc_live);
}

static void test_idle(void)
{
	fresh();
	tick(1u);
	svc_audio_out(0u);
	EXPECT(svc_audio_vol(50u) == 0u && svc_audio_gen(1u) == 0u && svc_audio_peak(1u) == 0u,
	       "an operation before the output is up");
	run_ms(1000u);
	EXPECT(calls == 0u && timer == 0u, "%u calls before the output is up", calls);
}

static void test_start(void)
{
	uint8_t i;

	fresh();
	svc_audio_out(1u);
	EXPECT(dvc_set == 0u, "target %u at the start", dvc_set);
	EXPECT(aud_view.vol == 0u && aud_view.user_mute == 0u, "volume %u, mute %u at the start",
	       aud_view.vol, aud_view.user_mute);
	run_ms(600u);
	EXPECT(tracking && window == 37u && range == AUDIO_RANGE_LOW, "tracking %u, window %u",
	       tracking, window);
	EXPECT(dvc_set == 0u, "volume before the DAC is ready");
	(void)svc_audio_vol(50u);
	run_ms(700u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(run.gain == 0x1FFFu && watch && run.restarts == 1u, "gain %u", run.gain);
	/* the log: the DAC stages, then the play */
	EXPECT(run.log_n == 6u, "%u states", run.log_n);
	for (i = 0u; i < run.log_n; i++) {
		static const uint8_t want[] = { AUD_ST_DAC_INIT, AUD_ST_DAC_CHG, AUD_ST_DAC_DEPOP,
						AUD_ST_WAIT,     AUD_ST_RAMP_UP, AUD_ST_PLAY };
		static const uint16_t after[] = { 0u, 100u, 500u, 100u, 0u, 0u };
		uint16_t t = U16(run.log_t_h[i], run.log_t_l[i]);
		uint16_t p = i == 0u ? t : U16(run.log_t_h[i - 1u], run.log_t_l[i - 1u]);

		EXPECT(run.log_st[i] == want[i], "log %u = %u", i, run.log_st[i]);
		EXPECT((uint16_t)(t - p) >= after[i], "stage %u after %u ms", i, (uint16_t)(t - p));
	}
}

static void test_volumes(void)
{
	uint8_t v;

	up_and_play(0u);
	for (v = 10u; v <= 100u; v += 10u) {
		(void)svc_audio_vol(v);
		run_ms(200u);
		EXPECT(run.gain == audio_vol_target(v), "volume %u: gain %u", v, run.gain);
	}
	(void)svc_audio_vol(AUD_VOL_MUTE | 70u);
	run_ms(200u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT(run.gain == 0u && !watch, "mute: gain %u", run.gain);
	(void)svc_audio_vol(70u);
	run_ms(200u);
	EXPECT_ST(AUD_ST_PLAY);
}

static void test_rate(void)
{
	fresh();
	/* the start some sources make: 34.16 kHz, the detector says 32 kHz: never plays */
	source(1u, 68u, 0u);
	svc_audio_out(1u);
	(void)svc_audio_vol(50u);
	run_ms(2000u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT(!tracking, "tracks 34.16 kHz");
	source(3u, 96u, 0u);
	run_ms(500u);
	EXPECT_ST(AUD_ST_PLAY);
	/* 48 -> 96 kHz while it plays: a slow ramp down, then the new range and window, play */
	ramp = 512u;
	source(6u, 192u, 0u);
	run_ms(20u);
	EXPECT(tracking && dvc_set == 0u, "the ramp down has no clock");
	run_ms(100u);
	EXPECT(tracking && range == AUDIO_RANGE_LOW && dvc_live != 0u,
	       "set to the new rate before the ramp down is over");
	ramp = 2048u;
	run_ms(600u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(range == AUDIO_RANGE_MID && window == 75u, "range %u window %u", range, window);
	/* the same code, another count: judged again while it plays */
	s_count = 150u;
	run_ms(200u);
	EXPECT_ST(AUD_ST_WAIT);
	/* no samples */
	source(3u, 96u, 0u);
	run_ms(600u);
	EXPECT_ST(AUD_ST_PLAY);
	source(0u, 0u, 0u);
	run_ms(200u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT(run.gain == 0u && !tracking, "gain %u, tracking %u", run.gain, tracking);
}

static void test_stream(void)
{
	up_and_play(100u);
	s_flags = FLAG_AVMUTE;
	run_ms(150u);
	EXPECT_ST(AUD_ST_WAIT);
	s_flags = 0u;
	run_ms(150u);
	EXPECT_ST(AUD_ST_PLAY);
	s_flags = FLAG_RAW;
	run_ms(150u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT(!gate_open, "gate open for a stream that is not LPCM");
	s_flags = 0u;
	run_ms(150u);
	EXPECT(gate_open, "gate closed for LPCM");
	EXPECT_ST(AUD_ST_PLAY);
	/* a FIFO flag: mute, counted once, 100 ms of tracking before it plays again */
	s_fifo = FLAG_OVER;
	run_ms(20u);
	EXPECT_ST(AUD_ST_RAMP_DOWN);
	EXPECT(run.faults == 1u, "%u faults", run.faults);
	run_ms(300u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(run.faults == 1u, "%u faults", run.faults);
	/* the panel dark: mute; the receiver without power: the set-up runs again */
	lit = 0u;
	run_ms(150u);
	EXPECT_ST(AUD_ST_WAIT);
	lit = 1u;
	rx_power = false;
	rx_set = false;
	pll = 0u;
	run_ms(150u);
	EXPECT_ST(AUD_ST_WAIT);
	rx_power = true;
	run_ms(600u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(run.restarts == 2u, "%u set-ups", run.restarts);
	/* the set-up lost with the power on (a reset between two steps): it runs again */
	rx_set = false;
	run_ms(600u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(run.restarts == 3u, "%u set-ups", run.restarts);
	/* the detector switched off by hand (C5 48 00 00), a slow ramp: the PLL stays until 0 */
	loud_pll = 0u;
	ramp = 1024u;
	rx_set = false;
	run_ms(100u);
	EXPECT(pll == 0x0Fu && dvc_live != 0u, "PLL %02X with the gain at %u", pll, dvc_live);
	run_ms(900u);
	EXPECT(loud_pll == 0u, "PLL off while it plays");
	ramp = 2048u;
	EXPECT_ST(AUD_ST_PLAY);
	/* power saving: DAC off, and the whole start after it */
	k_pnl_state = PS_GA_DOWN;
	run_ms(200u);
	EXPECT_ST(AUD_ST_OFF);
	EXPECT(timer != 0u, "the step stopped in power saving");
	k_pnl_state = PS_LIT;
	run_ms(1200u);
	EXPECT_ST(AUD_ST_PLAY);
}

static void test_generator(void)
{
	up_and_play(50u);
	EXPECT(run.peak == 0u || run.peak == 3u, "peak %u", run.peak);
	EXPECT(svc_audio_gen(1u) == 1u, "generator refused");
	run_ms(400u);
	EXPECT(gen && loud_pll == 0u, "generator %u, %u PLL starts with the volume open", gen,
	       loud_pll);
	EXPECT_ST(AUD_ST_PLAY);
	(void)svc_audio_peak(0x20u);
	run_ms(20u);
	EXPECT(run.peak == 3u, "peak %u", run.peak);
	source(0u, 0u, 0u); /* the stream does not matter now */
	run_ms(200u);
	EXPECT_ST(AUD_ST_PLAY);
	(void)svc_audio_gen(0u);
	run_ms(400u);
	EXPECT(!gen, "generator still on");
	EXPECT_ST(AUD_ST_WAIT);
}

/* the gain after a reset is full scale: to 0 at once behind the closed gate, then the ramp up */
static void test_full_scale(void)
{
	fresh();
	source(0u, 0u, 0u);
	svc_audio_out(1u);
	(void)svc_audio_vol(50u);
	run_ms(900u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT(run.gain == 0u && gate_open && !direct, "gain %u, gate %u, direct %u", run.gain,
	       gate_open, direct);
	source(3u, 96u, 0u);
	run_ms(500u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(gate_open, "gate closed in play");
	/* the samples stop inside the ramp down: 400 ms, then the old gain goes at once */
	ramp = 0u;
	source(0u, 0u, 0u);
	run_ms(300u);
	EXPECT_ST(AUD_ST_RAMP_DOWN);
	run_ms(200u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT(run.gain == 0u && gate_open && !direct, "gain %u, gate %u, direct %u", run.gain,
	       gate_open, direct);
	ramp = 2048u;
	source(3u, 96u, 0u);
	run_ms(500u);
	EXPECT_ST(AUD_ST_PLAY);
	/* the hardware closed it (PLL without lock): open again in the next step */
	gate_open = false;
	run_ms(20u);
	EXPECT(gate_open, "gate not opened again");
	/* the generator as the first source: the clock range is set before its clock runs */
	fresh();
	svc_audio_out(1u);
	(void)svc_audio_vol(50u);
	(void)svc_audio_gen(1u);
	run_ms(1300u);
	EXPECT_ST(AUD_ST_PLAY);
}

/* the mute goes away inside a ramp down that hits its time limit: up again from 0 and by a ramp */
static void test_ramp_limit(void)
{
	up_and_play(50u);
	ramp = 0u;
	(void)svc_audio_vol(0x80u | 50u);
	run_ms(300u);
	EXPECT_ST(AUD_ST_RAMP_DOWN);
	(void)svc_audio_vol(50u);
	run_ms(200u);
	EXPECT_ST(AUD_ST_RAMP_UP);
	EXPECT(dvc_live == 0u && dvc_set == audio_vol_target(50u) && gate_open && !direct,
	       "gain %u, target %u, gate %u, direct %u", dvc_live, dvc_set, gate_open, direct);
	ramp = 2048u;
	run_ms(200u);
	EXPECT_ST(AUD_ST_PLAY);
}

static void test_down(void)
{
	up_and_play(100u);
	svc_audio_out(0u);
	EXPECT(svc_audio_vol(10u) == 0u, "volume on the way down");
	run_ms(20u);
	EXPECT(dac == AUD_OUT_NORMAL && pll != 0u, "cut off before the ramp");
	run_ms(300u);
	EXPECT(dac == AUD_OUT_OFF && pll == 0u && timer == 0u && dvc_live == 0u, "not down: %u",
	       dac);
	/* up again */
	svc_audio_out(1u);
	(void)svc_audio_vol(30u);
	run_ms(1300u);
	EXPECT_ST(AUD_ST_PLAY);
	/* down and up inside the ramp: goes on without a second start */
	svc_audio_out(0u);
	run_ms(20u);
	svc_audio_out(1u);
	run_ms(300u);
	EXPECT(run.gain == 0u && run.restarts == 1u, "gain %u, %u set-ups", run.gain, run.restarts);
	(void)svc_audio_vol(30u);
	run_ms(300u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(run.gain == audio_vol_target(30u), "gain %u", run.gain);
	/* a warm restart left the DAC up: off before the start */
	fresh();
	dac = AUD_OUT_NORMAL;
	svc_audio_out(1u);
	EXPECT(dac == AUD_OUT_OFF && window == 37u, "DAC %u, window %u", dac, window);
}

/* power saving: the PLL goes with the DAC, no register work until the panel has power again */
static void test_dark(void)
{
	unsigned int n;

	up_and_play(50u);
	lit = 0u;
	k_pnl_state = PS_HELD_OFF;
	run_ms(20u);
	EXPECT(dac == AUD_OUT_NORMAL && pll != 0u, "cut off before the ramp");
	run_ms(400u);
	EXPECT(dac == AUD_OUT_OFF && pll == 0u && dvc_live == 0u, "dark: DAC %u, PLL %02X", dac,
	       pll);
	/* the source goes on; the receiver's power goes and comes back for its looks */
	n = calls;
	run_ms(500u);
	rx_power = false;
	run_ms(500u);
	rx_power = true;
	run_ms(500u);
	EXPECT(calls == n && pll == 0u, "%u register calls in the dark", calls - n);
	/* Audio Off and On in the dark: still nothing but the way down */
	svc_audio_out(0u);
	run_ms(200u);
	EXPECT(timer == 0u, "off, but the timer runs");
	svc_audio_out(1u);
	EXPECT(svc_audio_vol(50u) == 1u, "volume refused");
	run_ms(500u);
	EXPECT(pll == 0u && dac == AUD_OUT_OFF && timer != 0u, "started in the dark: PLL %02X",
	       pll);
	k_pnl_state = PS_LIT;
	lit = 1u;
	run_ms(1400u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(run.gain == audio_vol_target(50u) && loud_pll == 0u, "gain %u", run.gain);
	/* a set-up that waits for the ramp when the panel goes: the PLL is off all the same */
	EXPECT(svc_audio_gen(1u) == 1u, "generator refused");
	run_ms(10u);
	k_pnl_state = PS_HELD_OFF;
	lit = 0u;
	run_ms(600u);
	EXPECT(pll == 0u && dac == AUD_OUT_OFF, "PLL %02X left on", pll);
}

/* the store hands its values over (svc/svc_set.c values_out(), set_put_value()) */
static uint8_t hdr_on;
static uint8_t vrr_on;

static void setting(uint8_t audio, uint8_t vol, uint8_t mute)
{
	static uint8_t live[SV_COUNT];

	memset(live, 0xEE, sizeof(live));
	live[SV_AUDIO] = audio;
	live[SV_VOLUME] = vol;
	live[SV_AUDIO_MUTE] = mute;
	live[SV_HDR] = hdr_on;
	live[SV_VRR] = vrr_on;
	live[SV_FREESYNC] = 0u;
	svc_audio_values(live);
}

static void test_setting(void)
{
	fresh();
	/* Off, and the 1 of old records: nothing at all */
	setting(0u, 50u, 0u);
	setting(1u, 50u, 0u);
	run_ms(100u);
	EXPECT(calls == 0u && edid_runs == 0u && hpd && timer == 0u, "Off did something");
	/* On */
	setting(AUD_SET_ON, 50u, 0u);
	run_ms(20u);
	EXPECT(!hpd && edid == EDID_FEAT_AUDIO && edid_runs == 1u, "hot-plug %u, EDID %02X", hpd,
	       edid);
	run_ms(175u);
	EXPECT(!hpd, "hot-plug up too early");
	run_ms(40u);
	EXPECT(hpd, "hot-plug still low");
	run_ms(1100u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(run.gain == audio_vol_target(50u), "gain %u", run.gain);
	/* volume and mute: no new EDID, no new start */
	setting(AUD_SET_ON, 80u, 0u);
	run_ms(200u);
	EXPECT(run.gain == audio_vol_target(80u), "gain %u", run.gain);
	setting(AUD_SET_ON, 80u, 1u);
	run_ms(300u);
	EXPECT(run.gain == 0u && dac == AUD_OUT_NORMAL, "muted: gain %u", run.gain);
	setting(AUD_SET_ON, 80u, 0u);
	run_ms(300u);
	EXPECT(run.gain == audio_vol_target(80u), "gain %u", run.gain);
	EXPECT(edid_runs == 1u && run.restarts == 1u && hpd, "%u EDID copies, %u set-ups",
	       edid_runs, run.restarts);
	/* Off: ramp, DAC off, the plain EDID, then nothing runs */
	setting(0u, 80u, 0u);
	run_ms(20u);
	EXPECT(!hpd && edid == 0u && edid_runs == 2u, "Off: hot-plug %u, EDID %02X", hpd, edid);
	run_ms(500u);
	EXPECT(hpd && dac == AUD_OUT_OFF && pll == 0u && timer == 0u, "Off: DAC %u, timer %u", dac,
	       timer);
	/* on muted: comes up, stays at 0 */
	setting(AUD_SET_ON, 30u, 1u);
	run_ms(1500u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT(run.gain == 0u && hpd, "on and muted: gain %u", run.gain);
}

static void test_edid(void)
{
	/* the store loads before the receiver raises the line: no pulse */
	fresh();
	hpd = false;
	hpd_raised = false;
	setting(AUD_SET_ON, 0u, 0u);
	run_ms(300u);
	EXPECT(edid == EDID_FEAT_AUDIO && edid_runs == 1u && !hpd, "early EDID %02X", edid);
	/* the store works on the flash: the pulse waits */
	fresh();
	writing = 1u;
	setting(AUD_SET_ON, 0u, 0u);
	run_ms(500u);
	EXPECT(hpd && edid_runs == 0u, "a pulse while the store writes");
	writing = 0u;
	run_ms(20u);
	EXPECT(!hpd && edid == EDID_FEAT_AUDIO, "no pulse after the write");
	/* back to Off inside the pulse: one more low time, the plain EDID */
	run_ms(150u);
	setting(0u, 0u, 0u);
	run_ms(150u);
	EXPECT(!hpd && edid == 0u && edid_runs == 2u, "Off inside the pulse: EDID %02X", edid);
	run_ms(100u);
	EXPECT(hpd, "hot-plug still low");
	/* there and back while the store writes: nothing changed */
	writing = 1u;
	setting(AUD_SET_ON, 0u, 0u);
	setting(0u, 0u, 0u);
	writing = 0u;
	run_ms(500u);
	EXPECT(hpd && edid_runs == 2u && timer == 0u, "%u EDID copies", edid_runs);
	/* the debug command without the output */
	svc_audio_edid(EDID_FEAT_AUDIO);
	run_ms(300u);
	EXPECT(hpd && edid == EDID_FEAT_AUDIO && timer == 0u && dac == AUD_OUT_OFF,
	       "C5 48 03: EDID %02X, timer %u", edid, timer);
}

/* design:hdr: the setting HDR changes the EDID with a pulse and leaves the audio output alone */
static void test_hdr(void)
{
	uint8_t restarts;

	fresh();
	hdr_on = 1u;
	setting(0u, 50u, 0u);
	run_ms(20u);
	EXPECT(hpd == !SILMA_HDR_IN && edid == (SILMA_HDR_IN ? EDID_FEAT_HDR : 0u),
	       "On: hot-plug %u, EDID %02X", hpd, edid);
	run_ms(500u);
	EXPECT(hpd && edid_runs == SILMA_HDR_IN && dac == AUD_OUT_OFF && timer == 0u,
	       "On: %u EDID copies, DAC %u", edid_runs, dac);
	/* with audio on: both, one set-up of the output */
	setting(AUD_SET_ON, 50u, 0u);
	run_ms(1500u);
	EXPECT(edid == (SILMA_HDR_IN ? (EDID_FEAT_AUDIO | EDID_FEAT_HDR) : EDID_FEAT_AUDIO) && hpd,
	       "both: EDID %02X", edid);
	restarts = run.restarts;
	hdr_on = 0u;
	setting(AUD_SET_ON, 50u, 0u);
	run_ms(500u);
	EXPECT(edid == EDID_FEAT_AUDIO && hpd && dac != AUD_OUT_OFF && run.restarts == restarts,
	       "Off: EDID %02X, DAC %u, %u set-ups", edid, dac, run.restarts);
	setting(0u, 0u, 0u);
	run_ms(1000u);
}

/* design:vrr: On and Off are a pulse each, with the feature bit; the audio output stays off */
static void test_vrr(void)
{
	uint8_t v;

	fresh();
	for (v = 1u; v <= 2u; v++) {
		vrr_on = v & 1u;
		setting(0u, 50u, 0u);
		run_ms(20u);
		EXPECT(!hpd, "%u: no pulse", v);
		run_ms(500u);
		EXPECT(hpd && edid == (vrr_on != 0u ? EDID_FEAT_VRR : 0u) && edid_runs == v &&
			       dac == AUD_OUT_OFF && timer == 0u,
		       "%u: hot-plug %u, EDID %02X, %u copies", v, hpd, edid, edid_runs);
#if SILMA_DP
		EXPECT((dp_edid_vary != 0u) == (vrr_on != 0u), "%u: USB-C input %u", v,
		       dp_edid_vary);
#endif
	}
}

#if SILMA_DP
/* the receive path changes while audio plays, both ways, and the DP receiver is reset */
static void test_path(void)
{
	uint8_t down = 0u;
	uint8_t i;

	dp_path = false;
	dp_edid_runs = 0u;
	up_and_play(50u);
	EXPECT(run.src == 0u, "source %u", run.src);
	for (i = 1u; i <= 2u; i++) {
		dp_path = i == 1u;
		run_ms(30u);
		EXPECT(svc_audio_state() != AUD_ST_PLAY, "plays on after a path change");
		run_ms(700u);
		EXPECT_ST(AUD_ST_PLAY);
		EXPECT(run.src == (dp_path ? 1u : 0u) && clk_dp == run.src, "source %u, clock %u",
		       run.src, clk_dp);
		EXPECT(dp_set == dp_path, "DP set-up %u", dp_set);
		EXPECT(dac != AUD_OUT_OFF, "the DAC went down");
		down++;
	}
	EXPECT(run.restarts == (uint8_t)(down + 1u), "%u set-ups", run.restarts);
	EXPECT(loud_pll == 0u, "PLL restarted while it played");
	/* a reset of the DP receiver takes the set-up with it */
	dp_path = true;
	run_ms(800u);
	dp_set = false;
	run_ms(800u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT(dp_set, "no new set-up after a reset of the DP receiver");
	/* the EDID of the USB-C input follows the HDMI input's */
	svc_audio_edid(1u);
	run_ms(300u);
	EXPECT(edid == 1u && dp_edid_runs == edid_runs && edid_runs == 1u, "%u and %u EDID copies",
	       edid_runs, dp_edid_runs);
	svc_audio_out(0u);
	run_ms(500u);
	EXPECT(!dp_set && pll == 0u, "the DP receiver's audio runs on");
	dp_path = false;
}
#else
static void test_path(void)
{
}
#endif

/* the line-in (spec/audio/README.md S13): the generator's way, its converter off otherwise */
#if BOARD_AUDIO_LINE_IN
static void test_linein(void)
{
	up_and_play(50u);
	EXPECT(!linein, "line-in on beside a stream");
	EXPECT(svc_audio_gen(AUD_GEN_LINE_IN) == 1u, "line-in refused");
	source(0u, 0u, 0u); /* no source is needed */
	run_ms(400u);
	EXPECT(linein && line_clk && loud_pll == 0u, "line-in %u, clock %u, %u loud starts", linein,
	       line_clk, loud_pll);
	EXPECT_ST(AUD_ST_PLAY);
	(void)svc_audio_gen(1u);
	run_ms(400u);
	EXPECT(!linein && gen, "line-in beside the generator");
	EXPECT_ST(AUD_ST_PLAY);
	(void)svc_audio_gen(AUD_GEN_LINE_IN);
	run_ms(400u);
	EXPECT_ST(AUD_ST_PLAY);
	k_pnl_state = PS_OFF;
	run_ms(600u);
	EXPECT(!linein && dac == AUD_OUT_OFF, "line-in on in power saving");
	k_pnl_state = PS_LIT;
	run_ms(1300u);
	EXPECT(linein && line_clk, "line-in gone after power saving");
	EXPECT_ST(AUD_ST_PLAY);
	(void)svc_audio_gen(0u);
	source(3u, 96u, 0u);
	run_ms(800u);
	EXPECT(!linein && !gen, "line-in on beside a stream");
	EXPECT_ST(AUD_ST_PLAY);
	(void)svc_audio_gen(AUD_GEN_LINE_IN);
	run_ms(400u);
	EXPECT_ST(AUD_ST_PLAY);
	svc_audio_out(0u);
	run_ms(600u);
	EXPECT(!linein && pll == 0u, "line-in on with the output off");
}
#else
static void test_linein(void)
{
}
#endif

static void test_all(void)
{
	test_idle();
	test_setting();
	test_edid();
	test_hdr();
	test_vrr();
	test_start();
	test_volumes();
	test_rate();
	test_stream();
	test_generator();
	test_full_scale();
	test_ramp_limit();
	test_down();
	test_dark();
	test_linein();
}

int main(void)
{
	test_all();
#if SILMA_DP
	dp_path = true;
	test_all();
#endif
	test_path();
	return expect_summary("test_svc_audio_run");
}
