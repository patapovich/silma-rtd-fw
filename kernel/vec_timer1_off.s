; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Vector 0x1B (Timer1) of the images without the backlight PWM: the source is disabled, a stray
; request returns at once (spec/irq.tsv). The PWM images link kernel/vec_timer1.s.
	.module	vec_timer1_off

	.area	VECTOR	(ABS,CODE)
	.org	0x001B
	reti				; Timer1
