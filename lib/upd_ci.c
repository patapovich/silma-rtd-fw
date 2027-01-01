// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The image's updater on DDC/CI 0x37 (spec/update/protocol.md): sessions, data writes (UP.T.IDEM),
 * the commands ARM / ERASE / COMMIT / ABORT and the status table. Every flash write goes through
 * lib/upd with the updater's allow list (UP.T.ALLOW: the armed staging slot and the boot record
 * log only). The reference model of this file is the fake board of tools/fwupd_target.py; the host
 * tool test runs both and compares them message by message (tests/host/test_silma_update.py).
 * Internal RAM: none; the state and the scratch sit in upd_ci (XDATA).
 */
#include "lib/upd_ci.h"
#include "lib/upd_int.h"
#include "lib/crc32.h"

/* spec/update/protocol.md: request bytes (payload, opcode first) */
#define CI_OP     0u /* E7 table write or E2 table read */
#define CI_VCP    1u /* F0 data, F1 command, F2 status */
#define CI_OFF    2u /* the table offset (2) */
#define CI_CMD    4u /* F1: the command byte, its arguments after it */
#define CI_ARGS   5u
#define CI_READ_N 4u /* E2 F2 offset (2) */
/* the shortest table write the updater takes: E7, VCP, offset, one byte */
#define CI_WRITE_N 5u
/* F0: E7 F0, unit offset (2), data, CRC-16 (2) */
#define CI_DATA_AT 4u
#define CI_CRC_N   2u
/* ARM: magic (4), slot, length (3); COMMIT: flags, CRC-32 (4); ERASE: sector */
#define CI_ARM_N    8u
#define CI_COMMIT_N 5u
#define CI_ERASE_N  1u
#define CI_ARM_SLOT 4u         /* the slot, behind the magic */
#define CI_ARM_LENM 0xFFFFFFUL /* the length is the low three bytes of slot and length */
/* status reply data bytes of the fixed offsets and of a sector CRC */
#define CI_ST_N   8u
#define CI_SEC_N  4u
#define CI_ST_2ND 4u /* the second of two ids */
#define CI_ST_LEN 3u /* session: the free slot, then the armed length (3) */
/*
 * image header bytes of the identity and image offsets: board, chip, variant; version and
 * build
 */
#define CI_IH_IDS  3u
#define CI_IH_VERB 8u

/* bytes of a message before its payload: address and length */
#define CI_FRAME_HEAD 2u
/* CRC-16/CCITT-FALSE (spec/update/protocol.md) */
#define CI_CRC_INIT 0xFFFFu
#define CI_CRC_TOP  0x8000u
#define CI_CRC_POLY 0x1021u
#define CI_CRC_BITS 8u /* of a byte */

STATIC_ASSERT(UPD_EQ(UPD_CI_REQ_MAX, CI_DATA_AT + UPP_DATA_MAX + CI_CRC_N),
	      "a full data write fills the slave buffer");
STATIC_ASSERT(UPD_LE(CI_ARGS + CI_ARM_N, UPD_CI_REQ_MAX), "ARM fits the slave buffer");
STATIC_ASSERT(UPD_LE(CI_ST_N, UPP_REPLY_MAX), "a status reply fits the slave buffer");
STATIC_ASSERT(UPD_LE(UPD_CI_OUT_MAX, UPP_CI_BUF), "the reply fits the slave buffer");
STATIC_ASSERT(UPD_EQ(UPD_IH_OFF_BUILD, UPD_IH_OFF_VERSION + BE32_LEN), "version and build adjoin");
STATIC_ASSERT(UPD_EQ(UPD_IH_OFF_CHIP, UPD_IH_OFF_BOARD + 1u) &&
		      UPD_EQ(UPD_IH_OFF_VARIANT, UPD_IH_OFF_CHIP + 1u),
	      "board, chip and variant adjoin");
STATIC_ASSERT(UPD_EQ(UPDL_PAGE % UPP_DATA_UNIT, 0u), "a data unit crosses no page");

/* the live image header (the home bank's header place, layout.md) */
#define CI_HDR (UPDL_HOME_BANK * UPDL_BANK + UPD_HDR_AT)

