// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the DEBUG part of the INT1 handler (kernel/int1_dbg.h): the C5 argument ranges the
 * handler accepts and posts to the debug service. The handler's shared state (kernel/kshared.h)
 * and its command codes (kernel/isr_exint1.c) are plain variables and copies here; the target
 * compiler's bit and fixed-address storage does not exist on the host.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define SILMA_DEBUG 1 /* before every header: lib/study_image.h reads it */
#if !(defined(SILMA_DP) && SILMA_DP)
#define SILMA_IR  1 /* the one of the two builds with the remote and CEC (lib/remote_image.h) */
#define SILMA_CEC 1
#endif

#include "port/compiler.h"
#include "lib/records.h"
#include "svc/svc.h"
#include "tests/host/expect.h"

#ifndef SILMA_DP
#define SILMA_DP 0 /* the Makefile builds this test without and with the DP build's part */
#endif

/* C5 41 and C5 49: not in a DP image, nor in one with the image updater (third build, SILMA_UPD) */
#ifdef SILMA_UPD
#define HAS_STUDY false
#define TEST_NAME "test_int1_dbg_upd"
#else
#define HAS_STUDY (!SILMA_DP)
#define TEST_NAME (SILMA_DP ? "test_int1_dbg_dp" : "test_int1_dbg")
#endif

#define EXPECT_EQ(a, b) EXPECT((a) == (b), "%s == %s", #a, #b)

/* the handler's command codes and gate bits (kernel/isr_exint1.c, protocol v1) */
#define CMD_POKE 0x3Bu
#define CMD_HOLD 0x80u
#define CMD_TEST 0xC5u
#define ARGS_MAX 16u
#define XBYTE(a) xmem[(a)]

/*
 * the shared state of kernel/kshared.h the hook reads and writes: not static, as the hook is a
 * plain C99 inline function. No gate compares these copies with kernel/kshared.h: a changed
 * type or a new field there must be made here by hand
 */
uint8_t xmem[0x10000];
uint8_t d_cmd;
uint8_t d_n;
uint8_t d_arg[ARGS_MAX];
uint8_t k_raw;
uint8_t k_dbg_req;
uint8_t k_dbg_arg;
uint8_t k_dbg_arg2;
bool k_dbg_hold;
uint8_t k_pnl_req;
uint8_t k_pnl_arg1;
uint8_t k_pnl_arg2;
uint8_t k_pnl_arg3;
bool k_safe;
bool k_dclk_up;
bool k_pnl_eclk;
bool k_pnl_stale;
uint8_t k_pnl_state;
uint8_t ga_bc[3];
#if SILMA_DP
uint8_t k_in_req; /* the DP build's input select hand-over */
#endif
#define K_RAW_DBG     0x01u
#define K_RAW_PNL     0x02u
#define K_RAW_POST(m) ((void)(k_raw |= (uint8_t)(m)))

/* a poke allowlist of one entry no address is inside (dbg_tables.h is generated per build) */
#define POKE_ENTRIES    1u
#define POKE_ENTRY_SIZE 6u
const uint8_t poke_tab[POKE_ENTRIES * POKE_ENTRY_SIZE] = {
	0xFFu, 0xFFu, 0x00u, 0x00u, 0x00u, 0x00u
};

#include "kernel/int1.h"
#include "tests/host/int1_dbg_host.h"

/* C5 b a1 a2 through the hook; true when accepted, the debug request cleared again */
static bool c5(uint8_t b, uint8_t a1, uint8_t a2, uint8_t nargs)
{
	bool ok;

	d_cmd = CMD_TEST;
	d_n = nargs;
	d_arg[0] = b;
	d_arg[1] = a1;
	d_arg[2] = a2;
	ok = int1_dbg_cmd(0u);
	if (ok)
		EXPECT(k_dbg_req == b && k_dbg_arg == a1 && k_dbg_arg2 == a2,
		       "C5 %02X %02X %02X posted", b, a1, a2);
	k_dbg_req = 0u;
	k_raw = 0u;
	return ok;
}

/*
 * C5 0E r e: every svc_osd_redraw_edit() mode passes the INT1 handler (the compact card mode 02 was
 * refused there while svc_osd and its host test took it), the next code is refused
 */
