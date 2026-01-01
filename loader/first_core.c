// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The tests of the core image (spec/first.md "The core image"). They run by themselves at the
 * start, because the debug slave of a first image takes no command. Every result becomes a record
 * of the log, which the host reads through 0x35. A group that ended in a reset is left out by the
 * next start: its bit is in RAM that no start clears.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/clk.h"
#include "hal/delay.h"
#include "ip/core/core_test.h"
#include "ip/core/core_test_blk.h"
#include "kernel/bootrec.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "loader/first_core.h"
#include "loader/first_input.h"
#include "loader/first_look.h"
#include "loader/first_link.h"
#include "loader/first_show.h"
#include "loader/first_block.h"

/* record numbers of the image's own steps, above every test of ip/core/core_test_dbg.c */
#define FC_T_XRAM  0x21u /* one byte a page from FC_PAGE_FIRST on: FC_RAM_* */
#define FC_T_BANK  0x22u /* a = bank */
#define FC_T_FETCH 0x23u /* the fast read of the code fetch */
#define FC_T_RUN   0x24u /* the RUN clock */

/* bytes of the results in the records of FC_T_BANK, FC_T_FETCH and FC_T_RUN */
enum {
	BK_MARK_H,
	BK_MARK_L,
	BK_PBANK,
	BK_ERRS,
	BK_SUM_H,
	BK_SUM_L,
	FC_BANK_N
};

enum {
	FT_WAS,
	FT_NOW,
	FT_ERRS,
	FC_FETCH_N
};

enum {
	RN_WAS,
	RN_BEFORE,
	RN_CTRL,
	RN_MUL,
	RN_DIV,
	RN_LOOP,
	RN_SRC,
	RN_FLASH,
	RN_MCU,
	RN_ERRS,
	RN_LOOPS_H,
	RN_LOOPS_L,
	RN_CLOCK,
	FC_RUN_N
};

/* the groups, bits of FI_CORE_DEAD */
#define FC_G_CORE  0x01u /* tests 1 to 8 on the crystal clock */
#define FC_G_XRAM  0x02u
#define FC_G_BANK  0x04u
#define FC_G_FETCH 0x08u
#define FC_G_RUN   0x10u /* until the image ran FC_RUN_OK_MS on that clock */
#define FC_G_AGAIN 0x20u /* some of the tests once more on the RUN clock */
#define FC_G_LOOK  0x40u /* the panel look (loader/first_look.c) */

/*
 * the group under way and the dead ones, in RAM that neither crt0 nor the linker touches.
 * Valid when the build id is this build's and the check byte fits, so a new image starts afresh
 */
#define FC_CRUMB_AT   0xD8F0u
#define FC_CR_NOW     4u /* after the build id */
#define FC_CR_DEAD    5u
#define FC_CR_CHECK   6u
#define FC_CR_LEN     7u
#define FC_CR_CHECK_V 0xA5u /* a cleared or erased crumb is not valid */
static volatile uint8_t XDATA __at(FC_CRUMB_AT) fc_crumb[FC_CR_LEN];

/* the export block of the core test: also the place where this file's own steps put their result */
static volatile uint8_t XDATA __at(X_CORE_TEST) fc_blk[CORE_TEST_SIZE];
#define FC_RES(i) fc_blk[CORE_TEST_RES + (i)]

/*
 * room for every record of one start, about 1300 bytes, 400 of the panel look, 400 of
 * the link look; the input look has no core test and 800 bytes in all, the show look 700 more
 */
#if FIRST_SHOW_IMAGE
#define FC_LOG_SIZE 1664u
#elif FIRST_LINK_IMAGE
#define FC_LOG_SIZE 2432u
#elif FIRST_LOOK_IMAGE
#define FC_LOG_SIZE 2048u
#elif FIRST_INPUT_IMAGE
#define FC_LOG_SIZE 1024u
#else
#define FC_LOG_SIZE 1600u
#endif
uint8_t XDATA first_core_log[FC_LOG_SIZE]; /* named in the manifest of the image */
static uint16_t XDATA fc_log_n;

