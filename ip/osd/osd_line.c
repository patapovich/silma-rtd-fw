// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The bottom line of the menu pages (ip/osd/osd_line.h). HICODE, beside its texts
 * (ip/osd/osd_linetab.c): the letters they are made of stay in code bank 3 (osd_text_letters).
 * Called from ip/osd/osd.c in main context only.
 */
#include <stddef.h> /* offsetof() */

#include "ip/osd/osd_line.h"
#include "ip/osd/osd.h"
#include "ip/osd/osd_port.h"
#include "ip/osd/osd_text.h"
#include "ip/osd/osd_tiles.h"
#include "hal/reg.h"
#include "chip_fields.h"

#define LN osd_dir.s.line

STATIC_ASSERT(sizeof(union osd_dir) <= OSD_PG_DIR_BYTES + sizeof(uint16_t),
	      "the state of the line fits behind the first section entry");

#define LINE_CHANGE 0x80u /* osd_line.have / text: the keys stand before the text */
STATIC_ASSERT(OSD_LINE_TEXTS <= LINE_CHANGE, "a text number leaves the bit of the keys free");

#define GLYPH_WORDS (OSD_TILE_BYTES / OSD_WORD_BYTES)

/*
 * spell() - the letters of text number @t into LN.letters, their count into LN.n
 *
 * The code of a pair stands for two codes: the second one waits at the end of the buffer, behind
 * the letters, while the first one is spelled. The two ends never meet, for each waiting code
 * stands for one letter of the text at least, and the text fits (tools/gen_osd_page.py line).
 * In assembler for the image, in C for the host tests, as the loops of ip/osd/osd_text_run.c: a
 * third of the compiler's code and none of its XDATA, both used up in the release DP image.
 */
#ifdef __SDCC
#define LETTERS_AT  27 /* LN.letters in osd_dir */
#define COUNT_AT    67 /* LN.n in osd_dir */
#define LETTERS_END 40 /* = OSD_LINE_LETTERS */
#define PAIR_BYTES  2  /* the codes of a pair */
STATIC_ASSERT(offsetof(union osd_dir, s.line.letters) == LETTERS_AT &&
		      offsetof(union osd_dir, s.line.n) == COUNT_AT &&
		      OSD_LINE_LETTERS == LETTERS_END && OSD_LINE_PAIR_FIRST == OSD_GLYPH_COUNT &&
		      sizeof(osd_line_pair[0]) == PAIR_BYTES,
	      "the assembler knows the buffer and the codes");
/* inline assembler: clang-format would join these lines */
/* clang-format off */
/*
 * R3:R2 = the text, R4 = codes left in it, R0 = letters made, R1 = the first waiting code,
 * R5 = the code
 */
static void spell(uint8_t t) __naked
{
	(void)t; /* in DPL */
	__asm
		mov	r7,dpl
		inc	r7
		mov	dptr,#_osd_line_text
		sjmp	00002$
	00001$:				; over a text and its count
		inc	a
		add	a,dpl
		mov	dpl,a
		jnc	00002$
		inc	dph
	00002$:
		mov	a,#0x00
		movc	a,@a+dptr
		djnz	r7,00001$
		mov	r4,a
		mov	r2,dpl
		mov	r3,dph
		mov	r0,#0x00
		mov	r1,#LETTERS_END
	00010$:				; the next code: a waiting one, else one of the text
		cjne	r1,#LETTERS_END,00012$
		mov	a,r4
		jz	00020$
		dec	r4
		mov	dpl,r2
		mov	dph,r3
		inc	dptr
		mov	r2,dpl
		mov	r3,dph
		mov	a,#0x00
		movc	a,@a+dptr
		sjmp	00013$
	00012$:
		mov	a,r1
		lcall	00030$
		movx	a,@dptr
		inc	r1
	00013$:
		mov	r5,a
		clr	c
		subb	a,#OSD_LINE_PAIR_FIRST
		jnc	00015$
		mov	a,r0			; a letter
		lcall	00030$
		xch	a,r5
		inc	r0
		movx	@dptr,a
		sjmp	00010$
	00015$:				; a pair
		mov	b,#PAIR_BYTES
		mul	ab
		mov	dptr,#_osd_line_pair
		add	a,dpl
		mov	dpl,a
		mov	a,b
		addc	a,dph
		mov	dph,a
		mov	a,#0x00
		movc	a,@a+dptr
		xch	a,r5
		mov	a,#0x01
		movc	a,@a+dptr
		xch	a,r6
		dec	r1
		mov	a,r1
		lcall	00030$
		xch	a,r6
		movx	@dptr,a
		mov	a,r5
		sjmp	00013$
	00020$:
		mov	dptr,#_osd_dir + COUNT_AT
		xch	a,r0
		movx	@dptr,a
		ret
	00030$:				; DPTR = the place A of the buffer
		mov	dptr,#_osd_dir + LETTERS_AT
		add	a,dpl
		mov	dpl,a
		clr	a
		addc	a,dph
		mov	dph,a
		ret
	__endasm;
}

