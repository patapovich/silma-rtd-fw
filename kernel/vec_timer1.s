; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Vector 0x1B (Timer1) of the images with the backlight PWM (spec/irq.tsv, spec/backlight.md). The
; other images link kernel/vec_timer1_off.s; the rest of the table is in kernel/vectors.s.
	.module	vec_timer1
	.globl	_isr_timer1

	.area	VECTOR	(ABS,CODE)
	.org	0x001B
	ljmp	_isr_timer1		; Timer1: backlight PWM edge