struct upd_ci_state XDATA upd_ci;

static void ci_reset(void)
{
	upd_ci.state = UPP_SS_IDLE;
	upd_ci.slot = UPD_SLOT_NONE;
	upd_ci.err = UPP_ERR_NONE;
	upd_ci.len = 0u;
}

void upd_ci_start(void)
{
	ci_reset();
	upd_ci.id = 0u;
	upd_log_begin();
}

bool8_t upd_ci_ready(void)
{
	/* cppcheck-suppress knownConditionTrueFalse ; 0 in a build with the loader's scan */
	if (upd_log_step())
		return 0;
	if (upd_live_check(0, &upd_ci.id) != E_OK)
		upd_ci.id = 0u;
	return 1;
}

bool8_t upd_ci_open(void)
{
	return upd_ci.state == UPP_SS_ARMED;
}

void upd_ci_abort(void)
{
	ci_reset();
}

/* ---- status replies */

/* the reply's frame around upd_ci.out[2 ..]: @n payload bytes */
static void ci_frame(uint8_t n)
{
	uint8_t cs = UPP_CI_SEED;

	upd_ci.out[0] = UPP_CI_DEST;
	upd_ci.out[1] = (uint8_t)(UPP_CI_LEN | n);
	upd_ci.out_n = (uint8_t)(n + CI_FRAME_HEAD);
	for (upd_ci.i = 0u; upd_ci.i < upd_ci.out_n; upd_ci.i++)
		cs ^= upd_ci.out[upd_ci.i];
	upd_ci.out[upd_ci.out_n] = cs;
	upd_ci.out_n++;
}

/* where the status data goes */
#define CI_SD (upd_ci.out + CI_FRAME_HEAD + UPD_CI_REPLY_HEAD)

static void ci_put_id(uint8_t at, uint8_t kind)
{
	upd_ci.v = 0u;
	if (upd_lg.rec[kind].kind)
		upd_ci.v = upd_lg.rec[kind].id;
	upd_put32(CI_SD + at, &upd_ci.v);
}

/* the id of the package staging slot @slot holds (UP.T.HOLD), 0 for none, at status byte @at */
static void ci_put_held(uint8_t at, uint8_t slot)
{
	static uint8_t XDATA hat;
	static uint8_t XDATA hslot;

	hat = at;
	hslot = slot;
	upd_ci.v = 0u;
	if (upd_slot_holds(hslot))
		upd_ci.v = upd_lg.rec[hslot].id;
	upd_put32(CI_SD + hat, &upd_ci.v);
}

/* the status data of offset upd_ci.v; returns its bytes, 0 for an offset without data */
static uint8_t ci_status_data(void)
{
	upd_fill(CI_SD, U8_MAX, CI_ST_N);
	/* if-chain, not a switch: a switch table is an indirect jump, which banked code may not
	 * hold (gate_xbank X4)
	 */
	if ((uint16_t)upd_ci.v == UPP_ST_IDENTITY) {
		CI_SD[0] = UPP_PROTO_VERSION;
		upd_fl_read(CI_HDR + UPD_IH_OFF_BOARD, CI_SD + 1u, CI_IH_IDS);
		CI_SD[4] = UPD_LOADER_VERSION;
		CI_SD[5] = UPP_DATA_MAX;
		CI_SD[6] = UPP_REPLY_MAX;
		return CI_ST_N;
	}
	if ((uint16_t)upd_ci.v == UPP_ST_IMAGE) {
		upd_fl_read(CI_HDR + UPD_IH_OFF_VERSION, CI_SD, CI_IH_VERB);
		return CI_ST_N;
	}
	if ((uint16_t)upd_ci.v == UPP_ST_IDS) {
		upd_put32(CI_SD, &upd_ci.id);
		ci_put_id(CI_ST_2ND, UPD_LG_CONFIRMED);
		return CI_ST_N;
	}
	if ((uint16_t)upd_ci.v == UPP_ST_SESSION) {
		CI_SD[0] = upd_ci.state;
		CI_SD[1] = upd_ci.slot;
		CI_SD[2] = upd_ci.err;
		upd_put32(CI_SD + CI_ST_LEN, &upd_ci.len); /* its 3 low bytes */
		CI_SD[3] = upd_free_slot();
		return CI_ST_N;
	}
	if ((uint16_t)upd_ci.v == UPP_ST_STAGED) {
		ci_put_held(0u, UPD_SLOT_A);
		ci_put_held(CI_ST_2ND, UPD_SLOT_B);
		return CI_ST_N;
	}
	/* a sector CRC: armed, and the sector starts inside the armed length */
	if (upd_ci.state != UPP_SS_ARMED || upd_ci.v < UPP_ST_SECTOR)
		return 0u;
	upd_ci.a = (upd_ci.v - UPP_ST_SECTOR) * UPDL_SECTOR;
	if (upd_ci.a >= upd_ci.len)
		return 0u;
	upd_ci.a += upd_slot_base(upd_ci.slot);
	upd_ci.v = upd_crc(upd_ci.a, UPDL_SECTOR);
	upd_put32(CI_SD, &upd_ci.v);
	return CI_SEC_N;
}