static void test_osd_edit_modes(void)
{
	uint8_t e;

	for (e = 0u; e < SVC_OSD_EDIT_MODES; e++)
		EXPECT(c5(DBG_CMD_OSD_EDIT, 1u, e, DBG_CMD_OSD_EDIT_NARGS),
		       "C5 0E 01 %02X accepted", e);
	EXPECT(!c5(DBG_CMD_OSD_EDIT, 1u, SVC_OSD_EDIT_MODES, DBG_CMD_OSD_EDIT_NARGS),
	       "next mode refused");
	EXPECT(!c5(DBG_CMD_OSD_EDIT, 1u, DBG_OSD_ON, 2u), "short command refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_OSD_EDIT, 1u, DBG_OSD_COMPACT, DBG_CMD_OSD_EDIT_NARGS),
	       "safe mode refused");
	k_safe = false;
	k_dbg_req = DBG_CMD_OSD_VALUE; /* an earlier C5 not run yet */
	d_cmd = CMD_TEST;
	d_n = DBG_CMD_OSD_EDIT_NARGS;
	d_arg[0] = DBG_CMD_OSD_EDIT;
	d_arg[1] = 1u;
	d_arg[2] = DBG_OSD_COMPACT;
	EXPECT(!int1_dbg_cmd(0u), "refused while a request waits");
	EXPECT_EQ(k_dbg_req, DBG_CMD_OSD_VALUE);
	k_dbg_req = 0u;
}

/* the other OSD commands keep their ranges */
static void test_osd_ranges(void)
{
	EXPECT(c5(DBG_CMD_OSD, DBG_OSD_ON, 0u, DBG_CMD_OSD_NARGS), "C5 09 01");
	EXPECT(!c5(DBG_CMD_OSD, DBG_OSD_ON + 1u, 0u, DBG_CMD_OSD_NARGS), "C5 09 02 refused");
	EXPECT(c5(DBG_CMD_OSD_PAGE, DBG_OSD_PAGE_MAX, 0u, DBG_CMD_OSD_PAGE_NARGS), "C5 0B max");
	EXPECT(!c5(DBG_CMD_OSD_PAGE, DBG_OSD_PAGE_MAX + 1u, 0u, DBG_CMD_OSD_PAGE_NARGS),
	       "C5 0B max+1");
	EXPECT(c5(DBG_CMD_OSD_VALUE, 1u, 0x20u, DBG_CMD_OSD_VALUE_NARGS), "C5 0C r v");
	EXPECT(c5(DBG_CMD_OSD_BLEND, DBG_OSD_BLEND_MAX, 0u, DBG_CMD_OSD_BLEND_NARGS), "C5 0D max");
	EXPECT(!c5(DBG_CMD_OSD_BLEND, DBG_OSD_BLEND_MAX + 1u, 0u, DBG_CMD_OSD_BLEND_NARGS),
	       "C5 0D max+1");
	/* design:aspect: C5 42 a takes every setting id, nothing above, never as a 1-byte command
	 */
	EXPECT(c5(DBG_CMD_DISP_ASPECT, DBG_DISP_ASPECT_COUNT - 1u, 0u, DBG_CMD_DISP_ASPECT_NARGS),
	       "C5 42 last setting");
	EXPECT(!c5(DBG_CMD_DISP_ASPECT, DBG_DISP_ASPECT_COUNT, 0u, DBG_CMD_DISP_ASPECT_NARGS),
	       "C5 42 count refused");
	EXPECT(!c5(DBG_CMD_DISP_ASPECT, 0u, 0u, 1u), "C5 42 without its argument refused");
	/* design:range: C5 4A m takes auto, limited and full, nothing above, never as 1 byte */
	EXPECT(c5(DBG_CMD_RANGE, DBG_RANGE_AUTO, 0u, DBG_CMD_RANGE_NARGS), "C5 4A auto");
	EXPECT(c5(DBG_CMD_RANGE, DBG_RANGE_MAX, 0u, DBG_CMD_RANGE_NARGS), "C5 4A max");
	EXPECT(!c5(DBG_CMD_RANGE, DBG_RANGE_MAX + 1u, 0u, DBG_CMD_RANGE_NARGS), "C5 4A max+1");
	EXPECT(!c5(DBG_CMD_RANGE, 0u, 0u, 1u), "C5 4A without its argument refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_RANGE, DBG_RANGE_FULL, 0u, DBG_CMD_RANGE_NARGS),
	       "C5 4A safe mode refused");
	k_safe = false;
	/* design:dither: C5 4B m takes on and off, nothing above, never as 1 byte */
	EXPECT(c5(DBG_CMD_DITHER, DBG_DITHER_ON, 0u, DBG_CMD_DITHER_NARGS), "C5 4B on");
	EXPECT(c5(DBG_CMD_DITHER, DBG_DITHER_OFF, 0u, DBG_CMD_DITHER_NARGS), "C5 4B off");
	EXPECT(!c5(DBG_CMD_DITHER, DBG_DITHER_MAX + 1u, 0u, DBG_CMD_DITHER_NARGS), "C5 4B max+1");
	EXPECT(!c5(DBG_CMD_DITHER, 0u, 0u, 1u), "C5 4B without its argument refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_DITHER, DBG_DITHER_OFF, 0u, DBG_CMD_DITHER_NARGS),
	       "C5 4B safe mode refused");
	k_safe = false;
	EXPECT_EQ(k_raw, 0u);
	EXPECT_EQ(k_pnl_req + k_pnl_arg1 + k_pnl_arg2 + k_pnl_arg3 + ga_bc[0], 0u);
	EXPECT_EQ((unsigned int)(k_dclk_up || k_pnl_eclk || k_pnl_stale || k_dbg_hold ||
				 k_pnl_state != 0u),
		  0u);
}

