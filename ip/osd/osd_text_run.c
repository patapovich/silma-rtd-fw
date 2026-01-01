// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The byte loops of the OSD texts (ip/osd/osd_text.h). Code bank 3, beside the letters: MOVC reads
 * the mapped bank. Called from ip/osd/osd_text.c in main context only.
 *
 * Twice the same work: in assembler for the image, in C for the host tests. The compiler's loops
 * took twice the time, and they are three quarters of what a menu page needs before it shows
 * [spec/osd/README.md "Page change": emu2 profile of a page load].
 */
#include "ip/osd/osd_tables.h"
#include "ip/osd/osd_text.h"
#include "ip/osd/osd_tiles.h"
#include "hal/reg.h"
#include "chip_fields.h"

#ifdef __SDCC
/*
 * One data pointer, the first: a handler may come at any instruction and saves it, as A, B, PSW
 * and the registers. No call and no static byte. Uses A, B, C, F0, F1 (the two bits of
 * osd_tr.see), R0-R7. A pointer argument comes in DPTR (SDCC large model). osd_tr: at 0, to 2,
 * rows 4, mul 5, see 6. The assembler takes no "u" behind a number, so the numbers in it have
 * names of their own here.
 */
#define CLEAR_LOOPS 27   /* of 8 bytes in a tile */
#define CLEAR_BYTES 8    /* of one loop */
#define PLANE_ROWS  36   /* bytes of one column of a plane = rows of a tile */
#define PLANE_REST  35   /* PLANE_ROWS less the step before */
#define PLANE_WORDS 9    /* of one plane of a sub-glyph, two rows each */
#define WORD_PARTS  4    /* two halves of two rows each */
#define TR_TO       2    /* osd_tr.to in osd_tr */
#define PLANE_LAST  107  /* the last byte of a plane of a tile */
#define PLANE_PAIRS 54   /* bytes of it that trade places */
#define TOKEN_ROWS  0x3f /* the rows in a token */
#define HI_HALF     0xf0 /* the upper pixels of a byte */
#define LO_HALF     0x0f /* the lower ones */
#define PORT_DATA   0x92 /* = OSD_PORT_DATA_REG, asserted here */
/*
 * 13 cycles or more from one byte at the port to the next. No row shows these tiles yet
 * (spec/osd/README.md "Lost writes")
 */
#define PORT_PAUSE 3
#define SUB_COLS   12 /* pixel columns of a sub-glyph */
#define SUB_ROWS   18 /* its rows */
#define BYTE_BITS  8
#define WORD_BYTES 3    /* = OSD_WORD_BYTES, asserted here */
#define TO_CARRY   0xFF /* added to a byte it leaves the carry set, if that is not 0 */
#define WORD_BACK  0xFE /* added to an address: two rows back */
STATIC_ASSERT(WORD_BYTES == OSD_WORD_BYTES, "the bytes of an OSD word");
STATIC_ASSERT(SUB_COLS + SUB_COLS == OSD_TEXT_TILE_W && SUB_ROWS + SUB_ROWS == OSD_TEXT_TILE_H,
	      "a sub-glyph is a quarter of a tile");
STATIC_ASSERT(OSD_TILE_BYTES / CLEAR_BYTES == CLEAR_LOOPS && PLANE_ROWS == OSD_TEXT_TILE_H &&
		      PLANE_REST + 1u == PLANE_ROWS && PLANE_ROWS / WORD_PARTS == PLANE_WORDS &&
		      TOKEN_ROWS == OSD_GLYPH_LEN && PORT_DATA == OSD_PORT_DATA_REG,
	      "the assembler loops know the tile and the tokens");
STATIC_ASSERT(PLANE_PAIRS + PLANE_PAIRS == PLANE_LAST + 1u &&
		      PLANE_PAIRS + PLANE_PAIRS + PLANE_LAST + 1u == OSD_TILE_BYTES,
	      "a tile has two planes");
