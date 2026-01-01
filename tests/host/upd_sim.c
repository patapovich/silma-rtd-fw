// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The firmware update core (lib/upd*.c) on a fake 1 MB NOR part, as a shared library for Python
 * (ctypes): the fake update target of tools/fwupd_target.py drives the real package check, boot log
 * and loader through it, so the host tool's tests run the C code the loader and updater link.
 * The image's updater (lib/upd_ci.c) sits behind lib/mccs's framing check as in the DDC/CI service.
 * A power cut at program / erase number N tears that operation and makes every later one of the
 * same power-on do nothing (the part has no power); sim_power_on() ends that.
 */
#include <string.h>
#include "lib/mccs.h"
#include "lib/upd.h"
#include "lib/upd_ci.h"

#define SIM_SIZE 0x100000u

static uint8_t sim_nor[SIM_SIZE];
static long sim_ops;
static long sim_cut;
static int sim_dead;
static long sim_outside;
static int sim_who;
static uint32_t sim_rng = 7;
#define sim_lg upd_lg
#define sim_pk upd_pk

static uint32_t sim_rnd(void)
{
	sim_rng = sim_rng * 1103515245u + 12345u;
	return sim_rng >> 8;
}

static int sim_in(uint32_t a, uint32_t n, uint32_t lo, uint32_t size)
{
	return a >= lo && a + n <= lo + size;
}

static int sim_may(uint32_t a, uint32_t n)
{
	if (sim_in(a, n, UPDL_LOG_START, UPDL_LOG_SIZE))
		return 1;
	if (sim_who == UPD_W_INSTALLER)
		return sim_in(a, n, UPDL_LIVE_START, UPDL_LIVE_SIZE);
	return sim_in(a, n, UPDL_STAGE_A_START, UPDL_STAGE_A_SIZE) ||
	       sim_in(a, n, UPDL_STAGE_B_START, UPDL_STAGE_B_SIZE);
}

/* the next operation is the cut one: tear it and lose power */
static int sim_cutting(void)
{
	sim_ops++;
	if (sim_dead)
		return 2;
	if (sim_cut && sim_ops == sim_cut) {
		sim_dead = 1;
		return 1;
	}
	return 0;
}

void upd_fl_read(uint32_t a, uint8_t *buf, uint16_t n)
{
	if (a + n > SIM_SIZE) {
		memset(buf, 0xFF, n);
		return;
	}
	memcpy(buf, sim_nor + a, n);
}

#ifdef UPDL_KEYS_START
/* the key guard's reads (UP.L1B.GUARD); one outside the two key sectors counts as outside */
uint8_t upd_fl_key_byte(uint32_t a)
{
	if (!sim_in(a, 1, UPDL_KEYS_START, UPDL_SECTOR) &&
	    !sim_in(a, 1, UPDL_OLD_KEYS_START, UPDL_SECTOR)) {
		sim_outside++;
		return 0xFF;
	}
	return sim_nor[a];
}
#endif

uint8_t upd_fl_erase(uint32_t a)
{
	uint32_t i;
	int c = sim_cutting();

	if (!sim_may(a, UPDL_SECTOR))
		sim_outside++;
	if (c == 2)
		return E_FLASH;
	for (i = 0; i < UPDL_SECTOR; i++)
		sim_nor[a + i] = c && (sim_rnd() & 1u) ? (uint8_t)(sim_nor[a + i] & sim_rnd()) :
							 0xFF;
	return c ? E_FLASH : E_OK;
}

uint8_t upd_fl_prog(uint32_t a, const uint8_t *buf, uint8_t n)
{
	uint8_t i;
	int c = sim_cutting();

	if (!sim_may(a, n))
		sim_outside++;
	if (c == 2)
		return E_FLASH;
	for (i = 0; i < n; i++) {
		if (c && i > n / 2u)
			break;
		sim_nor[a + i] &= c && i == n / 2u ? (uint8_t)(buf[i] | sim_rnd()) : buf[i];
	}
	return c ? E_FLASH : E_OK;
}

/* ---- the Python side */

uint8_t *sim_flash(void)
{
	return sim_nor;
}

void sim_power_on(long cut_at)
{
	sim_dead = 0;
	sim_ops = 0;
	sim_cut = cut_at;
}

long sim_state(long *outside)
{
	*outside = sim_outside;
	return sim_dead ? -sim_ops : sim_ops;
}