/*
 * C5 18-1D: every OSD poke of the bench tests passes the INT1 handler with its argument count
 * (C5 1D was in the debug service but not in this handler: every OSD_WLEVEL of two bench runs
 * on 2026-12-15 was refused), and none in safe mode
 */
static void test_osd_pokes(void)
{
	static const uint8_t pokes[][2] = {
		{ DBG_CMD_OSD_WPTR, DBG_CMD_OSD_WPTR_NARGS },
		{ DBG_CMD_OSD_WSTAGE, DBG_CMD_OSD_WSTAGE_NARGS },
		{ DBG_CMD_OSD_WPUT, DBG_CMD_OSD_WPUT_NARGS },
		{ DBG_CMD_OSD_WREG, DBG_CMD_OSD_WREG_NARGS },
		{ DBG_CMD_OSD_WLUT, DBG_CMD_OSD_WLUT_NARGS },
		{ DBG_CMD_OSD_WLEVEL, DBG_CMD_OSD_WLEVEL_NARGS },
		{ DBG_CMD_OSD_FADE_MS, DBG_CMD_OSD_FADE_MS_NARGS },
		{ DBG_CMD_OSD_SRAM_RD, DBG_CMD_OSD_SRAM_RD_NARGS },
	};
	uint8_t i;

	for (i = 0u; i < (uint8_t)ARRAY_LEN(pokes); i++) {
		EXPECT(c5(pokes[i][0], 0x26u, 1u, pokes[i][1]), "C5 %02X accepted", pokes[i][0]);
		k_safe = true;
		EXPECT(!c5(pokes[i][0], 0x26u, 1u, pokes[i][1]), "C5 %02X safe mode refused",
		       pokes[i][0]);
		k_safe = false;
	}
}

