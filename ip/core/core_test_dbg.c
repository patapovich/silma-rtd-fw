// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DEBUG 8051 core test (C5 41 t a, spec/core_test.md, BL-145): the core SFRs are out of reach of
 * the debug slave's peek (XDATA only), so the firmware reads them on itself and copies what it saw
 * into the export block DC00-DC4F for the bench. This build serves T1 (dump of the direct
 * addresses 0x80-0xFF), T2 (write masks of the safe list), T3 (the page of MOVX @R0), T4 (the
 * second data pointer), T5 (timer rates), T6 (MOVX stretch), T7 (interrupt priorities, with
 * the counting handlers of kernel/isr_core_test_dbg.c) and T8 (idle: single entries, or a soak
 * with one idle entry per main loop pass through the svc/svc.h hook svc_core_pass()). T10 and T11
 * are no core tests: the bench proofs of the red LED's PWM0 driver (hal/led_pwm.c) and of the green
 * LED's software PWM (hal/led_soft.c, spec/led.md). Every SFR a
 * test changes is put back before it returns, with interrupts off while it is changed. DEBUG builds
 * link it in code bank 5 (spec/build/modules.tsv); release, LAB and DP builds do not. Main context
 * only; calls its own static routines and, from T10, the LED drivers and k_now16() (common area).
 */
#include "ip/core/core_test.h"
#include "ip/core/core_test_blk.h"
#include "hal/reg.h" /* REG_VTEST, REG_VPUT */
#include "hal/led_pwm.h"
#include "hal/led_soft.h"
#include "kernel/dbg_cmd.h"
#include "kernel/k.h" /* k_now16 */
#include "kernel/kshared.h"
#include "chip_fields.h"

STATIC_ASSERT(CORE_TEST_RES + CORE_TEST_RES_LEN == CORE_TEST_SIZE,
	      "the result field ends the block");
STATIC_ASSERT(CORE_TEST_HDR + CORE_TEST_HEAD_BYTES == CORE_TEST_RES,
	      "the header lies before the results");
STATIC_ASSERT(CORE_TEST_T_SOFT == DBG_CORE_T_MAX,
	      "INT1 takes the test numbers up to the last test");
STATIC_ASSERT(CORE_TEST_LED_A_MAX <= DBG_CORE_A_MAX, "INT1 takes a up to the last LED level");
STATIC_ASSERT(CORE_TEST_LED_MS + sizeof(uint16_t) == CORE_TEST_LED_LEN &&
		      CORE_TEST_LED_FF49 < CORE_TEST_RES,
	      "the milliseconds end the LED result, the LED header bytes are header bytes");
STATIC_ASSERT(CORE_TEST_ROW_SCON1 == DBG_CORE_A_MAX, "INT1 takes a up to the last safe-list row");
STATIC_ASSERT(CORE_TEST_DP_LO1 < CORE_TEST_RES,
	      "the second pointer's header byte is a header byte");
STATIC_ASSERT(sizeof(uint32_t) == CORE_TEST_DP_REGS,
	      "the four pointer bytes come back as one return");

static volatile uint8_t XDATA __at(X_CORE_TEST) ct_blk[CORE_TEST_SIZE];
/* the result field on its own: the generated dump routines store into it */
static volatile uint8_t XDATA __at(X_CORE_TEST + CORE_TEST_RES) ct_res[CORE_TEST_RES_LEN];
/* T4 scratch: the targets of the first and the second data pointer (linker XDATA, not exported) */
static volatile uint8_t XDATA ct_scr0;
static volatile uint8_t XDATA ct_scr1;

/* T3 marker bytes: page A / B with the low byte of R0 (fixed scratch behind the export block) */
#define CT_PAGE_A_AT U16(CORE_TEST_PAGE_A, CORE_TEST_PAGE_R0)
#define CT_PAGE_B_AT U16(CORE_TEST_PAGE_B, CORE_TEST_PAGE_R0)
STATIC_ASSERT(CT_PAGE_A_AT - CORE_TEST_SIZE >= X_CORE_TEST, "page A lies behind the export block");
STATIC_ASSERT(CORE_TEST_PAGE_A == HI8(X_CORE_TEST) && CORE_TEST_PAGE_B == CORE_TEST_PAGE_A + 1u,
	      "both marker pages lie in the fixed scratch of the export block's page and the next");
static volatile uint8_t XDATA __at(CT_PAGE_A_AT) ct_page_a;
static volatile uint8_t XDATA __at(CT_PAGE_B_AT) ct_page_b;

STATIC_ASSERT(CORE_TEST_TM_LEN / CORE_TEST_TM_RUN_LEN == CORE_TEST_TM_RUNS &&
		      CORE_TEST_TM_LEN % CORE_TEST_TM_RUN_LEN == 0u,
	      "the timer runs fill their result bytes");
STATIC_ASSERT(CORE_TEST_RES + CORE_TEST_TM_LEN <= CORE_TEST_SIZE,
	      "the timer runs fit the result field");
STATIC_ASSERT(CORE_TEST_ST_READS - 1u == U8_MAX, "an 8-bit count from 0 makes the MOVX reads");

/* the state and detail a test leaves when it does not end done (core_test_run() sets the default)
 */
static uint8_t XDATA ct_state;
static uint8_t XDATA ct_detail;
/* T5: the timer under test (0 / 1), TMOD and CKCON of a run, and the values put back after it */
static uint8_t XDATA tm_sel;
static uint8_t XDATA tm_mod;
static uint8_t XDATA tm_ck;
static uint8_t XDATA tm_mod0;
static uint8_t XDATA tm_ck0;
/* T8: the counters of the result (CORE_TEST_ID_ENTRIES ... ID_INT1_N, one word each) */
static uint16_t XDATA id_cnt[CORE_TEST_ID_WORDS];
/* T8: Timer2 before and after one idle wait (fixed XDATA: the DEBUG IRAM has no room for spills) */
static uint16_t XDATA id_t2a;
static uint16_t XDATA id_t2b;
/* T8: 1 while a soak runs (the svc/svc.h hook svc_core_pass() idles once per main loop pass) */
uint8_t XDATA core_test_soak;

