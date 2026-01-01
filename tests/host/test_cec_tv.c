// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the display's answers as a TV on the CEC bus (lib/cec_tv.c, spec/cec/README.md "The
 * display as a TV"): every message with its answer, every opcode sent to one and to all, short
 * messages, senders without an address, and the physical address of the input against the EDID.
 */
#include <stdbool.h>
#include <string.h>

#include "board/pcb800869/board.h"
#include "lib/cec_words.h"
#include "lib/cec_tv.h"
#include "tests/host/expect.h"

#define EDID_CTA 128 /* the CTA-861 extension block */

static const char *hex(const uint8_t *d, uint8_t n)
{
	static char s[3 * CEC_FRAME_MAX + 1];
	uint8_t i;

	s[0] = '\0';
	for (i = 0u; i < n; i++)
		sprintf(s + 3 * i, "%02X ", d[i]);
	return s;
}

/* "40 83" -> bytes; returns their number */
static uint8_t bytes(uint8_t *d, const char *s)
{
	unsigned int v;
	int used;
	uint8_t n = 0u;

	while (n < CEC_FRAME_MAX && sscanf(s, "%2x%n", &v, &used) == 1) {
		d[n++] = (uint8_t)v;
		s += used;
	}
	return n;
}

/* one frame in: this answer ("" = none) and this act */
static void in_out(const char *what, const char *in, const char *out, uint8_t act)
{
	uint8_t f[CEC_FRAME_MAX], want[CEC_FRAME_MAX];
	uint8_t n, m = bytes(want, out);

	memset(f, 0xA5, sizeof(f)); /* old bytes behind the frame count for nothing */
	n = bytes(f, in);
	memset(&cec_tv.act, 0x5A, sizeof(cec_tv) - 2u);
	cec_tv_serve(f, n);
	EXPECT(cec_tv.act == act, "%s: act %u, not %u", what, cec_tv.act, act);
	EXPECT(cec_tv.n == m && (m == 0u || !memcmp(cec_tv.out, want, m)), "%s: answer %s", what,
	       hex(cec_tv.out, cec_tv.n <= CEC_FRAME_MAX ? cec_tv.n : 0u));
}

static void test_messages(void)
{
	cec_tv.own = CEC_M_ADDR_TV;
	cec_tv.power = CEC_M_POWER_STANDBY;
	in_out("Give Physical Address", "40 83", "0F 84 00 00 00", 0u);
	in_out("the same without an address", "F0 83", "0F 84 00 00 00", 0u);
	in_out("Give OSD Name", "40 46", "04 47 53 69 6C 6D 61", 0u);
	in_out("Give Device Power Status", "80 8F", "08 90 01", 0u);
	in_out("Get CEC Version", "40 9F", "04 9E 05", 0u);
	in_out("Get Menu Language", "40 91", "0F 32 65 6E 67", 0u);
	in_out("Give Device Vendor ID", "40 8C", "04 00 8C 00", 0u);
	in_out("Give Features (CEC 2.0)", "40 A5", "04 00 A5 00", 0u);
	in_out("Abort", "40 FF", "04 00 FF 04", 0u);
	in_out("an unknown opcode", "40 FE", "04 00 FE 00", 0u);
	in_out("a key of a remote", "40 44 41", "04 00 44 00", 0u);
	in_out("Feature Abort gets none", "40 00 90 00", "", 0u);
	in_out("a poll", "40", "", 0u);
	in_out("an unknown opcode without an address", "F0 FE", "", 0u);

	in_out("Image View On", "40 04", "", CEC_TV_VIEW);
	in_out("Image View On without an address", "F0 04", "", CEC_TV_VIEW);
	in_out("Text View On", "40 0D", "", CEC_TV_VIEW);
	in_out("Standby", "40 36", "", CEC_TV_STANDBY);
	in_out("Standby for all", "4F 36", "", CEC_TV_STANDBY);
	in_out("Active Source 1.0.0.0", "4F 82 10 00", "", CEC_TV_SOURCE);
	in_out("Active Source 1.2.0.0", "4F 82 12 00", "", CEC_TV_SOURCE);
	in_out("Active Source of a TV", "EF 82 00 00", "", 0u);
	in_out("Active Source elsewhere", "4F 82 20 00", "", 0u);
	in_out("Active Source cut short", "4F 82 10", "", 0u);
	in_out("Active Source to one", "40 82 10 00", "", 0u);
	in_out("Image View On to all", "4F 04", "", 0u);

	cec_tv.own = CEC_M_ADDR_FREE;
	in_out("as the second TV", "4E 8F", "E4 90 01", 0u);
	in_out("its place", "4E 83", "EF 84 00 00 00", 0u);
	cec_tv_poll();
	EXPECT(cec_tv.n == 1u && cec_tv.out[0] == 0xEEu, "%s", "the poll of its own address");
}

