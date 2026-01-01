// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/mccs: ddcutil-style transcripts as the slave sees them (getvcp 10, setvcp 10 50,
 * capabilities read in fragments until the empty one, timing report), dropped requests (bad
 * checksum, wrong source byte, length byte, byte count or opcode length; unknown opcode),
 * unsupported VCP code, the null message. Checksums come from an independent reference XOR and
 * from full byte sequences worked out by hand.
 */
#include <stdio.h>
#include <string.h>

#include "lib/mccs.h"
#include "lib/settings_values.h"
#include "tests/host/expect.h"

#define EXPECT_EQ(a, b)                                                       \
	do {                                                                  \
		unsigned long got_ = (unsigned long)(a);                      \
		unsigned long want_ = (unsigned long)(b);                     \
		EXPECT(got_ == want_, "%s = %lu, want %lu", #a, got_, want_); \
	} while (0)

#define EXPECT_BYTES(got, want, n) \
	EXPECT(!memcmp((got), (want), (n)), "%s differs from %s", #got, #want)

/* the firmware's capabilities string (generated from spec/settings/values.tsv, svc_ddcci serves it)
 */
static const char caps[] = SV_CAPS;
#define CAPS_LEN ((uint16_t)(sizeof(caps) - 1u))

/* the IIC slave's buffer depth while OF-DDCCI-BUF is open (slave 0: 16 bytes) */
#define SLAVE_BUF 16u

/* reference checksum, written apart from lib/mccs: XOR of a seed and n bytes */
static uint8_t ref_xor(uint8_t seed, const uint8_t *p, size_t n)
{
	size_t i;

	for (i = 0u; i < n; i++)
		seed ^= p[i];
	return seed;
}

/* a reply is well formed: 6E, its length byte, payload, checksum of 0x50 and the bytes before */
static void check_reply(const uint8_t *r, uint8_t n)
{
	EXPECT_EQ(r[0], 0x6Eu);
	EXPECT_EQ(r[n - 1u], ref_xor(0x50u, r, n - 1u));
}

/* build a host write as the slave sees it: buf = 80|len, payload, checksum; returns its size */
static uint8_t host_write(uint8_t *buf, const uint8_t *payload, uint8_t len)
{
	uint8_t head[2] = { 0x6Eu, 0x51u };

	buf[0] = (uint8_t)(0x80u | len);
	memcpy(&buf[1], payload, len);
	buf[len + 1u] = ref_xor(ref_xor(0u, head, sizeof(head)), buf, len + 1u);
	return (uint8_t)(len + 2u);
}

/* ddcutil getvcp 10: request 6E 51 82 01 10 AC, reply 6E 88 02 00 10 00 00 64 00 32 F2 */
static void test_getvcp(void)
{
	/* by hand: 6E ^ 51 = 3F, ^ 82 = BD, ^ 01 = BC, ^ 10 = AC */
	static const uint8_t req_bytes[] = { 0x82u, 0x01u, 0x10u, 0xACu };
	/* by hand: 50 ^ 6E = 3E, ^ 88 = B6, ^ 02 = B4, ^ 10 = A4, ^ 64 = C0, ^ 32 = F2 */
	static const uint8_t reply[] = { 0x6Eu, 0x88u, 0x02u, 0x00u, 0x10u, 0x00u,
					 0x00u, 0x64u, 0x00u, 0x32u, 0xF2u };
	struct mccs_req req;
	uint8_t out[MCCS_REPLY_MAX];
	uint8_t built[8];
	static const uint8_t payload[] = { 0x01u, 0x10u };

	/* the reference builder gives the same request */
	EXPECT_EQ(host_write(built, payload, sizeof(payload)), sizeof(req_bytes));
	EXPECT_BYTES(built, req_bytes, sizeof(req_bytes));

	EXPECT_EQ(mccs_parse(0x51u, req_bytes, sizeof(req_bytes), &req), E_OK);
	EXPECT_EQ(req.op, MCCS_OP_GET_VCP);
	EXPECT_EQ(req.vcp, 0x10u);
	EXPECT_EQ(req.value, 0u);
	EXPECT_EQ(req.offset, 0u);

	EXPECT_EQ(mccs_reply_vcp(out, 0x10u, true, MCCS_TYPE_SET, 100u, 50u), MCCS_VCP_REPLY_SIZE);
	EXPECT_BYTES(out, reply, sizeof(reply));
	check_reply(out, MCCS_VCP_REPLY_SIZE);
}

/* ddcutil setvcp 10 50 (decimal): 6E 51 84 03 10 00 32 9A; no reply; a value above max clamps */
static void test_setvcp(void)
{
	/* by hand: 6E ^ 51 = 3F, ^ 84 = BB, ^ 03 = B8, ^ 10 = A8, ^ 32 = 9A */
	static const uint8_t req_bytes[] = { 0x84u, 0x03u, 0x10u, 0x00u, 0x32u, 0x9Au };
	static const uint8_t big[] = { 0x03u, 0x12u, 0x02u, 0x00u };
	struct mccs_req req;
	uint8_t buf[8];
	uint8_t n;

	EXPECT_EQ(mccs_parse(0x51u, req_bytes, sizeof(req_bytes), &req), E_OK);
	EXPECT_EQ(req.op, MCCS_OP_SET_VCP);
	EXPECT_EQ(req.vcp, 0x10u);
	EXPECT_EQ(req.value, 50u);
	EXPECT_EQ(mccs_clamp(req.value, 100u), 50u);

	n = host_write(buf, big, sizeof(big));
	EXPECT_EQ(mccs_parse(0x51u, buf, n, &req), E_OK);
	EXPECT_EQ(req.vcp, 0x12u);
	EXPECT_EQ(req.value, 0x0200u);
	EXPECT_EQ(mccs_clamp(req.value, 100u), 100u);
	EXPECT_EQ(mccs_clamp(100u, 100u), 100u);
	EXPECT_EQ(mccs_clamp(0u, 100u), 0u);
}

/* unsupported code 60: rc 01, type and values 0; by hand 50^6E^88^02^01^60 = D5 */
static void test_unsupported(void)
{
	static const uint8_t reply[] = { 0x6Eu, 0x88u, 0x02u, 0x01u, 0x60u, 0x00u,
					 0x00u, 0x00u, 0x00u, 0x00u, 0xD5u };
	uint8_t out[MCCS_REPLY_MAX];

	EXPECT_EQ(mccs_reply_vcp(out, 0x60u, false, MCCS_TYPE_MOMENTARY, 0x1234u, 0x5678u),
		  MCCS_VCP_REPLY_SIZE);
	EXPECT_BYTES(out, reply, sizeof(reply));
	check_reply(out, MCCS_VCP_REPLY_SIZE);
}

/* ddcutil capabilities: F3 oh ol from offset 0, next offset = offset + k, until k = 0 */
static void read_caps(uint8_t chunk_max, uint8_t want_k)
{
	char got[sizeof(caps) + MCCS_CAPS_FRAGMENT_MAX];
	uint8_t out[MCCS_REPLY_MAX + 1u];
	uint8_t buf[8];
	uint8_t payload[3];
	struct mccs_req req;
	uint16_t offset = 0u;
	uint8_t n;
	uint8_t k;
	unsigned int fragments = 0u;

	memset(got, 0, sizeof(got));
	for (;;) {
		payload[0] = 0xF3u;
		payload[1] = (uint8_t)(offset >> 8);
		payload[2] = (uint8_t)offset;
		n = host_write(buf, payload, sizeof(payload));
		EXPECT_EQ(mccs_parse(0x51u, buf, n, &req), E_OK);
		EXPECT_EQ(req.op, MCCS_OP_CAPS);
		EXPECT_EQ(req.offset, offset);

		out[MCCS_REPLY_MAX] = 0xA5u; /* guard */
		n = mccs_reply_caps(out, req.offset, caps, CAPS_LEN, chunk_max);
		EXPECT_EQ(out[MCCS_REPLY_MAX], 0xA5u);
		EXPECT(n >= MCCS_CAPS_OVERHEAD && n <= MCCS_REPLY_MAX, "caps reply size %u", n);
		check_reply(out, n);
		k = (uint8_t)(n - MCCS_CAPS_OVERHEAD);
		EXPECT_EQ(out[1], 0x80u | (3u + k));
		EXPECT_EQ(out[2], 0xE3u);
		EXPECT_EQ(out[3], offset >> 8);
		EXPECT_EQ(out[4], offset & 0xFFu);
		if (offset + want_k <= CAPS_LEN)
			EXPECT_EQ(k, want_k);
		if (!k)
			break;
		memcpy(&got[offset], &out[5], k);
		offset = (uint16_t)(offset + k);
		if (++fragments > CAPS_LEN)
			break; /* no end: fails below */
	}
	EXPECT_EQ(offset, CAPS_LEN);
	EXPECT(!strcmp(got, caps), "chunk %u: reassembled '%s'", chunk_max, got);
}

static void test_caps(void)
{
	/* by hand: 6E ^ 51 = 3F, ^ 83 = BC, ^ F3 = 4F (offset 0) */
	static const uint8_t req_bytes[] = { 0x83u, 0xF3u, 0x00u, 0x00u, 0x4Fu };
	/* past the end: 6E 83 E3 00 FF A1; by hand 50 ^ 6E = 3E, ^ 83 = BD, ^ E3 = 5E, ^ FF = A1 */
	static const uint8_t end_reply[] = { 0x6Eu, 0x83u, 0xE3u, 0x00u, 0xFFu, 0xA1u };
	uint8_t out[MCCS_REPLY_MAX];
	struct mccs_req req;

	EXPECT_EQ(mccs_parse(0x51u, req_bytes, sizeof(req_bytes), &req), E_OK);
	EXPECT_EQ(req.op, MCCS_OP_CAPS);
	EXPECT_EQ(req.offset, 0u);

	EXPECT_EQ(MCCS_CAPS_CHUNK_FOR(SLAVE_BUF), 10u);
	read_caps(MCCS_CAPS_CHUNK_FOR(SLAVE_BUF), 10u);
	read_caps(MCCS_CAPS_FRAGMENT_MAX, 32u);
	read_caps(MCCS_CAPS_FRAGMENT_MAX + 8u, 32u); /* above the standard's fragment: 32 */
	read_caps(1u, 1u);

	EXPECT_EQ(mccs_reply_caps(out, 0x00FFu, caps, CAPS_LEN, 10u), sizeof(end_reply));
	EXPECT_BYTES(out, end_reply, sizeof(end_reply));
	EXPECT_EQ(mccs_reply_caps(out, CAPS_LEN, caps, CAPS_LEN, 10u), MCCS_CAPS_OVERHEAD);
	check_reply(out, MCCS_CAPS_OVERHEAD);
}

/* timing report: 51 81 07 B9 (known good); reply 6E 06 4E 03 1A 5E 17 70 56 */
/* frame rates of real modes: pixel_khz * 100000 would overflow 32 bits above 42.9 MHz */
static struct mccs_vf vf;

static uint16_t vfreq(uint32_t pixel_khz, uint32_t total)
{
	vf.num = pixel_khz;
	vf.tot = total;
	vf.hz = 0xA5A5A5A5u; /* the scratch is written before it is read */
	vf.rem = 0x5A5A5A5Au;
	return mccs_vfreq(&vf);
}

static void test_vfreq(void)
{
	EXPECT(vfreq(148500u, 2200u * 1125u) == 6000u, "1080p60: 60.00 Hz");
	EXPECT(vfreq(25175u, 800u * 525u) == 5994u, "640x480: 59.94 Hz");
	EXPECT(vfreq(594000u, 4400u * 2250u) == 6000u, "2160p60: 60.00 Hz");
	EXPECT(vfreq(74250u, 1980u * 750u) == 5000u, "720p50: 50.00 Hz");
	EXPECT(vfreq(148500u, 0u) == 0u, "no total: 0");
	EXPECT(vf.tot == 0u, "no total: the input is kept");
}

static void test_timing(void)
{
	static const uint8_t req_bytes[] = { 0x81u, 0x07u, 0xB9u };
	/* 67.50 kHz = 6750 x 10 Hz = 1A5E, 60.00 Hz = 6000 x 0.01 Hz = 1770, both polarities
	 * positive; by hand 50^6E = 3E, ^06 = 38, ^4E = 76, ^03 = 75, ^1A = 6F, ^5E = 31, ^17 = 26,
	 * ^70 = 56
	 */
	static const uint8_t reply[] = { 0x6Eu, 0x06u, 0x4Eu, 0x03u, 0x1Au,
					 0x5Eu, 0x17u, 0x70u, 0x56u };
	uint8_t out[MCCS_REPLY_MAX];
	struct mccs_req req;
	uint8_t n;

	EXPECT_EQ(mccs_parse(0x51u, req_bytes, sizeof(req_bytes), &req), E_OK);
	EXPECT_EQ(req.op, MCCS_OP_TIMING);
	n = mccs_reply_timing(out, MCCS_TIMING_HSYNC_POS | MCCS_TIMING_VSYNC_POS, 6750u, 6000u);
	EXPECT_EQ(n, MCCS_TIMING_REPLY_SIZE);
	EXPECT_BYTES(out, reply, sizeof(reply));
	check_reply(out, n);

	n = mccs_reply_timing(out, MCCS_TIMING_OUT_OF_RANGE | MCCS_TIMING_UNSTABLE, 0u, 0u);
	EXPECT_EQ(out[3], 0xC0u);
	check_reply(out, n);
}

static void test_save_and_null(void)
{
	/* by hand: 6E ^ 51 ^ 81 ^ 0C = BE ^ 0C = B2 */
	static const uint8_t save[] = { 0x81u, 0x0Cu, 0xB2u };
	static const uint8_t null_msg[] = { 0x6Eu, 0x80u, 0xBEu };
	uint8_t out[MCCS_REPLY_MAX];
	struct mccs_req req;

	EXPECT_EQ(mccs_parse(0x51u, save, sizeof(save), &req), E_OK);
	EXPECT_EQ(req.op, MCCS_OP_SAVE);
	/* by hand: 50 ^ 6E = 3E, ^ 80 = BE */
	EXPECT_EQ(mccs_reply_null(out), sizeof(null_msg));
	EXPECT_BYTES(out, null_msg, sizeof(null_msg));
	check_reply(out, MCCS_NULL_REPLY_SIZE);
}

static void test_dropped(void)
{
	static const uint8_t good[] = { 0x82u, 0x01u, 0x10u, 0xACu };
	static const uint8_t bad_cs[] = { 0x82u, 0x01u, 0x10u, 0xADu };
	/* length byte without bit 7: 6E ^ 51 ^ 02 ^ 01 ^ 10 = 2C */
	static const uint8_t no_flag[] = { 0x02u, 0x01u, 0x10u, 0x2Cu };
	static const uint8_t get3[] = { 0x01u, 0x10u, 0x00u }; /* Get VCP with 3 payload bytes */
	static const uint8_t set3[] = { 0x03u, 0x10u, 0x00u }; /* Set VCP with 3 payload bytes */
	static const uint8_t ident[] = { 0xF1u };              /* identification: not served */
	static const uint8_t timing2[] = { 0x07u, 0x00u };
	struct mccs_req req;
	uint8_t buf[8];
	uint8_t n;

	/* a failed parse clears the request */
	EXPECT_EQ(mccs_parse(0x51u, good, sizeof(good), &req), E_OK);
	EXPECT_EQ(mccs_parse(0x51u, bad_cs, sizeof(bad_cs), &req), E_ARG);
	EXPECT_EQ(req.op, 0u);
	EXPECT_EQ(req.vcp, 0u);

	EXPECT_EQ(mccs_parse(0x50u, good, sizeof(good), &req), E_ARG); /* source byte */
	EXPECT_EQ(mccs_parse(0x51u, no_flag, sizeof(no_flag), &req), E_ARG);
	EXPECT_EQ(mccs_parse(0x51u, good, sizeof(good) - 1u, &req), E_ARG); /* short write */
	memcpy(buf, good, sizeof(good));
	buf[sizeof(good)] = 0x00u;
	EXPECT_EQ(mccs_parse(0x51u, buf, sizeof(good) + 1u, &req), E_ARG); /* a byte too many */
	EXPECT_EQ(mccs_parse(0x51u, good, 0u, &req), E_ARG);
	EXPECT_EQ(mccs_parse(0x51u, good, 1u, &req), E_ARG);

	n = host_write(buf, get3, sizeof(get3));
	EXPECT_EQ(mccs_parse(0x51u, buf, n, &req), E_ARG);
	n = host_write(buf, set3, sizeof(set3));
	EXPECT_EQ(mccs_parse(0x51u, buf, n, &req), E_ARG);
	n = host_write(buf, timing2, sizeof(timing2));
	EXPECT_EQ(mccs_parse(0x51u, buf, n, &req), E_ARG);
	n = host_write(buf, ident, sizeof(ident));
	EXPECT_EQ(mccs_parse(0x51u, buf, n, &req), E_OPCODE);
	EXPECT_EQ(req.op, 0u);
	/* a zero-length write with a correct checksum (6E ^ 51 ^ 80 = BF) is dropped too */
	buf[0] = 0x80u;
	buf[1] = 0xBFu;
	EXPECT_EQ(mccs_parse(0x51u, buf, 2u, &req), E_ARG);
}

/* review 2026-12-14: chunk_max 0 builds no reply (an empty fragment would end the string) */
static void test_caps_zero_chunk(void)
{
	static const char CODE zcaps[] = "(prot(monitor))";
	uint8_t out[MCCS_REPLY_MAX + 1u];

	out[0] = 0xA5u;
	EXPECT(mccs_reply_caps(out, 0u, zcaps, sizeof(zcaps) - 1u, 0u) == 0u,
	       "chunk_max 0: no reply");
	EXPECT(out[0] == 0xA5u, "chunk_max 0: buffer untouched");
}

int main(void)
{
	test_caps_zero_chunk();
	test_getvcp();
	test_setvcp();
	test_unsupported();
	test_caps();
	test_timing();
	test_vfreq();
	test_save_and_null();
	test_dropped();
	return expect_summary("test_mccs");
}