/*
 * chip_sfr.h after the result field: its core test part (MPAGE, DPL1 ..., one name per direct
 * address, the dump routines of test 1 that store into SFR_DUMP_DST) needs it declared
 */
#define SFR_DUMP_DST ct_res
#define SILMA_SFR_CORE_TEST
#include "chip_sfr.h"

STATIC_ASSERT(CORE_TEST_TM_A_MAX <= DBG_CORE_A_MAX && CORE_TEST_ST_A_MAX <= DBG_CORE_A_MAX,
	      "INT1 takes a up to the last timer case and the last MOVX stretch");
STATIC_ASSERT(CORE_TEST_PR_A_MAX <= DBG_CORE_A_MAX, "INT1 takes a up to the last priority case");
STATIC_ASSERT(CORE_TEST_PR_LOG + CORE_TEST_PR_LOG_MAX == CORE_TEST_PR_INT3_N &&
		      CORE_TEST_PR_GUARD + 1u == CORE_TEST_PR_ILOG_LEN &&
		      CORE_TEST_PR_ILOG_LEN <= CORE_TEST_PR_HELD,
	      "the handlers' log is the head of the result field, before the test's own bytes");
STATIC_ASSERT(CORE_TEST_PR_T2 + sizeof(uint16_t) == CORE_TEST_PR_LEN &&
		      CORE_TEST_PR_LEN <= CORE_TEST_RES_LEN,
	      "the priority result fits the result field");
STATIC_ASSERT(CORE_TEST_PR_IP >= CORE_TEST_TM_CKCON + 1u && CORE_TEST_PR_EXIF < CORE_TEST_RES,
	      "the priority header follows the TMOD / CKCON bytes of the busy check");

/*
 * T4 core: load the first data pointer with &ct_scr0, select the second (DPS 0 -> 1), load it
 * with &ct_scr1, complement the byte there through it, select the first again (DPS 1 -> 0). The
 * return value (DPL, DPH, B, A = bytes 0..3) holds DPL, DPH, DPL1, DPH1 after that: a core
 * without a second pointer shows DPL / DPH = &ct_scr1 instead of &ct_scr0. Interrupts off (the
 * caller): every handler uses the first data pointer and assumes DPS = 0. The INC / DEC pair
 * puts DPS back to the value crt0 wrote; this is the one routine besides crt0 that writes DPS
 * (tools/gates/gate_neverwrite.py DPS_OWNERS).
 */
static uint32_t dptr1_run(void) __naked
{
	/* inline assembler: clang-format would join these lines */
	/* clang-format off */
	__asm
		mov	dptr,#_ct_scr0
		inc	_DPS
		mov	dptr,#_ct_scr1
		movx	a,@dptr
		cpl	a
		movx	@dptr,a
		dec	_DPS
		mov	b,_DPL1
		mov	a,_DPH1
		ret
	__endasm;
	/* clang-format on */
}

/* T4: the second data pointer (spec/core_test.md test 4); returns the result count */
static uint8_t test_dptr1(void)
{
	uint8_t i;
	union {
		uint32_t v;
		uint8_t b[CORE_TEST_DP_REGS];
	} r;

	__critical {
		ct_blk[CORE_TEST_DP_DPS] = DPS;
		ct_blk[CORE_TEST_DP_DPL1] = DPL1;
		ct_blk[CORE_TEST_DP_DPH1] = DPH1;
		ct_blk[CORE_TEST_DP_LO0] = (uint8_t)(uint16_t)&ct_scr0;
		ct_blk[CORE_TEST_DP_LO1] = (uint8_t)(uint16_t)&ct_scr1;
		ct_scr0 = CORE_TEST_MARKER0;
		ct_scr1 = CORE_TEST_MARKER1;
		r.v = dptr1_run();
		ct_res[CORE_TEST_DP_SCR1] = ct_scr1;
		ct_res[CORE_TEST_DP_SCR0] = ct_scr0;
		DPH1 = ct_blk[CORE_TEST_DP_DPH1];
		DPL1 = ct_blk[CORE_TEST_DP_DPL1];
	}
	for (i = 0u; i < CORE_TEST_DP_REGS; i++)
		ct_res[i] = r.b[i];
	return CORE_TEST_DP_LEN;
}

/*
 * one safe-list row of T2: bits @m written 0, then 1, then the saved value back, a read after
 * each write; the other bits keep the saved value in every write
 */
#define MASK_ROW(sfr, m)                                                 \
	do {                                                             \
		ct_blk[CORE_TEST_MASK_ADDR] = (uint8_t)SFR_##sfr##_ADDR; \
		ct_blk[CORE_TEST_MASK_BITS] = (m);                       \
		s = (sfr);                                               \
		(sfr) = (uint8_t)(s & (uint8_t)(U8_MAX ^ (m)));          \
		ct_res[CORE_TEST_MASK_RD0] = (sfr);                      \
		(sfr) = (uint8_t)(s | (m));                              \
		ct_res[CORE_TEST_MASK_RD1] = (sfr);                      \
		(sfr) = s;                                               \
		ct_res[CORE_TEST_MASK_RDBACK] = (sfr);                   \
	} while (0)