/* inline assembler: clang-format would join these lines */
/* clang-format off */
void osd_text_clear(uint8_t XDATA *tile) __naked
{
	(void)tile; /* in DPTR */
	__asm
		mov	r0,#CLEAR_LOOPS
		clr	a
		sjmp	00002$
	00001$:
		inc	dptr
	00002$:
		movx	@dptr,a
		inc	dptr
		movx	@dptr,a
		inc	dptr
		movx	@dptr,a
		inc	dptr
		movx	@dptr,a
		inc	dptr
		movx	@dptr,a
		inc	dptr
		movx	@dptr,a
		inc	dptr
		movx	@dptr,a
		inc	dptr
		movx	@dptr,a
		djnz	r0,00001$
		ret
	__endasm;
}

/* R5:R4 = at, R7:R6 = to, R3 = rows left, R2 = mul, R0 = rows of the token, R1 = low byte */
void osd_text_col(void) __naked
{
	__asm
		mov	dptr,#_osd_tr
		movx	a,@dptr
		inc	dptr
		mov	r4,a
		movx	a,@dptr
		inc	dptr
		mov	r5,a
		movx	a,@dptr
		inc	dptr
		mov	r6,a
		movx	a,@dptr
		inc	dptr
		mov	r7,a
		movx	a,@dptr
		inc	dptr
		mov	r3,a
		movx	a,@dptr
		inc	dptr
		mov	r2,a
		movx	a,@dptr
		mov	c,acc.0
		mov	psw.5,c
		mov	c,acc.1
		mov	psw.1,c
	00010$:				; the next token
		mov	dpl,r4
		clr	a
		mov	dph,r5
		movc	a,@a+dptr
		inc	dptr
		mov	r1,a
		anl	a,#TOKEN_ROWS
		mov	r0,a			; its rows
		mov	a,r3
		clr	c
		subb	a,r0
		mov	r3,a
		mov	a,r1
		jb	acc.7,00030$
		jb	acc.6,00020$
		mov	r4,dpl			; rows without ink
		mov	r5,dph
	00011$:				; the target over the rows of the token
		mov	a,r6
		add	a,r0
		mov	r6,a
		jnc	00012$
		inc	r7
	00012$:
		mov	a,r3
		jnz	00010$
		mov	a,r4			; all rows: at and to go back
		mov	dptr,#_osd_tr
		movx	@dptr,a
		mov	a,r5
		inc	dptr
		movx	@dptr,a
		mov	a,r6
		inc	dptr
		movx	@dptr,a
		mov	a,r7
		inc	dptr
		movx	@dptr,a
		ret
	00020$:				; R0 inked bytes
		jb	psw.5,00021$
		jb	psw.1,00021$
		mov	a,dpl			; none of them in the tile
		add	a,r0
		mov	r4,a
		clr	a
		addc	a,dph
		mov	r5,a
		sjmp	00011$
	00021$:
		mov	r4,dpl
		mov	r5,dph
	00022$:
		mov	dpl,r4
		clr	a
		mov	dph,r5
		movc	a,@a+dptr
		inc	dptr
		mov	r4,dpl
		mov	r5,dph
		jz	00026$			; a blank row of one plane
		mov	b,r2
		mul	ab
		mov	r1,a
		mov	dpl,r6
		mov	dph,r7
		jnb	psw.5,00023$
		movx	a,@dptr
		orl	a,b
		movx	@dptr,a
	00023$:
		jnb	psw.1,00026$
		mov	a,dpl
		add	a,#PLANE_ROWS
		mov	dpl,a
		jnc	00024$
		inc	dph
	00024$:
		movx	a,@dptr
		orl	a,r1
		movx	@dptr,a
	00026$:
		inc	r6
		cjne	r6,#0x00,00027$
		inc	r7
	00027$:
		djnz	r0,00022$
		sjmp	00012$
	00030$:				; one inked byte for R0 rows
		clr	a
		mov	b,r2
		movc	a,@a+dptr
		inc	dptr
		mov	r4,dpl
		mov	r5,dph
		mul	ab
		mov	r1,a
		mov	a,r0			; its rows once more for the second loop
		push	acc
		jnb	psw.5,00033$
		mov	a,b
		jz	00033$
		mov	dpl,r6
		mov	dph,r7
		sjmp	00032$
	00031$:
		inc	dptr
	00032$:
		movx	a,@dptr
		orl	a,b
		movx	@dptr,a
		djnz	r0,00031$
	00033$:
		pop	acc
		mov	r0,a
		jnb	psw.1,00035$
		mov	a,r1
		jz	00035$
		mov	b,r0
		mov	a,r6
		add	a,#PLANE_ROWS
		mov	dpl,a
		clr	a
		addc	a,r7
		mov	dph,a
		sjmp	00036$
	00034$:
		inc	dptr
	00036$:
		movx	a,@dptr
		orl	a,r1
		movx	@dptr,a
		djnz	r0,00034$
		mov	r0,b
	00035$:
		ljmp	00011$
	__endasm;
}

