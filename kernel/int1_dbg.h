/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * DEBUG-only part of the INT1 handler: poke (allowlist debug_poke_allow.tsv), hold and the
 * C5 tests (spec/QUESTIONS.md Q26). Included through kernel/int1.h by kernel/isr_exint1.c only, in
 * DEBUG builds; release does not compile it. Plain C99 inline: SDCC inlines it into the handler
 * and emits no body, so the handler makes no call (its rule: no calls, no runtime helpers).
 */
#ifndef SILMA_KERNEL_INT1_DBG_H
#define SILMA_KERNEL_INT1_DBG_H

#include "kernel/dbg_cmd.h"

#define ARGS_POKE 3u /* arguments of CMD_POKE: lo hi v (spec/debug_slave.md) */

/**
 * int1_dbg_cmd() - serve a DEBUG command (3B poke, 80 hold, C5 test) in the INT1 handler
 * @g: the allowlist gates in force (GATE_* bits), read once per command by the caller
 *
 * Uses the command byte and arguments the handler collected (d_cmd, d_n, d_arg). A poke writes
 * only an address and value of the poke allowlist; a C5 test is checked against the panel state
 * and posted to the debug or panel service.
 * Context: INT1 handler only.
 * Return: true when the command was accepted, false when it is not a DEBUG command or refused.
 */
