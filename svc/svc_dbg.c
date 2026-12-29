// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Debug commands the INT1 handler hands to the main loop (spec/debug_slave.md, C5 xx, DEBUG builds
 * only). C5 01/02 hang the main loop on purpose, inside this handler: the watchdog tests (bench
 * B0.3, OF-WDT-*). C5 05 parks the slave from main context with the park sequence of
 * spec/debug_slave_park.md (interrupts off, the address moved to 0x7F, events off DDC1) and
 * connects it again at the end of the pause (flags and buffer cleared, interrupts on, channel, the
 * address 0x35 last: rule R4). The SCL hold (FF2E bit 0) is never set while main runs (the INT1
 * handler releases it before it returns, INT2 never returns), so the park needs no release of its
 * own. With FF28 = 0x00 no INT1 entry touches the slave registers, so main may write its flags and
 * buffer here. DEBUG builds only: the release build does not link this file (svc/svc.h hook).
 */
#include "ip/dbgslave/dbgslave.h"
#include "ip/edp/edp.h"            /* edptx_efuse_dump(): the svc_dbg_efuse() hook */
#include "ip/core/core_test_blk.h" /* CORE_TEST_T_INIT: the svc_dbg_core_init() hook */
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "kernel/bootrec.h"
#include "kernel/dbg_cmd.h"
#include "kernel/wdt.h"
#include "lib/key_event.h"
#include "lib/settings_log.h" /* SV_LED_MENU: the ids after the values */
#include "lib/settings_values.h"
#include "svc/power_key.h"
#include "svc/svc.h"
#include "svc/svc_cec.h"
#include "svc/svc_ir.h"
#include "lib/policy_limits.h"       /* POLICY_ASPECT_COUNT */
#include "ip/colour/colour_range.h"  /* RANGE_* setting codes */
#include "ip/colour/colour_dither.h" /* DITHER_* setting codes */

STATIC_ASSERT(DBG_DISP_ASPECT_COUNT == POLICY_ASPECT_COUNT, "C5 42 takes every aspect setting");
STATIC_ASSERT(DBG_RANGE_MAX == RANGE_SETTING_MAX && DBG_RANGE_AUTO == RANGE_AUTO &&
		      DBG_RANGE_LIMITED == RANGE_LIMITED && DBG_RANGE_FULL == RANGE_FULL,
	      "C5 4A takes the range setting codes");
STATIC_ASSERT(DBG_DITHER_MAX == DITHER_SETTING_MAX && DBG_DITHER_ON == DITHER_ON &&
		      DBG_DITHER_OFF == DITHER_OFF,
	      "C5 4B takes the dither setting codes");

STATIC_ASSERT(DBG_OSD_OFF == SVC_OSD_EDIT_OFF && DBG_OSD_ON == SVC_OSD_EDIT_ON &&
		      DBG_OSD_COMPACT == SVC_OSD_EDIT_COMPACT,
	      "the OSD_EDIT arguments are the svc_osd_redraw_edit() modes");
/* the INT1 handler passes every mode of svc_osd_redraw_edit() and refuses the rest */
STATIC_ASSERT(SVC_OSD_EDIT_MODES - DBG_OSD_EDIT_MAX == 1u, "OSD_EDIT_MAX is the last mode");
STATIC_ASSERT(DBG_OSD_BLEND_MAX == SVC_OSD_BLEND_LOW, "C5 0D takes every stored blend");
STATIC_ASSERT(DBG_MENU_KEY_MAX == KEV_POWER && KEV_MENU == 1u && DBG_MENU_KEY_MAX + 1u == KEV_COUNT,
	      "C5 1F takes every event KEV_MENU .. KEV_POWER");

STATIC_ASSERT(LED_MF_COUNT - DBG_LED_SET_MAX == 1u, "C5 45 takes every LED menu row");

#define PAUSE_UNIT_MS 100u /* spec/debug_slave.md C5 05 t, t x 100 ms */

