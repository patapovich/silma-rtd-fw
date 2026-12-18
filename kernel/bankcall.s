; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Code bank trampoline (docs/banking.md; spec/image.md BK1-BK6; design:banking phase 2, USER
; 2026-12-10).
;
; SDCC 4.6.5 compiles a call of a __banked function f to
;     mov r0,#f  /  mov r1,#(f >> 8)  /  mov r2,#(f >> 16)  /  lcall sdcc_banked_call
; and ends f with ljmp sdcc_banked_ret. Arguments and the return value stay in DPL, DPH, B and A
; (and the XDATA parameter block); both routines keep A, B and DPTR and use R2-R5 (the caller
; saves live registers around every call).
;
; The chip maps the WHOLE 64 KB code space to flash bank MCU.FFFF.PBANK_SWITCH (BK1-BK2:
; emu2 cpu8051 model + reference image compare), so this file sits in the common area (CSEG),
; present byte for byte at the same address in bank 0 and bank 1: after the FFFF write the
; next instruction comes out of the other bank, where it is the same byte.
;
; The saved bank comes from the shadow _k_pbank, never from FFFF (BK7), so a banked call made
; from bank 1 code (also bank 1 -> bank 1) returns into bank 1.
;
; Stack: a banked call holds 3 bytes while the callee runs (return address + saved bank) and 5 for
; a moment here (+ target address). Interrupts stay enabled: no handler runs banked code or writes
; FFFF, and the whole interrupt path is common, so a handler may run in either bank at any point
; of these routines (BK3: the vector is taken in the mapped bank, from BK1;
; interrupts taken with bank 1 mapped returned correctly).
	.module	bankcall
	.globl	sdcc_banked_call
	.globl	sdcc_banked_ret
	.globl	_k_pbank
	; HOME_BANK: the image's home bank, 0 or 1 in layout L1b (build/<variant>/gen/layout.inc)
	.include	"layout.inc"

; MCU.FFFF.PBANK_SWITCH (spec/chip/rl6492/regs.tsv): code bank of the program space
	PBANK_SWITCH	= 0xFFFF
	ar0	= 0x00
	ar1	= 0x01

; the mapped code bank, kept here because FFFF cannot be read back (BK7, a MOVX
; read of FFFF gives 0 while bank 1 is mapped). XDATA, not DATA: IDATA is full in the LAB images.
; Written only here, right before every FFFF write; crt0 writes FFFF = 0 first and clears the linker
; XRAM (spec/seq/crt0.tsv) before any banked call, so it starts as 0 = bank 0. No code reads
; FFFF (gate_xbank X7); the crash recorder (kernel/isr_int2_wdt.c) reads this byte instead.
	.area	XSEG	(XDATA)
_k_pbank:
	.ds	1

	.area	CSEG	(CODE)
; in: R0:R1 = target address (low, high), R2 = target bank; A, B, DPTR = arguments
sdcc_banked_call:
	mov	r3,dpl
	mov	r4,dph
	mov	r5,a			; the caller's A
	.if	HOME_BANK
	; layout L1b (spec/update/layout.md UP.R.CALL0): a __banked function of the main area (a
	; module of the common area, or a pointer to one) links below 0x10000, so its call carries
	; bank 0, which is the loader's in L1b; the main area is in the home bank: map that
	mov	a,r2
	jnz	1$
	mov	r2,#HOME_BANK
1$:
	.endif
	mov	dptr,#_k_pbank
	movx	a,@dptr
	push	acc			; the mapped bank (shadow), restored by sdcc_banked_ret
	push	ar0			; target address, taken by the ret below
	push	ar1
	mov	a,r2
	movx	@dptr,a			; shadow first, then the switch (no handler switches banks)
	mov	dptr,#PBANK_SWITCH
	movx	@dptr,a			; map the target bank (R2)
	mov	dpl,r3
	mov	dph,r4
	mov	a,r5
	ret

; in: DPL, DPH, B, A = return value; stack top = the bank saved by sdcc_banked_call
sdcc_banked_ret:
	mov	r3,dpl
	mov	r4,dph
	mov	r2,a
	pop	acc			; the caller's bank
	mov	dptr,#_k_pbank
	movx	@dptr,a
	mov	dptr,#PBANK_SWITCH
	movx	@dptr,a			; map the caller's bank again
	mov	dpl,r3
	mov	dph,r4
	mov	a,r2
	ret
