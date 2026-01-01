; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Vectors 0x0B (Timer0) and 0x4B (INT3) of the core test images (DEBUG without LAB and DP): the
; counting handlers of test 7 (spec/core_test.md, kernel/isr_core_test_dbg.c). Both sources are
; enabled only inside a test 7 window. The other images link kernel/vec_core_off.s; the rest of the
; table is in kernel/vectors.s.
	.module	vec_core_test
	.globl	_isr_ct_timer0
	.globl	_isr_ct_int3

	.area	VECTOR	(ABS,CODE)
	.org	0x000B
	ljmp	_isr_ct_timer0		; Timer0: test 7 entry log
	.org	0x004B
	ljmp	_isr_ct_int3		; INT3: test 7 entry log, flood guard
