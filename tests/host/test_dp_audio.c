// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the audio side of the DP receiver (ip/dp_rx/dp_audio.c) on a register model with the
 * chip's reset values. The set-up is checked against spec/seq/dprx_audio.tsv, the values of the
 * reference build; the buffer starts last and the gate stays closed. The poll: code, count, mute,
 * coding type, flags, and a set-up that is gone. Flags clear by a written 1 only, and a buffer
 * whose flags stay up is started anew. Tracking, watches, gate and stop change their own bits only.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "hal/reg.h"
#include "chip_fields.h"
#include "tests/host/expect.h"

#define SILMA_DP 1 /* the part under test: other images have macros in its place */
#define __at(a)
static uint8_t fake_rd(uint16_t a);
static void fake_wr(uint16_t a, uint8_t v);

#undef REG8
#define REG8(a) fake_rd((uint16_t)(a))
#undef reg_wr
#define reg_wr(a, v) fake_wr((uint16_t)(a), (uint8_t)(v))
#undef reg_wr_byte
#define reg_wr_byte(R, v) fake_wr((uint16_t)(R##_REG), (uint8_t)(v))
#undef reg_upd
#define reg_upd(a, m, v)                                                            \
	fake_wr((uint16_t)(a), (uint8_t)((fake_rd((uint16_t)(a)) & (uint8_t)~(m)) | \
					 ((uint8_t)(v) & (uint8_t)(m))))
