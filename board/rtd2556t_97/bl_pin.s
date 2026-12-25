; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; The backlight enable of the RTD2556T 9.7 inch board for the Timer1 handler (kernel/isr_timer1.s):
; P6.4, open drain, 0 = on, 1 = released = off (board_pins.h). Not FE23 as on the first board: that
; is the hot plug of the HDMI input here.
	BOARD_BL_PIN	= 0xFE14
; what the handler writes for "on": 1 as well, so the light stays off (BOARD_PANEL_DARK of
; board_pins.h, BL-446)
	BOARD_BL_ON	= 0x01
