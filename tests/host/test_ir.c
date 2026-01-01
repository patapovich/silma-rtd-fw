// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the infrared remote (spec/ir/README.md): lib/ir_key with the board's table and
 * svc/svc_ir with a fake decoder. Every command byte (only the table's give an event, once), codes
 * with a wrong inverse byte (every single-bit error), other addresses; the hold: steps from the
 * fifth repeat code, one lost repeat code, a stale hold, a bad code in between, the clock's wrap;
 * the dark display: wake, no event, also after the light; the debug command.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "ip/ir/ir.h"
#include "ir_cfg.h"
#include "kernel/dbg_cmd.h"
#include "kernel/k.h"
#include "lib/ir_key.h"
#include "svc/svc.h"
#include "svc/svc_ir.h"
#include "tests/host/expect.h"

#define FRAME_MS 108u
#define SAMPLE   10u

static uint16_t now;
static bool lit;
static uint8_t hw_got;   /* what the fake decoder gives at the next look */
static uint8_t hw_flags; /* its flags */
static struct ir_code hw_code;
static unsigned int starts, stops, flushes, wakes, looks;

uint16_t k_now16(void)
{
	return now;
}

bool svc_panel_bl_lit(void)
{
	return lit;
}

void k_post(uint8_t svc, uint8_t ev)
{
	EXPECT(svc == SVC_HDMI && ev == EV_KEY, "post %u %u", svc, ev);
	wakes++;
}

void ir_start(void)
{
	starts++;
}

void ir_stop(void)
{
	stops++;
}

void ir_flush(void)
{
	flushes++;
}

uint8_t ir_poll(struct ir_code XDATA *code, uint8_t XDATA *flags)
{
	uint8_t got = hw_got;

	looks++;
	*flags = hw_flags;
	if (got != IR_GOT_NONE)
		*code = hw_code;
	hw_got = IR_GOT_NONE;
	hw_flags = 0u;
	return got;
}

static uint8_t tick(void)
{
	return svc_ir_tick();
}

static void fresh(void)
{
	memset(&ir_svc, 0, sizeof(ir_svc));
	memset(&ir_keys, 0, sizeof(ir_keys));
	lit = true;
	starts = 0u;
	stops = 0u;
	flushes = 0u;
	wakes = 0u;
	looks = 0u;
	svc_ir_dbg(DBG_IR_POWER, DBG_IR_ON);
}

static void put(uint8_t addr, uint8_t cmd)
{
	hw_code.addr = addr;
	hw_code.addr_n = (uint8_t)~addr;
	hw_code.cmd = cmd;
	hw_code.cmd_n = (uint8_t)~cmd;
	hw_got = IR_GOT_CODE;
}

/* the event of the board's table for a command, KEV_NONE = not in it */
static uint8_t want(uint8_t cmd)
{
	uint8_t i;

	for (i = 0u; i < board_ir_key_count; i++) {
		if (board_ir_keys[i].cmd == cmd)
			return board_ir_keys[i].ev;
	}
	return KEV_NONE;
}

static void test_commands(void)
{
	unsigned int c;
	unsigned int n = 0u;
	uint8_t ev;

	fresh();
	EXPECT(starts == 1u && ir_svc.on == 1u, "%s", "decoder started");
	for (c = 0u; c <= U8_MAX; c++) {
		put(BOARD_IR_ADDRESS, (uint8_t)c);
		ev = tick();
		EXPECT(ev == (want((uint8_t)c) & KEV_EVENT_MASK), "command %02X: %02X", c, ev);
		n += ev != KEV_NONE;
		now += SAMPLE;
		EXPECT(tick() == KEV_NONE, "command %02X: once only", c);
		now += FRAME_MS;
	}
	EXPECT(n == board_ir_key_count && ir_keys.good == n, "%u keys", n);
	EXPECT(ir_keys.foreign == U8_MAX + 1u - n && flushes == 0u, "foreign %u", ir_keys.foreign);
	put((uint8_t)~BOARD_IR_ADDRESS, board_ir_keys[0].cmd);
	EXPECT(tick() == KEV_NONE, "%s", "another address");
}

/* every single-bit error of every key's code is seen, none gives an event */
static void test_bad(void)
{
	uint8_t i;
	uint8_t b;
	uint8_t *p = (uint8_t *)&hw_code;
	unsigned int n = 0u;

	fresh();
	for (i = 0u; i < board_ir_key_count; i++) {
		for (b = 0u; b < 8u * sizeof(hw_code); b++) {
			put(BOARD_IR_ADDRESS, board_ir_keys[i].cmd);
			p[b / 8u] ^= (uint8_t)(1u << (b % 8u));
			EXPECT(tick() == KEV_NONE, "key %u, bit %u", i, b);
			n++;
		}
	}
	EXPECT(flushes == n && ir_keys.bad == (n > U8_MAX ? U8_MAX : n), "%u flushes", flushes);
	EXPECT(ir_keys.good == 0u, "%u good", ir_keys.good);
}

/* @n repeat codes, @gap ms apart; the events they give */
static unsigned int repeats(unsigned int n, uint16_t gap, uint8_t ev)
{
	unsigned int got = 0u;
	uint8_t e;

	while (n--) {
		now = (uint16_t)(now + gap);
		hw_got = IR_GOT_REPEAT;
		e = tick();
		EXPECT(e == KEV_NONE || e == (ev | KEV_REPEAT), "repeat gives %02X", e);
		got += e != KEV_NONE;
	}
	return got;
}

static void test_hold(void)
{
	uint8_t i;
	uint8_t ev;
	uint16_t t;
	bool rep;

	for (i = 0u; i < board_ir_key_count; i++) {
		ev = board_ir_keys[i].ev & KEV_EVENT_MASK;
		rep = (board_ir_keys[i].ev & KEV_REPEAT) != 0u;
		for (t = 0u; t < 4u; t++) {
			fresh();
			now = (uint16_t)(0u - t * FRAME_MS); /* over the wrap of the clock */
			put(BOARD_IR_ADDRESS, board_ir_keys[i].cmd);
			EXPECT(tick() == ev, "key %u", i);
			EXPECT(repeats(IR_HOLD_CODES - 1u, FRAME_MS, ev) == 0u, "key %u early", i);
			EXPECT(repeats(10u, FRAME_MS, ev) == (rep ? 10u : 0u), "key %u steps", i);
			EXPECT(repeats(1u, 2u * FRAME_MS, ev) == rep, "key %u, one lost", i);
			EXPECT(repeats(5u, 3u * FRAME_MS, ev) == 0u, "key %u, hold over", i);
			EXPECT(repeats(9u, FRAME_MS, ev) == 0u, "key %u stays over", i);
		}
		/* a bad and a foreign code end the hold */
		put(BOARD_IR_ADDRESS, board_ir_keys[i].cmd);
		(void)tick();
		put(BOARD_IR_ADDRESS, board_ir_keys[i].cmd);
		hw_code.cmd_n ^= 1u;
		(void)tick();
		EXPECT(repeats(9u, FRAME_MS, ev) == 0u, "key %u after a bad code", i);
	}
	fresh();
	EXPECT(repeats(9u, FRAME_MS, 0u) == 0u, "%s", "repeat codes without a command");
}

static void test_dark(void)
{
	fresh();
	lit = false;
	put(BOARD_IR_ADDRESS, board_ir_keys[0].cmd);
	EXPECT(tick() == KEV_NONE && wakes == 1u, "dark press: %u wakes", wakes);
	EXPECT(repeats(3u, FRAME_MS, 0u) == 0u && wakes == 1u, "dark hold: %u wakes", wakes);
	lit = true;
	EXPECT(repeats(9u, FRAME_MS, 0u) == 0u, "%s", "held into the light");
	lit = false;
	put((uint8_t)~BOARD_IR_ADDRESS, board_ir_keys[0].cmd);
	EXPECT(tick() == KEV_NONE && wakes == 1u, "%s", "a foreign remote wakes nothing");
}

static void test_noise(void)
{
	unsigned int i;

	fresh();
	for (i = 0u; i < 7u; i++) {
		hw_flags = 0x10u;
		EXPECT(tick() == KEV_NONE, "%s", "noise");
		(void)tick();
	}
	EXPECT(ir_svc.noise == 7u && ir_svc.flags == 0x10u, "noise %u", ir_svc.noise);
	ir_svc.noise = U16_MAX;
	hw_flags = 1u;
	(void)tick();
	EXPECT(ir_svc.noise == U16_MAX, "%s", "the counter stops");
}

/* fed codes take the same way, also with the decoder off */
static void test_dbg(void)
{
	uint8_t on;
	uint8_t cmd = board_ir_keys[0].cmd;
	uint8_t ev = board_ir_keys[0].ev & KEV_EVENT_MASK;

	for (on = 0u; on < 2u; on++) {
		fresh();
		svc_ir_dbg(DBG_IR_POWER, on);
		EXPECT(ir_svc.on == on, "power %u", on);
		svc_ir_dbg(DBG_IR_CODE, cmd);
		EXPECT(tick() == ev && ir_svc.last_ev == ev, "on %u: fed", on);
		EXPECT(tick() == KEV_NONE, "on %u: once", on);
		EXPECT(looks == on, "on %u: %u looks", on, looks);
		svc_ir_dbg(DBG_IR_BAD, cmd);
		EXPECT(tick() == KEV_NONE && ir_keys.bad == 1u, "on %u: bad", on);
		svc_ir_dbg(DBG_IR_FOREIGN, cmd);
		EXPECT(tick() == KEV_NONE && ir_keys.foreign == 1u, "on %u: foreign", on);
		svc_ir_dbg(DBG_IR_REPEAT, 0u);
		EXPECT(tick() == KEV_NONE && ir_keys.repeats == 1u, "on %u: repeat", on);
	}
	EXPECT(starts == 2u && stops == 0u, "%u starts, %u stops", starts, stops);
	svc_ir_dbg(DBG_IR_POWER, 2u);
	EXPECT(ir_svc.on == 1u && starts == 2u, "%s", "v = 2 does nothing");
	svc_ir_dbg(DBG_IR_POWER, 0u);
	EXPECT(ir_svc.on == 0u && stops == 1u, "%s", "off");
	hw_got = IR_GOT_CODE;
	EXPECT(tick() == KEV_NONE && looks == 1u, "%s", "off: no look at the decoder");
}

int main(void)
{
	test_commands();
	test_bad();
	test_hold();
	test_dark();
	test_noise();
	test_dbg();
	return expect_summary("test_ir");
}