/* T2: the write masks of safe-list row @a (spec/core_test.md test 2); returns the result count */
static uint8_t test_masks(uint8_t a)
{
	uint8_t s = 0u;

	__critical {
		switch (a) {
		case CORE_TEST_ROW_MPAGE:
			MASK_ROW(MPAGE, CORE_TEST_BITS_ALL);
			break;
		case CORE_TEST_ROW_DPL1:
			MASK_ROW(DPL1, CORE_TEST_BITS_ALL);
			break;
		case CORE_TEST_ROW_DPH1:
			MASK_ROW(DPH1, CORE_TEST_BITS_ALL);
			break;
		case CORE_TEST_ROW_CKCON:
			MASK_ROW(CKCON, CORE_TEST_BITS_CKCON);
			break;
		case CORE_TEST_ROW_IP:
			MASK_ROW(IP, CORE_TEST_BITS_IP);
			break;
		case CORE_TEST_ROW_EIE:
			MASK_ROW(EIE, CORE_TEST_BITS_EIX);
			break;
		case CORE_TEST_ROW_EIP:
			MASK_ROW(EIP, CORE_TEST_BITS_EIX);
			break;
		case CORE_TEST_ROW_PCON:
			MASK_ROW(PCON, CORE_TEST_BITS_PCON);
			break;
		case CORE_TEST_ROW_SBUF0:
			MASK_ROW(SBUF0, CORE_TEST_BITS_ALL);
			break;
		case CORE_TEST_ROW_SBUF1:
			MASK_ROW(SBUF1, CORE_TEST_BITS_ALL);
			break;
		case CORE_TEST_ROW_SCON0:
			MASK_ROW(SCON0, CORE_TEST_BITS_ALL);
			break;
		case CORE_TEST_ROW_SCON1:
			MASK_ROW(SCON1, CORE_TEST_BITS_ALL);
			break;
		default: /* TA: read back only, a write would open the timed access */
			ct_blk[CORE_TEST_MASK_ADDR] = (uint8_t)SFR_TA_ADDR;
			ct_blk[CORE_TEST_MASK_BITS] = CORE_TEST_BITS_NONE;
			s = TA;
			ct_res[CORE_TEST_MASK_RD0] = TA;
			ct_res[CORE_TEST_MASK_RD1] = TA;
			ct_res[CORE_TEST_MASK_RDBACK] = TA;
			break;
		}
		ct_res[CORE_TEST_MASK_SAVED] = s;
	}
	return CORE_TEST_MASK_LEN;
}

/* T1: dump of 64 direct addresses (spec/core_test.md test 1); returns the result count */
static uint8_t test_dump(uint8_t a)
{
	ct_blk[CORE_TEST_DUMP_SP] = SP;
	ct_blk[CORE_TEST_DUMP_PSW] = PSW;
	if (a == 0u)
		sfr_dump_lo();
	else
		sfr_dump_hi();
	return CORE_TEST_RES_LEN;
}

/* MOVX @R0 of R0 = PAGE_R0: the page byte comes from the core (MPAGE or P2), not from the code */
#define CT_AT_R0 (*(volatile __pdata uint8_t *)CORE_TEST_PAGE_R0)

/*
 * T3: the page of MOVX @R0 (spec/core_test.md test 3); returns the result count. The one routine
 * with MOVX @Ri (tools/gates/gate_neverwrite.py RI_OWNERS): two reads with MPAGE = page A, then
 * page B; the write runs only when both reads showed the MPAGE page, so it never goes to an
 * address the test does not know. P2 is read, never written (whether it drives pins is not known).
 */
static uint8_t test_page(void)
{
	uint8_t m;

	__critical {
		m = MPAGE;
		ct_blk[CORE_TEST_PAGE_MPAGE] = m;
		ct_blk[CORE_TEST_PAGE_P2] = P2;
		ct_page_a = CORE_TEST_PAGE_MARK_A;
		ct_page_b = CORE_TEST_PAGE_MARK_B;
		MPAGE = CORE_TEST_PAGE_A;
		ct_res[CORE_TEST_PAGE_RD_A] = CT_AT_R0;
		MPAGE = CORE_TEST_PAGE_B;
		ct_res[CORE_TEST_PAGE_RD_B] = CT_AT_R0;
		if (ct_res[CORE_TEST_PAGE_RD_A] == CORE_TEST_PAGE_MARK_A &&
		    ct_res[CORE_TEST_PAGE_RD_B] == CORE_TEST_PAGE_MARK_B) {
			CT_AT_R0 = CORE_TEST_PAGE_MARK_W;
			ct_res[CORE_TEST_PAGE_WROTE] = 1u;
		}
		MPAGE = m;
		ct_res[CORE_TEST_PAGE_AT_A] = ct_page_a;
		ct_res[CORE_TEST_PAGE_AT_B] = ct_page_b;
	}
	return CORE_TEST_PAGE_LEN;
}

/* Timer2's count into @hi and @lo, read again when its high byte stepped between the two reads */
#define T2_READ(hi, lo)                                                                      \
	do {                                                                                 \
		(hi) = TH2;                                                                  \
		(lo) = TL2;                                                                  \
		/* cppcheck-suppress knownConditionTrueFalse ; TH2 counts on between them */ \
		if ((hi) != TH2) {                                                           \
			(hi) = TH2;                                                          \
			(lo) = TL2;                                                          \
		}                                                                            \
	} while (0)

static uint16_t t2_now(void)
{
	uint8_t hi;
	uint8_t lo;

	T2_READ(hi, lo);
	return U16(hi, lo);
}

/*
 * one run of T5 from result offset @o with TMOD tm_mod and CKCON tm_ck: the timer from 0 until TH2
 * has made the steps of TM_WIN (the first step may come at once, and the one of a reload is shorter
 * by RCAP2L), both overflow flags polled. A poll must end within one overflow period (1024 clocks
 * in the 8-bit modes at /4), also when its code comes from the flash for the first time, or an
 * overflow is lost: so the loop reads only TH2, and Timer2's whole count is read right after the
 * start and right after the stop. An overflow at the very stop is lost too, its flag reads 0 and
 * the low byte 00: so the run goes on while the low byte is TM_STOP_TL or
 * more, and the stop comes well before the next overflow or some clocks after the last one.
 * Interrupts off for the run (shorter than one Timer2 period: the tick comes late, none is lost).
 * Returns E_OK, or E_RETRY_LIMIT when the poll bound ended it.
 */