/* per word R0 = q[0], R1 = q[1] with its halves changed over, R2 = q[36], A = q[37] */
void osd_text_left(const uint8_t XDATA *q) __naked
{
	(void)q; /* in DPTR */
	__asm
		mov	r3,#PLANE_WORDS
	00040$:
		mov	r6,dpl
		mov	r7,dph
		movx	a,@dptr
		inc	dptr
		mov	r0,a
		movx	a,@dptr
		swap	a
		mov	r1,a
		mov	a,dpl
		add	a,#PLANE_REST
		mov	dpl,a
		jnc	00041$
		inc	dph
	00041$:
		movx	a,@dptr
		inc	dptr
		mov	r2,a
		movx	a,@dptr
		mov	dptr,#PORT_DATA
		swap	a
		anl	a,#LO_HALF
		mov	r4,a
		mov	a,r1
		anl	a,#HI_HALF
		orl	a,r4
		movx	@dptr,a
		nop
		nop
		nop
		mov	a,r2
		anl	a,#HI_HALF
		mov	r4,a
		mov	a,r1
		anl	a,#LO_HALF
		orl	a,r4
		movx	@dptr,a
		mov	r4,#PORT_PAUSE
	00042$:
		djnz	r4,00042$
		xch	a,r0
		movx	@dptr,a
		mov	dpl,r6
		mov	dph,r7
		inc	dptr
		inc	dptr
		djnz	r3,00040$
		ret
	__endasm;
}

/* per word R0 = q[0], R1 = q[1], R2 = q[36] with its halves changed over, A = q[37] */
void osd_text_right(const uint8_t XDATA *q) __naked
{
	(void)q; /* in DPTR */
	__asm
		mov	r3,#PLANE_WORDS
	00050$:
		mov	r6,dpl
		mov	r7,dph
		movx	a,@dptr
		inc	dptr
		mov	r0,a
		movx	a,@dptr
		xch	a,r1
		mov	a,dpl
		add	a,#PLANE_REST
		mov	dpl,a
		jnc	00051$
		inc	dph
	00051$:
		movx	a,@dptr
		inc	dptr
		swap	a
		mov	r2,a
		movx	a,@dptr
		mov	dptr,#PORT_DATA
		movx	@dptr,a
		nop
		nop
		nop
		mov	a,r2
		anl	a,#HI_HALF
		mov	r4,a
		mov	a,r1
		anl	a,#LO_HALF
		orl	a,r4
		movx	@dptr,a
		nop
		nop
		mov	a,r2
		anl	a,#LO_HALF
		mov	r4,a
		mov	a,r0
		swap	a
		anl	a,#HI_HALF
		orl	a,r4
		movx	@dptr,a
		mov	dpl,r6
		mov	dph,r7
		inc	dptr
		inc	dptr
		djnz	r3,00050$
		ret
	__endasm;
}

/*
 * osd_text_right() from its last word to the first, each word with its bits reversed: R7:R6 = q,
 * R3 = words left; per word R0 = q[0] and R2 = q[36] with their halves changed over, R1 = q[1],
 * R4 = q[37]
 */
