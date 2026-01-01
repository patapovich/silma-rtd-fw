/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The image's updater (spec/update/protocol.md): the update messages of DDC/CI 0x37 (manufacturer
 * VCP F0 data, F1 commands, F2 status) over the update core of lib/upd. The DDC/CI service hands it
 * every checked request whose opcode lib/mccs does not serve (Table Write E7, Table Read E2) and
 * loads the reply it builds; the framing check (source byte, length, checksum) is mccs_parse()'s.
 * The update host tool's fake board runs this module (tests/host/upd_sim.c), so the host tool
 * test covers the code the image links. State in one XDATA object, no pointer parameters.
 */
#ifndef SILMA_LIB_UPD_CI_H
#define SILMA_LIB_UPD_CI_H

#include "port/compiler.h"
#include "lib/upd.h"
#include "lib/upd_proto.h"

/* DDC/CI 1.1 reply: 6E, length, payload, checksum; the status reply payload is E4, offset (2), data
 */
#define UPD_CI_REPLY_HEAD 3u /* E4 and the offset */
#define UPD_CI_OUT_MAX    (2u + UPD_CI_REPLY_HEAD + UPP_REPLY_MAX + 1u)
/* the longest request payload that fits the slave buffer: length byte and checksum beside it */
#define UPD_CI_REQ_MAX (UPP_CI_BUF - 2u)

/* upd_ci_serve() results */
#define UPD_CI_NOT_MINE 0u /* not an update message: the caller treats it as before */
#define UPD_CI_TAKEN    1u /* taken; no reply (a host read sees the null message) */
#define UPD_CI_REPLY    2u /* taken; the reply is upd_ci.out[0..upd_ci.out_n - 1] */
#define UPD_CI_INSTALL  3u /* COMMIT with install done: reset into the loader */

/**
 * struct upd_ci_state - the updater session (protocol.md; nothing of it survives a reset,
 * UP.T.RESUME)
 * @state: UPP_SS_*
 * @slot: armed staging slot, UPD_SLOT_NONE when idle
 * @err: last error (UPP_ERR_*), kept until the next ARM, COMMIT or ABORT that succeeds
 * @len: armed package length
 * @id: running image id (the CRC of the live image header), 0 when the header does not check
 * @req: the request payload, opcode first
 * @n: bytes in @req
 * @out: the reply
 * @out_n: bytes in @out
 * @a: scratch: flash address
 * @v: scratch: a 32-bit value (offset, length, CRC)
 * @w: scratch: the rounded armed length (data writes may pad the last unit with 0xFF)
 * @i: scratch: byte index
 * @k: scratch: data bytes of a write, the slot of an ARM
 * @pc: scratch: bytes of one program piece
 * @buf: the flash bytes under a data write
 */
struct upd_ci_state {
	uint8_t state;
	uint8_t slot;
	uint8_t err;
	uint32_t len;
	uint32_t id;
	uint8_t req[UPD_CI_REQ_MAX];
	uint8_t n;
	uint8_t out[UPD_CI_OUT_MAX];
	uint8_t out_n;
	uint32_t a;
	uint32_t v;
	uint32_t w;
	uint8_t i;
	uint8_t k;
	uint8_t pc;
	uint8_t buf[UPP_DATA_MAX];
};

extern struct upd_ci_state XDATA upd_ci;

/**
 * upd_ci_start() - a boot of the image: no session; reading the boot log starts
 *
 * Context: image, once; then upd_ci_ready() until it says so.
 */
void upd_ci_start(void);

/**
 * upd_ci_ready() - the next step of the start: a piece of the boot log (upd_log_step()), last the
 * running image's id
 *
 * Context: image, main context, after upd_ci_start(). No upd_ci_serve() before it is nonzero, and
 * no call after that.
 * Return: nonzero once upd_lg and upd_ci.id are whole.
 */
bool8_t upd_ci_ready(void);

/**
 * upd_ci_serve() - take one checked DDC/CI request
 * @p: the payload (opcode first), as mccs_parse() checked it
 * @n: payload bytes
 *
 * Context: image, main context; may erase one sector or check a whole package (the slave is busy
 * meanwhile: the host retries a NACKed transfer).
 * Return: UPD_CI_NOT_MINE, UPD_CI_TAKEN, UPD_CI_REPLY or UPD_CI_INSTALL.
 */
uint8_t upd_ci_serve(const uint8_t XDATA *p, uint8_t n);

/**
 * upd_ci_open() - a session is armed (the slave stays on 0x37 meanwhile, protocol.md ARM)
 *
 * Context: any.
 * Return: nonzero while armed.
 */
bool8_t upd_ci_open(void);

/**
 * upd_ci_abort() - close the session, nothing appended (ABORT, or UPP_SESSION_S_S without traffic)
 *
 * Context: image, main context.
 */
void upd_ci_abort(void);

#endif /* SILMA_LIB_UPD_CI_H */