/* clang-format on */

#else
static void spell(uint8_t t)
{
	const uint8_t *p = osd_line_text;
	uint8_t left;
	uint8_t wait = OSD_LINE_LETTERS;
	uint8_t c;

	for (; t != 0u; t--)
		p += *p + 1u;
	left = *p;
	LN.n = 0u;
	while (left != 0u || wait != OSD_LINE_LETTERS) {
		if (wait != OSD_LINE_LETTERS) {
			c = LN.letters[wait];
			wait++;
		} else {
			p++;
			left--;
			c = *p;
		}
		while (c >= OSD_GLYPH_COUNT) {
			wait--;
			LN.letters[wait] = osd_line_pair[c - OSD_GLYPH_COUNT][1];
			c = osd_line_pair[c - OSD_GLYPH_COUNT][0];
		}
		LN.letters[LN.n] = c;
		LN.n++;
	}
}
#endif

uint8_t osd_line_pick(void) BANKED
{
	/* the page's line set, 0 = none; then the place of a record in osd_line */
	uint8_t r = (uint8_t)(osd_dir.b[OSD_PG_AT_FLAGS] >> OSD_PG_FLAG_LINE_SHIFT);
	uint8_t c;

	if (r == 0u)
		return OSD_LINE_NONE;
	r = osd_line_at[(uint8_t)(r - 1u)];
	LN.tiles = osd_line[(uint8_t)(r + OSD_LINE_AT_TILES)];
	c = LN.row & (uint8_t)~OSD_PG_ROW_COMPACT;
	if (c >= osd_line[(uint8_t)(r + OSD_LINE_AT_NROWS)])
		return OSD_LINE_NONE;
	LN.i = osd_line[(uint8_t)(r + OSD_LINE_AT_LIST)];
	r += (uint8_t)(OSD_LINE_HEAD + (uint8_t)(c * OSD_LINE_ROW));
	c = osd_line[(uint8_t)(r + OSD_LINE_ROW_AT_CARD)];
	if ((LN.row & OSD_PG_ROW_COMPACT) != 0u)
		LN.i = c & (uint8_t)~OSD_LINE_ROW_BY;
	LN.text = osd_line[(uint8_t)(r + OSD_LINE_ROW_AT_TEXT)];
	if (LN.text == 0u)
		return OSD_LINE_NONE;
	LN.keys = 0u;
	if (LN.change != 0u) {
		LN.keys = OSD_LINE_KEYS;
		if ((c & OSD_LINE_ROW_BY) != 0u)
			LN.text += LN.choice + 1u;
		LN.text |= LINE_CHANGE;
	}
	c = (uint8_t)(LN.i * OSD_LINE_CARD_BYTES);
	if ((osd_rd.orient & OSD_ORIENT_QUARTER) != 0u)
		LN.word = OSD_LINE_QUARTER_FIRST +
			  (uint16_t)osd_line_card[(uint8_t)(c + OSD_LINE_CARD_QUARTER)] *
				  OSD_LINE_QUARTER_STEP;
	else
		LN.word = osd_line_card[(uint8_t)(c + (osd_rd.orient >> 1))];
	if (LN.text == LN.have)
		return OSD_LINE_SAME;
	LN.have = 0u;
	LN.next = 0u;
	LN.n = 0u;
	return OSD_LINE_NEW;
}