void osd_text_right_back(const uint8_t XDATA *q) __naked
{
	(void)q; /* in DPTR */
	__asm
		mov	r3,#PLANE_WORDS
		mov	r6,dpl
		mov	r7,dph
	00080$:
		movx	a,@dptr
		inc	dptr
		swap	a
		mov	r0,a
		movx	a,@dptr
		xch	a,r1
		mov	a,dpl
		add	a,#PLANE_REST
		mov	dpl,a
		jnc	00081$
		inc	dph
	00081$:
		movx	a,@dptr
		inc	dptr
		swap	a
		mov	r2,a
		movx	a,@dptr
		xch	a,r4
		mov	a,r2
		anl	a,#LO_HALF
		mov	r5,a
		mov	a,r0
		anl	a,#HI_HALF
		orl	a,r5
		mov	dptr,#_osd_font_rev
		movc	a,@a+dptr
		mov	dptr,#PORT_DATA
		movx	@dptr,a
		mov	dptr,#_osd_font_rev
		mov	a,r2
		anl	a,#HI_HALF
		mov	r5,a
		mov	a,r1
		anl	a,#LO_HALF
		orl	a,r5
		movc	a,@a+dptr
		mov	dptr,#PORT_DATA
		movx	@dptr,a
		mov	dptr,#_osd_font_rev
		nop
		nop
		mov	a,r4
		movc	a,@a+dptr
		mov	dptr,#PORT_DATA
		movx	@dptr,a
		mov	a,r6
		add	a,#WORD_BACK
		mov	r6,a
		jc	00082$
		dec	r7
	00082$:
		mov	dpl,r6
		mov	dph,r7
		djnz	r3,00080$
		ret
	__endasm;
}

/*
 * osd_text_left() the same way: per word R0 = q[0], R1 = q[1] and R4 = q[37] with their halves
 * changed over, R2 = q[36]
 */
void osd_text_left_back(const uint8_t XDATA *q) __naked
{
	(void)q; /* in DPTR */
	__asm
		mov	r3,#PLANE_WORDS
		mov	r6,dpl
		mov	r7,dph
	00090$:
		movx	a,@dptr
		inc	dptr
		mov	r0,a
		movx	a,@dptr
		swap	a
		mov	r1,a
		mov	a,dpl
		add	a,#PLANE_REST
		mov	dpl,a
		jnc	00091$
		inc	dph
	00091$:
		movx	a,@dptr
		inc	dptr
		mov	r2,a
		movx	a,@dptr
		swap	a
		mov	r4,a
		mov	a,r0
		mov	dptr,#_osd_font_rev
		movc	a,@a+dptr
		mov	dptr,#PORT_DATA
		movx	@dptr,a
		mov	dptr,#_osd_font_rev
		mov	a,r2
		anl	a,#HI_HALF
		mov	r5,a
		mov	a,r1
		anl	a,#LO_HALF
		orl	a,r5
		movc	a,@a+dptr
		mov	dptr,#PORT_DATA
		movx	@dptr,a
		mov	dptr,#_osd_font_rev
		mov	a,r4
		anl	a,#LO_HALF
		mov	r5,a
		mov	a,r1
		anl	a,#HI_HALF
		orl	a,r5
		movc	a,@a+dptr
		mov	dptr,#PORT_DATA
		movx	@dptr,a
		mov	a,r6
		add	a,#WORD_BACK
		mov	r6,a
		jc	00092$
		dec	r7
	00092$:
		mov	dpl,r6
		mov	dph,r7
		djnz	r3,00090$
		ret
	__endasm;
}

/* R5:R4 = the first byte, R7:R6 = the last one, R3 = pairs left */
void osd_text_turn(void) __naked
{
	__asm
		mov	dptr,#_osd_tr + TR_TO
		movx	a,@dptr
		inc	dptr
		mov	r4,a
		add	a,#PLANE_LAST
		mov	r6,a
		movx	a,@dptr
		xch	a,r5
		clr	a
		addc	a,r5
		mov	r7,a
		mov	r3,#PLANE_PAIRS
	00060$:
		mov	dpl,r4
		mov	dph,r5
		movx	a,@dptr
		xch	a,r1
		mov	dpl,r6
		mov	dph,r7
		movx	a,@dptr
		mov	dptr,#_osd_font_rev
		movc	a,@a+dptr
		mov	r0,a
		mov	a,r1
		movc	a,@a+dptr
		mov	dpl,r6
		mov	dph,r7
		movx	@dptr,a
		mov	a,r6
		jnz	00061$
		dec	r7
	00061$:
		dec	r6
		mov	dpl,r4
		mov	dph,r5
		xch	a,r0
		movx	@dptr,a
		inc	r4
		cjne	r4,#0x00,00062$
		inc	r5
	00062$:
		djnz	r3,00060$
		ret
	__endasm;
}

