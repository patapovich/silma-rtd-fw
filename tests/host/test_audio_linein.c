// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the line-in converter's verb (ip/audio/audio_linein.c) with the volume block's real
 * code on a register model with the chip's reset values: every write of audio_linein(1) in the
 * order of spec/seq/audio_linein.tsv, the gains taken over after the converter's own mute is off
 * (without that it gives only zeros) and the DAC's power bits kept; audio_linein(0) gives the
 * receivers back and leaves the converter muted and without power.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "hal/reg.h"
#include "chip_fields.h"
#include "tests/host/expect.h"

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
#undef reg_fwr_name
#define reg_fwr_name(F, V) reg_upd(F##_REG, F##_MASK, V)

#include "ip/audio/audio_dvc.c"
#include "ip/audio/audio_linein.c"
#include "tests/host/boards/audio_linein/audio_linein_pins.c"

static uint8_t regs[0x10000];
static struct {
	uint16_t a;
	uint8_t v;
} wrote[64];
static unsigned int n_wrote;

static uint8_t fake_rd(uint16_t a)
{
	return regs[a];
}

static void fake_wr(uint16_t a, uint8_t v)
{
	if (n_wrote < ARRAY_LEN(wrote)) {
		wrote[n_wrote].a = a;
		wrote[n_wrote].v = v;
	}
	n_wrote++;
	/* the take-over bit of the gains reads 0 */
	regs[a] = a == AUDIO_AD_GAIN_L_REG ? v & 0x7Fu : v;
}

/* the reset values (register database); the DAC is powered */
static void reset(void)
{
	memset(regs, 0, sizeof(regs));
	regs[AUDIO_AD_CTRL0_REG] = 0x08u;
	regs[AUDIO_AD_FE_GAIN_REG] = 0x11u;
	regs[AUDIO_AD_CTRL_REG] = 0x40u;
	regs[AUDIO_AD_MUTE_REG] = 0xC0u;
	regs[AUDIO_AD_GAIN_L_REG] = 0x17u;
	regs[AUDIO_AD_GAIN_R_REG] = 0x17u;
	regs[AUDIO_DAC_PWR_REG] = 0xFBu;
	regs[AUDIO_DVC_CTRL_REG] = 0x8Fu;
	n_wrote = 0u;
}

static void test_on(void)
{
	/* spec/seq/audio_linein.tsv, verb audio_linein(1): register and byte after the write */
	static const struct {
		uint16_t a;
		uint8_t v;
	} want[] = {
		{ 0x102Au, 0x03u }, { 0x102Bu, 0x03u }, { 0x06B4u, 0x48u }, { 0x06B0u, 0xC0u },
		{ 0x06C0u, 0xFBu }, { 0x06B2u, 0x38u }, { 0x06B3u, 0x77u }, { 0x06B0u, 0xC1u },
		{ 0x06B5u, 0x00u }, { 0x06B6u, 0x17u }, { 0x06B7u, 0x17u }, { 0x06B6u, 0x97u },
		{ 0x06D1u, 0x08u }, { 0x6F01u, 0x06u }, { 0x08A0u, 0xCFu }, { 0x08A0u, 0x8Fu },
	};
	unsigned int i;

	reset();
	audio_linein(1u);
	EXPECT(n_wrote == ARRAY_LEN(want), "%u writes, want %u", n_wrote,
	       (unsigned int)ARRAY_LEN(want));
	for (i = 0u; i < ARRAY_LEN(want) && i < n_wrote; i++)
		EXPECT(wrote[i].a == want[i].a && wrote[i].v == want[i].v,
		       "write %u: %04X = %02X, want %04X = %02X", i, wrote[i].a, wrote[i].v,
		       want[i].a, want[i].v);
}

static void test_off(void)
{
	reset();
	audio_linein(1u);
	audio_linein(0u);
	EXPECT(regs[AUDIO_DAC_SRC_REG] == 0u && regs[AUDIO_DA_MUTE_REG] == 0u,
	       "source %02X, DAC input %02X", regs[AUDIO_DAC_SRC_REG], regs[AUDIO_DA_MUTE_REG]);
	EXPECT(regs[AUDIO_AD_MUTE_REG] == 0xC0u && regs[AUDIO_AD_PWR_REG] == 0u,
	       "converter: mute %02X, power %02X", regs[AUDIO_AD_MUTE_REG], regs[AUDIO_AD_PWR_REG]);
	EXPECT(regs[AUDIO_DAC_PWR_REG] == 0xFBu, "DAC power %02X", regs[AUDIO_DAC_PWR_REG]);
}

int main(void)
{
	test_on();
	test_off();
	return expect_summary("test_audio_linein");
}
