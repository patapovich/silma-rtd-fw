/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Audio math (design:audio, spec/audio/README.md): sample rate from the receiver's rate code and
 * from its 2 ms sample count, the expected CTS of the audio clock regeneration for a TMDS clock,
 * the DAC clock range, the volume law. Pure: no registers; host-tested (tests/host/test_audio.c).
 * No image links it yet (spec/board/pcb800869_audio.tsv).
 */
#ifndef SILMA_LIB_AUDIO_H
#define SILMA_LIB_AUDIO_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/*
 * (IEC 60958 sample rates): every rate code is one of three base rates times a power of
 * two (spec/audio/README.md A4: codes 1-3 = 32 / 44.1 / 48 kHz, 4-6 twice, 7-9 four times)
 */
#define AUDIO_FS_32K   32000ul
#define AUDIO_FS_44K1  44100ul
#define AUDIO_FS_48K   48000ul
#define AUDIO_FS_BASES 3u /* three base rates per doubling */
#define AUDIO_CODE_MAX 9u /* belief: highest code of A4, 192 kHz */

/* spec/audio/README.md A5 (belief, OF-AUD-COUNT): samples counted in a 2 ms window */
#define AUDIO_COUNT_WINDOW_MS 2u
#define AUDIO_MS_PER_S        1000ul
/* fs = count / window */
#define AUDIO_HZ_PER_COUNT (AUDIO_MS_PER_S / AUDIO_COUNT_WINDOW_MS)
#define AUDIO_COUNT_TOL                                 \
	3u /* over the +-2 seen, under half of 88 to 96 \
	    */

/* HDMI-1.4b audio clock regeneration: 128 x fs = f_TMDS x N / CTS */
#define AUDIO_ACR_FS_MUL 128ul
/*
 * a measured CTS may differ from the expected one by one count (rounding of the source), on
 * top of the CTS of the TMDS clock's measuring step (audio_cts_ok)
 */
#define AUDIO_CTS_TOL 1ul

/* audio_dac_clk_range answers (interface codes; the DAC verb maps them, A12) */
#define AUDIO_DAC_CLK_LOW  0u /* fs up to 64 kHz */
#define AUDIO_DAC_CLK_MID  1u /* fs up to 128 kHz */
#define AUDIO_DAC_CLK_HIGH 2u /* fs above 128 kHz */
/* belief: the range edges of A12 */
#define AUDIO_DAC_CLK_LOW_MAX 64000ul
#define AUDIO_DAC_CLK_MID_MAX 128000ul

/* volume law (spec/audio/README.md C1): 0-100 linear to the 14-bit DVC target */
#define AUDIO_VOL_MAX    100u    /* belief: top of the stock volume scale */
#define AUDIO_DVC_TARGET 0x3FFFu /* 14-bit full scale of the DVC target (A14) */

uint32_t audio_fs_hz(uint8_t code);
uint32_t audio_fs_from_count(uint16_t count);
bool audio_fs_count_ok(uint8_t code, uint16_t count);
uint32_t audio_muldiv(uint32_t a, uint32_t b, uint32_t c);
uint32_t audio_cts_expect(uint32_t tmds_khz, uint32_t n, uint32_t fs_hz);
bool audio_cts_ok(uint32_t cts, uint32_t tmds_khz, uint32_t step_khz, uint32_t n, uint32_t fs_hz);
uint8_t audio_dac_clk_range(uint32_t fs_hz);
uint16_t audio_vol_target(uint8_t vol);

#endif