/*
 * R5:R4 = the byte column, R2 = the bit, R3 = columns left, R6 = rows left, R1 = the byte,
 * R0 = its bits, R7 = the bytes left of a word, whose others are on the stack
 */
void osd_text_quarter(void) __naked
{
	__asm
		mov	dptr,#_osd_tr + TR_TO
		movx	a,@dptr
		inc	dptr
		mov	r4,a
		movx	a,@dptr
		inc	dptr
		xch	a,r5
		inc	dptr
		movx	a,@dptr
		xch	a,r2
		mov	r3,#SUB_COLS
		mov	r0,#BYTE_BITS
		mov	r7,#WORD_BYTES
	00070$:
		mov	dpl,r4
		mov	dph,r5
		mov	r6,#SUB_ROWS
	00071$:
		movx	a,@dptr
		inc	dptr
		anl	a,r2
		add	a,#TO_CARRY		; carry = the pixel
		mov	a,r1
		rlc	a
		mov	r1,a
		djnz	r0,00072$
		mov	r0,#BYTE_BITS
		djnz	r7,00074$
		mov	r7,dpl			; a word: its last byte first
		mov	b,dph
		mov	dptr,#PORT_DATA
		movx	@dptr,a
		nop
		nop
		nop
		nop
		nop
		nop
		nop
		nop
		pop	acc
		movx	@dptr,a
		nop
		nop
		nop
		nop
		nop
		nop
		nop
		nop
		pop	acc
		movx	@dptr,a
		mov	dpl,r7
		mov	dph,b
		mov	r7,#WORD_BYTES
		sjmp	00072$
	00074$:
		push	acc
	00072$:
		djnz	r6,00071$
		mov	a,r2
		rl	a
		mov	r2,a
		cjne	a,#0x01,00073$
		mov	a,r4			; the byte column to the left
		clr	c
		subb	a,#PLANE_ROWS
		mov	r4,a
		jnc	00073$
		dec	r5
	00073$:
		djnz	r3,00070$
		ret
	__endasm;
}

/* clang-format on */

#else

#define NIBBLE    4u    /* bits of half a byte */
#define HI_NIBBLE 0xF0u /* NIBBLE bits each */
#define LO_NIBBLE 0x0Fu
#define PLANES    2u /* bit planes of a tile */
#define ROWS_STEP 2u /* rows of a sub-glyph in one word */
#define BYTE_LAST 7u /* bits of a byte less one */
/* words of one plane of a sub-glyph */
#define WORDS     (OSD_TEXT_TILE_H / PLANES / ROWS_STEP)

void osd_text_clear(uint8_t XDATA *tile)
{
	uint8_t n = OSD_TILE_BYTES;

	do {
		*tile = 0u;
		tile++;
	} while (--n != 0u);
}

/* the inked byte @v into the row at @d */
static void ink_row(uint8_t XDATA *d, uint8_t v)
{
	uint16_t p = (uint16_t)v * osd_tr.mul;

	if ((osd_tr.see & OSD_TEXT_SEE_HERE) != 0u)
		*d |= HI8(p);
	if ((osd_tr.see & OSD_TEXT_SEE_LOW) != 0u)
		d[OSD_TEXT_TILE_H] |= LO8(p);
}

void osd_text_col(void)
{
	uint8_t left = osd_tr.rows;
	uint8_t token;
	uint8_t n;

	do {
		token = *osd_tr.at;
		osd_tr.at++;
		n = token & OSD_GLYPH_LEN;
		left -= n;
		do {
			if (token >= OSD_GLYPH_LITERAL)
				ink_row(osd_tr.to, *osd_tr.at);
			if (token >= OSD_GLYPH_LITERAL && token < OSD_GLYPH_RUN)
				osd_tr.at++;
			osd_tr.to++;
		} while (--n != 0u);
		if (token >= OSD_GLYPH_RUN)
			osd_tr.at++;
	} while (left != 0u);
}

