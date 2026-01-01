// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Boot record and the deliberate reset. The INT2 handler also writes the records, so every
 * main-context update runs with interrupts masked (design:interrupts: registers and records written
 * by a handler and by main).
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "hal/gpio.h"
#include "ip/dbgslave/dbgslave_ch.h"
#include "kernel/bootrec.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/bootrec_calc.h"

const uint8_t CODE silma_build_id[4] = {
	(uint8_t)((SILMA_BUILD_ID >> 24) & 0xFFu),
	(uint8_t)((SILMA_BUILD_ID >> 16) & 0xFFu),
	(uint8_t)((SILMA_BUILD_ID >> 8) & 0xFFu),
	(uint8_t)(SILMA_BUILD_ID & 0xFFu),
};

static uint8_t XDATA work[REC_SIZE];
static uint8_t XDATA snap[CRT0_SNAP_LEN];

static void boot_load(void)
{
	uint8_t i;

	for (i = 0u; i < REC_SIZE; i++)
		work[i] = rec_boot[i];
}

static void boot_store(void)
{
	uint8_t i;

	rec_seal(work);
	for (i = 0u; i < REC_SIZE; i++)
		rec_boot[i] = work[i];
}

/*
 * store the count, the flags and the check byte of a changed copy. Interrupts are masked for these
 * three bytes only: the whole copy took about 140 us, and a pulse of the backlight PWM that ended
 * in it was longer. As bootrec_uptime: nothing else changes the record between
 * the copy and the store, and the INT2 crash path, which does, never returns
 */
static void boot_head_store(void)
{
	rec_seal(work);
	__critical {
		REC_HEAD_STORE(rec_boot, work);
	}
}

uint8_t bootrec_boot(void)
{
	uint8_t i;
	uint8_t safe;

	for (i = 0u; i < CRT0_SNAP_LEN; i++)
		snap[i] = rec_snap[i]; /* written by crt0 before its first watchdog write */
	boot_load();
	safe = bootrec_decide(work, silma_build_id, snap);
	boot_store();
	return safe;
}

uint8_t bootrec_count(void)
{
	return rec_boot[BR_COUNT];
}

uint8_t bootrec_cause(void)
{
	return rec_boot[BR_CAUSE];
}

void bootrec_uptime(void)
{
	uint8_t t[4];

	k_now32(t);
	/*
	 * once a second, so the masked window is kept to the five bytes that change: the whole copy
	 * held interrupts off for about 130 us (spec/backlight.md). Between the
	 * copy and the store nothing else changes the record: its other writers run in main, or in
	 * the INT2 crash path, which never returns
	 */
	boot_load();
	rec_set_uptime(work, t);
	__critical {
		REC_UPTIME_STORE(rec_boot, work);
	}
}

void bootrec_stable(void)
{
	boot_load();
	if ((work[BR_FLAGS] & BRF_SAFE_NOW) == 0u)
		work[BR_COUNT] = 0u;
	boot_head_store();
	st_blk[ST_BOOT_COUNT] = rec_boot[BR_COUNT];
}

void bootrec_set_next_safe(void)
{
	boot_load();
	work[BR_FLAGS] |= BRF_NEXT_SAFE;
	boot_head_store();
}

void bootrec_clear(void)
{
	boot_load();
	work[BR_COUNT] = 0u;
	work[BR_FLAGS] = 0u;
	boot_head_store();
	st_blk[ST_BOOT_COUNT] = 0u;
}

void crashrec_clear(void)
{
	uint8_t i;
	uint8_t c;

	__critical {
		rec_crash[CR_VALID] = 0u;
		c = 0xA5u;
		for (i = 0u; i < REC_SIZE - 1u; i++)
			c ^= rec_crash[i];
		rec_crash[CR_CHECK] = c;
	}
}

void k_reset_deliberate(void)
{
	uint8_t t[4];
	uint8_t i;

	k_now32(t);
	EA = 0; /* no more kicks: the hardware watchdog is the backstop */
	boot_load();
	work[BR_FLAGS] |= BRF_DELIBERATE;
	rec_set_uptime(work, t);
	boot_store();
	/*
	 * M1a (spec/seq/fault_paths.tsv, deliberate reset path,
	 * spec/seq/reset_paths.tsv steps 1a-8): before the debug slave is parked, the
	 * backlight off. Panel VCC is not written (rule M1A.RST.VCC): it goes off once, at the chip
	 * reset or in the next crt0 (OF-VCCGLITCH)
	 */
	gpio_backlight_off();
	/*
	 * SCL of the HDMI DDC released before anything else of the slave changes. Main
	 * context never sees the hold set (the INT1 handler clears it before it returns, INT2 never
	 * returns), so this write is a guarantee, not a repair; the gate checks the order
	 * (NW-HOLD).
	 */
	DBGSLAVE_FREE_OTHERS(); /* nothing in an image with one channel */
	reg_wr(DDC_CH1_CTRL2_REG, DDC_CH1_CTRL2_ISP_EN_ON | DDC_CH1_CTRL2_DDCCI_EN_ON);
	/* debug slave interrupts off (rule R4) */
	reg_wr_byte(DDC_DBG_IRQ_EN, REG_FIELDS_OFF);
	/* address parked at 0x7F: 0x35 gets no acknowledge (OF-PARK) */
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_PARK);
	reg_wr(DDC_DBG_CH_SEL_REG, DDC_DBG_CH_SEL_CH_SEL_PARK); /* slave events off DDC1 */
	for (i = 0u; i < HAL_SPIN5_PER_MS; i++)                 /* >= 1 ms */
		hal_spin(hal_loops5);
	/* soft reset (open fact OF-SOFRST) */
	reg_wr(MCU_CLK_CTRL_REG, MCU_CLK_CTRL_PERI_NON_STOP_ON | MCU_CLK_CTRL_MCU_CLK_DIV_DIV1 |
					 MCU_CLK_CTRL_SOF_RST_ON);
	/* wait for the reset (the watchdog is the backstop) */
	for (;;)
		;
}