/* every opcode: to all never an answer; to one an answer or a known message; own address used */
static void test_all_opcodes(void)
{
	static const uint8_t quiet[] = { 0x00, 0x04, 0x0D, 0x32, 0x36, 0x47, 0x80, 0x81, 0x82,
					 0x84, 0x85, 0x86, 0x87, 0x8E, 0x90, 0x9D, 0x9E };
	uint8_t f[CEC_FRAME_MAX] = { 0 };
	unsigned int op, i, answers = 0u, known = 0u;

	cec_tv.own = CEC_M_ADDR_TV;
	for (op = 0u; op < 256u; op++) {
		f[0] = 0x4Fu;
		f[1] = (uint8_t)op;
		cec_tv_serve(f, CEC_FRAME_MAX);
		EXPECT(cec_tv.n == 0u, "opcode %02X to all is answered", op);
		f[0] = 0x40u;
		cec_tv_serve(f, CEC_FRAME_MAX);
		answers += cec_tv.n != 0u;
		EXPECT(cec_tv.n == 0u || (cec_tv.n <= CEC_FRAME_MAX && cec_tv.out[0] >> 4 == 0u),
		       "opcode %02X: the answer comes from the own address", op);
		for (i = 0u; i < sizeof(quiet); i++)
			if (quiet[i] == op) {
				known++;
				EXPECT(cec_tv.n == 0u, "opcode %02X needs no answer", op);
			}
		f[0] = 0xF0u;
		cec_tv_serve(f, CEC_FRAME_MAX);
		/* a frame to 15 is one to all: only what everybody may hear */
		EXPECT(cec_tv.n == 0u ||
			       (cec_tv.out[0] == 0x0Fu &&
				(cec_tv.out[1] == CEC_M_PHYS || cec_tv.out[1] == CEC_M_MENU_LANG)),
		       "opcode %02X: a sender without an address gets no answer of its own", op);
	}
	EXPECT(known == sizeof(quiet) && answers == 256u - sizeof(quiet),
	       "%u opcodes answered, %u only told", answers, known);
}

/* a source takes its address from the EDID: the input the display wakes for is that one */
static void test_edid(void)
{
	const uint8_t *cta = &board_edid[EDID_CTA];
	unsigned int at = 4u;
	bool seen = false;

	while (at < cta[2]) {
		const uint8_t *b = &cta[at];

		if (b[0] >> 5 == 3u && b[1] == 0x03u && b[2] == 0x0Cu && b[3] == 0x00u) {
			seen = true;
			EXPECT(b[4] == CEC_M_PATH_INPUT && b[5] == 0x00u,
			       "the EDID gives %02X%02X, the CEC input is %02X", b[4], b[5],
			       CEC_M_PATH_INPUT);
		}
		at += 1u + (b[0] & 0x1Fu);
	}
	EXPECT(seen, "%s", "the EDID has a physical address");
}

int main(void)
{
	test_messages();
	test_all_opcodes();
	test_edid();
	return expect_summary("test_cec_tv");
}