void osd_text_left(const uint8_t XDATA *q)
{
	uint8_t n = WORDS;
	uint8_t v;
	uint8_t w;

	do {
		v = q[1];
		w = q[OSD_TEXT_TILE_H + 1u];
		w = (uint8_t)(v << NIBBLE) | (uint8_t)(w >> NIBBLE);
		reg_fwr_rt(OSD_PORT_DATA_DATA, w);
		w = (q[OSD_TEXT_TILE_H] & HI_NIBBLE) | (uint8_t)(v >> NIBBLE);
		reg_fwr_rt(OSD_PORT_DATA_DATA, w);
		reg_fwr_rt(OSD_PORT_DATA_DATA, *q);
		q += ROWS_STEP;
	} while (--n != 0u);
}

void osd_text_right(const uint8_t XDATA *q)
{
	uint8_t n = WORDS;
	uint8_t v;
	uint8_t w;

	do {
		w = q[OSD_TEXT_TILE_H + 1u];
		reg_fwr_rt(OSD_PORT_DATA_DATA, w);
		v = q[OSD_TEXT_TILE_H];
		w = (uint8_t)(v << NIBBLE) | (q[1] & LO_NIBBLE);
		reg_fwr_rt(OSD_PORT_DATA_DATA, w);
		w = *q;
		w = (uint8_t)(w << NIBBLE) | (uint8_t)(v >> NIBBLE);
		reg_fwr_rt(OSD_PORT_DATA_DATA, w);
		q += ROWS_STEP;
	} while (--n != 0u);
}

/* a word with its bits reversed, @hi to @lo = its bytes as they are in the tile that is not turned
 */
static void put_back(uint8_t hi, uint8_t mid, uint8_t lo)
{
	reg_fwr_rt(OSD_PORT_DATA_DATA, osd_font_rev[hi]);
	reg_fwr_rt(OSD_PORT_DATA_DATA, osd_font_rev[mid]);
	reg_fwr_rt(OSD_PORT_DATA_DATA, osd_font_rev[lo]);
}

void osd_text_right_back(const uint8_t XDATA *q)
{
	uint8_t n = WORDS;
	uint8_t v;

	do {
		v = q[OSD_TEXT_TILE_H];
		put_back((uint8_t)(*q << NIBBLE) | (uint8_t)(v >> NIBBLE),
			 (uint8_t)(v << NIBBLE) | (q[1] & LO_NIBBLE), q[OSD_TEXT_TILE_H + 1u]);
		q -= ROWS_STEP;
	} while (--n != 0u);
}

void osd_text_left_back(const uint8_t XDATA *q)
{
	uint8_t n = WORDS;
	uint8_t v;

	do {
		v = q[1];
		put_back(*q, (q[OSD_TEXT_TILE_H] & HI_NIBBLE) | (uint8_t)(v >> NIBBLE),
			 (uint8_t)(v << NIBBLE) | (uint8_t)(q[OSD_TEXT_TILE_H + 1u] >> NIBBLE));
		q -= ROWS_STEP;
	} while (--n != 0u);
}

void osd_text_turn(void)
{
	uint8_t XDATA *lo = osd_tr.to;
	uint8_t XDATA *hi = lo + (OSD_TILE_BYTES / PLANES - 1u);
	uint8_t v;

	while (lo < hi) {
		v = osd_font_rev[*lo];
		*lo = osd_font_rev[*hi];
		*hi = v;
		lo++;
		hi--;
	}
}

void osd_text_quarter(void)
{
	const uint8_t XDATA *q = osd_tr.to;
	uint8_t m = osd_tr.mul;
	uint8_t acc = 0u;
	uint8_t bits = 0u;
	uint8_t w[OSD_WORD_BYTES];
	uint8_t n = 0u;
	uint8_t k;
	uint8_t y;

	for (k = 0u; k < OSD_TEXT_TILE_W / PLANES; k++) {
		for (y = 0u; y < OSD_TEXT_TILE_H / PLANES; y++) {
			acc = (uint8_t)(acc << 1) | ((q[y] & m) != 0u ? 1u : 0u);
			bits++;
			if ((bits & BYTE_LAST) != 0u)
				continue;
			w[n++] = acc;
			if (n != OSD_WORD_BYTES)
				continue;
			do { /* the last byte of a word first */
				reg_fwr_rt(OSD_PORT_DATA_DATA, w[--n]);
			} while (n != 0u);
		}
		m = (uint8_t)(m << 1);
		if (m == 0u) { /* the byte column to the left */
			m = 1u;
			q -= OSD_TEXT_TILE_H;
		}
	}
}
#endif
