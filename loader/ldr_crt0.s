; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Reset entry of the loader (spec/update/boot.md step 1). The safety writes of the image's crt0
; (kernel/crt0.s): VBUS switch off, banking on with bank 0, panel latches off (UP.B.DARK: an
; install runs tens of seconds with the panel dark), watchdog clear; then interrupts off, the
; crystal profile and the clears of IRAM and the loader's linker XRAM. The reset-cause snapshot
; (D760-D76C) stays the image's: the loader reads none of those registers and writes only FFEA.
	.module	ldr_crt0
	.globl	__ldr_crt0
	.globl	_ldr_main
	.globl	_ldr_handover
	.globl	ldr_hand_at
	.globl	_clk_xtal_init
	.globl	s_XSEG
	.globl	l_XSEG

	.area	HOME	(CODE)
__ldr_crt0:
	clr	0xB7			; VBUS source switch off (pin 23, as kernel/crt0.s)
	mov	dptr,#0xFFFF		; code bank 0
	clr	a
	movx	@dptr,a
	mov	dptr,#0xFFFC		; scaler pages in XDATA, bank by FFFF, banking on
	mov	a,#0x1F
	movx	@dptr,a
	inc	dptr			; FFFD
	clr	a
	movx	@dptr,a
	inc	dptr			; FFFE
	movx	@dptr,a
	mov	dptr,#0x100F		; pin 23 push-pull, driven 0
	mov	a,#0x01
	movx	@dptr,a
	mov	dptr,#0xFE23		; backlight enable released (off), rule M1A.BL.FIRST
	mov	a,#0x01
	movx	@dptr,a
	mov	dptr,#0xFE21		; panel VCC latch off
	clr	a
	movx	@dptr,a
	mov	dptr,#0x1033		; pin 79 open drain
	mov	a,#0x02
	movx	@dptr,a
	mov	dptr,#0x1031		; pin 78 push-pull
	mov	a,#0x01
	movx	@dptr,a
	mov	dptr,#0xFFEA		; watchdog clear, N = 8
	mov	a,#0x47
	movx	@dptr,a
	mov	0xA8,#0x00		; IE
	mov	0xE8,#0x00		; EIE
	mov	0xD0,#0x00		; PSW: register bank 0
	mov	0x86,#0x00		; DPS: data pointer 0
	mov	0x81,#0x7F		; SP: stack 0x80-0xFF
	lcall	_clk_xtal_init
	mov	r0,#0x7F		; IRAM 0x7F..0x01 = 0
	clr	a
00002$:
	mov	@r0,a
	djnz	r0,00002$
	mov	dptr,#s_XSEG		; linker XRAM = 0: R7:R6 bytes left, counted down
	mov	r6,#l_XSEG
	mov	r7,#(l_XSEG >> 8)
00007$:
	mov	a,r6
	orl	a,r7
	jz	00009$
	mov	a,r6			; R6 before the decrement: zero means a borrow from R7
	dec	r6
	jnz	00008$
	dec	r7
00008$:
	clr	a
	movx	@dptr,a
	inc	dptr
	sjmp	00007$
00009$:
	ljmp	_ldr_main

; void ldr_handover(uint8_t bank): A = bank (DPL), DPTR = FFFF, into the shared routine
_ldr_handover:
	mov	a,dpl
	mov	dptr,#0xFFFF
	ljmp	ldr_hand_at