static uint8_t tm_run(uint8_t o)
{
	uint8_t run = SFR_TCON_TR0_MASK;
	uint8_t wrap = (uint8_t)(0u - RCAP2H); /* steps of TH2 from the reload value to 0 */
	uint8_t hi0;
	uint8_t lo0;
	uint8_t hi;
	uint8_t lo;
	uint8_t f0 = 0u;
	uint8_t f1 = 0u;
	uint16_t loops = 0u;
	uint16_t t2;

	if (tm_sel != 0u)
		run = SFR_TCON_TR1_MASK;
	else if ((tm_mod & CORE_TEST_TM_MODE_MASK) == CORE_TEST_TM_MODE_MASK)
		/* Timer0 in mode 3: TR1 runs TH0, whose overflow sets TF1 */
		run = (uint8_t)(SFR_TCON_TR0_MASK | SFR_TCON_TR1_MASK);
	__critical {
		TMOD = tm_mod;
		CKCON = tm_ck;
		TH0 = 0u;
		TL0 = 0u;
		TH1 = 0u;
		TL1 = 0u;
		TCON &= SFR_TCON_TF0_KEEP;
		TF1 = 0;
		TCON |= run;
		T2_READ(hi0, lo0);
		do {
			if (REG_VTEST(SFR_TCON_TF0, TCON) != 0u) {
				TCON &= SFR_TCON_TF0_KEEP;
				f0++;
			}
			if (TF1) {
				TF1 = 0;
				f1++;
			}
			loops++;
			hi = TH2;
			if (hi < hi0) /* reloaded from RCAP2 on the way */
				hi += wrap;
			hi -= hi0;
			/* the low byte is read last: only a few clocks to the stop */
		} while (loops < CORE_TEST_TM_LOOP_MAX &&
			 (hi < HI8(CORE_TEST_TM_WIN_COUNT) ||
			  (tm_sel != 0u ? TL1 : TL0) >= CORE_TEST_TM_STOP_TL));
		TR0 = 0;
		TR1 = 0;
		T2_READ(hi, lo);
		/* an overflow after the last poll */
		if (REG_VTEST(SFR_TCON_TF0, TCON) != 0u)
			f0++;
		if (TF1)
			f1++;
		if (tm_sel == 0u) {
			ct_res[o + CORE_TEST_TM_TL] = TL0;
			ct_res[o + CORE_TEST_TM_TH] = TH0;
			ct_res[o + CORE_TEST_TM_OVF] = f0;
			ct_res[o + CORE_TEST_TM_OVF2] = f1;
		} else {
			ct_res[o + CORE_TEST_TM_TL] = TL1;
			ct_res[o + CORE_TEST_TM_TH] = TH1;
			ct_res[o + CORE_TEST_TM_OVF] = f1;
			ct_res[o + CORE_TEST_TM_OVF2] = f0;
		}
		TCON &= SFR_TCON_TF0_KEEP;
		TF1 = 0;
		CKCON = tm_ck0;
		TMOD = tm_mod0;
	}
	t2 = (uint16_t)(U16(hi, lo) - U16(hi0, lo0));
	if (U16(hi, lo) < U16(hi0, lo0)) /* reloaded from RCAP2 on the way */
		t2 -= U16(RCAP2H, RCAP2L);
	ct_res[o + CORE_TEST_TM_T2] = LO8(t2);
	ct_res[o + CORE_TEST_TM_T2 + 1u] = HI8(t2);
	ct_res[o + CORE_TEST_TM_LOOPS] = LO8(loops);
	ct_res[o + CORE_TEST_TM_LOOPS + 1u] = HI8(loops);
	if (loops >= CORE_TEST_TM_LOOP_MAX)
		return E_RETRY_LIMIT;
	return E_OK;
}

/* Timer0 / Timer1 have an owner now (the DEBUG backlight PWM runs both): T5 and T6 refuse */
static uint8_t timers_busy(void)
{
	if (TR0 || TR1 || (IE & (uint8_t)(SFR_IE_ET0_MASK | SFR_IE_ET1_MASK)) != 0u) {
		ct_state = CORE_TEST_ST_BUSY;
		ct_detail = E_BUSY;
		return 1u;
	}
	tm_mod0 = TMOD;
	tm_ck0 = CKCON;
	ct_blk[CORE_TEST_TM_TMOD] = tm_mod0;
	ct_blk[CORE_TEST_TM_CKCON] = tm_ck0;
	return 0u;
}

/* T5: timer @a / 4 in mode @a % 4 at /12, then /4 (spec/core_test.md test 5); returns the count */
static uint8_t test_timers(uint8_t a)
{
	uint8_t mode = (uint8_t)(a & CORE_TEST_TM_MODE_MASK);
	uint8_t tk = SFR_CKCON_T0M_MASK;
	uint8_t e;

	if (timers_busy() != 0u)
		return 0u;
	ct_blk[CORE_TEST_TM_RCAP_LO] = RCAP2L;
	ct_blk[CORE_TEST_TM_RCAP_HI] = RCAP2H;
	tm_sel = (uint8_t)(a >> CORE_TEST_TM_TIMER_SHIFT);
	tm_mod = (uint8_t)((tm_mod0 & (uint8_t)(U8_MAX ^ CORE_TEST_TM_HALF)) | mode);
	if (tm_sel != 0u) {
		tk = SFR_CKCON_T1M_MASK;
		tm_mod = (uint8_t)((tm_mod0 & CORE_TEST_TM_HALF) |
				   (uint8_t)(mode << CORE_TEST_TM_T1_SHIFT));
	}
	tm_ck = (uint8_t)(tm_ck0 & (uint8_t)(U8_MAX ^ tk));
	e = tm_run(0u);
	if (e == E_OK) {
		tm_ck = (uint8_t)(tm_ck0 | tk);
		e = tm_run(CORE_TEST_TM_RUN_LEN);
	}
	if (e != E_OK) {
		ct_state = CORE_TEST_ST_EARLY;
		ct_detail = e;
	}
	return CORE_TEST_TM_LEN;
}