/* C5 1F e: the key events KEV_MENU .. KEV_POWER pass, KEV_NONE and safe mode not */
static void test_menu_key(void)
{
	uint8_t e;

	for (e = 1u; e <= DBG_MENU_KEY_MAX; e++) {
		/* c5() checks that the debug service got it */
		EXPECT(c5(DBG_CMD_MENU_KEY, e, 0u, DBG_CMD_MENU_KEY_NARGS), "C5 1F %02X accepted",
		       e);
	}
	EXPECT(!c5(DBG_CMD_MENU_KEY, 0u, 0u, DBG_CMD_MENU_KEY_NARGS), "%s", "C5 1F 00 refused");
	EXPECT(!c5(DBG_CMD_MENU_KEY, DBG_MENU_KEY_MAX + 1u, 0u, DBG_CMD_MENU_KEY_NARGS), "%s",
	       "C5 1F above the last event refused");
	EXPECT(!c5(DBG_CMD_MENU_KEY, 1u, 0u, 1u), "%s", "C5 1F without its argument refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_MENU_KEY, 1u, 0u, DBG_CMD_MENU_KEY_NARGS), "%s", "C5 1F in safe mode");
	k_safe = false;
}

/*
 * C5 49 o v (colour stage proof, design:colour): every operation up to COLOUR_MAX with its
 * argument count, a higher one refused, the one-byte form refused (no stray arguments), none in
 * safe mode; an image without the bench studies refuses every operation
 */
static void test_colour(void)
{
	uint8_t o;

	for (o = DBG_COLOUR_OFF; o <= DBG_COLOUR_MAX; o++)
		EXPECT(c5(DBG_CMD_COLOUR, o, 0x80u, DBG_CMD_COLOUR_NARGS) == HAS_STUDY,
		       "C5 49 %02X", o);
	EXPECT(!c5(DBG_CMD_COLOUR, DBG_COLOUR_MAX + 1u, 0u, DBG_CMD_COLOUR_NARGS),
	       "C5 49 above max refused");
	EXPECT(!c5(DBG_CMD_COLOUR, 0u, 0u, 1u), "C5 49 without arguments refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_COLOUR, DBG_COLOUR_OFF, 0u, DBG_CMD_COLOUR_NARGS),
	       "C5 49 safe mode refused");
	k_safe = false;
}

/* C5 40 s through the hook: true when accepted (posted as k_in_req = s + 1, not to a service) */
static bool c5_input(uint8_t s, uint8_t nargs)
{
	d_cmd = CMD_TEST;
	d_n = nargs;
	d_arg[0] = DBG_CMD_INPUT_SEL;
	d_arg[1] = s;
	d_arg[2] = 0u;
	return int1_dbg_cmd(0u);
}

/*
 * C5 40 s (input select): DP builds take AUTO / HDMI / DP once no earlier select waits and hand it
 * over in k_in_req; every other build refuses it
 */
static void test_input_sel(void)
{
#if SILMA_DP
	uint8_t s;

	for (s = DBG_INPUT_AUTO; s <= DBG_INPUT_DP; s++) {
		k_in_req = 0u;
		EXPECT(c5_input(s, DBG_CMD_INPUT_SEL_NARGS) && k_in_req == (uint8_t)(s + 1u) &&
			       k_dbg_req == 0u && k_pnl_req == 0u && k_raw == 0u,
		       "C5 40 %02X handed over", s);
	}
	EXPECT(!c5_input(DBG_INPUT_HDMI, DBG_CMD_INPUT_SEL_NARGS) &&
		       k_in_req == (uint8_t)(DBG_INPUT_DP + 1u),
	       "%s", "C5 40 refused while an earlier select waits");
	k_in_req = 0u;
	EXPECT(!c5_input(DBG_INPUT_DP + 1u, DBG_CMD_INPUT_SEL_NARGS) && k_in_req == 0u, "%s",
	       "C5 40 03 refused");
	EXPECT(!c5_input(DBG_INPUT_HDMI, DBG_CMD_INPUT_SEL_NARGS + 1u) && k_in_req == 0u, "%s",
	       "C5 40 with a wrong count refused");
	k_safe = true;
	EXPECT(!c5_input(DBG_INPUT_HDMI, DBG_CMD_INPUT_SEL_NARGS) && k_in_req == 0u, "%s",
	       "C5 40 refused in safe mode");
	k_safe = false;
	k_dbg_hold = true;
	EXPECT(!c5_input(DBG_INPUT_HDMI, DBG_CMD_INPUT_SEL_NARGS) && k_in_req == 0u, "%s",
	       "C5 40 refused while 80 01 holds the main loop");
	k_dbg_hold = false;
#else
	EXPECT(!c5_input(DBG_INPUT_HDMI, DBG_CMD_INPUT_SEL_NARGS) && k_dbg_req == 0u &&
		       k_pnl_req == 0u,
	       "%s", "C5 40 refused without the DP receiver");
#endif
}

/*
 * C5 4C t a (eFuse dump, BL-159): both address types with any start address pass and reach the
 * debug service; a higher type, a short command, safe mode and a waiting command are refused; a
 * DP image has no eFuse dump (no XDATA room): every form refused
 */
static void test_efuse_dump(void)
{
	EXPECT(c5(DBG_CMD_EFUSE_DUMP, DBG_EFUSE_TYPE1, 0x1Au, DBG_CMD_EFUSE_DUMP_NARGS) ==
		       !SILMA_DP,
	       "%s", "C5 4C 01 1A accepted (refused in DP images)");
	EXPECT(c5(DBG_CMD_EFUSE_DUMP, DBG_EFUSE_TYPE0, 0xF0u, DBG_CMD_EFUSE_DUMP_NARGS) ==
		       !SILMA_DP,
	       "%s", "C5 4C 00 F0 accepted (refused in DP images)");
	EXPECT(!c5(DBG_CMD_EFUSE_DUMP, DBG_EFUSE_TYPE1 + 1u, 0u, DBG_CMD_EFUSE_DUMP_NARGS), "%s",
	       "C5 4C 02 refused");
	EXPECT(!c5(DBG_CMD_EFUSE_DUMP, DBG_EFUSE_TYPE1, 0u, 2u), "%s",
	       "C5 4C without the address refused");
	EXPECT(!c5(DBG_CMD_EFUSE_DUMP, DBG_EFUSE_TYPE1, 0u, 1u), "%s",
	       "C5 4C without arguments refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_EFUSE_DUMP, DBG_EFUSE_TYPE1, 0u, DBG_CMD_EFUSE_DUMP_NARGS), "%s",
	       "C5 4C in safe mode refused");
	k_safe = false;
	k_dbg_hold = true;
	EXPECT(!c5(DBG_CMD_EFUSE_DUMP, DBG_EFUSE_TYPE1, 0u, DBG_CMD_EFUSE_DUMP_NARGS) &&
		       k_pnl_req == 0u,
	       "%s", "C5 4C under 80 01 refused");
	k_dbg_hold = false;
}

/*
 * C5 4E s (spread spectrum sampler, BL-178): both sources pass and reach the debug service; a
 * higher source, a wrong count and safe mode are refused; a DP image refuses every form
 */
static void test_ssc_sample(void)
{
	EXPECT(c5(DBG_CMD_SSC_SAMPLE, DBG_SSC_TX, 0u, DBG_CMD_SSC_SAMPLE_NARGS) == !SILMA_DP, "%s",
	       "C5 4E 00 accepted (refused in DP images)");
	EXPECT(c5(DBG_CMD_SSC_SAMPLE, DBG_SSC_DPLL, 0u, DBG_CMD_SSC_SAMPLE_NARGS) == !SILMA_DP,
	       "%s", "C5 4E 01 accepted (refused in DP images)");
	EXPECT(!c5(DBG_CMD_SSC_SAMPLE, DBG_SSC_DPLL + 1u, 0u, DBG_CMD_SSC_SAMPLE_NARGS), "%s",
	       "C5 4E 02 refused");
	EXPECT(!c5(DBG_CMD_SSC_SAMPLE, 0u, 0u, 1u), "%s", "C5 4E without its argument refused");
	EXPECT(!c5(DBG_CMD_SSC_SAMPLE, 0u, 0u, 3u), "%s", "C5 4E 00 00 refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_SSC_SAMPLE, DBG_SSC_TX, 0u, DBG_CMD_SSC_SAMPLE_NARGS), "%s",
	       "C5 4E in safe mode refused");
	k_safe = false;
}

/*
 * C5 41 t a (8051 core test, BL-145): every t from 1 to CORE_T_MAX with any a up to CORE_A_MAX
 * reaches the debug service (main checks the test's own range); t = 0, t = 9 (stop mode), a
 * higher a, the one-byte and two-byte forms and safe mode are refused; an image without
 * the bench studies refuses every form
 */
static void test_core_test(void)
{
	uint8_t t;

	for (t = 1u; t <= DBG_CORE_T_MAX; t++)
		EXPECT(c5(DBG_CMD_CORE_TEST, t, DBG_CORE_A_MAX, DBG_CMD_CORE_TEST_NARGS) ==
			       HAS_STUDY,
		       "C5 41 %02X 0C accepted (refused without the studies)", t);
	EXPECT(!c5(DBG_CMD_CORE_TEST, 0u, 0u, DBG_CMD_CORE_TEST_NARGS), "%s", "C5 41 00 refused");
	EXPECT(!c5(DBG_CMD_CORE_TEST, DBG_CORE_T_MAX + 1u, 0u, DBG_CMD_CORE_TEST_NARGS), "%s",
	       "C5 41 09 (stop mode) refused");
	EXPECT(!c5(DBG_CMD_CORE_TEST, 1u, DBG_CORE_A_MAX + 1u, DBG_CMD_CORE_TEST_NARGS), "%s",
	       "C5 41 01 0D refused");
	EXPECT(!c5(DBG_CMD_CORE_TEST, 1u, 0u, 2u), "%s", "C5 41 without a refused");
	EXPECT(!c5(DBG_CMD_CORE_TEST, 0u, 0u, 1u), "%s", "C5 41 without arguments refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_CORE_TEST, 1u, 0u, DBG_CMD_CORE_TEST_NARGS), "%s",
	       "C5 41 in safe mode refused");
	k_safe = false;
}

/*
 * C5 48 o v (audio registers, EDID with audio, output, setting): the packet store takes any
 * address, volume, peak detector and setting any value, the other operations 0 or 1; an operation
 * above AUDIO_MAX, a wrong count and safe mode are refused. The generator operation takes the
 * line-in as well, on a board that has one. The same in a DP image
 */
static void test_audio_cmd(void)
{
	uint8_t o;

	for (o = 0u; o <= DBG_AUDIO_MAX; o++) {
		EXPECT(c5(DBG_CMD_AUDIO, o, 0u, DBG_CMD_AUDIO_NARGS), "C5 48 %02X 00 accepted", o);
		EXPECT(c5(DBG_CMD_AUDIO, o, DBG_AUDIO_ON, DBG_CMD_AUDIO_NARGS),
		       "C5 48 %02X 01 accepted", o);
		EXPECT(c5(DBG_CMD_AUDIO, o, 0xF0u, DBG_CMD_AUDIO_NARGS) ==
			       (o == DBG_AUDIO_STORE || o == DBG_AUDIO_VOL || o == DBG_AUDIO_PEAK ||
				o == DBG_AUDIO_SET),
		       "C5 48 %02X F0: only packet store, volume, peak and setting take it", o);
		EXPECT(!c5(DBG_CMD_AUDIO, o, 0u, 2u), "C5 48 %02X without v refused", o);
	}
	for (o = 0u; o < DBG_AUDIO_STORE; o++)
		EXPECT(!c5(DBG_CMD_AUDIO, o, DBG_AUDIO_LINE_IN, DBG_CMD_AUDIO_NARGS),
		       "C5 48 %02X 02 refused", o);
	EXPECT(c5(DBG_CMD_AUDIO, DBG_AUDIO_GEN, DBG_AUDIO_LINE_IN, DBG_CMD_AUDIO_NARGS) ==
		       (INT1_LINE_IN != 0),
	       "%s", "C5 48 05 02: the line-in of a board that has one");
	EXPECT(!c5(DBG_CMD_AUDIO, DBG_AUDIO_GEN, DBG_AUDIO_LINE_IN + 1u, DBG_CMD_AUDIO_NARGS), "%s",
	       "C5 48 05 03 refused");
	EXPECT(!c5(DBG_CMD_AUDIO, DBG_AUDIO_MAX + 1u, 0u, DBG_CMD_AUDIO_NARGS), "%s",
	       "C5 48 09 refused");
	EXPECT(!c5(DBG_CMD_AUDIO, 0u, 0u, 1u), "%s", "C5 48 without arguments refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_AUDIO, DBG_AUDIO_LOOK, 0u, DBG_CMD_AUDIO_NARGS), "%s",
	       "C5 48 in safe mode refused");
	k_safe = false;
}

/*
 * C5 46 o v (infrared remote): every operation with any v (the service checks it); an operation
 * above IR_MAX, a wrong count and safe mode are refused; a DP image refuses every form
 */
static void test_ir_cmd(void)
{
	uint8_t o;

	for (o = 0u; o <= DBG_IR_MAX; o++) {
		EXPECT(c5(DBG_CMD_IR, o, 0x18u, DBG_CMD_IR_NARGS) == !SILMA_DP,
		       "C5 46 %02X 18 accepted (refused in DP images)", o);
		EXPECT(!c5(DBG_CMD_IR, o, 0u, 2u), "C5 46 %02X without v refused", o);
	}
	EXPECT(!c5(DBG_CMD_IR, DBG_IR_MAX + 1u, 0u, DBG_CMD_IR_NARGS), "%s", "C5 46 05 refused");
	EXPECT(!c5(DBG_CMD_IR, 0u, 0u, 1u), "%s", "C5 46 without arguments refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_IR, DBG_IR_CODE, 0x18u, DBG_CMD_IR_NARGS), "%s",
	       "C5 46 in safe mode refused");
	k_safe = false;
}

/*
 * C5 47 o v (HDMI CEC): operations 0 to CEC_MAX with any v (svc/svc_cec.c checks it); a higher
 * operation, a wrong count and safe mode are refused; a DP image refuses every form
 */
static void test_cec_cmd(void)
{
	uint8_t o;

	for (o = 0u; o <= DBG_CEC_MAX; o++) {
		EXPECT(c5(DBG_CMD_CEC, o, 0xFFu, DBG_CMD_CEC_NARGS) == !SILMA_DP,
		       "C5 47 %02X FF accepted (refused in DP images)", o);
		EXPECT(!c5(DBG_CMD_CEC, o, 0u, 2u), "C5 47 %02X without v refused", o);
	}
	EXPECT(!c5(DBG_CMD_CEC, DBG_CEC_MAX + 1u, 0u, DBG_CMD_CEC_NARGS), "%s", "C5 47 06 refused");
	EXPECT(!c5(DBG_CMD_CEC, 0u, 0u, 1u), "%s", "C5 47 without arguments refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_CEC, DBG_CEC_SEND, 1u, DBG_CMD_CEC_NARGS), "%s",
	       "C5 47 in safe mode refused");
	k_safe = false;
}

/*
 * C5 45 o v (LED menu rows): every row with any choice (the store checks it); a row above
 * LED_SET_MAX, a wrong count and safe mode are refused; a DP image refuses every form
 */
static void test_led_set(void)
{
	uint8_t o;

	for (o = 0u; o <= DBG_LED_SET_MAX; o++) {
		EXPECT(c5(DBG_CMD_LED_SET, o, 0u, DBG_CMD_LED_SET_NARGS) == !SILMA_DP,
		       "C5 45 %02X 00 accepted (refused in DP images)", o);
		EXPECT(!c5(DBG_CMD_LED_SET, o, 0u, 2u), "C5 45 %02X without v refused", o);
	}
	EXPECT(!c5(DBG_CMD_LED_SET, DBG_LED_SET_MAX + 1u, 0u, DBG_CMD_LED_SET_NARGS), "%s",
	       "C5 45 0B refused");
	EXPECT(!c5(DBG_CMD_LED_SET, 0u, 0u, 1u), "%s", "C5 45 without arguments refused");
	k_safe = true;
	EXPECT(!c5(DBG_CMD_LED_SET, 0u, 0u, DBG_CMD_LED_SET_NARGS), "%s",
	       "C5 45 in safe mode refused");
	k_safe = false;
}

int main(void)
{
	test_menu_key();
	test_osd_edit_modes();
	test_osd_ranges();
	test_osd_pokes();
	test_input_sel();
	test_colour();
	test_efuse_dump();
	test_ssc_sample();
	test_core_test();
	test_audio_cmd();
	test_led_set();
	test_ir_cmd();
	test_cec_cmd();
	return expect_summary(TEST_NAME);
}
