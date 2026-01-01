; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Vectors 0x0B (Timer0) and 0x4B (INT3) of the images without the core test: both sources are
; disabled, a stray request returns at once (spec/irq.tsv). The core test images link
; kernel/vec_core_test.s; the rest of the table is in kernel/vectors.s.
	.module	vec_core_off

	.area	VECTOR	(ABS,CODE)
	.org	0x000B
	reti				; Timer0
	.org	0x004B
	reti				; INT3
