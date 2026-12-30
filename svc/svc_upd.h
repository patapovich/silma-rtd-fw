/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The image's updater in the DDC/CI service (spec/update/protocol.md UP.T.IMAGE): builds with
 * SILMA_UPD (layout L1b release and DEBUG) link svc/svc_upd.c; in every other build these names are
 * constants, so the DDC/CI service compiles to the same code as without the updater. The updater
 * lies in code bank 7 (docs/banking.md "Bank 7"), the DDC/CI service in bank 6: these four entries
 * are BANKED.
 */
#ifndef SILMA_SVC_SVC_UPD_H
#define SILMA_SVC_SVC_UPD_H

#include "port/compiler.h"
#include "lib/records.h"

#ifdef SILMA_UPD
/**
 * svc_upd_start() - a boot: no session, nothing read yet (the first ticks read the boot log and
 * the running image's id, a piece each; the first one starts the confirmation clock, UP.B.CONF)
 *
 * Context: main context, the DDC/CI service's EV_START; BANKED: code bank 7.
 */
void svc_upd_start(void) BANKED;

/**
 * svc_upd_serve() - offer a host write the DDC/CI service's framing check did not take
 * @n: bytes of the write in dbgslave_ci_buf
 *
 * A well-formed request whose opcode lib/mccs does not serve goes to the updater (UP.T.MODULE); a
 * reply it builds is loaded into the slave; after COMMIT with install svc_upd_tick() resets into
 * the loader.
 * Context: main context; may erase a sector or check a whole package; BANKED: code bank 7.
 * Return: true when the updater took the write (the service neither counts nor answers it).
 */
bool svc_upd_serve(uint8_t n) BANKED;

/**
 * svc_upd_hold() - an update session is armed: the slave stays on 0x37 (protocol.md ARM)
 *
 * Context: main context; BANKED: code bank 7.
 * Return: true while armed.
 */
bool svc_upd_hold(void) BANKED;

/**
 * svc_upd_tick() - the service tick: the first ones read the boot log and the running image's id,
 * a piece each (about 1.7 s; no update message is taken before the end); then the session's quiet
 * time (UPP_SESSION_S_S, then ABORT) and the confirmation of the running image after UPD_CONF_S_S
 * seconds (UP.B.CONF). After COMMIT with install: the reset, once the settings are saved
 * (UP.T.SAVE)
 *
 * Context: main context, every DDC/CI service tick once the share runs; BANKED: code bank 7.
 */
void svc_upd_tick(void) BANKED;
#else
#define svc_upd_start()  ((void)0)
#define svc_upd_serve(n) (false && (n) != 0u)
#define svc_upd_hold()   false
#define svc_upd_tick()   ((void)0)
#endif

#endif /* SILMA_SVC_SVC_UPD_H */