/* the code pages every bank holds (tools/first_pack.py copy_end), their sums in bank 0 */
#if FIRST_SHOW_IMAGE
#define FC_CODE_PAGES 0xA0u /* as far as the code goes */
#elif FIRST_INPUT_IMAGE
#define FC_CODE_PAGES 0x70u /* as far as the code goes */
#else
#define FC_CODE_PAGES 0x60u /* as far as the code goes */
#endif
#define FC_BANKS 8u /* 512 KB of code, as the RL6492 images */
static uint16_t XDATA fc_ref[FC_CODE_PAGES];
static uint16_t XDATA fc_sum;
static uint8_t XDATA fc_errs;
static uint8_t XDATA fc_soak_bank;
static uint8_t XDATA fc_soak_page;
static uint16_t XDATA fc_run_from;

/* one code page a turn: under 1 ms on the crystal clock, 0.2 ms on the RUN clock */
#define FC_SOAK_MASK 0x03u
/* this long on the RUN clock and a later reset is not its fault */
#define FC_RUN_OK_MS 5000u
/* ticks in another bank, so the tick handler runs there */
#define FC_STAY_MS 3u
/* the PLL's waits in ticks: more than the 150 us and 1 ms of seq/clock_run.tsv */
#define FC_PLL_MS 3u

/*
 * the end of the XRAM: known RAM up to F6FF, then up to the last byte below the MCU
 * registers. The linker's variables end below the first page (tests/host/test_first.py)
 */
#define FC_PAGE_FIRST 0xF4u
#define FC_PAGE_LAST  0xFCu
#define FC_PAGE_AT    0x80u /* the byte of the page */
#define FC_RAM_HOLDS  0x01u /* the complement read back */
#define FC_RAM_BACK   0x02u /* the old value read back */
#define FC_RAM_ALIAS  0x04u /* the byte 8 KB below changed with it */
#define FC_RAM_SIZE   0x20u /* in pages: 8 KB */

static void fc_ticks(uint8_t n)
{
	uint16_t t = k_now16();

	k_checkin = 1;
	while ((uint16_t)(k_now16() - t) <= n)
		;
}

/* ---- the crumb */
static void fc_crumb_put(uint8_t now, uint8_t dead)
{
	fc_crumb[FC_CR_NOW] = now;
	fc_crumb[FC_CR_DEAD] = dead;
	fc_crumb[FC_CR_CHECK] = (uint8_t)(now ^ dead ^ FC_CR_CHECK_V);
	st_m1a[FI_CORE_NOW] = now;
	st_m1a[FI_CORE_DEAD] = dead;
}

static void fc_crumb_init(void)
{
	uint8_t i;
	uint8_t dead = (uint8_t)(fc_crumb[FC_CR_NOW] | fc_crumb[FC_CR_DEAD]);

	if (fc_crumb[FC_CR_CHECK] !=
	    (uint8_t)(fc_crumb[FC_CR_NOW] ^ fc_crumb[FC_CR_DEAD] ^ FC_CR_CHECK_V))
		dead = 0u;
	for (i = 0u; i < FC_CR_NOW; i++) {
		if (fc_crumb[i] != silma_build_id[i])
			dead = 0u;
		fc_crumb[i] = silma_build_id[i];
	}
	fc_crumb_put(0u, dead);
}

/* true: the group may run and is under way now */
static bool fc_begin(uint8_t g)
{
	k_checkin = 1;
	if ((fc_crumb[FC_CR_DEAD] & g) != 0u)
		return false;
	fc_crumb_put(g, fc_crumb[FC_CR_DEAD]);
	return true;
}

static void fc_end(void)
{
	fc_crumb_put(0u, fc_crumb[FC_CR_DEAD]);
}

/* ---- the log: t, a, state, detail, n, the header bytes, n result bytes of the export block */
static void fc_keep(void)
{
	uint8_t i;
	uint8_t end = (uint8_t)(CORE_TEST_RES + fc_blk[CORE_TEST_N]);

	k_checkin = 1;
	if (end > CORE_TEST_SIZE || fc_log_n + end > FC_LOG_SIZE)
		return;
	for (i = CORE_TEST_T; i < end; i++)
		first_core_log[fc_log_n++] = fc_blk[i];
	st_m1a[FI_CORE_LOGN] = HI8(fc_log_n);
	st_m1a[FI_CORE_LOGN + 1u] = LO8(fc_log_n);
}

#if !FIRST_INPUT_IMAGE
static void fc_test(uint8_t t, uint8_t a)
{
	k_checkin = 1;
	core_test_run(t, a);
	fc_keep();
}
#endif

