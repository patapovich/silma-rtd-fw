// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * M0 start-up after crt0 (spec/seq/boot_order.md): boot record, phases 02-06, then the kernel loop.
 * Phase 01 (crystal clock) runs inside crt0, before its RAM clears. Phases 07 and 08 (internal
 * oscillator trim, RUN clock) run as the clock service; safe mode never starts them. M1a: the panel
 * service powers display group A up between phases 07 and 08 (spec/seq/display_power.tsv) and
 * starts the panel after phase 08 (spec/seq/sysclk_txoff.tsv). In safe mode it starts right after
 * phase 06 and only switches the eDP transmitter off (the group-A power-up, then the safe-mode path
 * of spec/seq/fault_paths.tsv), with every gate closed.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/clk.h"
#include "hal/delay.h"
#include "hal/gpio.h"
#include "ip/ddc/ddc.h"
#include "ip/dbgslave/dbgslave.h"
#include "kernel/bootrec.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "kernel/wdt.h"
#include "svc/svc.h"

#ifndef SILMA_DEBUG
#define SILMA_DEBUG 0
#endif
#ifndef SILMA_CLK_RUN
#define SILMA_CLK_RUN 1
#endif

static void status_init(uint8_t safe)
{
	uint8_t i;

	st_blk[ST_MAGIC] = 0x53u;      /* 'S' */
	st_blk[ST_MAGIC + 1u] = 0x54u; /* 'T' */
	st_blk[ST_VERSION] = ST_VERSION_V;
	st_blk[ST_MODE] = MODE_BOOT;
	for (i = 0u; i < 4u; i++)
		st_blk[(uint8_t)(ST_BUILD_ID + i)] = silma_build_id[i];
	st_blk[ST_BUILD_FLAGS] =
		(uint8_t)((SILMA_DEBUG ? STF_DEBUG : 0u) | (SILMA_CLK_RUN ? STF_CLK_RUN : 0u) |
			  (SILMA_LAB ? STF_LAB : 0u));
	st_blk[ST_CLOCK] = CLK_PROFILE_XTAL;
	st_blk[ST_BOOT_COUNT] = bootrec_count();
	st_blk[ST_RESET_CAUSE] = bootrec_cause();
	st_blk[ST_LED] = 0u;
	st_blk[ST_STACK_HW] = 0x7Fu;
	st_put16(ST_RELOAD, T2_RELOAD_XTAL);
	/*
	 * M1a status block (spec/edp/debug_panel.md): until the group-A power-up has passed the
	 * panel state is GA_DOWN (no group-A access); safe mode never leaves it (its transmitter
	 * off keeps the gates closed). The AUX timing fields read 0xFF until a DEBUG build measures
	 * them.
	 */
	st_m1a[PL_MAGIC] = 0x50u;      /* 'P' */
	st_m1a[PL_MAGIC + 1u] = 0x4Cu; /* 'L' */
	st_m1a[PL_VERSION] = PL_VERSION_V;
	st_m1a[PL_STATE] = PS_GA_DOWN;
	st_m1a[PL_AUXT_1] = 0xFFu;
	st_m1a[PL_AUXT_16] = 0xFFu;
	k_pnl_state = PS_GA_DOWN; /* read by INT1 for the C5 11/12 refusals */
	svc_lab_blk_init();       /* LAB builds: the LAB block, before phase 05 */
	(void)safe;
}

/**
 * silma_main() - C entry after crt0: hardware and kernel init, first events, kernel loop
 *
 * Context: main, once; never returns.
 */
void silma_main(void)
{
	uint8_t safe;

	safe = bootrec_boot(); /* after crt0, which ran phase 01 */
	gpio_safe_init();      /* phase 02 */
	status_init(safe);
	timer2_start(); /* phase 03: tick, EA on */
	hal_delay_cal(T2_PERIOD(T2_RELOAD_XTAL));
	ddc_isp_edid_init();   /* phase 04 */
	k_safe = safe ? 1 : 0; /* read by INT1 from now on */
	dbgslave_init();       /* phase 05 */
	wdt_init();            /* phase 06 */

	k_init();
	k_post(SVC_BOOT, EV_START);
	k_post(SVC_LED, EV_START);
	k_post(SVC_STATUS, EV_START);
	if (safe) {
		k_set_mode(MODE_SAFE);
		k_post(SVC_LED, EV_SAFE);
		k_post(SVC_PANEL, EV_START); /* safe mode: group A and the transmitter off only */
	} else {
		svc_dbg_boot_holdoff(); /* recovery rule R5 (DEBUG builds) */
		k_post(SVC_CLK, EV_START);
		/* waits in RX_OFF until the board runs with group A up */
		k_post(SVC_HDMI, EV_START);
		k_post(SVC_OSD, EV_START); /* the OSD block to its off state; nothing shows it */
		/* the keys service starts at RUN (svc_clk) */
		k_post(SVC_SET, EV_START); /* the settings from the log (spec/settings/README.md) */
		k_post(SVC_DDCCI, EV_START); /* DDC/CI 0x37 by turns with 0x35 on slave 0 */
	}
	k_run();
}
