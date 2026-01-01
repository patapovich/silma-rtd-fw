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

; the three pin registers that kernel/crt0.s copies into the no-init record as the reset left them:
; the latch of pin 78, the functions of pins 78 and 79
	BOARD_SNAP	= 0x01
	BOARD_SNAP_A	= 0xFE21
	BOARD_SNAP_B	= 0x1031
	BOARD_SNAP_C	= 0x1033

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