/* a record of this file: the block cleared, then its head; the caller fills FC_RES */
static void fc_own(uint8_t t, uint8_t a, uint8_t n)
{
	uint8_t i;

	for (i = CORE_TEST_T; i < CORE_TEST_SIZE; i++)
		fc_blk[i] = 0u;
	fc_blk[CORE_TEST_T] = t;
	fc_blk[CORE_TEST_A] = a;
	fc_blk[CORE_TEST_STATE] = CORE_TEST_ST_DONE;
	fc_blk[CORE_TEST_N] = n;
}

#if FIRST_LOOK_IMAGE || FIRST_INPUT_IMAGE
void first_core_rec(uint8_t t, uint8_t a, uint8_t detail, const uint8_t XDATA *res, uint8_t n)
{
	uint8_t i;

	if (n > CORE_TEST_SIZE - CORE_TEST_RES)
		return;
	fc_own(t, a, n);
	fc_blk[CORE_TEST_DETAIL] = detail;
	for (i = 0u; i < n; i++)
		FC_RES(i) = res[i];
	fc_keep();
}
#endif

/* ---- the groups; the core test is not in the input look, which needs its room */
#if !FIRST_INPUT_IMAGE
static void fc_core(void)
{
	uint8_t a;

	fc_test(CORE_TEST_T_DUMP, 0u);
	fc_test(CORE_TEST_T_DUMP, CORE_TEST_DUMP_A_MAX);
	for (a = 0u; a <= CORE_TEST_ROW_SCON1; a++)
		fc_test(CORE_TEST_T_MASKS, a);
	fc_test(CORE_TEST_T_PAGE, 0u);
	fc_test(CORE_TEST_T_DPTR1, 0u);
	for (a = 0u; a <= CORE_TEST_TM_A_MAX; a++)
		fc_test(CORE_TEST_T_TIMERS, a);
	for (a = 0u; a <= CORE_TEST_ST_A_MAX; a++)
		fc_test(CORE_TEST_T_STRETCH, a);
	for (a = 0u; a <= CORE_TEST_PR_A_MAX; a++)
		fc_test(CORE_TEST_T_PRIO, a);
	fc_test(CORE_TEST_T_IDLE, CORE_TEST_ID_SINGLE);
}

/* the core test's cases that depend on the clock or on the code fetch */
static void fc_again(void)
{
	uint8_t a;

	fc_test(CORE_TEST_T_PAGE, 0u);
	fc_test(CORE_TEST_T_TIMERS, CORE_TEST_TM_MODE16);
	fc_test(CORE_TEST_T_STRETCH, 0u);
	fc_test(CORE_TEST_T_STRETCH, 1u);
	for (a = 0u; a <= CORE_TEST_PR_A_MAX; a++)
		fc_test(CORE_TEST_T_PRIO, a);
	fc_test(CORE_TEST_T_IDLE, CORE_TEST_ID_SINGLE);
}

#endif

/*
 * one XDATA byte at any address. Calls of their own: SDCC drops a read of the place it has just
 * written, volatile or not, and the test would pass on nothing
 */
static uint8_t fc_rd(uint16_t at)
{
	return *(const volatile uint8_t XDATA *)at;
}

static void fc_wr(uint16_t at, uint8_t v)
{
	*(volatile uint8_t XDATA *)at = v;
}

/*
 * does one byte of page @page hold a value, and is it the byte 8 KB below: put back at once. The
 * byte below is read between the write and the read back, so a bus that keeps its last value does
 * not look like RAM
 */
static uint8_t fc_ram_page(uint8_t page)
{
	uint16_t at = U16(page, FC_PAGE_AT);
	uint16_t below = U16((uint8_t)(page - FC_RAM_SIZE), FC_PAGE_AT);
	uint8_t was;
	uint8_t low;
	uint8_t r = 0u;

	__critical {
		was = fc_rd(at);
		low = fc_rd(below);
		fc_wr(at, (uint8_t)(was ^ U8_MAX));
		if (fc_rd(below) != low)
			r |= FC_RAM_ALIAS;
		if (fc_rd(at) == (uint8_t)(was ^ U8_MAX))
			r |= FC_RAM_HOLDS;
		fc_wr(at, was);
		(void)fc_rd(below);
		if (fc_rd(at) == was)
			r |= FC_RAM_BACK;
	}
	return r;
}