/* the loader's boot; the started image's id in *id */
int sim_boot(uint32_t *id)
{
	int act;

	sim_who = UPD_W_INSTALLER;
	act = upd_boot();
	*id = 0;
	if (act == UPD_ACT_START && upd_live_check(0, id) != E_OK)
		act = -1;
	return act;
}

/* the image's view of the log: newest record ids and slots (0 = none), the free slot */
void sim_scan(uint32_t *out)
{
	sim_who = UPD_W_UPDATER;
	upd_log_scan();
	/* what status 0x0004 reports: the id a slot's record names, when the slot holds it */
	out[0] = upd_slot_holds(UPD_SLOT_A) ? sim_lg.rec[UPD_SLOT_A].id : 0;
	out[1] = upd_slot_holds(UPD_SLOT_B) ? sim_lg.rec[UPD_SLOT_B].id : 0;
	out[2] = sim_lg.rec[UPD_LG_CONFIRMED].kind ? sim_lg.rec[UPD_LG_CONFIRMED].id : 0;
	out[3] = sim_lg.rec[UPD_LG_INSTALLED].kind ? sim_lg.rec[UPD_LG_INSTALLED].id : 0;
	out[4] = upd_free_slot();
	out[5] = sim_lg.rec[UPD_LG_BAD].kind ? sim_lg.rec[UPD_LG_BAD].id : 0;
}

int sim_confirm(uint32_t id)
{
	sim_who = UPD_W_UPDATER;
	upd_log_scan();
	return upd_confirm(id);
}

int sim_check(int slot, uint32_t *id, uint32_t *total)
{
	int r;

	sim_who = UPD_W_UPDATER;
	r = upd_pkg_check((uint8_t)slot);
	*id = r == E_OK ? sim_pk.id : 0;
	*total = r == E_OK ? sim_pk.total : 0;
	return r;
}

int sim_commit(int slot, uint32_t id, int install)
{
	sim_who = UPD_W_UPDATER;
	upd_log_scan();
	return upd_commit((uint8_t)slot, id, (bool8_t)install);
}

int sim_erase(uint32_t a)
{
	sim_who = UPD_W_UPDATER;
	return upd_erase(UPD_W_UPDATER, a);
}

int sim_prog(uint32_t a, const uint8_t *p, int n)
{
	sim_who = UPD_W_UPDATER;
	return upd_prog(UPD_W_UPDATER, a, p, (uint8_t)n);
}

uint32_t sim_crc(uint32_t a, uint32_t n)
{
	return upd_crc(a, n);
}

int sim_allowed(uint32_t a, uint32_t n)
{
	return upd_allowed(UPD_W_UPDATER, a, n);
}

uint32_t sim_slot_base(int slot)
{
	return upd_slot_base((uint8_t)slot);
}

/* ---- the image's updater (lib/upd_ci.c) behind the DDC/CI framing check of the DDC/CI service */

static uint8_t XDATA sim_ci_buf[UPP_CI_BUF];

void sim_ci_start(void)
{
	sim_who = UPD_W_UPDATER;
	upd_ci_start();
	while (!upd_ci_ready())
		;
}

/*
 * one host write as the slave takes it (frame[0] = the source byte, latched as the sub-address;
 * then the buffer): mccs_parse() checks it, a well-formed request of an opcode lib/mccs does not
 * serve goes to the updater (svc/svc_ddcci.c serve()). Returns the upd_ci_serve() result, or -1
 * for a request the service drops (null message) and -2 for one lib/mccs serves itself.
 */
int sim_ci_write(const uint8_t *frame, int n)
{
	static struct mccs_req XDATA req;
	uint8_t r;
	int i;

	if (n < 1 || n - 1 > (int)UPP_CI_BUF)
		return -1;
	for (i = 1; i < n; i++)
		sim_ci_buf[i - 1] = frame[i];
	r = mccs_parse(frame[0], sim_ci_buf, (uint8_t)(n - 1), &req);
	if (r == E_OK)
		return -2;
	if (r != E_OPCODE)
		return -1;
	sim_who = UPD_W_UPDATER;
	return upd_ci_serve(sim_ci_buf + 1, (uint8_t)(sim_ci_buf[0] & MCCS_LEN_MASK));
}

/* the reply of the last UPD_CI_REPLY: bytes into out, returns their count */
int sim_ci_reply(uint8_t *out)
{
	memcpy(out, upd_ci.out, upd_ci.out_n);
	return upd_ci.out_n;
}
