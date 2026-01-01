// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DDC/CI request check and reply build (spec/ddcci/README.md "Messages"). Pure, no module state;
 * host test tests/host/test_mccs.c.
 */
#include "lib/mccs.h"

/* DDC/CI 1.1 host write after the source byte: length byte, payload, checksum */
#define REQ_LEN_AT  0u /* length byte */
#define REQ_OP_AT   1u /* opcode, the first payload byte */
#define REQ_ARG_AT  2u /* first byte after the opcode: VCP code or offset high byte */
#define REQ_EXTRA   2u /* bytes beside the payload: length byte and checksum */
#define REQ_VAL_AT  3u /* Set VCP: value high byte (low byte after it) */
#define REQ_OFFL_AT 3u /* capabilities: offset low byte */

/* DDC/CI 1.1 reply: 6E, length byte, payload, checksum */
#define REPLY_LEN_AT 1u /* length byte */
#define REPLY_HEAD   2u /* bytes before the payload: 6E and the length byte */

/* the pointers of mccs_parse() and mccs_reply_caps() (volatile: reloaded, never an IRAM spill) */
static const uint8_t XDATA *volatile XDATA m_buf;
static struct mccs_req XDATA *volatile XDATA m_req;
static uint8_t XDATA *volatile XDATA m_out;
static const char CODE *volatile XDATA m_caps;
static uint16_t XDATA m_off;

/* the payload length of a request opcode, 0 for an opcode Silma does not serve */
static uint8_t req_len(uint8_t op)
{
	switch (op) {
	case MCCS_OP_GET_VCP:
		return MCCS_GET_VCP_LEN;
	case MCCS_OP_SET_VCP:
		return MCCS_SET_VCP_LEN;
	case MCCS_OP_TIMING:
		return MCCS_TIMING_LEN;
	case MCCS_OP_SAVE:
		return MCCS_SAVE_LEN;
	case MCCS_OP_CAPS:
		return MCCS_CAPS_LEN;
	default:
		return 0u;
	}
}

/**
 * mccs_parse() - check a host write and take its request
 * @sub: the byte the slave latched after its address (the source byte, must be 0x51)
 * @buf: the bytes written after it: length byte, payload, checksum
 * @n: bytes in @buf
 * @req: the request; cleared first, filled only on E_OK
 *
 * The length byte has bit 7 set and counts the payload; @n is the payload plus the length byte and
 * the checksum. The checksum is the XOR of 0x6E, the source byte, the length byte and the payload
 * (DDC/CI 1.1). A request that fails a check is dropped by the caller: no reply, the host's read
 * sees the null message.
 *
 * Context: main only; not reentrant (its pointers are static: m_buf, m_req).
 * Return: E_OK; E_ARG for a wrong source byte, length byte, byte count, checksum or payload length
 * of the opcode; E_OPCODE for a well-formed request with an opcode Silma does not serve.
 */
uint8_t mccs_parse(uint8_t sub, const uint8_t XDATA *buf, uint8_t n,
		   struct mccs_req XDATA *req) MCCS_ENTRY
{
	uint8_t len;
	uint8_t cs;
	uint8_t i;
	uint8_t want;

	m_req = req; /* both kept in XDATA across the calls below: no SDCC spill bytes in IRAM */
	m_buf = buf;

	m_req->op = 0u;
	m_req->vcp = 0u;
	m_req->value = 0u;
	m_req->offset = 0u;
	if (sub != MCCS_HOST_SOURCE || n < REQ_EXTRA + 1u)
		return E_ARG;
	if (!(m_buf[REQ_LEN_AT] & MCCS_LEN_FLAG))
		return E_ARG;
	len = m_buf[REQ_LEN_AT] & MCCS_LEN_MASK;
	if (!len || n != len + REQ_EXTRA)
		return E_ARG;
	cs = MCCS_DISPLAY_ADDR ^ MCCS_HOST_SOURCE;
	for (i = REQ_LEN_AT; i <= len; i++)
		cs ^= m_buf[i];
	if (cs != m_buf[len + 1u])
		return E_ARG;
	want = req_len(m_buf[REQ_OP_AT]);
	if (!want)
		return E_OPCODE;
	if (len != want)
		return E_ARG;
	m_req->op = m_buf[REQ_OP_AT];
	if (m_req->op == MCCS_OP_GET_VCP || m_req->op == MCCS_OP_SET_VCP)
		m_req->vcp = m_buf[REQ_ARG_AT];
	if (m_req->op == MCCS_OP_SET_VCP)
		m_req->value = U16(m_buf[REQ_VAL_AT], m_buf[REQ_VAL_AT + 1u]);
	if (m_req->op == MCCS_OP_CAPS)
		m_req->offset = U16(m_buf[REQ_ARG_AT], m_buf[REQ_OFFL_AT]);
	return E_OK;
}