inline bool int1_dbg_cmd(uint8_t g)
{
	uint8_t b;
	uint8_t n;
	uint8_t j;
	uint16_t a;
	const uint8_t CODE *p;
	uint8_t ok = 0u;

	if (d_cmd == CMD_POKE && d_n == ARGS_POKE && !k_safe) {
		/*
		 * 3B lo hi v: only an address and value of the poke allowlist
		 * (generated poke_tab, debug_poke_allow.tsv); everything else
		 * is refused and counted
		 */
		a = U16(d_arg[1], d_arg[0]);
		b = d_arg[2];
		p = poke_tab;
		for (j = 0u; j < POKE_ENTRIES; j++) {
			if (a >= U16(p[0], p[1]) && a <= U16(p[2], p[3]) &&
			    (b & (uint8_t)(U8_MAX ^ p[4])) == 0u &&
			    (p[5] & (uint8_t)(U8_MAX ^ g)) == 0u) {
				ok = 1u;
				break;
			}
			p += POKE_ENTRY_SIZE;
		}
		if (ok)
			XBYTE(a) = b;
	} else if (d_cmd == CMD_HOLD && d_n == 1u && !k_safe) {
		/* 80 01 is refused while the LAB sweep is armed (its timer must run) */
		if (d_arg[0] == DBG_HOLD_ON && !int1_lab_armed()) {
			k_dbg_hold = 1;
			ok = 1u;
		} else if (d_arg[0] == DBG_HOLD_RELEASE) {
			k_dbg_hold = 0;
			ok = 1u;
		}
	} else if (d_cmd == CMD_TEST && d_n >= 1u) {
		b = d_arg[0];
		n = k_pnl_state;
		if (d_n == 1u && DBG_CMD_TO_DEBUG(b) && b != DBG_CMD_SLAVE_PAUSE &&
		    b != DBG_CMD_OSD && b != DBG_CMD_OSD_ORIENT && b != DBG_CMD_OSD_PAGE &&
		    b != DBG_CMD_OSD_VALUE && b != DBG_CMD_OSD_BLEND && b != DBG_CMD_OSD_EDIT &&
		    b != DBG_CMD_OSD_PLACE && b != DBG_CMD_OSD_QUICK && b != DBG_CMD_OSD_SRAM_RD &&
		    b != DBG_CMD_OSD_WPTR && b != DBG_CMD_OSD_WSTAGE && b != DBG_CMD_OSD_WPUT &&
		    b != DBG_CMD_OSD_WREG && b != DBG_CMD_OSD_WLUT && b != DBG_CMD_OSD_WLEVEL &&
		    b != DBG_CMD_OSD_FADE_MS && b != DBG_CMD_MENU_KEY && b < DBG_CMD_CORE_TEST) {
			/* every debug service command from DBG_CMD_CORE_TEST on takes arguments */
			ok = 1u;
		} else if (d_n == DBG_CMD_OSD_NARGS && b == DBG_CMD_OSD && d_arg[1] <= DBG_OSD_ON &&
			   !k_safe) {
			/* C5 09 a: OSD info page hide / show (svc/svc_osd.c; not in safe mode) */
			ok = 1u;
		} else if (d_n == DBG_CMD_OSD_ORIENT_NARGS && b == DBG_CMD_OSD_ORIENT &&
			   d_arg[1] <= DBG_OSD_ORIENT_MAX && !k_safe) {
			/* C5 0A o: OSD orientation (svc/svc_osd.c checks what is proven) */
			ok = 1u;
		} else if (d_n == DBG_CMD_OSD_PAGE_NARGS && b == DBG_CMD_OSD_PAGE &&
			   d_arg[1] <= DBG_OSD_PAGE_MAX && !k_safe) {
			/* C5 0B p: OSD page (svc/svc_osd.c) */
			ok = 1u;
		} else if (d_n == DBG_CMD_OSD_VALUE_NARGS && b == DBG_CMD_OSD_VALUE && !k_safe) {
			/* C5 0C r v: OSD range item value (svc/svc_osd.c checks row and value) */
			ok = 1u;
		} else if (d_n == DBG_CMD_OSD_BLEND_NARGS && b == DBG_CMD_OSD_BLEND &&
			   d_arg[1] <= DBG_OSD_BLEND_MAX && !k_safe) {
			/* C5 0D b: OSD panel colour blend, off / high / low (svc/svc_osd.c) */
			ok = 1u;
		} else if (d_n == DBG_CMD_OSD_EDIT_NARGS && b == DBG_CMD_OSD_EDIT &&
			   d_arg[2] <= DBG_OSD_EDIT_MAX && !k_safe) {
			/*
			 * C5 0E r e: OSD value-edit state of row r off / on / compact card
			 * (svc_osd checks r)
			 */
			ok = 1u;
		} else if (d_n == DBG_CMD_OSD_PLACE_NARGS && b == DBG_CMD_OSD_PLACE &&
			   d_arg[1] <= DBG_OSD_PLACE_MAX && !k_safe) {
			/* C5 0F s: OSD position preset (svc/svc_osd.c) */
			ok = 1u;
		} else if (d_n == DBG_CMD_OSD_QUICK_NARGS && b == DBG_CMD_OSD_QUICK &&
			   d_arg[1] <= DBG_OSD_QUICK_UP && !k_safe) {
			/* C5 16 d: OSD quick card step (svc/svc_osd.c) */
			ok = 1u;
		} else if (d_n == DBG_CMD_OSD_WPTR_NARGS &&
			   (b == DBG_CMD_OSD_WPTR || b == DBG_CMD_OSD_WSTAGE ||
			    b == DBG_CMD_OSD_WPUT || b == DBG_CMD_OSD_WREG ||
			    b == DBG_CMD_OSD_WLUT || b == DBG_CMD_OSD_WLEVEL ||
			    b == DBG_CMD_OSD_FADE_MS) &&
			   !k_safe) {
			/* C5 18-1E: OSD pokes of the bench format, blend and fade tests (svc_osd)
			 */
			ok = 1u;
		} else if (d_n == DBG_CMD_MENU_KEY_NARGS && b == DBG_CMD_MENU_KEY &&
			   d_arg[1] != 0u && d_arg[1] <= DBG_MENU_KEY_MAX && !k_safe) {
			/* C5 1F e: one logical key event to the firmware menu (svc/svc_menu.c) */
			ok = 1u;
		} else if (d_n == DBG_CMD_DISP_ASPECT_NARGS && b == DBG_CMD_DISP_ASPECT &&
			   d_arg[1] < DBG_DISP_ASPECT_COUNT && !k_safe) {
			/* C5 42 a: aspect setting (svc/svc_disp.c, design:aspect) */
			ok = 1u;
		} else if (d_n == DBG_CMD_RANGE_NARGS && b == DBG_CMD_RANGE &&
			   d_arg[1] <= DBG_RANGE_MAX && !k_safe) {
			/* C5 4A m: input RGB range setting (svc/svc_disp.c, design:range) */
			ok = 1u;
		} else if (d_n == DBG_CMD_DITHER_NARGS && b == DBG_CMD_DITHER &&
			   d_arg[1] <= DBG_DITHER_MAX && !k_safe) {
			/* C5 4B m: D-dither setting (svc/svc_disp.c, design:dither) */
			ok = 1u;
		} else if (d_n == DBG_CMD_OSD_SRAM_RD_NARGS && b == DBG_CMD_OSD_SRAM_RD &&
			   !k_safe) {
			/* C5 17 h l: OSD SRAM read-back (svc/svc_osd.c, a built page only) */
			ok = 1u;
		} else if (INT1_COLOUR_IMAGE && d_n == DBG_CMD_COLOUR_NARGS &&
			   b == DBG_CMD_COLOUR && d_arg[1] <= DBG_COLOUR_MAX && !k_safe) {
			/* C5 49 o v: colour proof, not in every image (svc_colour_dbg checks v) */
			ok = 1u;
		} else if (INT1_AUDIO_IMAGE && d_n == DBG_CMD_AUDIO_NARGS && b == DBG_CMD_AUDIO &&
			   d_arg[1] <= DBG_AUDIO_MAX &&
			   (d_arg[1] == DBG_AUDIO_STORE || d_arg[1] >= DBG_AUDIO_VOL ||
			    d_arg[2] <= DBG_AUDIO_ON ||
			    (INT1_LINE_IN && d_arg[1] == DBG_AUDIO_GEN &&
			     d_arg[2] == DBG_AUDIO_LINE_IN)) &&
			   !k_safe) {
			/* C5 48 o v: audio registers, EDID, output (svc/svc_audio_dbg.c) */
			ok = 1u;
		} else if (INT1_LED_IMAGE && d_n == DBG_CMD_LED_SET_NARGS && b == DBG_CMD_LED_SET &&
			   d_arg[1] <= DBG_LED_SET_MAX && !k_safe) {
			/* C5 45 o v: an LED menu row (svc/svc_set.c checks v) */
			ok = 1u;
		} else if (INT1_IR_IMAGE && d_n == DBG_CMD_IR_NARGS && b == DBG_CMD_IR &&
			   d_arg[1] <= DBG_IR_MAX && !k_safe) {
			/* C5 46 o v: infrared decoder, fed codes (svc/svc_ir.c checks v) */
			ok = 1u;
		} else if (INT1_CEC_IMAGE && d_n == DBG_CMD_CEC_NARGS && b == DBG_CMD_CEC &&
			   d_arg[1] <= DBG_CEC_MAX && !k_safe) {
			/* C5 47 o v: HDMI CEC driver (svc/svc_cec.c checks v) */
			ok = 1u;
		} else if (INT1_CORE_IMAGE && d_n == DBG_CMD_CORE_TEST_NARGS &&
			   b == DBG_CMD_CORE_TEST && d_arg[1] != 0u && d_arg[1] <= DBG_CORE_T_MAX &&
			   d_arg[2] <= DBG_CORE_A_MAX && !k_safe) {
			/*
			 * C5 41 t a: 8051 core test, not in every image (spec/core_test.md); the
			 * test's own range of a is checked in main (ip/core/core_test_dbg.c)
			 */
			ok = 1u;
		} else if (d_n == DBG_CMD_SLAVE_PAUSE_NARGS && b == DBG_CMD_SLAVE_PAUSE &&
			   d_arg[1] != 0u) {
			ok = 1u;
		} else if (d_n == DBG_CMD_PNL_BG_NARGS && b == DBG_CMD_PNL_BG) {
			/* C5 10 r g b: refused while the DPLL is down */
			ok = k_dclk_up ? 1u : 0u;
		} else if (d_n == DBG_CMD_PNL_HOLD_NARGS && b == DBG_CMD_PNL_HOLD &&
			   d_arg[1] == DBG_PNL_HOLD_OFF) {
			/* C5 11 00: refused in GA_DOWN and with E_CLK */
			ok = (n != PS_GA_DOWN && !k_pnl_eclk) ? 1u : 0u;
		} else if (d_n == DBG_CMD_PNL_HOLD_NARGS && b == DBG_CMD_PNL_HOLD &&
			   d_arg[1] == DBG_PNL_HOLD_RELEASE) {
			/*
			 * C5 11 01: refused in GA_DOWN (an open breadcrumb of
			 * E_GA_STALE is closed first, below, so the next boot runs
			 * the group-A power-up again), in POWERING_OFF and with E_CLK
			 */
			ok = (n != PS_GA_DOWN && n != PS_POWERING_OFF && !k_pnl_eclk) ? 1u : 0u;
		} else if (d_n == DBG_CMD_PNL_RETRAIN_NARGS && b == DBG_CMD_PNL_RETRAIN) {
			/* C5 12: only while VIDEO or LIT */
			ok = (n == PS_LIT || n == PS_VIDEO) ? 1u : 0u;
		} else if (int1_bl_pwm_test(b)) {
			ok = 1u;
		} else if (int1_lab_test(b, n, g)) {
			ok = 1u;
		} else if (int1_dp_test(b)) {
			/* C5 40 s: input select (DP builds, kernel/int1_dp.h) */
			ok = 1u;
		} else if (int1_efuse_test(b)) {
			/* C5 4C t a, C5 4E s: eFuse dump, SSC sampler (kernel/int1_efuse.h) */
			ok = 1u;
		}
		/* safe mode: only reset (03) and the record clears (06, 07) */
		if (k_safe && b != DBG_CMD_RESET && b != DBG_CMD_BOOTREC_CLEAR &&
		    b != DBG_CMD_CRASHREC_CLEAR)
			ok = 0u;
		/*
		 * the main loop runs a C5: refused while 80 01 holds it or while an
		 * earlier C5 has not run yet, so no command waits unseen and none
		 * replaces another (QUESTIONS Q26)
		 */
		if (k_dbg_hold || k_dbg_req != 0u || k_pnl_req != 0u) {
			ok = 0u;
		} else if (d_n == DBG_CMD_PNL_HOLD_NARGS && b == DBG_CMD_PNL_HOLD &&
			   d_arg[1] == DBG_PNL_HOLD_RELEASE && n == PS_GA_DOWN && k_pnl_stale &&
			   !k_safe) {
			/*
			 * C5 11 01 in GA_DOWN with E_GA_STALE (debug_panel.md):
			 * refused, but the group-A breadcrumb is closed (open count 0,
			 * check byte), so the next boot runs the group-A power-up again. RAM only
			 * (rule M1A.ISR)
			 */
			ga_bc[1] = 0x00u;
			ga_bc[2] = (uint8_t)(GA_BC_KEY ^ GA_BC_MAGIC);
		}
		if (ok && !int1_lab_post(b) && !int1_dp_post(b) && !int1_efuse_post(b)) {
			if (!DBG_CMD_TO_DEBUG(b)) {
				k_pnl_arg1 = d_arg[1];
				k_pnl_arg2 = d_arg[2];
				k_pnl_arg3 = d_arg[3];
				k_pnl_req = b;
				K_RAW_POST(K_RAW_PNL);
			} else {
				k_dbg_arg = d_arg[1];
				k_dbg_arg2 = d_arg[2];
				k_dbg_req = b;
				K_RAW_POST(K_RAW_DBG);
			}
		}
	}
	return ok != 0u;
}

#endif /* SILMA_KERNEL_INT1_DBG_H */
