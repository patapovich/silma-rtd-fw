; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; The core image's way into a code bank (spec/first.md "The core image"): SDCC makes the bank of a
; banked call a constant, the test needs every bank. Every bank it names holds a copy of this image,
; so the target has one address in all of them.
	.module	first_bank
	.globl	_first_bank_sum
	.globl	_first_bank_sum_PARM_2
	.globl	_first_bank_mark
	.globl	_first_bank_code
	.globl	sdcc_banked_call

	.area	XSEG	(XDATA)
_first_bank_sum_PARM_2:
	.ds	1

	.area	CSEG	(CODE)
; in: DPL = page, PARM_2 = bank; out: DPTR = the return value of first_bank_code(). The jump leaves
; the caller's return address where sdcc_banked_ret (kernel/bankcall.s) looks for it
_first_bank_sum:
	mov	r7,dpl
	mov	dptr,#_first_bank_sum_PARM_2
	movx	a,@dptr
	mov	dpl,r7
	mov	r2,a
	mov	r0,#_first_bank_code
	mov	r1,#(_first_bank_code >> 8)
	ljmp	sdcc_banked_call

; bank 0's mark: B0 + bank, then its complement (tools/first_pack.py writes the other banks')
_first_bank_mark:
	.db	0xB0, 0x4F
