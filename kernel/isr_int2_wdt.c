// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * INT2 handler (vector 0x43, high priority): watchdog threshold match = the main loop stopped
 * checking in. Releases the HDMI DDC clock line first, switches the backlight off (panel VCC goes
 * off at the reset), writes the crash record, marks the boot record, stops kicking, turns the debug
 * slave off and resets the chip (seq/reset_paths.tsv steps 9-14). Never returns: if the
 * soft reset does not happen, it spins with interrupts off and the hardware watchdog (N = 8) resets
 * the chip. Naked: the stack frame is read exactly as the hardware left it (PC high byte at SP, low
 * byte at SP - 1).
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "hal/gpio.h"
#include "ip/dbgslave/dbgslave_ch.h"
#include "kernel/kshared.h"
#include "kernel/wdt.h"

/* an interrupt puts two bytes on the stack, the return address */
#define FRAME_LEN 2u

uint8_t DATA int2_sp;
uint8_t DATA int2_psw;
uint8_t DATA int2_ie;

#define IRAM(a) (*(volatile uint8_t IDATA *)(uint8_t)(a))

void isr_int2_wdt(void) __interrupt(VEC_INT2) __naked
{
	/* Inline assembler is not C: clang-format would join these lines. */
	/* clang-format off */
	__asm
		mov	_int2_sp,sp
		mov	_int2_psw,psw
		mov	_int2_ie,ie
		clr	ea
		mov	psw,#0x00
		ljmp	_int2_crash
	__endasm;
	/* clang-format on */
}