#undef reg_fwr
#define reg_fwr(F, v)                \
	fake_wr((uint16_t)(F##_REG), \
		(uint8_t)((fake_rd((uint16_t)(F##_REG)) & F##_KEEP) | F##_FIXED | reg_fval(F, v)))
/* kernel/kshared.h has SDCC bit variables the host compiler has no type for */
#define SILMA_KERNEL_KSHARED_H
#define AUDIO_RX_LEN 4u
#define X_AUDIO_RX   0u

#include "ip/dp_rx/dp_audio.c"

struct rxaud_state rxaud;

static uint8_t b6_regs[0x100]; /* page B6 */
static uint8_t stuck;          /* buffer flags that stay up while the buffer runs */
static unsigned int loads;     /* fine tuning code loads */
static unsigned int fsm_starts;

static uint8_t rxpath; /* the receive path select register */

static uint8_t fake_rd(uint16_t a)
{
	if (a == SYS_RXPATH_SEL_HDMI_REG)
		return rxpath;
	EXPECT((a & 0xFF00u) == 0xB600u, "read of %04X", a);
	if (a == DPRX_AUD_LOAD_REG)
		return b6_regs[LO8(a)] & 0x7Fu; /* the strobe reads 0 */
	return b6_regs[LO8(a)];
}

static void fake_wr(uint16_t a, uint8_t v)
{
	uint8_t *r = &b6_regs[LO8(a)];

	EXPECT((a & 0xFF00u) == 0xB600u, "write of %04X", a);
	if (a == DPRX_AUD_BUF_REG) {
		*r = (uint8_t)((v & 0xE0u) | (*r & 0x0Fu & (uint8_t)~v));
		if ((b6_regs[LO8(DPRX_AUD_FSM_REG)] & DPRX_AUD_FSM_AUD_EN_MASK) != 0u)
			*r |= stuck;
		return;
	}
	if (a == DPRX_AUD_FSM_REG && (v & ~*r & DPRX_AUD_FSM_AUD_EN_MASK) != 0u) {
		fsm_starts++;
		stuck = 0u; /* a new start ends the fault */
		EXPECT((b6_regs[LO8(DPRX_AUD_DET_REG)] & DPRX_AUD_DET_AFREQ_DET_MASK) != 0u,
		       "buffer started before the detector");
	}
	if (a == DPRX_AUD_LOAD_REG && (v & DPRX_AUD_LOAD_AUD_LOAD_OFFSET_MASK) != 0u)
		loads++;
	*r = v;
}

#define R(name) b6_regs[LO8(name##_REG)]

/* the reset values (register database) that are not 0 */
static void reset(void)
{
	memset(b6_regs, 0, sizeof(b6_regs));
	R(DPRX_AUD_DET) = 0x83u;
	R(DPRX_AUD_FSM) = 0x56u;
	R(DPRX_AUD_SDM) = 0x40u;
	R(DPRX_AUD_BDRY) = 0x30u;
	R(DPRX_AUD_TRND) = 0x47u;
	R(DPRX_AUD_SPDIF) = 0xC0u;
	R(DPRX_AUD_CH) = 0x03u;
	stuck = 0u;
	loads = 0u;
	fsm_starts = 0u;
}

static void test_init(void)
{
	/* the reference build's values (spec/seq/dprx_audio.tsv) */
	static const uint8_t want[][2] = {
		{ 0x52, 0x00 },
		{ 0x53, 0x00 },
		{ 0x54, 0x28 },
		{ 0x55, 0x4C },
		{ 0x56, 0x5C },
		{ 0x57, 0x70 },
		{ 0x51, 0xA9 },
		{ 0x2B, 0x8F },
		{ 0x83, 0x00 },
		{ 0x84, 0x40 },
		{ 0x85, 0x7F },
		{ 0x86, 0xFF },
		{ 0x99, 0x00 },
		{ 0x9A, 0x02 },
		{ 0x9B, 0x7F },
		{ 0x9C, 0xFF },
		{ 0xB1, 0x00 },
		{ 0x58, 0x30 },
		{ 0x59, 0x20 },
		{ 0x5A, 0x20 },
		{ 0x5B, 0x29 },
		{ 0x5C, 0xE0 },
		{ 0x5D, 0xD3 },
		{ 0x5E, 0x34 },
		{ 0x5F, 0x29 },
		{ 0x60, 0xE0 },
		{ 0x76, 0x8F },
		{ 0x77, 0x01 },
		{ 0x78, 0x00 },
		{ 0x79, 0x25 },
		{ 0x80, 0xC0 },
		{ 0xB0, 0xA0 },
		{ 0xB8, 0x0F },
		/* the rest of the byte keeps its reset value */
		{ 0x50, 0x86 },
		{ 0x74, 0xD4 },
		{ 0x81, 0x30 },
		{ 0x92, 0x47 },
		{ 0xA9, 0xCF },
		{ 0xB3, 0x00 },
		{ 0x39, 0x00 },
		{ 0x70, 0x00 },
	};
	unsigned int i;

	reset();
	R(DPRX_AUD_BUF) = 0x03u;
	dprx_audio_init();
	for (i = 0u; i < ARRAY_LEN(want); i++)
		EXPECT(b6_regs[want[i][0]] == want[i][1], "B6%02X = %02X, want %02X", want[i][0],
		       b6_regs[want[i][0]], want[i][1]);
	EXPECT(fsm_starts == 1u && loads == 1u, "%u starts, %u loads", fsm_starts, loads);
}

static void test_poll(void)
{
	unsigned int i;

	reset();
	EXPECT(dprx_audio_poll() == 0u, "a poll without a set-up");
	dprx_audio_init();
	R(DPRX_AUD_COUNT_H) = 0x31u;
	R(DPRX_AUD_COUNT_L) = 0x60u;
	EXPECT(dprx_audio_poll() == 1u, "no poll after the set-up");
	EXPECT(rxaud.code == 3u && rxaud.count_h == 1u && rxaud.count_l == 0x60u && !rxaud.status,
	       "code %u, count %02X%02X, status %02X", rxaud.code, rxaud.count_h, rxaud.count_l,
	       rxaud.status);
	R(DPRX_VBID) = 0xEFu; /* every bit but the audio mute */
	(void)dprx_audio_poll();
	EXPECT(rxaud.status == 0u, "status %02X without a mute", rxaud.status);
	/* a wrong read or four in a row change nothing; the fifth does, in both directions */
	for (i = 0u; i < 40u; i++) {
		R(DPRX_VBID) = i % 5u != 4u ? DPRX_VBID_AMUTE_MASK : 0u;
		(void)dprx_audio_poll();
		EXPECT(rxaud.status == 0u, "status %02X at poll %u", rxaud.status, i);
	}
	R(DPRX_VBID) = DPRX_VBID_AMUTE_MASK;
	for (i = 1u; i <= 6u; i++) {
		(void)dprx_audio_poll();
		EXPECT(rxaud.status == (i < 5u ? 0u : RXAUD_AVMUTE), "status %02X, mute poll %u",
		       rxaud.status, i);
	}
	R(DPRX_VBID) = 0u;
	for (i = 1u; i <= 6u; i++) {
		(void)dprx_audio_poll();
		EXPECT(rxaud.status == (i < 5u ? RXAUD_AVMUTE : 0u), "status %02X, end poll %u",
		       rxaud.status, i);
	}
	R(DPRX_AUD_CTRL) |= DPRX_AUD_CTRL_ATYPE_MASK;
	(void)dprx_audio_poll();
	EXPECT(rxaud.status == RXAUD_RAW, "status %02X, not LPCM", rxaud.status);
	R(DPRX_AUD_CTRL) = 0xA1u;
	(void)dprx_audio_poll();
	EXPECT(rxaud.status == RXAUD_RAW, "status %02X, other packet type", rxaud.status);
	R(DPRX_AUD_CTRL) = 0xA0u;
	R(DPRX_AUD_BUF) = 0x0Cu; /* empty and full alone are no fault */
	(void)dprx_audio_poll();
	EXPECT(rxaud.status == 0u, "status %02X, empty / full", rxaud.status);
	R(DPRX_AUD_BUF) = 0x01u;
	(void)dprx_audio_poll();
	EXPECT(rxaud.status == RXAUD_FIFO, "status %02X, overflow", rxaud.status);
	R(DPRX_AUD_BUF) = 0x02u;
	(void)dprx_audio_poll();
	EXPECT(rxaud.status == RXAUD_FIFO, "status %02X, underflow", rxaud.status);
	R(DPRX_AUD_CTRL) = 0u;
	EXPECT(dprx_audio_poll() == 0u, "a poll after a reset of the buffer enable");
}

static void test_track(void)
{
	reset();
	dprx_audio_init();
	dprx_audio_track(1u);
	EXPECT(R(DPRX_AUD_BDRY) == 0xB0u && R(DPRX_AUD_TRND) == 0xC7u, "tracking %02X %02X",
	       R(DPRX_AUD_BDRY), R(DPRX_AUD_TRND));
	EXPECT(fsm_starts == 1u, "the buffer was started anew without a fault");
	dprx_audio_steady();
	EXPECT(R(DPRX_AUD_BDRY_I_L) == 0x02u, "steady code %02X", R(DPRX_AUD_BDRY_I_L));
	stuck = 0x01u;
	R(DPRX_AUD_BUF) = 0x01u;
	dprx_audio_track(1u);
	EXPECT(fsm_starts == 2u && R(DPRX_AUD_BUF) == 0u, "%u starts, flags %02X", fsm_starts,
	       R(DPRX_AUD_BUF));
	EXPECT(R(DPRX_AUD_BDRY_I_L) == 0x40u, "start code %02X", R(DPRX_AUD_BDRY_I_L));
	loads = 0u;
	dprx_audio_track(0u);
	EXPECT(R(DPRX_AUD_BDRY) == 0x30u && R(DPRX_AUD_TRND) == 0x47u && loads == 1u,
	       "tracking off %02X %02X, %u loads", R(DPRX_AUD_BDRY), R(DPRX_AUD_TRND), loads);
}

static void test_gate_watch_stop(void)
{
	uint8_t out[DPRX_AUDIO_LOOK_LEN];

	reset();
	R(DPRX_AUD_WDG) = 0x2Fu;
	dprx_audio_init();
	R(DPRX_AUD_BUF) = 0x02u;
	dprx_audio_watch(1u);
	EXPECT(R(DPRX_AUD_WDG) == 0xEFu && R(DPRX_AUD_BUF) == 0u, "watches %02X, flags %02X",
	       R(DPRX_AUD_WDG), R(DPRX_AUD_BUF));
	dprx_audio_watch(0u);
	EXPECT(R(DPRX_AUD_WDG) == 0x2Fu, "watches %02X", R(DPRX_AUD_WDG));
	dprx_audio_gate(1u);
	EXPECT(R(DPRX_AUD_CH) == 0xFFu, "gate %02X", R(DPRX_AUD_CH));
	R(DPRX_VBID) = 0x5Au;
	R(DPRX_AUD_CTRL) = 0xA0u;
	rxpath = 0xFFu;
	EXPECT(dprx_audio_path() == 0u && dprx_audio_look(out) == 0u && b6_regs[0] == 0u, "%s",
	       "a look with HDMI on the receive path");
	rxpath = (uint8_t)~SYS_RXPATH_SEL_HDMI_MASK;
	EXPECT(dprx_audio_path() == 1u && dprx_audio_look(out) == 1u, "no look with DP on it");
	EXPECT((b6_regs[0] & DPRX_MSA_CTRL_MN_AUDIO_POPUP_MASK) != 0u, "no M / N pop-up");
	EXPECT(out[0] == 0x5Au && out[18] == 0xA0u, "look %02X .. %02X", out[0], out[18]);
	dprx_audio_track(1u);
	dprx_audio_stop();
	EXPECT(R(DPRX_AUD_CH) == 0u && R(DPRX_AUD_BDRY) == 0x30u && R(DPRX_AUD_FSM) == 0x54u &&
		       R(DPRX_AUD_CTRL) == 0x20u && R(DPRX_AUD_DET) == 0x06u,
	       "after the stop: %02X %02X %02X %02X %02X", R(DPRX_AUD_CH), R(DPRX_AUD_BDRY),
	       R(DPRX_AUD_FSM), R(DPRX_AUD_CTRL), R(DPRX_AUD_DET));
	EXPECT(dprx_audio_poll() == 0u, "a poll after the stop");
}

int main(void)
{
	test_init();
	test_poll();
	test_track();
	test_gate_watch_stop();
	return expect_summary("test_dp_audio");
}
