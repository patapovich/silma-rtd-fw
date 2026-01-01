; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; The learner in the reset entry (kernel/crt0.s includes this file by its plain name): it knows no
; pin of the board, so it leaves every pin as the firmware before it or the reset left it.

	.macro	board_pins_first
	.endm

	.macro	board_pins_mapped
	.endm

	BOARD_SNAP	= 0x00
	BOARD_SNAP_A	= 0x0000
	BOARD_SNAP_B	= 0x0000
	BOARD_SNAP_C	= 0x0000

	.macro	board_pins_safe
	.endm
