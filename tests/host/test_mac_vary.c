// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the variable refresh packets of an HDMI source (ip/hdmi_rx/mac_vary.c) on a model
 * of packet slot 2: it takes only the type it asks for and keeps the packet when the type changes.
 * The packets are the ones the bench sent with single bytes changed.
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

#include "ip/hdmi_rx/mac_vary.c"

#define T_SPD   0x83u
#define T_EMP   0x7Fu
#define T_SLOT  0x8Cu
#define T_BYTES 12u
#define T_HAVE  0x80u /* arrival flag of slot 2 */

/* type, header bytes 1 and 2, PB0 .. PB8 */
static const uint8_t amd[T_BYTES] = { 0x83, 1, 8, 0xE0, 0x1A, 0, 0, 0, 0, 7, 55, 60 };
static const uint8_t vtem[T_BYTES] = { 0x7F, 0xC0, 0, 0x40, 0, 1, 0, 1, 0, 4, 1, 3 };
static const uint8_t own[T_BYTES] = { 0x83, 1, 25, 0, 'S', 'i', 'l', 'm', 'a', 0xFF, 0, 0 };

static uint8_t slot_type;
static bool came;
static uint8_t mem[0x100];
static uint8_t mem_at;
static unsigned int bad;

uint8_t rxaud_port_rd(uint8_t index)
{
	if (index == HDMIRX_P_SLOT2_TYPE_INDEX)
		return slot_type;
	bad += index != HDMIRX_P_DETECT_INDEX;
	return came ? (uint8_t)(T_HAVE | 0x22u) : 0x22u;
}

void rxaud_port_wr(uint8_t index, uint8_t v)
{
	bad += index != HDMIRX_P_SLOT2_TYPE_INDEX;
	slot_type = v;
}

void rxaud_port_upd(uint8_t index, uint8_t keep, uint8_t v)
{
	(void)index;
	(void)keep;
	(void)v;
	bad++;
}

static uint8_t fake_rd(uint16_t a)
{
	bad += a != HDMIRX_PKT_DATA_REG;
	return mem[mem_at];
}

static void fake_wr(uint16_t a, uint8_t v)
{
	bad += a != HDMIRX_PKT_ADDR_REG;
	mem_at = v;
}

/* a frame's packet @p with the error flags @err reaches the receiver */
static void send(const uint8_t *p, uint8_t err)
{
	if (p[0] != slot_type)
		return;
	mem[T_SLOT] = err;
	memcpy(&mem[T_SLOT + 1u], p + 1, T_BYTES - 1u);
	came = true;
}

/* one look after a frame with @a and @b (NULL = not sent), then the clear of the watch */
static uint8_t look(uint8_t was, const uint8_t *a, const uint8_t *b)
{
	if (a)
		send(a, 0u);
	if (b)
		send(b, 0x20u); /* no checksum in this type */
	was = hdmirx_vary_look(was);
	came = false;
	return was;
}

static void begin(void)
{
	slot_type = 0u;
	came = false;
	memset(mem, 0, sizeof(mem));
	EXPECT(look(0u, amd, vtem) == 0u && slot_type == T_SPD, "%s",
	       "first look: nothing, asks for AMD VRR");
}

/* the byte after a look for each kind with one byte of @p changed */
static uint8_t with(const uint8_t *p, uint8_t at, uint8_t v)
{
	uint8_t q[T_BYTES];
	uint8_t r;

	memcpy(q, p, T_BYTES);
	q[at] = v;
	begin();
	r = look(0u, p == amd ? q : NULL, p == vtem ? q : NULL);
	return look(r, p == amd ? q : NULL, p == vtem ? q : NULL);
}

static void test_turns(void)
{
	uint8_t v;

	begin();
	v = look(0u, amd, NULL);
	EXPECT(v == 0x0Fu && slot_type == T_EMP, "AMD VRR, on: %02X", v);
	v = look(v, amd, NULL);
	EXPECT(v == 0x0Fu && slot_type == T_SPD, "no HDMI 2.1 packet: %02X", v);
	v = look(v, amd, vtem);
	v = look(v, amd, vtem);
	EXPECT(v == 0xFFu, "both: %02X", v);
	/* AMD VRR stays away: three looks for it, the other half stays */
	v = look(look(v, NULL, vtem), NULL, vtem);
	EXPECT(v == 0xFBu, "one miss: %02X", v);
	v = look(look(v, NULL, vtem), NULL, vtem);
	EXPECT(v == 0xF7u, "two: %02X", v);
	v = look(look(v, NULL, vtem), NULL, vtem);
	EXPECT(v == 0xF0u, "three: %02X", v);
	v = look(look(v, amd, NULL), amd, NULL);
	EXPECT(v == 0xBFu, "back, and the other missed once: %02X", v);
}

static void test_bytes(void)
{
	uint8_t i;

	EXPECT(with(amd, 9u, 3u) == 0x0Du, "%s", "AMD VRR not active");
	EXPECT(with(vtem, 10u, 0u) == 0xD0u, "%s", "HDMI 2.1 not on");
	EXPECT(with(amd, 1u, 2u) == 0x0Fu, "%s", "a later version of the packet");
	for (i = 4u; i <= 6u; i++)
		EXPECT(with(amd, i, 0x55u) == 0u, "another maker's packet, byte %u", i);
	EXPECT(with(vtem, 1u, 0x40u) == 0u, "%s", "not the first packet of the set");
	for (i = 5u; i <= 7u; i++)
		EXPECT(with(vtem, i, 2u) == 0u, "another data set, byte %u", i);
	begin();
	EXPECT(look(look(0u, own, NULL), own, NULL) == 0u, "%s", "the source's own name");
}

/* a packet with an error, and one left in the slot from the look before */
static void test_errors(void)
{
	uint8_t v;

	begin();
	send(amd, 0x20u);
	EXPECT(hdmirx_vary_look(0u) == 0u, "%s", "AMD VRR with a wrong checksum");
	came = false;
	send(vtem, 0x21u);
	EXPECT(hdmirx_vary_look(0u) == 0u, "%s", "HDMI 2.1 with a wrong header");
	/* the flag of a late packet of the type before: its bytes are no packet of the new type */
	begin();
	send(amd, 0u);
	v = hdmirx_vary_look(0u);
	EXPECT(hdmirx_vary_look(v) == v, "%s", "AMD VRR bytes are no HDMI 2.1 packet");
	begin();
	(void)look(0u, NULL, NULL);
	send(vtem, 0x20u);
	v = hdmirx_vary_look(0u);
	EXPECT(hdmirx_vary_look(v) == v, "%s", "HDMI 2.1 bytes are no AMD VRR packet");
}

int main(void)
{
	test_turns();
	test_bytes();
	test_errors();
	EXPECT(bad == 0u, "%u accesses of another register", bad);
	return expect_summary("test_mac_vary");
}