/* T6: ST_READS MOVX reads timed by Timer0 at /4 with CKCON.MD = @a (spec/core_test.md test 6) */
static uint8_t test_stretch(uint8_t a)
{
	uint8_t i = (uint8_t)CORE_TEST_ST_READS; /* zero: the count down makes 256 loops */
	uint8_t v = 0u;

	if (timers_busy() != 0u)
		return 0u;
	__critical {
		TMOD = (uint8_t)((tm_mod0 & (uint8_t)(U8_MAX ^ CORE_TEST_TM_HALF)) |
				 CORE_TEST_TM_MODE16);
		/* Timer0 at /4, MOVX stretch a; the other bits as they were */
		CKCON = (uint8_t)((tm_ck0 & SFR_CKCON_MD_KEEP & SFR_CKCON_T0M_KEEP) |
				  REG_VPUT(SFR_CKCON_T0M, 1u) | REG_VPUT(SFR_CKCON_MD, a));
		TH0 = 0u;
		TL0 = 0u;
		TCON &= SFR_TCON_TF0_KEEP;
		TR0 = 1;
		do {
			v = ct_scr0;
		} while (--i != 0u);
		TR0 = 0;
		CKCON = tm_ck0;
		TMOD = tm_mod0;
		ct_res[CORE_TEST_ST_TL] = TL0;
		ct_res[CORE_TEST_ST_TH] = TH0;
		if (REG_VTEST(SFR_TCON_TF0, TCON) != 0u)
			ct_res[CORE_TEST_ST_OVF] = 1u;
		TCON &= SFR_TCON_TF0_KEEP;
	}
	ct_scr1 = v; /* keeps the reads */
	return CORE_TEST_ST_LEN;
}

/*
 * one wait of T7 with the handlers' enables as the caller left them and EA = 1 (main): until both
 * handlers entered or PR_WAIT_COUNT Timer2 counts passed; returns the Timer2 counts it took
 */
static uint16_t pr_wait(void)
{
	uint16_t rcap = U16(RCAP2H, RCAP2L);
	uint16_t prev = t2_now();
	uint16_t cur;
	uint16_t t2 = 0u;

	while (t2 < CORE_TEST_PR_WAIT_COUNT && core_test_ilog[CORE_TEST_PR_N] < CORE_TEST_PR_WANT) {
		cur = t2_now();
		t2 += (uint16_t)(cur - prev);
		if (cur < prev) /* reloaded from RCAP2 on the way */
			t2 -= rcap;
		prev = cur;
	}
	return t2;
}

/*
 * T7: interrupt priorities, case @a (spec/core_test.md test 7); returns the result count. TF0 and
 * EXIF.5 are set by software with interrupts off, then the handlers of kernel/isr_core_test_dbg.c
 * log their entries while EA = 1 (main). Timer0 does not run (timers_busy): only the software TF0
 * enters. IP / EIP go back as they were; ET0, EX3, TF0 and EXIF.5 end 0.
 */
static uint8_t test_prio(uint8_t a)
{
	uint8_t i;
	uint16_t t2;

	if (timers_busy() != 0u)
		return 0u;
	for (i = 0u; i < CORE_TEST_PR_ILOG_LEN; i++)
		core_test_ilog[i] = 0u;
	__critical {
		ct_blk[CORE_TEST_PR_IP] = IP;
		ct_blk[CORE_TEST_PR_EIP] = EIP;
		ct_blk[CORE_TEST_PR_IE] = IE;
		ct_blk[CORE_TEST_PR_EIE] = EIE;
		ct_blk[CORE_TEST_PR_EXIF] = EXIF;
		if (a != CORE_TEST_PR_CASE_LOW && a != CORE_TEST_PR_CASE_HELD)
			EIP |= SFR_EIP_PX3_MASK;
		if (a == CORE_TEST_PR_CASE_BOTH)
			IP |= SFR_IP_PT0_MASK;
		TCON |= SFR_TCON_TF0_MASK;
		EXIF |= SFR_EXIF_IE3_MASK;
		if (a != CORE_TEST_PR_CASE_HELD) {
			IE |= SFR_IE_ET0_MASK;
			EIE |= SFR_EIE_EX3_MASK;
		}
	}
	t2 = pr_wait();
	if (a == CORE_TEST_PR_CASE_HELD) {
		ct_res[CORE_TEST_PR_HELD] = core_test_ilog[CORE_TEST_PR_N];
		__critical {
			IE |= SFR_IE_ET0_MASK;
			EIE |= SFR_EIE_EX3_MASK;
		}
		t2 += pr_wait();
	}
	__critical {
		IE &= SFR_IE_ET0_KEEP;
		EIE &= (uint8_t)(U8_MAX ^ SFR_EIE_EX3_MASK);
		ct_res[CORE_TEST_PR_EXIF_END] = EXIF;
		EXIF &= (uint8_t)(U8_MAX ^ SFR_EXIF_IE3_MASK);
		TCON &= SFR_TCON_TF0_KEEP;
		IP = ct_blk[CORE_TEST_PR_IP];
		EIP = ct_blk[CORE_TEST_PR_EIP];
	}
	for (i = 0u; i < CORE_TEST_PR_ILOG_LEN; i++)
		ct_res[i] = core_test_ilog[i];
	ct_res[CORE_TEST_PR_T2] = LO8(t2);
	ct_res[CORE_TEST_PR_T2 + 1u] = HI8(t2);
	if (ct_res[CORE_TEST_PR_GUARD] != 0u) {
		ct_state = CORE_TEST_ST_EARLY;
		ct_detail = E_RETRY_LIMIT;
	}
	return CORE_TEST_PR_LEN;
}

