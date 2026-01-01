/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_IP_DBGSLAVE_CI_H
#define SILMA_IP_DBGSLAVE_CI_H

/*
 * DDC/CI 0x37 on the debug slave's own block (slave 0, FF22-FF2B), by turns with the debug
 * protocol at 0x35 (spec/ddcci/README.md "Which slave"): mode CI is polled from main with the
 * slave interrupts off, so INT1 never enters for a DDC/CI byte; the address in force is the only
 * difference the host sees. Slave 1 stays as phase 05 parks it (m3-3i 2026-12-16). The
 * buffer protocol is the bench-proven one of the debug slave (kernel/isr_exint1.c). code bank 6.
 */

#include <stdbool.h>
#include <stdint.h>
#include "chip_fields.h"
#include "hal/reg.h"
#include "port/compiler.h"
#include "lib/hdmi2_image.h"

/* data buffer bytes: of the debug slave (OF-DDCCI-BUF) */
#define DBGSLAVE_CI_DEPTH 16u
/*
 * dbgslave_ci_poll results above the byte counts and DBGSLAVE_CI_DEPTH + 1 (too long):
 * "a write began, its end is not certain yet; poll again after DBGSLAVE_CI_AGAIN_MS" and "a host
 * read ended" (the share counts both as traffic at 0x37)
 */
#define DBGSLAVE_CI_AGAIN (DBGSLAVE_CI_DEPTH + 2u)
#define DBGSLAVE_CI_READ  (DBGSLAVE_CI_DEPTH + 3u)
/*
 * longer than the longest write that fits the buffer (address, sub-address, 16 bytes:
 * 162 clocks) at 81 kHz or more (spec/ddcci/README.md "stale STOP")
 */
#define DBGSLAVE_CI_AGAIN_MS 2u

/*
 * a transfer at 0x37 ended and no poll has seen it. At 0x35 the INT1 handler takes the flag, so
 * the address is read only when it is set
 */
#define DBGSLAVE_CI_NEWS()                                                  \
	((reg_rd(DDC_DBG_STATUS_REG) & DDC_DBG_STATUS_STOP_I_MASK) != 0u && \
	 reg_rd(DDC_DBG_ADDR_REG) == DDC_DBG_ADDR_IIC_ADDR_DDCCI)

/**
 * dbgslave_to_ci() - switch slave 0 from the debug protocol (0x35) to DDC/CI (0x37)
 *
 * Slave interrupts off first; a 0x35 command whose STOP has not come keeps the debug protocol
 * (interrupts back on); so does a C5 05 pause (the address is parked). Else flags cleared and the
 * address 0x37 last; the buffer is kept (a 0x35 reply not read yet survives a turn without DDC/CI
 * traffic; phase 05's auto reset empties it at the first DDC/CI host write). The channel (FF22)
 * stays DDC1; in the images with the DP receiver the chip switches it to DDC0 when a host writes
 * there (over the AUX channel of the USB-C input), in those with a second HDMI connector to DDC3,
 * and it is back on DDC1 after each request.
 * Return: E_OK when CI is in force, E_BUSY when a 0x35 command is open and the debug protocol
 * stays (try again at a later tick).
 * Context: main context, not inside a C5 05 pause; BANKED: code bank 6.
 */
uint8_t dbgslave_to_ci(void) BANKED;

/**
 * dbgslave_to_dbg() - switch slave 0 back to the debug protocol (0x35)
 *
 * Flags cleared, the buffer reset when a DDC/CI host wrote or read in this turn, interrupts
 * STOP_I + SUB_I on, the address 0x35 last (rule R4), on DDC1 only in every image.
 * Context: main context, mode CI; BANKED: code bank 6.
 */
void dbgslave_to_dbg(void) BANKED;

/*
 * The last host write dbgslave_ci_poll() took (data, not a call: gate neverwrite follows the
 * block's reads only into fixed arrays): its first byte (DDC/CI: the source address 0x51) and the
 * rest
 */