/* Entered by LJMP from the handler above, interrupts off; never returns. */
void int2_crash(void)
{
	static uint8_t XDATA i;
	static uint8_t XDATA c;

	/*
	 * First: INT2 (high priority) can interrupt the INT1 handler between its reply
	 * begin (FF2E = 0x19, SCL of the HDMI DDC held) and end; this path never returns there, so
	 * it releases SCL itself before anything else (recovery rule R1: the ISP slave 0x4A shares
	 * that bus). The gate checks that this is the first XDATA write (NW-HOLD).
	 */
	DBGSLAVE_FREE_OTHERS(); /* nothing in an image with one channel */
	reg_wr(DDC_CH1_CTRL2_REG, DDC_CH1_CTRL2_ISP_EN_ON | DDC_CH1_CTRL2_DDCCI_EN_ON);
	EXIF &= (uint8_t)(U8_MAX ^ SFR_EXIF_IE2_MASK); /* clear the INT2 request */
	/*
	 * M1a (seq/fault_paths.tsv, the crash path): the backlight off with the next
	 * XDATA write. MCU pin register only: no scaler page (group A may be why the main loop
	 * hangs). Panel VCC is not written (rule M1A.RST.VCC): it goes off once, at the chip reset
	 * about 5 ms later or in the next crt0; a FE21 = 0 here would let the reset switch it on
	 * again before crt0 (OF-VCCGLITCH)
	 */
	gpio_backlight_off();
	/* clear the match flag, timer mode, interrupt off */
	reg_wr_byte(WDT_TIMER_CFG, WDT_TIMER_CFG_OVF_FLAG_CLEAR | WDT_TIMER_CFG_TIMER_MODE_ON);
	k_wdt_stop = 1;

	/* crash record */
	rec_crash[CR_VALID] = 0u;
	rec_crash[CR_MAGIC0] = CR_MAGIC0_V;
	rec_crash[CR_MAGIC1] = CR_MAGIC1_V;
	rec_crash[CR_VERSION] = CR_VERSION_V;
	rec_crash[CR_COUNT] = rec_boot[BR_COUNT];
	rec_crash[CR_PC] = IRAM(int2_sp);
	rec_crash[CR_PC + 1u] = IRAM(int2_sp - 1u);
	rec_crash[CR_SP] = int2_sp;
	rec_crash[CR_PSW] = int2_psw;
	rec_crash[CR_BANK] = k_pbank; /* BK7: not FFFF, it reads 0 under bank 1 */
	rec_crash[CR_SVC] = k_cur_svc;
	rec_crash[CR_EVENT] = k_cur_ev;
	rec_crash[CR_TICK] = k_tick[0];
	rec_crash[CR_TICK + 1u] = k_tick[1];
	rec_crash[CR_TICK + BE32_15_8] = k_tick[2];
	rec_crash[CR_TICK + BE32_7_0] = k_tick[3];
	rec_crash[CR_AGE] = HI8(k_age);
	rec_crash[CR_AGE + 1u] = LO8(k_age);
	rec_crash[CR_IE] = int2_ie;
	for (i = 0u; i < CR_IRAM_LEN; i++)
		rec_crash[(uint8_t)(CR_IRAM + i)] = IRAM(int2_sp - FRAME_LEN - i);
	for (i = (uint8_t)(CR_IRAM + CR_IRAM_LEN); i < CR_VALID; i++)
		rec_crash[i] = 0u;
	rec_crash[CR_VALID] = 0x01u;
	c = REC_CHECK_SEED;
	for (i = 0u; i < REC_SIZE - 1u; i++)
		c ^= rec_crash[i];
	rec_crash[CR_CHECK] = c;

	/*
	 * Boot record: crash flag (cause 1 at the next boot) and this boot's uptime. The
	 * kicks were still being written (check-in age below the limit) with the Timer2 interrupt
	 * enabled means the threshold was reached without ticks: the MCU did not run for 586 ms or
	 * more (an ISP halt). That boot is cause 4 and does not count towards safe mode. With ET2 =
	 * 0 at the entry the hang was inside a Timer2-masked section, which only the INT1 burst
	 * reply has (the main loop never masks Timer2, so an MCU halt there keeps ET2 = 1: gate
	 * maskwin, T2MASK): the age froze together with the tick, so a small age proves nothing and
	 * the crash counts (spec/watchdog.md, halt evidence).
	 */
	rec_boot[BR_FLAGS] |= BRF_CRASHED;
	if (k_age < WDT_CHECKIN_MAX_MS && REG_VTEST(SFR_IE_ET2, int2_ie) != 0u)
		rec_boot[BR_FLAGS] |= BRF_CRASH_HALT;
	rec_boot[BR_UPTIME_NOW] = k_tick[0];
	rec_boot[BR_UPTIME_NOW + 1u] = k_tick[1];
	rec_boot[BR_UPTIME_NOW + BE32_15_8] = k_tick[2];
	rec_boot[BR_UPTIME_NOW + BE32_7_0] = k_tick[3];
	c = REC_CHECK_SEED;
	for (i = 0u; i < REC_SIZE - 1u; i++)
		c ^= rec_boot[i];
	rec_boot[BR_CHECK] = c;

	/* the deliberate reset path (its SCL release was done first) */
	reg_wr_byte(DDC_DBG_IRQ_EN, REG_FIELDS_OFF); /* debug slave interrupts off (rule R4) */
	/* address parked at 0x7F: 0x35 gets no acknowledge (OF-PARK) */
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_PARK);
	reg_wr(DDC_DBG_CH_SEL_REG, DDC_DBG_CH_SEL_CH_SEL_PARK); /* slave events off DDC1 */
	for (i = 0u; i < HAL_SPIN5_PER_MS; i++) /* >= 1 ms: let a byte on the bus finish */
		hal_spin(hal_loops5);
	/* soft reset */
	reg_wr(MCU_CLK_CTRL_REG, MCU_CLK_CTRL_PERI_NON_STOP_ON | MCU_CLK_CTRL_MCU_CLK_DIV_DIV1 |
					 MCU_CLK_CTRL_SOF_RST_ON);
	/* wait for the reset; the hardware watchdog is the backstop */
	for (;;)
		;
}
