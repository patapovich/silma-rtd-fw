; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; The backlight enable of PCB800869 for the Timer1 handler (kernel/isr_timer1.s): pin 79, open
; drain, 0 = on, 1 = released = off (gpio_backlight_on() and gpio_backlight_off() in board_pins.h).
	BOARD_BL_PIN	= 0xFE23
	BOARD_BL_ON	= 0x00
