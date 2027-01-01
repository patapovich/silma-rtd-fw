// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The loader's flow after crt0 (spec/update/boot.md "Boot flow of the loader"): the PLL clock for
 * the checks and the install (UP.B.CLOCK), the block protect (UP.L.BP), the decision of lib/upd
 * (install, count a try, fall back), then back to the crystal and the hand-over to the home bank
 * (UP.B.HAND), or RECOVER: the loader waits with the watchdog kicked and the ISP slave answers
 * (UP.ISP, UP.B.REC phase 1).
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "chip_cfg.h"
#include "hal/reg.h"
#include "hal/clk.h"
#include "hal/delay.h"
#include "kernel/wdt.h"
#include "lib/upd.h"
#include "loader/ldr.h"
#include "loader/ldr_fl.h"

/*
 * Timer0 counts of the crystal profile (CKCON = 0: the MCU clock / 12, clk_xtal_init):
 * 14318 kHz / 12 = 1193 counts per ms; per 5 us 6 (rounded up)
 */
#define T0_PER_MS  ((uint16_t)(CHIP_XTAL_KHZ / 12u))
#define T0_PER_5US ((uint16_t)((T0_PER_MS * 5u + 999u) / 1000u))
/* more than seq/clock_run.tsv: PLL power-up >= 150 us (step 8), settle >= 1 ms (step 12) */
#define PLL_UP_5US     40u  /* 200 us */
#define PLL_SETTLE_5US 250u /* 1.25 ms */
/* Timer0 mode 1 (16 bit), Timer1 bits kept */
#define TMOD_T0_16BIT 0x01u
#define TMOD_T1_BITS  0xF0u

/* busy wait of @counts Timer0 counts (polled overflow; interrupts are off in the loader) */
static void t0_wait(uint16_t counts)
{
	TR0 = 0;
	TCON &= (uint8_t)(U8_MAX ^ SFR_TCON_TF0_MASK);
	TMOD = (uint8_t)((TMOD & TMOD_T1_BITS) | TMOD_T0_16BIT);
	counts = (uint16_t)(0u - counts);
	TH0 = HI8(counts);
	TL0 = LO8(counts);
	TR0 = 1;
	while ((TCON & SFR_TCON_TF0_MASK) == 0u)
		;
	TR0 = 0;
	TCON &= (uint8_t)(U8_MAX ^ SFR_TCON_TF0_MASK);
}

/* hal/delay.h for hal/clk_pll.c: the loader runs these waits on the crystal (no calibration) */
void hal_delay_5us(uint8_t n)
{
	while (n-- != 0u)
		t0_wait(T0_PER_5US);
}

/* UP.B.CLOCK: the MCU on the M2PLL like the image (seq/clock_run.tsv); false: crystal */
static void clock_pll(void)
{
	clk_pll_on();
	hal_delay_5us(PLL_UP_5US);
	clk_pll_wd_pulse();
	hal_delay_5us(PLL_SETTLE_5US);
	(void)clk_pll_run(); /* an abnormal PLL stays off: the loader goes on, slower */
	EA = 0;              /* clk_pll_run() ends with EA = 1; the loader takes no interrupt */
}

/*
 * The hand-over state (UP.B.HAND): the crystal profile of phase 01 and the M2PLL powered down, so
 * the image's crt0 and clock service start as after a reset
 */
static void clock_xtal(void)
{
	clk_xtal_init();
	reg_upd(CLK_M2PLL_CTRL_REG, CLK_M2PLL_CTRL_PWDN_MASK, CLK_M2PLL_CTRL_PWDN_DOWN);
}

/*
 * UP.L.BP: the volatile block protect at every boot (a plug cut leaves the part unprotected): the
 * write window opened (bank 0 protected, the rest not) and closed again, which leaves the lock
 * status on the whole part. A part that does not take it changes nothing: the boot goes on
 */
static void flash_lock(void)
{
	(void)ldr_fl_ready();
	ldr_fl_close();
}

void ldr_main(void)
{
	uint8_t act;

	ldr_fl_init();
	clock_pll();
	flash_lock();
	act = upd_boot();
	ldr_fl_close();
	clock_xtal();
	if (act == UPD_ACT_START)
		ldr_handover((uint8_t)UPDL_HOME_BANK);
	for (;;) /* RECOVER: nothing startable; the ISP slave answers (UP.ISP) */
		wdt_kick();
}
