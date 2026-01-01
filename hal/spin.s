; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; void hal_spin(uint16_t n): n iterations of 'djnz r6' (n = 0: returns at once).
; Uses A, R6, R7 only and no RAM: safe to call from the main loop and from the reset paths of the
; handlers.
	.module	spin
	.globl	_hal_spin
	.area	CSEG	(CODE)
_hal_spin:
	mov	a,dpl
	orl	a,dph
	jz	00009$
	mov	r6,dpl
	mov	r7,dph
	mov	a,r6
	jz	00001$
	inc	r7
00001$:
	djnz	r6,00001$
	djnz	r7,00001$
00009$:
	ret