static uint8_t ci_status(void)
{
	uint8_t n;

	upd_ci.v = U16(upd_ci.req[CI_OFF], upd_ci.req[CI_OFF + 1u]);
	upd_ci.out[2] = UPP_OP_TABLE_REPLY;
	upd_ci.out[3] = upd_ci.req[CI_OFF];
	upd_ci.out[4] = upd_ci.req[CI_OFF + 1u];
	n = ci_status_data();
	/* no data: the null message 6E 80 BE */
	ci_frame(n == 0u ? 0u : (uint8_t)(UPD_CI_REPLY_HEAD + n));
	return UPD_CI_REPLY;
}

/* ---- data writes (UP.T.IDEM) */

/* CRC-16/CCITT-FALSE of the offset bytes and the data: req[CI_OFF .. n - CI_CRC_N - 1] */
static uint16_t ci_crc16(void)
{
	static uint16_t XDATA c;
	static uint8_t XDATA b;

	c = CI_CRC_INIT;
	for (upd_ci.i = CI_OFF; upd_ci.i < upd_ci.n - CI_CRC_N; upd_ci.i++) {
		c ^= (uint16_t)upd_ci.req[upd_ci.i] << 8;
		for (b = 0u; b < CI_CRC_BITS; b++) {
			if (c & CI_CRC_TOP)
				c = (uint16_t)((c << 1) ^ CI_CRC_POLY);
			else
				c = (uint16_t)(c << 1);
		}
	}
	return c;
}

static void ci_data(void)
{
	if (upd_ci.state != UPP_SS_ARMED) {
		upd_ci.err = UPP_ERR_STATE;
		return;
	}
	/* data bytes: whole units, at least one */
	upd_ci.k = (uint8_t)(upd_ci.n - CI_DATA_AT - CI_CRC_N);
	if (upd_ci.n < CI_DATA_AT + CI_CRC_N + UPP_DATA_UNIT || upd_ci.k % UPP_DATA_UNIT != 0u ||
	    ci_crc16() != U16(upd_ci.req[upd_ci.n - CI_CRC_N], upd_ci.req[upd_ci.n - 1u])) {
		upd_ci.err = UPP_ERR_CRC;
		return;
	}
	upd_ci.v = U16(upd_ci.req[CI_OFF], upd_ci.req[CI_OFF + 1u]);
	upd_ci.v *= UPP_DATA_UNIT;
	/* the last write may pad its unit with 0xFF */
	upd_ci.w = upd_ci.len + (UPP_DATA_UNIT - 1u);
	upd_ci.w -= upd_ci.w % UPP_DATA_UNIT;
	upd_ci.v += upd_ci.k;
	if (upd_ci.v > upd_ci.w) {
		upd_ci.err = UPP_ERR_RANGE;
		return;
	}
	upd_ci.v -= upd_ci.k;
	upd_ci.a = upd_slot_base(upd_ci.slot);
	upd_ci.a += upd_ci.v;
	upd_fl_read(upd_ci.a, upd_ci.buf, upd_ci.k);
	for (upd_ci.i = 0u; upd_ci.i < upd_ci.k; upd_ci.i++)
		if (upd_ci.buf[upd_ci.i] != U8_MAX &&
		    upd_ci.buf[upd_ci.i] != upd_ci.req[CI_DATA_AT + upd_ci.i]) {
			upd_ci.err = UPP_ERR_NOT_ERASED; /* nothing written */
			return;
		}
	for (upd_ci.i = 0u; upd_ci.i < upd_ci.k; upd_ci.i++)
		if (upd_ci.buf[upd_ci.i] != upd_ci.req[CI_DATA_AT + upd_ci.i])
			break;
	if (upd_ci.i == upd_ci.k)
		return; /* the flash holds it already: a resent message */
	/* a write of two units may cross a page: one program each side */
	for (upd_ci.i = 0u; upd_ci.i < upd_ci.k; upd_ci.i += upd_ci.pc) {
		/* bytes to the page end (1..UPDL_PAGE), at most the bytes left */
		upd_ci.pc = (uint8_t)(upd_ci.k - upd_ci.i);
		if (UPDL_PAGE - (uint16_t)(upd_ci.a % UPDL_PAGE) < upd_ci.pc)
			upd_ci.pc = (uint8_t)(UPDL_PAGE - (uint16_t)(upd_ci.a % UPDL_PAGE));
		if (upd_prog(UPD_W_UPDATER, upd_ci.a, upd_ci.req + CI_DATA_AT + upd_ci.i,
			     upd_ci.pc) != E_OK) {
			upd_ci.err = UPP_ERR_FLASH;
			return;
		}
		upd_ci.a += upd_ci.pc;
	}
}