extern uint8_t XDATA dbgslave_ci_sub;
extern uint8_t XDATA dbgslave_ci_buf[DBGSLAVE_CI_DEPTH];

/**
 * dbgslave_edid_read() - has a host read the EDID on DDC1 since the last call?
 *
 * The chip's EDID read flag (FFE5 bit 0), cleared here when it is set; no interrupt is used. A
 * DDC/CI host reads the EDID just before its first request (spec/ddcci/README.md "EDID read").
 * Return: true once per EDID read (or more reads between two calls); never true for a flag that
 * does not clear, so it cannot hold the slave at 0x37, and never while the EDID is NACKed (a failed
 * copy, phase 04), whose NACK it leaves on.
 * Context: main context; BANKED: code bank 6.
 */
bool dbgslave_edid_read(void) BANKED;

/**
 * dbgslave_bus_seen() - did a host clock the HDMI DDC since the last call?
 *
 * The chip's SCL activity flag (FFE5 bit 2), cleared here when it is set; no interrupt is used. It
 * comes up for a transfer to any address, also one the chip does not acknowledge, so in mode CI it
 * shows a 0x35 host that tries (spec/ddcci/README.md "No 0x35 host"). While the EDID is NACKed the
 * flag is left alone, as in dbgslave_edid_read().
 * Return: true when SCL moved. Context: main context; BANKED: code bank 6.
 */
bool dbgslave_bus_seen(void) BANKED;

/**
 * dbgslave_ci_poll() - take a finished host write into dbgslave_ci_sub and dbgslave_ci_buf
 *
 * Return: the bytes in dbgslave_ci_buf, 0 when nothing happened since the last poll,
 * DBGSLAVE_CI_DEPTH + 1 when the write did not fit (the buffer is reset), DBGSLAVE_CI_AGAIN when
 * a write began and its STOP may still come (call again after DBGSLAVE_CI_AGAIN_MS; its bytes may
 * be in dbgslave_ci_buf already: the caller leaves that alone until the write is returned),
 * DBGSLAVE_CI_READ when the host's read after a write of this CI turn ended (a read with no
 * write before it, e.g. a 0x35 reply read on the bus at the switch, gives 0). Context: main
 * context, mode CI; BANKED: code bank 6.
 */
uint8_t dbgslave_ci_poll(void) BANKED;

/**
 * dbgslave_ci_reply() - load the reply the host reads next
 * @buf: the reply bytes
 * @n: at most DBGSLAVE_CI_DEPTH (more are dropped by the full buffer)
 *
 * Nothing is loaded when the host writes again already: the buffer holds that write.
 *
 * Context: main context, mode CI; BANKED: code bank 6.
 */
void dbgslave_ci_reply(const uint8_t XDATA *buf, uint8_t n) BANKED;

#if HDMI2_IMAGE
/* the last host write came over the second HDMI connector (DDC3), and so did the read after it */
extern bool XDATA dbgslave_ci_far;

/**
 * dbgslave_ci_far_busy() - is a request of the host at the second connector being served?
 * @tick: the poll was one of the service's ticks, not one that a message called for: those count
 *
 * Ends a request that takes too long (a write without its STOP, writes without a pause): the slave
 * is back on DDC1 then, and stays there for 60 ms.
 * Return: true from its first byte until its answer was read, or given up, or it needed none.
 * Context: main context, mode CI, once after each poll; BANKED: code bank 6.
 */
bool dbgslave_ci_far_busy(bool tick) BANKED;

/**
 * dbgslave_ci_first() - serve the first connector alone, or both again
 * @on: true = the first connector alone, from the end of the request being served
 *
 * Context: main context, mode CI, every tick; BANKED: code bank 6.
 */
void dbgslave_ci_first(bool on) BANKED;
#else
#define dbgslave_ci_far            false
#define dbgslave_ci_far_busy(tick) ((void)(tick), false)
#endif

#endif /* SILMA_IP_DBGSLAVE_CI_H */