/**
 * mccs_clamp() - limit a Set VCP value to the control's maximum
 * @value: the value the host sent
 * @max: the control's maximum
 *
 * MCCS 2.2: the display limits a value above the maximum to the maximum (spec/ddcci/README.md).
 *
 * Context: any (pure).
 * Return: @value, or @max when @value is above it.
 */
uint16_t mccs_clamp(uint16_t value, uint16_t max)
{
	return value > max ? max : value;
}

/* reply checksum over out[0..n-1] (6E included) written at out[n]; returns the reply size */
static uint8_t reply_end(uint8_t XDATA *out, uint8_t n)
{
	uint8_t cs = MCCS_REPLY_CS_SEED;
	uint8_t i;

	for (i = 0u; i < n; i++)
		cs ^= out[i];
	out[n] = cs;
	return n + 1u;
}

/**
 * mccs_reply_vcp() - build the Get VCP reply
 * @out: reply buffer of at least MCCS_VCP_REPLY_SIZE bytes
 * @vcp: the VCP code asked for (echoed)
 * @supported: Silma serves this code; false gives result code 01 with type and values 0
 * @type: MCCS_TYPE_SET or MCCS_TYPE_MOMENTARY
 * @max: the maximum value
 * @cur: the current value
 *
 * Bytes: 6E 88 02 rc vc tp mh ml ch cl cs, values big-endian (MCCS 2.2).
 *
 * Context: any (pure).
 * Return: the reply size, MCCS_VCP_REPLY_SIZE.
 */
uint8_t mccs_reply_vcp(uint8_t XDATA *out, uint8_t vcp, bool supported, uint8_t type, uint16_t max,
		       uint16_t cur)
{
	uint8_t i = 0u;

	if (!supported) {
		type = MCCS_TYPE_SET;
		max = 0u;
		cur = 0u;
	}
	out[i++] = MCCS_DISPLAY_ADDR;
	out[i++] = MCCS_LEN_FLAG | (MCCS_VCP_REPLY_SIZE - REPLY_HEAD - 1u);
	out[i++] = MCCS_OP_GET_VCP_REPLY;
	out[i++] = supported ? MCCS_RC_OK : MCCS_RC_UNSUPPORTED;
	out[i++] = vcp;
	out[i++] = type;
	out[i++] = HI8(max);
	out[i++] = LO8(max);
	out[i++] = HI8(cur);
	out[i++] = LO8(cur);
	return reply_end(out, i);
}

/**
 * mccs_reply_caps() - build one capabilities reply fragment
 * @out: reply buffer of at least MCCS_CAPS_OVERHEAD + @chunk_max bytes
 * @offset: the string offset the host asked for (echoed)
 * @caps: the capabilities string (no terminating zero is sent)
 * @caps_len: its length in bytes
 * @chunk_max: string bytes per fragment at most (the slave buffer's room); above
 *             MCCS_CAPS_FRAGMENT_MAX it is limited to that
 *
 * Bytes: 6E 80|(3+k) E3 oh ol, k string bytes from @offset, cs. k is the rest of the string after
 * @offset, at most @chunk_max; at or past the end k = 0, which ends the string for the host
 * (DDC/CI 1.1).
 *
 * Context: main only; not reentrant (its pointers are static: m_out, m_caps).
 * Return: the reply size, MCCS_CAPS_OVERHEAD + k; 0 (no reply built) for @chunk_max 0, which would
 * end the string at every offset.
 */