/* the counter (id_cnt index) of T8 result offset @off */
#define ID_W(off) ((uint8_t)((off) / sizeof(uint16_t)))
STATIC_ASSERT(CORE_TEST_ID_WORDS * sizeof(uint16_t) == CORE_TEST_ID_LEN &&
		      CORE_TEST_ID_LEN - CORE_TEST_ID_INT1_N == sizeof(uint16_t) &&
		      CORE_TEST_ID_LEN <= CORE_TEST_RES_LEN,
	      "the idle counters are the words of the idle result, the INT1 entries last");
STATIC_ASSERT(CORE_TEST_ID_RCAP_HI < CORE_TEST_RES && CORE_TEST_ID_SOAK <= DBG_CORE_A_MAX,
	      "the idle header fits the header, INT1 takes a up to the soak");

/* a T8 counter + 1, stopping at 0xFFFF (a soak of 15 min makes far more entries) */
static void id_inc(uint8_t w)
{
	if (id_cnt[w] != U16_MAX)
		id_cnt[w]++;
}

/*
 * one idle entry of T8 (spec/core_test.md test 8), EA = 1 (main): PCON.IDL set by a bit OR (never
 * the stop bit); the core waits there for an enabled interrupt and goes on after its RETI. The wake
 * is told by what changed during the wait: a Timer2 reload (the tick), INT1 entries (the debug
 * slave), else another source. The counters go to the result field after every entry, so the
 * bench sees a soak's counts while it runs.
 */
static void idle_once(void)
{
	uint8_t i1;
	uint8_t w = 0u;

	i1 = st_blk[ST_INT1 + 1u];
	id_t2a = t2_now();
	PCON |= SFR_PCON_IDL_MASK;
	id_t2b = t2_now();
	i1 = (uint8_t)(st_blk[ST_INT1 + 1u] - i1);
	ct_blk[CORE_TEST_ID_PCON_END] = PCON;
	id_inc(ID_W(CORE_TEST_ID_ENTRIES));
	if (id_t2b < id_t2a) { /* reloaded from RCAP2 on the way: the tick woke the core */
		id_t2b -= U16(RCAP2H, RCAP2L);
		id_inc(ID_W(CORE_TEST_ID_TICK));
		w = 1u;
	}
	id_t2b -= id_t2a; /* the wait in Timer2 counts */
	if (i1 != 0u) {
		id_inc(ID_W(CORE_TEST_ID_INT1));
		id_cnt[ID_W(CORE_TEST_ID_INT1_N)] += i1;
		w = 1u;
	}
	if (w == 0u)
		id_inc(ID_W(CORE_TEST_ID_OTHER));
	if (id_t2b > id_cnt[ID_W(CORE_TEST_ID_LONGEST)])
		id_cnt[ID_W(CORE_TEST_ID_LONGEST)] = id_t2b;
	for (w = 0u; w < CORE_TEST_ID_WORDS; w++) {
		ct_res[(uint8_t)(w * sizeof(uint16_t))] = LO8(id_cnt[w]);
		ct_res[(uint8_t)(w * sizeof(uint16_t) + 1u)] = HI8(id_cnt[w]);
	}
}

/*
 * T8 a = SINGLE / SOAK: the header and cleared counters; SINGLE then runs ID_N entries with the
 * watchdog check-in before and after, SOAK leaves state ST_RUN and the entries to the hook
 */
static uint8_t test_idle(uint8_t a)
{
	uint8_t i;

	for (i = 0u; i < CORE_TEST_ID_WORDS; i++)
		id_cnt[i] = 0u;
	ct_blk[CORE_TEST_ID_PCON] = PCON;
	ct_blk[CORE_TEST_ID_RCAP_LO] = RCAP2L;
	ct_blk[CORE_TEST_ID_RCAP_HI] = RCAP2H;
	if (a == CORE_TEST_ID_SOAK) {
		core_test_soak = 1u;
		ct_state = CORE_TEST_ST_RUN;
		return CORE_TEST_ID_LEN;
	}
	k_checkin = 1;
	for (i = 0u; i < CORE_TEST_ID_N; i++)
		idle_once();
	k_checkin = 1;
	return CORE_TEST_ID_LEN;
}

void core_test_idle_pass(void) BANKED
{
	idle_once();
}

#ifdef SILMA_FIRST /* a first image writes no pin (spec/first.md): no test 10, no test 11 */
#define CORE_TEST_LEDS 0
#define test_led(a)    ((uint8_t)((a) & 0u))
#define test_soft(a)   ((uint8_t)((a) & 0u))
#else
#define CORE_TEST_LEDS 1

/* T10 counters (fixed XDATA: the DEBUG IRAM has no room for spills) */
static uint16_t XDATA led_lit;
static uint16_t XDATA led_edges;
static uint16_t XDATA led_ms;

/* T10: the duty of level @a (spec/core_test.tsv led_*): 0 for the steady ends and ZERO */
static uint16_t led_duty(uint8_t a)
{
	if (a == CORE_TEST_LED_DIM10)
		return LED_PWM_DUTY(LED_PWM_DIM10);
	if (a == CORE_TEST_LED_DIM25)
		return LED_PWM_DUTY(LED_PWM_DIM25);
	if (a == CORE_TEST_LED_DIM50)
		return LED_PWM_DUTY(LED_PWM_DIM50);
	if (a == CORE_TEST_LED_FULL)
		return LED_PWM_PERIOD - 1u;
	return 0u;
}

