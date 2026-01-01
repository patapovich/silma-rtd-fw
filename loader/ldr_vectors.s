; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Vectors of the loader (bank 0, spec/update/boot.md) and the hand-over routine at 0x0078
; (UP.B.HAND). The loader runs with interrupts off: every interrupt vector is a RETI.
	.module	ldr_vectors
	.globl	__ldr_crt0
	.globl	ldr_hand_at

	; code area order: crt0 first, then the compiled code and the constants; no initialised RAM
	.area	HOME	(CODE)
	.area	GSINIT0	(CODE)
	.area	GSINIT	(CODE)
	.area	GSFINAL	(CODE)
	.area	CSEG	(CODE)
	.area	CONST	(CODE)
	.area	XINIT	(CODE)

	.area	LDRVEC	(ABS,CODE)
	.org	0x0000
	ljmp	__ldr_crt0		; reset
	.org	0x0003
	reti				; INT0
	.org	0x000B
	reti				; Timer0
	.org	0x0013
	reti				; INT1
	.org	0x001B
	reti				; Timer1
	.org	0x0023
	reti				; serial 0
	.org	0x002B
	reti				; Timer2
	.org	0x0033
	reti				; power fail
	.org	0x003B
	reti				; serial 1
	.org	0x0043
	reti				; INT2
	.org	0x004B
	reti				; INT3
	.org	0x0053
	reti				; INT4
	.org	0x005B
	reti				; INT5
	.org	0x0063
	reti				; core watchdog
	; UP.B.HAND: the same eight bytes in the loader and at 0x0078 of every image of the live
	; slot. Entered with A = home bank, DPTR = FFFF: the write maps the home bank; however
	; many of the following bytes still come from bank 0 (open fact OF-UP-HAND), they are the
	; same NOPs in both banks, and 0x0080 of the home bank is the image's crt0.
	.org	0x0078
ldr_hand_at:
	movx	@dptr,a
	nop
	nop
	nop
	nop
	nop
	nop
	nop
	; 0x0080 of bank 0: reached only if the FFFF write mapped nothing else; wait like RECOVER
	; with the watchdog kicked (enable, clear, N = 8: kernel/wdt.h wdt_kick)
	.org	0x0080
00001$:
	mov	dptr,#0xFFEA
	mov	a,#0xC7
	movx	@dptr,a
	sjmp	00001$
