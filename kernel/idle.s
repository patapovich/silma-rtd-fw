; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; The core idle between two main loop passes (design:idle).
;
; void k_idle(void)
;
; A pass that leaves nothing to do ends in PCON.IDL: the core clock stops, the peripherals and the
; interrupt logic run on, and the next enabled interrupt starts the core again. The longest wait is
; one tick (1 ms), because Timer2 always runs (spec/watchdog.md).
; The last look runs with interrupts off, so no handler posts between the look and the idle. The
; core runs one more instruction after a write of EA before it takes an interrupt
; : that is the write of PCON.IDL, and a waiting interrupt ends the idle at once.
; Assembly, not C, so that nothing can come between those two instructions, and for its size.
; A tick since the start of the pass means that a timer may be due: no idle, the next pass comes at
; once. One byte of the tick is enough: a pass is far shorter than 256 ms. PCON.IDL is set by a bit
; OR, never the stop bit. Uses A, R7 and DPTR only.
	.module	idle
	.globl	_k_idle
	.globl	_k_pending
	.globl	_k_pass_tick
	.globl	_k_raw
	.globl	_k_tick
	PEND_LEN	= 26		; bytes of k_pending (kernel/k.h K_PENDING_BYTES)
	PCON_IDL	= 0x01		; SFR.PCON.IDL
	_PCON	= 0x0087		; SFR.PCON
	_EA	= 0x00af		; IE.EA

	.area	CSEG	(CODE)
_k_idle:
	mov	dptr,#_k_pending
	mov	r7,#PEND_LEN
00001$:
	movx	a,@dptr
	jnz	00009$			; an event is pending
	inc	dptr
	djnz	r7,00001$
	mov	dptr,#_k_pass_tick	; low byte first (SDCC)
	movx	a,@dptr
	clr	_EA
	xrl	a,(_k_tick + 0x0003)	; the tick's low byte (big-endian)
	orl	a,_k_raw
	jnz	00008$			; a new tick or a raw bit
	setb	_EA
	orl	_PCON,#PCON_IDL
	ret
00008$:
	setb	_EA
00009$:
	ret