uint8_t osd_line_step(void) BANKED
{
	if (LN.n == 0u) {
		/* the keys while their cells are made, then the text */
		spell(LN.next < LN.keys ? OSD_LINE_TEXT_KEYS : (uint8_t)(LN.text & ~LINE_CHANGE));
		return 0u; /* the tiles in steps of their own */
	}
	osd_rd.piece = LN.next;
	if (LN.next >= LN.keys)
		osd_rd.piece -= LN.keys;
	/* the first glyph slots of the page are the line's */
	OSD_PORT_AT(OSD_PORT_WOPT_BYTESEL_ALL | OSD_PORT_WOPT_TARGET_SRAM,
		    U16(osd_dir.b[OSD_PG_AT_FONT_BASE], osd_dir.b[OSD_PG_AT_FONT_BASE + 1u]) +
			    (uint16_t)LN.next * GLYPH_WORDS);
	osd_text_letters();
	LN.next++;
	if (LN.next == LN.keys)
		LN.n = 0u; /* the text's letters next */
	if (LN.next < LN.tiles)
		return 0u;
	LN.have = LN.text;
	return 1u;
}

#define HOLD_INK  11u /* 44 cycles or more from byte to byte in put_ink */
#define HOLD_SLOT 7u  /* the same in put_slots */

/* the colour byte LN.work of the cells, LN.i = which one: the port's byte select */
static void put_ink(void)
{
	uint8_t v = LN.work;
	uint8_t n = LN.tiles;
	uint8_t h;

	OSD_PORT_AT(LN.i, LN.word);
	do {
		reg_fwr_rt(OSD_PORT_DATA_DATA, v);
		OSD_PORT_HOLD(h, HOLD_INK);
	} while (--n != 0u);
}

/* the glyph slots of the cells, at 180 degrees the last one first; off: the width of the blanks */
static void put_slots(void)
{
	uint8_t n = LN.tiles;
	uint8_t h;

	OSD_PORT_AT(OSD_PORT_WOPT_BYTESEL_B1 | OSD_PORT_WOPT_TARGET_SRAM, LN.word);
	do {
		n--;
		if (LN.next == 0u)
			reg_fwr_rt(OSD_PORT_DATA_DATA, OSD_LINE_OFF1);
		else if (osd_rd.orient == OSD_ORIENT_180)
			reg_fwr_rt(OSD_PORT_DATA_DATA, n);
		else /* tiles - 1 - n */
			reg_fwr_rt(OSD_PORT_DATA_DATA, (uint8_t)(LN.tiles + (uint8_t)~n));
		OSD_PORT_HOLD(h, HOLD_SLOT);
	} while (n != 0u);
}

void osd_line_put(uint8_t on) BANKED
{
	/*
	 * a pass for each byte, as a row of the menu (row_put of ip/osd/osd.c). Off = clear blanks:
	 * a glyph draws in colour 0 too, whatever its slot holds
	 */
	LN.next = on;
	LN.work = on != 0u ? OSD_LINE_INK0 : OSD_LINE_OFF0;
	LN.i = OSD_PORT_WOPT_BYTESEL_B0 | OSD_PORT_WOPT_TARGET_SRAM;
	put_ink();
	put_slots();
	LN.work = LN.next != 0u ? OSD_LINE_INK2 : OSD_LINE_OFF2;
	LN.i = OSD_PORT_WOPT_BYTESEL_B2 | OSD_PORT_WOPT_TARGET_SRAM;
	put_ink();
}
