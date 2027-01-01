// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the audio look of the HDMI receiver (ip/hdmi_rx/mac_audio.c) on a model of the MAC
 * port that does what the bench showed: the result strobes are write-only, a
 * strobe takes the pair of that moment, and the pair stands until the next strobe.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "hal/reg.h"
#include "chip_fields.h"
#include "tests/host/expect.h"

static uint8_t fake_rd(uint16_t a);

#undef REG8
#define REG8(a) fake_rd((uint16_t)(a))
#undef reg_wr
#define reg_wr(a, v) ((void)(a), (void)(v)) /* the packet store is not looked at here */

/* kernel/kshared.h has SDCC bit variables the host compiler has no type for */
#define SILMA_KERNEL_KSHARED_H
#define __at(a)
#define AUDIO_RX_LEN 4u
#define X_AUDIO_RX   0u

#include "ip/hdmi_rx/mac_audio.c"

#define T_STROBES (HDMIRX_P_CSC_AUTO_PUCNR_MASK | HDMIRX_P_CSC_AUTO_PUCSR_MASK)
#define T_NCTS    5u  /* bytes of CTS and N */
#define T_BYTES   10u /* and the channel status after them */
#define T_AUTO    0x44u
#define T_OPEN    0x5Au

static uint8_t port[0x100];
static uint8_t stream[T_BYTES]; /* what the source sends now */
static unsigned int reads;      /* port reads of the results */
static unsigned int early;      /* of them before a strobe of this look */
static unsigned int strobes;
static bool taken;

static bool is_result(uint8_t index)
{
	return index >= HDMIRX_P_ACR_CTS_H_INDEX && index < HDMIRX_P_ACR_CTS_H_INDEX + T_BYTES;
}

uint8_t rxaud_port_rd(uint8_t index)
{
	if (is_result(index)) {
		reads++;
		early += !taken;
	}
	return port[index];
}

void rxaud_port_wr(uint8_t index, uint8_t v)
{
	if (index == HDMIRX_P_CSC_AUTO_INDEX) {
		if ((v & HDMIRX_P_CSC_AUTO_PUCNR_MASK) != 0u)
			memcpy(&port[HDMIRX_P_ACR_CTS_H_INDEX], stream, T_NCTS);
		if ((v & HDMIRX_P_CSC_AUTO_PUCSR_MASK) != 0u)
			memcpy(&port[HDMIRX_P_AUD_CS0_INDEX], &stream[T_NCTS], T_BYTES - T_NCTS);
		if ((v & T_STROBES) == T_STROBES) {
			taken = true;
			strobes++;
		}
		v &= (uint8_t)~T_STROBES;
	}
	port[index] = v;
}

void rxaud_port_upd(uint8_t index, uint8_t keep, uint8_t v)
{
	rxaud_port_wr(index, (uint8_t)((rxaud_port_rd(index) & keep) | v));
}

static uint8_t fake_rd(uint16_t a)
{
	return a == HDMIRX_STATUS_REG ? T_OPEN : 0u;
}

static void look(uint8_t *out)
{
	taken = false;
	memset(out, 0xEE, RXAUD_LOOK_LEN);
	hdmirx_audio_read(out);
}

/* the results of a look: bytes 5 on, after the status and the four detector bytes */
static bool has(const uint8_t *out, const uint8_t *want)
{
	return memcmp(&out[1u + HDMIRX_P_AUD_COUNT_L_INDEX - HDMIRX_P_AUDIO_DET_INDEX + 1u], want,
		      T_BYTES) == 0;
}

int main(void)
{
	static const uint8_t first[T_BYTES] = { 0x18, 0x19, 0xB0, 0x18, 0x00, 4, 0, 0, 2, 0 };
	static const uint8_t second[T_BYTES] = { 0x21, 0xD6, 0x00, 0x18, 0x00, 4, 0, 0, 3, 0 };
	uint8_t out[RXAUD_LOOK_LEN];

	port[HDMIRX_P_CSC_AUTO_INDEX] = T_AUTO;
	memcpy(stream, first, sizeof(stream));
	look(out);
	EXPECT(out[0] == T_OPEN, "%s", "the status is not the first byte");
	EXPECT(has(out, first), "%s", "the first look has not the pair of the source");
	EXPECT(strobes == 1u && reads == T_BYTES && early == 0u, "%s",
	       "a result read before the strobe");
	EXPECT(port[HDMIRX_P_CSC_AUTO_INDEX] == T_AUTO, "%s",
	       "colour space or pixel repetition changed");

	memcpy(stream, second, sizeof(stream));
	look(out);
	EXPECT(has(out, second), "%s", "the second look has the pair of the first");
	EXPECT(strobes == 2u && reads == 2u * T_BYTES && early == 0u, "%s", "one strobe a look");
	return expect_summary("test_mac_audio");
}