/* a 16-bit result, low byte first, at result offset @o */
static void ct_put16(uint8_t o, uint16_t v)
{
	ct_res[o] = LO8(v);
	ct_res[(uint8_t)(o + 1u)] = HI8(v);
}

#if LED_SOFT_RED
/*
 * T10 with the backlight on PWM0: the red LED at level @a by the slots, which have OFF, ON, DIM25
 * and DIM50. Return: E_OK, or E_ARG for the others, which change nothing
 */
static uint8_t led_slots(uint8_t a)
{
	uint8_t p = 0u;

	if (a == CORE_TEST_LED_DIM25)
		p = LED_SOFT_P25;
	else if (a == CORE_TEST_LED_DIM50)
		p = LED_SOFT_P50;
	else if (a != CORE_TEST_LED_OFF && a != CORE_TEST_LED_ON)
		return E_ARG;
	led_soft_pins(LED_SOFT_PIN_RED);
	return led_soft_set((a == CORE_TEST_LED_OFF) ? 0u : LED_SOFT_N1, p);
}
#else
#define led_slots(a) ((uint8_t)((a) & 0u))
#endif

/*
 * T10 a = level (spec/core_test.md test 10): the LED driver sets the red LED, the PWM0 registers
 * are read back, then LED_N reads of the pin 45 level (FE0E reads the pin: port read source of M0)
 * count lit reads (pin low) and dark to lit changes, timed by the kernel tick. EA as it is: an
 * interrupt delays a read, but the PWM runs on its own clock. The watchdog check-in every 256
 * reads.
 */
static uint8_t test_led(uint8_t a)
{
	uint16_t n;
	uint8_t was;
	uint8_t now;

	if (LED_SOFT_RED) {
		ct_detail = led_slots(a);
		if (ct_detail != E_OK) {
			ct_state = CORE_TEST_ST_REFUSED;
			return 0u;
		}
	} else if (a == CORE_TEST_LED_OFF || a == CORE_TEST_LED_ON) {
		led_pwm_off(a == CORE_TEST_LED_ON ? 1u : 0u);
	} else {
		led_pwm_on(led_duty(a));
	}
	ct_blk[CORE_TEST_LED_FF3A] = reg_rd(MCU_FF3A_REG);
	ct_blk[CORE_TEST_LED_FF3B] = reg_rd(MCU_PWM_DIV1_REG);
	ct_blk[CORE_TEST_LED_FF3D] = reg_rd(MCU_PWM01_DIV2_HI_REG);
	ct_blk[CORE_TEST_LED_FF3E] = reg_rd(MCU_PWM0_DIV2_LO_REG);
	ct_blk[CORE_TEST_LED_FF46] = reg_rd(MCU_PWM_OUT_LEVEL_REG);
	ct_blk[CORE_TEST_LED_FF47] = reg_rd(MCU_PWM_FRAME_RESET_REG);
	ct_blk[CORE_TEST_LED_FF48] = reg_rd(MCU_PWM_ENABLE_REG);
	ct_blk[CORE_TEST_LED_FF49] = reg_rd(MCU_PWM_CLK_STAGE_REG);
	ct_res[CORE_TEST_LED_FF4A] = reg_rd(MCU_PWM0_DUTY_HI_REG);
	ct_res[CORE_TEST_LED_FF4C] = reg_rd(MCU_PWM01_DUTY_LO_REG);
	ct_res[CORE_TEST_LED_FF53] = reg_rd(MCU_PWM_DUTY_WIDTH_REG);
	ct_res[CORE_TEST_LED_FFF2] = reg_rd(MCU_FFF2_REG);
	ct_res[CORE_TEST_LED_PINFN] = reg_rd(SYS_PINFN_LED1_REG);
	ct_res[CORE_TEST_LED_LEVEL] = reg_rd(SYS_PIN_LED1_REG);
	ct_put16(CORE_TEST_LED_DUTY, led_duty(a));
	led_lit = 0u;
	led_edges = 0u;
	was = reg_ftest(SYS_PIN_LED1_PORT56_PIN_REG);
	k_checkin = 1;
	led_ms = k_now16();
	for (n = 0u; n < CORE_TEST_LED_N; n++) {
		now = reg_ftest(SYS_PIN_LED1_PORT56_PIN_REG);
		if (now == 0u) { /* lit */
			led_lit++;
			if (was != 0u)
				led_edges++;
		}
		was = now;
		if (LO8(n) == 0u)
			k_checkin = 1;
	}
	led_ms = (uint16_t)(k_now16() - led_ms);
	k_checkin = 1;
	ct_put16(CORE_TEST_LED_SAMPLES, CORE_TEST_LED_N);
	ct_put16(CORE_TEST_LED_LIT, led_lit);
	ct_put16(CORE_TEST_LED_EDGES, led_edges);
	ct_put16(CORE_TEST_LED_MS, led_ms);
	return CORE_TEST_LED_LEN;
}

/* T11: the period of level @a (spec/core_test.tsv soft_*): 0 for the steady ends */
static uint8_t soft_period(uint8_t a)
{
	if (a == CORE_TEST_SOFT_DIM50)
		return LED_SOFT_P50;
	if (a == CORE_TEST_SOFT_DIM25)
		return LED_SOFT_P25;
	if (a == CORE_TEST_SOFT_DIM20)
		return LED_SOFT_P20;
	if (a == CORE_TEST_SOFT_DIM10)
		return LED_SOFT_P10;
	return 0u;
}

/*
 * T11 a = level (spec/core_test.md test 11): the software PWM driver sets the green LED (a = 5,
 * the 10 % level, is refused by it: state refused, E_ARG, nothing changed), then LED_N reads of
 * the pin 46 level (FE0F) count lit reads (pin low) and dark to lit changes, timed by the kernel
 * tick, as test 10. EA as it is: the tick makes the edges. The watchdog check-in every 256 reads.
 */