uint8_t mccs_reply_caps(uint8_t XDATA *out, uint16_t offset, const char CODE *caps,
			uint16_t caps_len, uint8_t chunk_max)
{
	uint16_t rest = offset < caps_len ? (uint16_t)(caps_len - offset) : 0u;
	uint8_t k = chunk_max > MCCS_CAPS_FRAGMENT_MAX ? MCCS_CAPS_FRAGMENT_MAX : chunk_max;
	uint8_t i = 0u;
	uint8_t j;

	m_out = out; /* kept in XDATA: no SDCC spill bytes in IRAM */
	m_caps = caps;
	m_off = offset;

	if (!k)
		return 0u;
	if (rest < k)
		k = (uint8_t)rest;
	m_out[i++] = MCCS_DISPLAY_ADDR;
	m_out[i++] = MCCS_LEN_FLAG | (MCCS_CAPS_OVERHEAD - REPLY_HEAD - 1u + k);
	m_out[i++] = MCCS_OP_CAPS_REPLY;
	m_out[i++] = HI8(m_off);
	m_out[i++] = LO8(m_off);
	for (j = 0u; j < k; j++)
		m_out[i++] = (uint8_t)m_caps[m_off + j];
	return reply_end(m_out, i);
}

/**
 * mccs_reply_timing() - build the timing report reply
 * @out: reply buffer of at least MCCS_TIMING_REPLY_SIZE bytes
 * @status: MCCS_TIMING_* bits
 * @h_10hz: horizontal frequency in 10 Hz units
 * @v_centihz: vertical frequency in 0.01 Hz units
 *
 * Bytes: 6E 06 4E ss hh hl vh vl cs; the length byte has no bit 7 here (DDC/CI 1.1, the timing
 * reply's own form); the checksum is the XOR of 0x50 and the bytes before it.
 *
 * Context: any (pure).
 * Return: the reply size, MCCS_TIMING_REPLY_SIZE.
 */
uint8_t mccs_reply_timing(uint8_t XDATA *out, uint8_t status, uint16_t h_10hz, uint16_t v_centihz)
{
	uint8_t i = 0u;

	out[i++] = MCCS_DISPLAY_ADDR;
	out[i++] = MCCS_TIMING_REPLY_SIZE - REPLY_HEAD - 1u;
	out[i++] = MCCS_OP_TIMING_REPLY;
	out[i++] = status;
	out[i++] = HI8(h_10hz);
	out[i++] = LO8(h_10hz);
	out[i++] = HI8(v_centihz);
	out[i++] = LO8(v_centihz);
	return reply_end(out, i);
}

/**
 * mccs_reply_null() - build the null message
 * @out: reply buffer of at least MCCS_NULL_REPLY_SIZE bytes
 *
 * Bytes: 6E 80 BE: no data, or not ready (DDC/CI 1.1). The DDC/CI service loads it for a dropped
 * request (spec/ddcci/README.md "SCL": the software null
 * message, as the factory firmware; the hardware null message stays off).
 *
 * Context: any (pure); main context in SILMA_UPD builds, where it is BANKED (lib/mccs.h).
 * Return: the reply size, MCCS_NULL_REPLY_SIZE.
 */
uint8_t mccs_reply_null(uint8_t XDATA *out) MCCS_ENTRY
{
	out[0] = MCCS_DISPLAY_ADDR;
	out[REPLY_LEN_AT] = MCCS_LEN_FLAG;
	return reply_end(out, REPLY_HEAD);
}

/**
 * mccs_vfreq() - the frame rate of a timing in 0.01 Hz (the timing report's unit)
 * @w: in: @w->num the pixel clock in kHz, at most 4294967 (num * 1000 fits 32 bits), @w->tot the
 *     pixels per frame (h_total x v_total); the rest is scratch, and @w->num is overwritten
 *
 * Whole hertz first, then the hundredths from the remainder: pixel_khz * 100000 does not fit
 * 32 bits above 42.9 MHz (1080p60: 148500 kHz). One 32-bit step per statement in the volatile
 * XDATA of @w: no SDCC spill bytes in IRAM. Return: 0 when @w->tot is 0.
 * Context: main only.
 */
uint16_t mccs_vfreq(volatile struct mccs_vf XDATA *w)
{
	if (w->tot == 0u)
		return 0u;
	w->num *= MCCS_HZ_PER_KHZ;
	w->hz = w->num;
	w->hz /= w->tot;
	w->rem = w->hz;
	w->rem *= w->tot;
	w->num -= w->rem; /* the remainder, below tot */
	w->num *= MCCS_CENTI;
	w->num /= w->tot;
	w->hz *= MCCS_CENTI;
	w->hz += w->num;
	return (uint16_t)w->hz;
}
