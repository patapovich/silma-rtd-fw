; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; void xdata_copy(uint8_t XDATA *dst, const uint8_t XDATA *src, uint8_t len) on both data pointers
; (lib/xcopy.h; design:xcopy). The image links this file; the host tests and the loader link the C
; loop of lib/xcopy.c.
;
; The source runs in the first data pointer, the target in the second (DPL1 / DPH1, loaded by
; direct writes while DPS = 0). Per byte: read through the first, DPS.SEL 0 -> 1, write through the
; second, DPS.SEL 1 -> 0: 7 instructions, about 18.5 cycles per byte with the window steps at
; CKCON.MD = 0, against 32 for the C loop (emulator, design:xcopy). The second pointer is
; bench-verified (spec/chip/rl6492/regs.tsv DPL1 / DPH1, core test T4).
;
; Interrupts: every handler uses the first data pointer and assumes DPS = 0 (design:interrupts).
; So DPS = 1 only inside a window with EA = 0, of at most XCOPY_WIN bytes; after each window EA
; goes back to its value at the start of the window (a caller that runs with EA = 0 stays masked).
; Between two windows a handler may run: it saves and restores the first pointer, and the second
; is not its own. Gate neverwrite (NW-SFR) checks that each DPS write lies inside the EA = 0
; window, with no call in it. Not called from a handler (the parameters are static).
;
; Arguments (SDCC large model): dst in DPH:DPL, src in _xdata_copy_PARM_2 (low byte first, as SDCC
; stores a pointer), len in _xdata_copy_PARM_3 (0 = nothing). Uses A, B, C, R4, R5 and both data
; pointers; returns with DPS = 0.
	.module	xcopy
	.globl	_xdata_copy
	.globl	_xdata_copy_PARM_2
	.globl	_xdata_copy_PARM_3

	_DPL1	= 0x0084		; second data pointer, low byte
	_DPH1	= 0x0085		; second data pointer, high byte
	_DPS	= 0x0086		; DPS.SEL = bit 0
	_EA	= 0x00af		; IE.EA
	XCOPY_WIN	= 16		; bytes per EA = 0 window (design:xcopy)

	.area	XSEG	(XDATA)
_xdata_copy_PARM_2:
	.ds	2
_xdata_copy_PARM_3:
	.ds	1

	.area	CSEG	(CODE)
_xdata_copy:
	mov	_DPL1,dpl		; target -> second pointer (DPS = 0: a direct write)
	mov	_DPH1,dph
	mov	dptr,#_xdata_copy_PARM_3
	movx	a,@dptr
	jz	00009$
	mov	r5,a			; bytes left
	mov	dptr,#(_xdata_copy_PARM_2 + 1)
	movx	a,@dptr			; source high byte
	mov	b,a
	mov	dptr,#_xdata_copy_PARM_2
	movx	a,@dptr			; source low byte
	mov	dph,b			; source -> first pointer
	mov	dpl,a
00001$:
	mov	a,r5			; R4 = this window's bytes = min(left, XCOPY_WIN)
	mov	r4,#XCOPY_WIN
	cjne	a,#XCOPY_WIN,00002$
00002$:
	jnc	00003$
	mov	r4,a
00003$:
	clr	c			; left -= window
	subb	a,r4
	mov	r5,a
	mov	c,_EA			; window: EA = 0, its old value in C
	clr	_EA
00004$:
	movx	a,@dptr			; read through the first pointer
	inc	dptr
	inc	_DPS			; DPS.SEL 0 -> 1
	movx	@dptr,a			; write through the second pointer
	inc	dptr
	dec	_DPS			; DPS.SEL 1 -> 0
	djnz	r4,00004$
	mov	_EA,c			; end of the window: EA as before
	mov	a,r5
	jnz	00001$
00009$:
	ret