/**
 * svc_dbg_boot_holdoff() - set the boot holdoff of the clock service (recovery rule R5)
 *
 * DEBUG builds wait 2 s after a cold boot before the clock work, so a debug host can stop a
 * bad image before the clock change. Also sets up the core test export block (C5 41,
 * spec/core_test.md) in the builds that link the core test.
 *
 * Context: main, once at boot before SVC_CLK gets EV_START; BANKED: code bank 7.
 */
void svc_dbg_boot_holdoff(void) BANKED
{
	/* a banked call is not the last statement of a BANKED function (docs/banking.md) */
	svc_dbg_core_init(); /* the core test export block DC00-DC4F: cleared, tagged */
	svc_clk_set_holdoff((bootrec_cause() == CAUSE_COLD) ? 1u : 0u);
}

/* the body of svc_dbg_run(): plain, so a banked call may stand last in it (docs/banking.md) */
static void dbg_run(uint8_t ev)
{
	uint8_t req;
	uint8_t arg;
	uint8_t arg2;

	if (ev == EV_DBG_CMD) {
		__critical {
			req = k_dbg_req;
			arg = k_dbg_arg;
			arg2 = k_dbg_arg2;
			k_dbg_req = 0u;
		}
		switch (req) {
		case DBG_CMD_HANG: /* spin without checking in: INT2 crash path */
			wdt_test_hang(false);
			break;
		case DBG_CMD_HANG_EA_OFF: /* spin with interrupts off: hardware watchdog */
			wdt_test_hang(true);
			break;
		case DBG_CMD_RESET:
			k_reset_deliberate();
			break;
		case DBG_CMD_NEXT_SAFE:
			bootrec_set_next_safe();
			break;
		/* park the slave for arg x 100 ms (OF-PARK, bench test) */
		case DBG_CMD_SLAVE_PAUSE:
			dbgslave_park(); /* park 2-4 */
			k_timer_start(TMR_DBG, (uint16_t)((uint16_t)arg * PAUSE_UNIT_MS));
			break;
		case DBG_CMD_BOOTREC_CLEAR:
			bootrec_clear();
			break;
		case DBG_CMD_CRASHREC_CLEAR:
			crashrec_clear();
			break;
		/*
		 * latch the watchdog counters into FFAA-FFAD (open fact OF-WDT-FFEB); the value is
		 * the phase-06 configuration, so nothing else changes
		 */
		case DBG_CMD_WDT_LATCH:
			wdt_irq_on();
			break;
		case DBG_CMD_OSD: /* the OSD service builds the page on the first show */
			k_post(SVC_OSD, arg == DBG_OSD_ON ? EV_OSD_SHOW : EV_OSD_HIDE);
			break;
		case DBG_CMD_OSD_ORIENT:
			(void)svc_osd_orient(arg); /* the result stays in the OSD service state */
			break;
		case DBG_CMD_OSD_PAGE:
			(void)svc_osd_page(arg); /* the result stays in the OSD service state */
			break;
		case DBG_CMD_DISP_ASPECT: /* the INT1 handler took only a setting id */
			(void)svc_disp_aspect_set(arg);
			break;
		case DBG_CMD_RANGE: /* the INT1 handler took only a setting code */
			/* the live setting; before the store is loaded the display alone */
			if (svc_set_put(SV_INPUT_RANGE, arg, SV_SRC_DDC) != E_OK)
				(void)svc_disp_range_set(arg);
			break;
		case DBG_CMD_DITHER: /* the INT1 handler took only a setting code */
			(void)svc_disp_dither_set(arg);
			break;
		case DBG_CMD_OSD_PLACE:
			svc_osd_dbg_place(arg); /* the result stays in the OSD service state */
			break;
		case DBG_CMD_OSD_QUICK:
			(void)svc_osd_quick(arg == DBG_OSD_QUICK_UP); /* result in the OSD state */
			break;
		case DBG_CMD_OSD_BLEND:
			svc_osd_dbg_blend(arg);
			break;
		case DBG_CMD_OSD_EDIT:
			svc_osd_key();                        /* as a key press does */
			(void)svc_osd_redraw_edit(arg, arg2); /* result in the OSD state */
			break;
		case DBG_CMD_OSD_WPTR: /* bench OSD format tests (osd-review2) */
		case DBG_CMD_OSD_WSTAGE:
		case DBG_CMD_OSD_WPUT:
		case DBG_CMD_OSD_WREG:
		case DBG_CMD_OSD_WLUT:
		case DBG_CMD_OSD_WLEVEL:
		case DBG_CMD_OSD_FADE_MS:
			svc_osd_dbg_poke((uint8_t)(req - DBG_CMD_OSD_WPTR), arg, arg2);
			break;
		case DBG_CMD_OSD_SRAM_RD: /* OF-OSD-READBACK: the bench write-path check */
			svc_osd_sram_read(U16(arg, arg2));
			break;
		case DBG_CMD_MENU_KEY:
			/*
			 * the bench stands in for the board keys, as svc_keys does: a press tells
			 * the receiver (spec/power/power.md KW1), a dark press gives no event
			 */
			if (SVC_POWER_KEY && arg == KEV_POWER && svc_panel_bl_lit()) {
				svc_power_key_off();
				break;
			}
			k_post(SVC_HDMI, EV_KEY);
			if (arg != KEV_POWER && svc_panel_bl_lit())
				svc_menu_key(arg);
			break;
		case DBG_CMD_COLOUR: /* colour stage proof (design:colour), study images */
			if (SILMA_STUDY)
				svc_colour_dbg(arg, arg2);
			break;
		case DBG_CMD_AUDIO: /* receiver audio registers, EDID with audio (not LAB) */
			svc_audio_dbg(arg, arg2);
			break;
		case DBG_CMD_IR: /* infrared decoder, fed codes (not LAB / DP) */
			svc_ir_dbg(arg, arg2);
			break;
		case DBG_CMD_CEC: /* HDMI CEC driver (not LAB / DP) */
			svc_cec_dbg(arg, arg2);
			break;
		case DBG_CMD_LED_SET: /* an LED menu row as a key change (not LAB / DP) */
			if (!SILMA_LAB && !SILMA_DP)
				(void)svc_set_put(SV_LED_MENU + arg, arg2, SV_SRC_KEY);
			break;
		case DBG_CMD_OSD_VALUE:
			svc_osd_key();
			(void)svc_osd_redraw_value(arg, arg2); /* the result stays in the OSD
								* service state
								*/
			break;
		default: /* C5 4C / 4E / 41: eFuse dump, SSC sampler, core test (svc.h hooks) */
			svc_dbg_efuse(req, arg, arg2);
			svc_dbg_core(req, arg, arg2);
			break;
		}
	} else if (ev == EV_TIMER) {
		dbgslave_connect(); /* end of the pause (rule R4): connect 1-5, the address last */
	} else if (ev == EV_BL_SYNC) {
		svc_bl_sync_tick();
	} else if (ev == EV_COLOUR_SYNC) {
		if (SILMA_STUDY)
			svc_colour_sync();
	}
}

/**
 * svc_dbg_run() - run a debug command the INT1 handler queued, or end a slave pause
 * @ev: EV_DBG_CMD (a command in k_dbg_req / k_dbg_arg), EV_TIMER (end of the C5 05 pause),
 * EV_BL_SYNC (a phase sample of the backlight PWM) or
 * EV_COLOUR_SYNC (a colour stage write left for the display blank, BL-255)
 *
 * Context: main context (kernel/sched.c), DEBUG builds; BANKED: code bank 7.
 */
void svc_dbg_run(uint8_t ev) BANKED
{
	dbg_run(ev);
}