static void fc_xram(void)
{
	uint8_t p;

	fc_own(FC_T_XRAM, FC_PAGE_FIRST, FC_PAGE_LAST - FC_PAGE_FIRST + 1u);
	for (p = FC_PAGE_FIRST; p <= FC_PAGE_LAST; p++)
		FC_RES((uint8_t)(p - FC_PAGE_FIRST)) = fc_ram_page(p);
	fc_keep();
}

/* common code: it lies at the same address in every bank and reads the bank it runs in */
uint16_t first_bank_code(uint8_t page) BANKED
{
	const uint8_t CODE *p;
	uint16_t sum = 0u;
	uint8_t i = 0u;

	if (page == FIRST_BANK_STAY) {
		fc_ticks(FC_STAY_MS);
		if ((uint8_t)(first_bank_mark[0] ^ first_bank_mark[1]) != U8_MAX)
			return 0u;
		return U16(first_bank_mark[0], k_pbank);
	}
	p = (const uint8_t CODE *)U16(page, 0u);
	do {
		sum += p[i];
	} while (++i != 0u);
	return sum;
}

/* every page of a bank against bank 0: fc_sum = the sum of all, fc_errs = pages that differ */
static void fc_bank_pages(uint8_t bank)
{
	uint8_t p;
	uint16_t s;

	fc_sum = 0u;
	fc_errs = 0u;
	for (p = 0u; p < FC_CODE_PAGES; p++) {
		s = first_bank_sum(p, bank);
		fc_sum += s;
		if (s != fc_ref[p])
			fc_errs++;
		k_checkin = 1;
	}
}

static void fc_refs(void)
{
	uint8_t p;

	for (p = 0u; p < FC_CODE_PAGES; p++) {
		fc_ref[p] = first_bank_sum(p, 0u);
		k_checkin = 1;
	}
}

static void fc_banks(void)
{
	uint8_t b;
	uint16_t m;

	for (b = 0u; b < FC_BANKS; b++) {
		m = first_bank_sum(FIRST_BANK_STAY, b);
		fc_bank_pages(b);
		fc_own(FC_T_BANK, b, FC_BANK_N);
		FC_RES(BK_MARK_H) = HI8(m); /* the mark */
		FC_RES(BK_MARK_L) = LO8(m); /* the shadow while the bank was mapped */
		FC_RES(BK_PBANK) = k_pbank;
		FC_RES(BK_ERRS) = fc_errs;
		FC_RES(BK_SUM_H) = HI8(fc_sum);
		FC_RES(BK_SUM_L) = LO8(fc_sum);
		fc_keep();
	}
}

/* fast read of the code fetch (seq/clock_xtal.tsv), still on the crystal */
static void fc_fetch(void)
{
	uint8_t was = reg_rd(MCU_FLASH_READ_REG);

	reg_wr_byte(MCU_FLASH_READ, MCU_FLASH_READ_READ_MODE_FAST);
	reg_wr_byte(MCU_FLASH_READ,
		    MCU_FLASH_READ_READ_MODE_FAST | MCU_FLASH_READ_LATCH_SO_FALLING);
	fc_bank_pages(0u);
	fc_own(FC_T_FETCH, 0u, FC_FETCH_N);
	FC_RES(FT_WAS) = was;
	FC_RES(FT_NOW) = reg_rd(MCU_FLASH_READ_REG);
	FC_RES(FT_ERRS) = fc_errs;
	fc_keep();
}

/* the RUN clock, in the steps of svc/svc_clk.c (seq/clock_run.tsv) */
static bool fc_run(void)
{
	uint8_t was = reg_rd(CLK_M2PLL_CTRL_REG);
	uint8_t before;
	bool ok;

	(void)clk_pll_start();
	fc_ticks(FC_PLL_MS);
	clk_pll_wd_pulse();
	fc_ticks(FC_PLL_MS);
	before = reg_rd(CLK_M2PLL_CTRL_REG);
	ok = clk_pll_run();
	if (ok) {
		st_blk[ST_CLOCK] = CLK_PROFILE_RUN;
		st_put16(ST_RELOAD, T2_RELOAD_RUN);
		hal_delay_cal(T2_PERIOD(T2_RELOAD_RUN));
	}
	fc_bank_pages(0u);
	fc_own(FC_T_RUN, ok ? 1u : 0u, FC_RUN_N);
	FC_RES(RN_WAS) = was;
	FC_RES(RN_BEFORE) = before;
	FC_RES(RN_CTRL) = reg_rd(CLK_M2PLL_CTRL_REG);
	FC_RES(RN_MUL) = reg_rd(CLK_M2PLL_MUL_REG);
	FC_RES(RN_DIV) = reg_rd(CLK_M2PLL_DIV_REG);
	FC_RES(RN_LOOP) = reg_rd(CLK_M2PLL_LOOP_REG);
	FC_RES(RN_SRC) = reg_rd(CLK_MCU_SRC_REG);
	FC_RES(RN_FLASH) = reg_rd(CLK_FLASH_CFG_REG);
	FC_RES(RN_MCU) = reg_rd(MCU_CLK_CTRL_REG);
	FC_RES(RN_ERRS) = fc_errs;
	FC_RES(RN_LOOPS_H) = st_blk[ST_LOOPS5];
	FC_RES(RN_LOOPS_L) = st_blk[ST_LOOPS5 + 1u];
	FC_RES(RN_CLOCK) = st_blk[ST_CLOCK];
	fc_keep();
	return ok;
}

