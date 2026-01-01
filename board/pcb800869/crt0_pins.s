; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; The pins of PCB800869 in the reset entry (spec/seq/crt0.tsv steps 0, 4a, 10a-10e). kernel/crt0.s
; includes this file by its plain name, so the board's include path picks the pins at build time;
; a board without such pins gives empty macros. A macro may use A, R2-R4 and DPTR, no call.

; the first instruction after a reset
	.macro	board_pins_first
	; VBUS source switch off (SFR.P3.7, pin 23) before anything else: the latch only. After a
	; chip reset or a power-on it is 1 and the pin an input that reads high; an ISP-halt
	; restart keeps the pin an output and its latch 0 (BL-087)
	clr	0xB7
	.endm

; as soon as the scaler pages are mapped
	.macro	board_pins_mapped
	; pin 23 push-pull, driven 0 by the latch above: the VBUS switch is held off from here on
	; instead of following the high input level until phase 02. As soon
	; as the bank control above maps the scaler pages
	mov	dptr,#0x100F
	mov	a,#0x01
	movx	@dptr,a
	.endm

; the pins as the reset left them, into the no-init record D76A-D76C; reads only
	.macro	board_pins_snap
	; (M1a) the panel pins as the reset left them, into D76A-D76C: FE21 (pin 78),
	; P10_31 and P10_33 (pin 78 and pin 79 functions): open facts OF-VCCGLITCH, OF-SCALER-RESET.
	; Reads only.
	mov	dptr,#0xFE21
	movx	a,@dptr
	mov	r2,a
	mov	dptr,#0x1031
	movx	a,@dptr
	mov	r3,a
	mov	dptr,#0x1033
	movx	a,@dptr
	mov	r4,a
	mov	dptr,#0xD76A
	mov	a,r2
	movx	@dptr,a
	inc	dptr
	mov	a,r3
	movx	@dptr,a
	inc	dptr
	mov	a,r4
	movx	@dptr,a
	.endm

; every pin with a load behind it to its safe level
	.macro	board_pins_safe
	; (rule M1A.CRT0.PINS, OF-VCCGLITCH): the panel pins safe a few microseconds
	; after any reset. An ISP-halt restart keeps a lit panel's FE23 = 0, FE21 = 1 and both pin
	; functions; a chip reset leaves FE21 = 1 and pin 78 an input on the board's pull. Latches
	; first (backlight before VCC, rule M1A.BL.FIRST), then the functions: pin 79 open drain
	; (released), pin 78 push-pull (driven 0). Phase 02 writes all four again.
	mov	dptr,#0xFE23		; backlight enable released (off)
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
	.endm