/* ---- commands */

static void ci_arm(void)
{
	if (upd_ci.n != CI_ARGS + CI_ARM_N || upd_ci.req[CI_ARGS] != UPP_ARM_MAGIC0 ||
	    upd_ci.req[CI_ARGS + 1u] != UPP_ARM_MAGIC1 ||
	    upd_ci.req[CI_ARGS + BE32_15_8] != UPP_ARM_MAGIC2 ||
	    upd_ci.req[CI_ARGS + BE32_7_0] != UPP_ARM_MAGIC3) {
		upd_ci.err = UPP_ERR_MAGIC;
		return;
	}
	upd_ci.v = 0u;
	upd_get32(&upd_ci.v, upd_ci.req + CI_ARGS + CI_ARM_SLOT);
	upd_ci.v &= CI_ARM_LENM; /* the slot byte above the 3 length bytes */
	upd_ci.k = upd_ci.req[CI_ARGS + CI_ARM_SLOT];
	/* the same ARM again: a resent message */
	if (upd_ci.state == UPP_SS_ARMED && upd_ci.k == upd_ci.slot && upd_ci.v == upd_ci.len)
		return;
	upd_ci.w = 0u;
	if (upd_ci.k == UPD_SLOT_A)
		upd_ci.w = UPDL_STAGE_A_SIZE;
	else if (upd_ci.k == UPD_SLOT_B)
		upd_ci.w = UPDL_STAGE_B_SIZE;
	/* UP.T.ALLOW: the free slot only, and the package fits it */
	upd_log_scan();
	if (upd_ci.k != upd_free_slot() || upd_ci.v == 0u || upd_ci.v > upd_ci.w) {
		upd_ci.err = UPP_ERR_SLOT;
		return;
	}
	upd_ci.state = UPP_SS_ARMED;
	upd_ci.slot = upd_ci.k;
	upd_ci.len = upd_ci.v;
	upd_ci.err = UPP_ERR_NONE;
}

static void ci_erase(void)
{
	if (upd_ci.state != UPP_SS_ARMED) {
		upd_ci.err = UPP_ERR_STATE;
		return;
	}
	upd_ci.a = (uint32_t)upd_ci.req[CI_ARGS] * UPDL_SECTOR;
	if (upd_ci.n != CI_ARGS + CI_ERASE_N || upd_ci.a >= upd_ci.len) {
		upd_ci.err = UPP_ERR_RANGE;
		return;
	}
	upd_ci.a += upd_slot_base(upd_ci.slot);
	if (upd_erase(UPD_W_UPDATER, upd_ci.a) != E_OK)
		upd_ci.err = UPP_ERR_FLASH;
}

