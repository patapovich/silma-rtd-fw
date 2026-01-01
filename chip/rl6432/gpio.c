// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The pins of a board with an RL6432 (hal/gpio.h). Which pin does what is in
 * hw/boards/<board>.conf; board_gen.h has the pins by their role and the writes of the safe set-up.
 * A reset leaves every pin of this chip an input, so the set-up writes only the pins of the panel
 * and the keys; the others become outputs when they are used (spec/chip/rl6432/boot.tsv, rows
 * pins_*).
 */
#include "chip_fields.h"
#include "hal/gpio.h"
#include "hal/led_soft.h"
#include "hal/reg.h"
#include "kernel/kshared.h"
#include "board_gen.h"

void gpio_safe_init(void)
{
	/*
	 * the backlight before the supply (rule M1A.BL.FIRST). A key line needs its converter
	 * function: at the reset function it keeps its reset result F8 whatever is pressed, as on
	 * the RL6492
	 */
	BOARD_PINS_SAFE();
}

#ifdef BOARD_PIN_LED1_REG
void gpio_leds(uint8_t led2, uint8_t led1)
{
	/* while the software PWM runs, both pins are its driver's (hal/led_soft.h) */
	if (LED_SOFT_IMAGE && k_led_p != 0u)
		return;
	reg_wr(BOARD_PIN_LED2_REG, led2);
	reg_wr(BOARD_PIN_LED1_REG, led1);
}
#else
/* a board without LEDs */
void gpio_leds(uint8_t led2, uint8_t led1)
{
	(void)led2;
	(void)led1;
}
#endif

/*
 * What the image drives, not what the pins show: the port registers read back their latches here
 * (SYS_PORT_READ_SRC stays at its reset), because an open drain pin can read 0 at the pin while it
 * is let go. The flash's write protect is an input outside a write window, so its
 * latch says nothing.
 */
uint8_t gpio_pin_levels(void)
{
	uint8_t v = 0u;

	if (reg_ftest(BOARD_PIN_HDMI_HPD) != 0u)
		v |= GPIO_LV_HPD;
	if (reg_ftest(BOARD_PIN_PANEL_VCC) != 0u)
		v |= GPIO_LV_VCC;
	if (reg_ftest(BOARD_PIN_BL_EN) != 0u)
		v |= GPIO_LV_BL;
	return v;
}
