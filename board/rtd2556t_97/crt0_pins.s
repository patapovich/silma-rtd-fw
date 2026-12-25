; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; The pins of the RTD2556T 9.7 inch board in the reset entry (kernel/crt0.s): none is written or
; read. What each pin of this board does is not known (spec/board/rtd2556t_97.md), so every pin
; stays as the reset left it.

	.macro	board_pins_first
	.endm

	.macro	board_pins_mapped
	.endm

	.macro	board_pins_safe
	.endm

; no pin register to keep. The three addresses are read by nothing (BOARD_SNAP = 0); they name the
; record itself, because the gates read the lines that the assembler skips too
	BOARD_SNAP	= 0x00
	BOARD_SNAP_A	= 0xD76A
	BOARD_SNAP_B	= 0xD76B
	BOARD_SNAP_C	= 0xD76C