/* the checked package's trailing CRC into upd_ci.buf */
static void ci_trailer(void)
{
	upd_ci.v = upd_pk.total;
	upd_ci.v -= UPD_CRC_SIZE;
	upd_ci.a = upd_slot_base(upd_ci.slot);
	upd_ci.a += upd_ci.v;
	upd_fl_read(upd_ci.a, upd_ci.buf, UPD_CRC_SIZE);
}

static uint8_t ci_commit(void)
{
	/* XDATA: a register local alive across the calls pushes their results into internal RAM */
	static uint8_t XDATA r;

	if (upd_ci.state == UPP_SS_DONE)
		return UPD_CI_TAKEN; /* a resent COMMIT */
	if (upd_ci.state != UPP_SS_ARMED || upd_ci.n != CI_ARGS + CI_COMMIT_N) {
		upd_ci.err = UPP_ERR_STATE;
		return UPD_CI_TAKEN;
	}
	r = upd_pkg_check(upd_ci.slot);
	if (r == E_OK && upd_pk.total == upd_ci.len) {
		/* the package's trailing CRC is the one the host sent */
		ci_trailer();
		for (upd_ci.i = 0u; upd_ci.i < UPD_CRC_SIZE; upd_ci.i++)
			if (upd_ci.buf[upd_ci.i] != upd_ci.req[CI_ARGS + 1u + upd_ci.i])
				r = E_UPD_PKG;
	} else if (r == E_OK) {
		r = E_UPD_PKG;
	}
	if (r != E_OK) {
		upd_ci.err = r == E_UPD_ID ? UPP_ERR_ID : UPP_ERR_PACKAGE;
		return UPD_CI_TAKEN;
	}
	upd_log_scan();
	/* constant install arguments: a computed flag would take an internal RAM bit */
	if (upd_ci.req[CI_ARGS] & UPP_COMMIT_INSTALL)
		r = upd_commit(upd_ci.slot, upd_pk.id, 1);
	else
		r = upd_commit(upd_ci.slot, upd_pk.id, 0);
	if (r != E_OK) {
		upd_ci.err = UPP_ERR_FLASH;
		return UPD_CI_TAKEN;
	}
	upd_ci.state = UPP_SS_DONE;
	upd_ci.err = UPP_ERR_NONE;
	if (upd_ci.req[CI_ARGS] & UPP_COMMIT_INSTALL)
		return UPD_CI_INSTALL;
	return UPD_CI_TAKEN;
}

static uint8_t ci_command(void)
{
	switch (upd_ci.req[CI_CMD]) {
	case UPP_CMD_ARM:
		ci_arm();
		break;
	case UPP_CMD_ERASE:
		ci_erase();
		break;
	case UPP_CMD_COMMIT:
		return ci_commit();
	case UPP_CMD_ABORT:
		ci_reset();
		break;
	default:
		break;
	}
	return UPD_CI_TAKEN;
}

uint8_t upd_ci_serve(const uint8_t XDATA *p, uint8_t n)
{
	if (n > UPD_CI_REQ_MAX)
		return UPD_CI_NOT_MINE;
	upd_ci.n = n;
	for (upd_ci.i = 0u; upd_ci.i < upd_ci.n; upd_ci.i++)
		upd_ci.req[upd_ci.i] = p[upd_ci.i];
	if (upd_ci.n == CI_READ_N && upd_ci.req[CI_OP] == UPP_OP_TABLE_READ &&
	    upd_ci.req[CI_VCP] == UPP_VCP_STATUS)
		return ci_status();
	if (upd_ci.n < CI_WRITE_N || upd_ci.req[CI_OP] != UPP_OP_TABLE_WRITE)
		return UPD_CI_NOT_MINE;
	if (upd_ci.req[CI_VCP] == UPP_VCP_DATA) {
		ci_data();
		return UPD_CI_TAKEN;
	}
	if (upd_ci.req[CI_VCP] == UPP_VCP_CTRL && upd_ci.req[CI_OFF] == 0u &&
	    upd_ci.req[CI_OFF + 1u] == 0u)
		return ci_command();
	return UPD_CI_NOT_MINE;
}