void first_core_tests(void)
{
	st_m1a[FI_CORE_KIND] = FI_CORE_KIND_V;
	st_m1a[FI_CORE_LOG] = HI8((uint16_t)first_core_log);
	st_m1a[FI_CORE_LOG + 1u] = LO8((uint16_t)first_core_log);
	fc_crumb_init();
#if !FIRST_INPUT_IMAGE
	core_test_run(CORE_TEST_T_INIT, 0u);
	if (fc_begin(FC_G_CORE)) {
		fc_core();
		fc_end();
	}
#endif
	fc_refs();
	if (fc_begin(FC_G_XRAM)) {
		fc_xram();
		fc_end();
	}
	if (fc_begin(FC_G_BANK)) {
		fc_banks();
		fc_end();
	}
	if (fc_begin(FC_G_FETCH)) {
		fc_fetch();
		fc_end();
		/* the group RUN stays under way until first_core_pass() ends it */
		if (fc_begin(FC_G_RUN) && fc_run()) {
#if !FIRST_INPUT_IMAGE
			if (fc_begin(FC_G_AGAIN)) {
				fc_again();
				fc_begin(FC_G_RUN);
			}
#endif
#if FIRST_LOOK_IMAGE && !FIRST_SHOW_IMAGE
			if (fc_begin(FC_G_LOOK)) {
				(void)first_look();
				fc_begin(FC_G_RUN);
			} else {
				first_look_off();
			}
#endif
		} else {
			fc_end();
		}
	}
	fc_run_from = k_now16();
	st_m1a[FI_CORE_DONE] = 1u;
}

#if FIRST_SHOW_IMAGE
bool first_core_look_begin(void)
{
	return fc_begin(FC_G_LOOK);
}

void first_core_look_end(void)
{
	fc_begin(FC_G_RUN); /* first_core_pass() ends it when its time is over */
}
#endif

void first_core_pass(uint16_t now)
{
	uint8_t i;
	uint8_t bank;

	if (st_m1a[FI_CORE_DONE] == 0u) /* safe mode: no tests */
		return;
	if (fc_crumb[FC_CR_NOW] != 0u && (uint16_t)(now - fc_run_from) >= FC_RUN_OK_MS)
		fc_end();
	if ((LO8(now) & FC_SOAK_MASK) != 0u)
		return;
	/* the banks only when their group ended well, else bank 0 alone */
	bank = (fc_crumb[FC_CR_DEAD] & FC_G_BANK) != 0u ? 0u : fc_soak_bank;
	if (first_bank_sum(fc_soak_page, bank) != fc_ref[fc_soak_page]) {
		if (st_m1a[FI_CORE_BAD] == 0u && st_m1a[FI_CORE_BAD + 1u] == 0u) {
			st_m1a[FI_CORE_BAD_AT] = bank;
			st_m1a[FI_CORE_BAD_AT + 1u] = fc_soak_page;
		}
		if (++st_m1a[FI_CORE_BAD + 1u] == 0u)
			++st_m1a[FI_CORE_BAD];
	}
	if (++fc_soak_bank >= FC_BANKS) {
		fc_soak_bank = 0u;
		if (++fc_soak_page >= FC_CODE_PAGES)
			fc_soak_page = 0u;
	}
	i = FI_CORE_SOAK + sizeof(uint32_t);
	do {
		i--;
	} while (++st_m1a[i] == 0u && i != FI_CORE_SOAK);
}
