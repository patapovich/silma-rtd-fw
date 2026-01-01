// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DEBUG 8051 core test (C5 41 t a, spec/core_test.md, BL-145): the core SFRs are out of reach of
 * the debug slave's peek (XDATA only), so the firmware reads them on itself and copies what it saw
 * into the export block DC00-DC4F for the bench. This build serves T1 (dump of the direct
 * addresses 0x80-0xFF), T2 (write masks of the safe list), T3 (the page of MOVX @R0), T4 (the
 * second data pointer), T5 (timer rates) and T6 (MOVX stretch); T7 and T8 are refused in main
 * (state ST_REFUSED, E_ARG) until their stage. Every SFR a test
 * changes is put back before it returns, with interrupts off while it is changed. DEBUG builds
 * link it in code bank 5 (spec/build/modules.tsv); release, LAB and DP builds do not. Main context
 * only; calls only its own static routines.
 */
#include "ip/core/core_test.h"
#include "ip/core/core_test_blk.h"
#include "hal/reg.h" /* REG_VTEST, REG_VPUT */
#include "kernel/dbg_cmd.h"
#include "kernel/kshared.h"

STATIC_ASSERT(CORE_TEST_RES + CORE_TEST_RES_LEN == CORE_TEST_SIZE,
	      "the result field ends the block");
STATIC_ASSERT(CORE_TEST_HDR + CORE_TEST_HEAD_BYTES == CORE_TEST_RES,
	      "the header lies before the results");
STATIC_ASSERT(CORE_TEST_T_IDLE == DBG_CORE_T_MAX,
	      "INT1 takes the test numbers up to the last test");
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

/*
 * chip_sfr.h after the result field: its core test part (MPAGE, DPL1 ..., one name per direct
 * address, the dump routines of test 1 that store into SFR_DUMP_DST) needs it declared
 */
#define SFR_DUMP_DST ct_res
#define SILMA_SFR_CORE_TEST
#include "chip_sfr.h"

STATIC_ASSERT(CORE_TEST_TM_A_MAX <= DBG_CORE_A_MAX && CORE_TEST_ST_A_MAX <= DBG_CORE_A_MAX,
	      "INT1 takes a up to the last timer case and the last MOVX stretch");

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

/* Timer2's count, read again when its high byte stepped between the two reads */
static uint16_t t2_now(void)
{
	uint8_t hi = TH2;
	uint8_t lo = TL2;

	/* cppcheck-suppress knownConditionTrueFalse ; TH2 counts on between the reads */
	if (hi != TH2) {
		hi = TH2;
		lo = TL2;
	}
	return U16(hi, lo);
}

/*
 * one run of T5 from result offset @o with TMOD tm_mod and CKCON tm_ck: the timer from 0 for
 * TM_WIN Timer2 counts, both overflow flags polled. Interrupts off for the run (shorter than one
 * Timer2 period: the tick comes late, none is lost). Returns E_OK, or E_RETRY_LIMIT when the poll
 * bound ended it.
 */
static uint8_t tm_run(uint8_t o)
{
	uint16_t rcap = U16(RCAP2H, RCAP2L);
	uint16_t prev;
	uint16_t cur;
	uint16_t t2 = 0u;
	uint16_t loops = 0u;
	uint8_t f0 = 0u;
	uint8_t f1 = 0u;

	__critical {
		TMOD = tm_mod;
		CKCON = tm_ck;
		TH0 = 0u;
		TL0 = 0u;
		TH1 = 0u;
		TL1 = 0u;
		TCON &= SFR_TCON_TF0_KEEP;
		TF1 = 0;
		if (tm_sel != 0u) {
			TR1 = 1;
		} else {
			TR0 = 1;
			/* Timer0 in mode 3: TR1 runs TH0, whose overflow sets TF1 */
			if ((tm_mod & CORE_TEST_TM_MODE_MASK) == CORE_TEST_TM_MODE_MASK)
				TR1 = 1;
		}
		/* the Timer2 reads bracket the run: the first right after the start */
		prev = t2_now();
		while (t2 < CORE_TEST_TM_WIN_COUNT && loops < CORE_TEST_TM_LOOP_MAX) {
			if (REG_VTEST(SFR_TCON_TF0, TCON) != 0u) {
				TCON &= SFR_TCON_TF0_KEEP;
				f0++;
			}
			if (TF1) {
				TF1 = 0;
				f1++;
			}
			cur = t2_now();
			t2 += (uint16_t)(cur - prev);
			if (cur < prev) /* reloaded from RCAP2 on the way */
				t2 -= rcap;
			prev = cur;
			loops++;
		}
		TR0 = 0;
		TR1 = 0;
		/* an overflow after the last poll, and the Timer2 counts up to the stop */
		cur = t2_now();
		t2 += (uint16_t)(cur - prev);
		if (cur < prev)
			t2 -= rcap;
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

void core_test_run(uint8_t t, uint8_t a) BANKED
{
	uint8_t i;
	uint8_t n = 0u;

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
	} else { /* outside the test's range, or not in this build */
		ct_state = CORE_TEST_ST_REFUSED;
		ct_detail = E_ARG;
	}
	ct_blk[CORE_TEST_N] = n;
	ct_blk[CORE_TEST_DETAIL] = ct_detail;
	ct_blk[CORE_TEST_STATE] = ct_state;
	ct_blk[CORE_TEST_SEQ]++; /* last: a host that sees it step reads a whole result */
}