static uint8_t test_soft(uint8_t a)
{
	uint16_t n;
	uint8_t was;
	uint8_t now;
	uint8_t p = soft_period(a);
	uint8_t lit = LED_SOFT_N1;

	if (p == 0u && a == CORE_TEST_SOFT_OFF)
		lit = 0u;
	led_soft_pins(LED_SOFT_PIN_GREEN);
	ct_detail = led_soft_set(lit, p);
	if (ct_detail != E_OK) {
		ct_state = CORE_TEST_ST_REFUSED;
		return 0u;
	}
	ct_res[CORE_TEST_SOFT_P] = p;
	ct_res[CORE_TEST_SOFT_N] = lit;
	ct_res[CORE_TEST_SOFT_PINFN] = reg_rd(SYS_PINFN_LED2_REG);
	ct_res[CORE_TEST_SOFT_LEVEL] = reg_rd(SYS_PIN_LED2_REG);
	led_lit = 0u;
	led_edges = 0u;
	was = reg_ftest(SYS_PIN_LED2_PORT57_PIN_REG);
	k_checkin = 1;
	led_ms = k_now16();
	for (n = 0u; n < CORE_TEST_LED_N; n++) {
		now = reg_ftest(SYS_PIN_LED2_PORT57_PIN_REG);
		if (now == 0u) { /* lit */
			led_lit++;
			if (was != 0u)
				led_edges++;
		}
		was = now;
		if (LO8(n) == 0u)
			k_checkin = 1;
	}
	led_ms = (uint16_t)(k_now16() - led_ms);
	k_checkin = 1;
	ct_put16(CORE_TEST_SOFT_SAMPLES, CORE_TEST_LED_N);
	ct_put16(CORE_TEST_SOFT_LIT, led_lit);
	ct_put16(CORE_TEST_SOFT_EDGES, led_edges);
	ct_put16(CORE_TEST_SOFT_MS, led_ms);
	return CORE_TEST_SOFT_LEN;
}
#endif

/*
 * a command while a T8 soak runs (spec/core_test.md "a new C5 41"): a = END ends it (state done,
 * the counters stay in the result field); any other is refused with state ST_BUSY and the soak
 * goes on (its counters stay and keep counting)
 */
static void soak_cmd(uint8_t t, uint8_t a)
{
	ct_blk[CORE_TEST_T] = t;
	ct_blk[CORE_TEST_A] = a;
	if (t == CORE_TEST_T_IDLE && a == CORE_TEST_ID_END) {
		core_test_soak = 0u;
		ct_blk[CORE_TEST_DETAIL] = E_OK;
		ct_blk[CORE_TEST_STATE] = CORE_TEST_ST_DONE;
	} else {
		ct_blk[CORE_TEST_DETAIL] = E_BUSY;
		ct_blk[CORE_TEST_STATE] = CORE_TEST_ST_BUSY;
	}
	ct_blk[CORE_TEST_SEQ]++;
}

void core_test_run(uint8_t t, uint8_t a) BANKED
{
	uint8_t i;
	uint8_t n = 0u;

	if (core_test_soak != 0u) {
		soak_cmd(t, a);
		return;
	}
	for (i = CORE_TEST_HDR; i < CORE_TEST_SIZE; i++)
		ct_blk[i] = 0u;
	if (t == CORE_TEST_T_INIT) { /* boot: the whole block, the tag last */
		for (i = 0u; i < CORE_TEST_HDR; i++)
			ct_blk[i] = 0u;
		ct_blk[CORE_TEST_TAG] = CORE_TEST_TAG_HI;
		ct_blk[CORE_TEST_TAG + 1u] = CORE_TEST_TAG_LO;
		return;
	}
	ct_blk[CORE_TEST_T] = t;
	ct_blk[CORE_TEST_A] = a;
	ct_state = CORE_TEST_ST_DONE;
	ct_detail = E_OK;
	if (t == CORE_TEST_T_DUMP && a <= CORE_TEST_DUMP_A_MAX) {
		n = test_dump(a);
	} else if (t == CORE_TEST_T_MASKS && a <= CORE_TEST_ROW_SCON1) {
		n = test_masks(a);
	} else if (t == CORE_TEST_T_PAGE && a == 0u) {
		n = test_page();
	} else if (t == CORE_TEST_T_DPTR1 && a == 0u) {
		n = test_dptr1();
	} else if (t == CORE_TEST_T_TIMERS && a <= CORE_TEST_TM_A_MAX) {
		n = test_timers(a);
	} else if (t == CORE_TEST_T_STRETCH && a <= CORE_TEST_ST_A_MAX) {
		n = test_stretch(a);
	} else if (t == CORE_TEST_T_PRIO && a <= CORE_TEST_PR_A_MAX) {
		n = test_prio(a);
	} else if (t == CORE_TEST_T_IDLE && a != CORE_TEST_ID_END && a <= CORE_TEST_ID_SOAK) {
		n = test_idle(a);
	} else if (CORE_TEST_LEDS && t == CORE_TEST_T_LED && a <= CORE_TEST_LED_A_MAX) {
		n = test_led(a);
	} else if (CORE_TEST_LEDS && t == CORE_TEST_T_SOFT && a <= CORE_TEST_SOFT_A_MAX) {
		n = test_soft(a);
	} else { /* outside the test's range (T8 a = END with no soak), t = 9, or not in this build
		  */
		ct_state = CORE_TEST_ST_REFUSED;
		ct_detail = E_ARG;
	}
	ct_blk[CORE_TEST_N] = n;
	ct_blk[CORE_TEST_DETAIL] = ct_detail;
	ct_blk[CORE_TEST_STATE] = ct_state;
	ct_blk[CORE_TEST_SEQ]++; /* last: a host that sees it step reads a whole result */
}
