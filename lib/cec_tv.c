// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * What a TV answers on the CEC bus (spec/cec/README.md "The display as a TV"). The rules of the
 * standard for every message: too few operands, or sent to all instead of to one (or the other way
 * round) = ignored; more operands than known = the rest is ignored; a message to this device that
 * it does not know = Feature Abort, but never to a sender without an address and never as an answer
 * to a message for everybody.
 */
#include "lib/cec_words.h"
#include "lib/cec_tv.h"
#include <stdbool.h>

struct cec_tv XDATA cec_tv;

/* the name a source shows for the display, the one of its EDID without the connector */
static const char CODE name[] = "Silma";
/* (Set Menu Language: ISO 639-2 letters); the menu is in English */
static const char CODE language[] = "eng";

/* places in a frame */
#define AT_HEADER 0u
#define AT_OPCODE 1u
#define AT_OPER   2u
/* header, opcode and the two bytes of a physical address */
#define PHYS_LEN (AT_OPER + 2u)
/* the header: sender in the high half, receiver in the low half */
#define ADDR_BITS 4u
#define ADDR_MASK 0x0Fu /* ADDR_BITS ones */

STATIC_ASSERT(sizeof(name) - 1u <= CEC_FRAME_MAX - AT_OPER, "the name fits one frame");

/* the operand v goes behind the answer */
static void put(uint8_t v)
{
	cec_tv.out[cec_tv.n] = v;
	cec_tv.n++;
}

/* the answer begins: to @to, opcode @op */
static void answer(uint8_t to, uint8_t op)
{
	cec_tv.n = 0u;
	put((uint8_t)(cec_tv.own << ADDR_BITS) | to);
	put(op);
}

static void put_text(const char CODE *s)
{
	while (*s != '\0') {
		put((uint8_t)*s);
		s++;
	}
}

void cec_tv_poll(void)
{
	cec_tv.n = 0u;
	put((uint8_t)(cec_tv.own << ADDR_BITS) | cec_tv.own);
}

void cec_tv_report(void)
{
	answer(CEC_BROADCAST, CEC_M_PHYS);
	put(0u); /* 0.0.0.0: the root of the tree, */
	put(0u); /* as every TV */
	put(CEC_M_TYPE_TV);
}

/* a message for everybody */
static void serve_all(const uint8_t XDATA *f, uint8_t len)
{
	if (f[AT_OPCODE] == CEC_M_STANDBY)
		cec_tv.act = CEC_TV_STANDBY;
	else if (f[AT_OPCODE] == CEC_M_ACTIVE_SOURCE && len >= PHYS_LEN &&
		 (f[AT_OPER] & CEC_M_PATH_MASK) == CEC_M_PATH_INPUT)
		cec_tv.act = CEC_TV_SOURCE;
}

/* a question to this device: the answer, false = not known here */
static bool serve_question(uint8_t op, uint8_t from)
{
	switch (op) {
	case CEC_M_GIVE_OSD_NAME:
		answer(from, CEC_M_OSD_NAME);
		put_text(name);
		break;
	case CEC_M_GIVE_POWER:
		answer(from, CEC_M_POWER);
		put(cec_tv.power);
		break;
	case CEC_M_GET_VERSION:
		answer(from, CEC_M_VERSION);
		put(CEC_M_VERSION_14);
		break;
	default:
		return false;
	}
	return true;
}

/* messages that tell this device something it has no use for: no answer, they are known */
static bool only_told(uint8_t op)
{
	return op == CEC_M_ABORT_REPLY || op == CEC_M_OSD_NAME || op == CEC_M_POWER ||
	       op == CEC_M_VERSION || op == CEC_M_INACTIVE_SOURCE || op == CEC_M_MENU_STATUS ||
	       op == CEC_M_MENU_LANG || (op >= CEC_M_TO_ALL_FIRST && op <= CEC_M_TO_ALL_LAST);
}

void cec_tv_serve(const uint8_t XDATA *f, uint8_t len)
{
	uint8_t op = f[AT_OPCODE];
	uint8_t from = f[AT_HEADER] >> ADDR_BITS;

	cec_tv.act = CEC_TV_NONE;
	cec_tv.n = 0u;
	if (len <= AT_OPCODE)
		return; /* a poll: the acknowledge was the answer */
	if ((f[AT_HEADER] & ADDR_MASK) == CEC_BROADCAST) {
		serve_all(f, len);
		return;
	}
	if (op == CEC_M_VIEW_IMAGE || op == CEC_M_VIEW_TEXT) {
		cec_tv.act = CEC_TV_VIEW;
		return;
	}
	if (op == CEC_M_STANDBY) {
		cec_tv.act = CEC_TV_STANDBY;
		return;
	}
	/* these two answers go to everybody, so a sender without an address gets them too */
	if (op == CEC_M_GIVE_PHYS) {
		cec_tv_report();
		return;
	}
	if (op == CEC_M_GET_MENU_LANG) {
		answer(CEC_BROADCAST, CEC_M_MENU_LANG);
		put_text(language);
		return;
	}
	if (from == CEC_BROADCAST || serve_question(op, from) || only_told(op))
		return;
	answer(from, CEC_M_ABORT_REPLY);
	put(op);
	put(op == CEC_M_ABORT ? CEC_M_WHY_REFUSED : CEC_M_WHY_OPCODE);
}
