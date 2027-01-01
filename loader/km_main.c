// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The key move tool (spec/update/keys.md): a program of bank 0 alone that moves the HDCP key
 * sector between the two key places of the update table, UP (0x5F000 -> 0xBF000, layout L0 ->
 * L1b) or DOWN (the way back, before an L0 image), chosen at build time (make keymove). It runs at
 * every power-on until path B replaces it and decides from the flash alone (KM.REC): the two
 * places S and D and its progress records in sector P of bank 0. Two more variants (make
 * keymove-block, KM.BLOCK) move only the key block, between the firmware a board came with, which
 * has it among the constants of one of its code banks (KM_BLOCK), and a key place: IN and OUT.
 * They never erase the source, and OUT erases nothing. Every write goes through one
 * allow check of three sectors (KM.ALLOW): D, S (erase only, once VERIFIED is in P: KM.ORDER) and
 * P. The key bytes pass one at a time from the read port through a CPU register into the port
 * program or the compare (KM.CHIP); no buffer, no XDATA variable and no record holds one, and the
 * tool answers nothing about them. The result is a record of P (KM.REPORT) and the LEDs.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/wdt.h"
#include "lib/records.h"
#include "lib/crc32.h"
#include "board_gen.h"
#include "upd_layout.h"
#include "loader/ldr.h"
#include "loader/ldr_fl.h"

/* KM.TOOL: the source S and the destination D of the direction */
#ifdef SILMA_KM_UP
#define KM_S         UPDL_OLD_KEYS_START
#define KM_D         UPDL_KEYS_START
#define KM_DIR       0x55u /* (keys.md KM.REC): ASCII U */
#define KM_D_ONLYKEY 1u    /* D holds a key sector or nothing (no image writes it) */
#endif
#ifdef SILMA_KM_DOWN
#define KM_S         UPDL_KEYS_START
#define KM_D         UPDL_OLD_KEYS_START
#define KM_DIR       0x44u /* (keys.md KM.REC): ASCII D */
#define KM_D_ONLYKEY 0u    /* D is live slot code in layout L1b */
#endif
/*
 * KM.BLOCK: the block of KM_BLOCK_LEN bytes at KM_BLOCK in the firmware the board came with, and
 * the same block at UPDL_KSV_AT of the key place KM_PLACE. BLOCK_BASE is where a sector would start
 * whose offset UPDL_KSV_AT is KM_BLOCK, so both sides are read by the one offset km_i; it may lie
 * below the bank of the block, so the bank byte comes from the block and the rest wraps in 16 bits
 */
#if defined(SILMA_KM_IN) || defined(SILMA_KM_OUT)
#include "hdcp_cfg.h"
#define KM_BLOCK_ONLY 1
#define KM_BLOCK_LEN  (HDCP_KSV_LEN + HDCP_KEYS_LEN)
#define KM_BLOCK_BASE (KM_BLOCK - UPDL_KSV_AT)
#define KM_FIRST      ((uint16_t)UPDL_KSV_AT)
#define KM_END        ((uint16_t)(UPDL_KSV_AT + KM_BLOCK_LEN))
#define KM_SIDE(bank, base, i)                                         \
	LDR_FL_PORT_AT3(bank, HI8((uint16_t)((uint16_t)(base) + (i))), \
			LO8((uint16_t)((uint16_t)(base) + (i))))
#define KM_PORT_S(i) KM_SIDE(KM_S_BANK, KM_S, i)
#define KM_PORT_D(i) KM_SIDE(KM_D_BANK, KM_D, i)
#else
#define KM_FIRST     0u
#define KM_END       ((uint16_t)UPDL_SECTOR)
#define KM_PORT_S(i) KM_PORT(KM_S, i)
#define KM_PORT_D(i) KM_PORT(KM_D, i)
#endif
#ifdef SILMA_KM_IN
#define KM_S         KM_BLOCK_BASE
#define KM_S_BANK    HI8_24(KM_BLOCK)
#define KM_D         KM_PLACE
#define KM_D_BANK    HI8_24(KM_PLACE)
#define KM_DIR       0x49u /* (keys.md KM.REC): ASCII I */
#define KM_D_ONLYKEY (KM_PLACE == UPDL_KEYS_START)
#endif
#ifdef SILMA_KM_OUT
#define KM_S      KM_PLACE
#define KM_S_BANK HI8_24(KM_PLACE)
#define KM_D      KM_BLOCK_BASE
#define KM_D_BANK HI8_24(KM_BLOCK)
#define KM_DIR    0x4Fu /* (keys.md KM.REC): ASCII O */
#endif

#ifndef KM_DIR
#error "the key move tool is built for one direction (make keymove, make keymove-block)"
#endif

/* (keys.md KM.ALLOW): the progress sector P, the last sector of bank 0 */
#define KM_P 0x0F000UL
/* the vectors and the code of the tool end here; the common area; a bank of code */
#define KM_CODE_END   0x02000UL
#define KM_COMMON_END 0x08000UL
#define KM_BANK       0x10000UL

/* the three address bytes of offset @i of the sector at @base (one sector, no 32-bit sum) */
#define KM_HI(base)      HI8_24(base)
#define KM_MID(base, i)  ((uint8_t)(HI8((uint16_t)(base)) | HI8(i)))
#define KM_PORT(base, i) LDR_FL_PORT_AT3(KM_HI(base), KM_MID(base, i), LO8(i))

STATIC_ASSERT(UPDL_SECTOR == 1UL << 12, "one sector is 4 KB: offsets are 12 bits");
#ifdef KM_BLOCK_ONLY
STATIC_ASSERT(KM_PLACE == UPDL_KEYS_START || KM_PLACE == UPDL_OLD_KEYS_START, "a key place");
STATIC_ASSERT(KM_BLOCK >= KM_CODE_END,
	      "the vectors and the code of the tool are its first sectors");
STATIC_ASSERT(KM_BLOCK + KM_BLOCK_LEN <= KM_P || KM_BLOCK >= KM_P + UPDL_SECTOR,
	      "the block is not in the progress sector");
STATIC_ASSERT(KM_BLOCK / KM_BANK == (KM_BLOCK + KM_BLOCK_LEN - 1u) / KM_BANK,
	      "the block is in one bank");
STATIC_ASSERT(KM_BLOCK + KM_BLOCK_LEN <= UPDL_OLD_KEYS_START ||
		      UPDL_OLD_KEYS_START + UPDL_SECTOR <= KM_BLOCK,
	      "the block is not in the old key place");
STATIC_ASSERT(KM_BLOCK + KM_BLOCK_LEN <= UPDL_KEYS_START ||
		      UPDL_KEYS_START + UPDL_SECTOR <= KM_BLOCK,
	      "and not in the new one");
#else
STATIC_ASSERT((KM_S | KM_D | KM_P) % UPDL_SECTOR == 0u, "S, D and P are sector starts");
STATIC_ASSERT(KM_S != KM_D && KM_P != KM_S && KM_P != KM_D, "S, D and P are three sectors");
#endif
STATIC_ASSERT(KM_P >= KM_COMMON_END && KM_P < KM_BANK,
	      "P is in bank 0 above the tool's code, the marker sector and the common area");
STATIC_ASSERT(UPDL_KSV_AT + UPDL_KSV_LEN <= UPDL_SECTOR, "the KSV lies in the sector");

/*
 * (keys.md KM.REC): a progress record of P, 16 bytes; the check is CRC-32 of bytes 0-10,
 * high byte first
 */
#define KM_REC_SIZE     16u
#define KM_OFF_KIND     0u
#define KM_OFF_DIR      1u
#define KM_OFF_STEP     2u
#define KM_OFF_FORMAT   3u
#define KM_CHECKED      11u /* bytes 0-10 under the check */
#define KM_OFF_CHECK    11u
#define KM_OFF_CHECK_ML 13u /* its two low bytes */
#define KM_OFF_CHECK_L  14u
#define KM_OFF_COMMIT   15u
#define KM_COMMIT       0x00u
#define KM_FORMAT       1u
#define KM_P_FULL       0x1000u /* no free record left */

/* ones are counted by half bytes: how many 0 to 15 have */
#define KM_NIB_M    0x0Fu
#define KM_NIB_ONES { 0u, 1u, 1u, 2u, 1u, 2u, 2u, 3u, 1u, 2u, 2u, 3u, 2u, 3u, 3u, 4u }

/* record kinds (keys.md KM.REC, KM.REPORT) */
#define KM_K_NONE     0x00u
#define KM_K_VERIFIED 0x01u /* D compared equal to S: S may be erased */
#define KM_K_DONE     0x02u /* S erased, the keys are at D */
#define KM_K_ALREADY  0x03u /* S holds no key sector, D does: nothing to do */
#define KM_K_FAIL     0x04u /* a step failed; S untouched unless VERIFIED */
#define KM_K_LOST     0x05u /* neither place holds a key sector */
#define KM_K_BOTH     0x06u /* both places hold key sectors that differ, D is a keys-only place */

/* the step a record names (where the run ended) */
#define KM_ST_START   0u
#define KM_ST_ERASE_D 1u
#define KM_ST_COPY    2u
#define KM_ST_CMP     3u
#define KM_ST_REC     4u
#define KM_ST_ERASE_S 5u
#define KM_ST_BLANK_S 6u
#define KM_ST_END     7u

static uint8_t XDATA km_rec[KM_REC_SIZE]; /* one record of P: never a key byte */
static uint16_t XDATA km_i;               /* byte offset in a sector, or record offset in P */
static uint8_t XDATA km_k;                /* byte of the KSV */
static uint8_t XDATA km_ones;             /* ones of a KSV (KM.VALID: a public count) */
static uint16_t XDATA km_free;            /* offset of the first free record in P */
static uint8_t XDATA km_state;            /* newest VERIFIED or DONE record of this direction */
static uint8_t XDATA km_last;             /* kind of the newest record of this direction */
static uint8_t XDATA km_last_step;        /* its step */
static bool8_t XDATA km_s_ok;             /* S holds a key sector (KM.VALID) */
static bool8_t XDATA km_d_ok;             /* D holds a key sector (KM.VALID) */

/* the ones of a nibble */
static const uint8_t CODE km_nib[16] = KM_NIB_ONES;

/*
 * the ones of the KSV at the place @hi @mid (sector start bytes) (KM.VALID); each byte only in a
 * register (KM.CHIP: a table lookup per nibble, no loop over the byte)
 */
#ifdef KM_BLOCK_ONLY
static uint8_t km_ksv_ones(uint8_t hi, uint16_t at)
#else
static uint8_t km_ksv_ones(uint8_t hi, uint8_t mid)
#endif
{
	uint8_t v;

	km_ones = 0u;
#ifdef KM_BLOCK_ONLY
	LDR_FL_PORT_AT3(hi, HI8(at), LO8(at));
#else
	LDR_FL_PORT_AT3(hi, (uint8_t)(mid | HI8(UPDL_KSV_AT)), LO8(UPDL_KSV_AT));
#endif
	for (km_k = 0u; km_k < (uint8_t)UPDL_KSV_LEN; km_k++) {
		v = LDR_FL_PORT_RD();
		km_ones = (uint8_t)(km_ones + km_nib[v & KM_NIB_M] + km_nib[v >> 4]);
	}
	LDR_FL_PORT_END();
	return km_ones;
}

/* does D equal S byte for byte (KM.BLOCK: the block); each pair only in registers (KM.CHIP) */
static bool8_t km_same(void)
{
	uint8_t v;

	for (km_i = KM_FIRST; km_i < KM_END; km_i++) {
		wdt_kick();
		KM_PORT_S(km_i);
		v = LDR_FL_PORT_RD();
		KM_PORT_D(km_i);
		v ^= LDR_FL_PORT_RD();
		LDR_FL_PORT_END();
		if (v != 0u)
			return 0;
	}
	return 1;
}

#ifndef KM_BLOCK_ONLY
/* does the sector of @hi @mid read erased */
static bool8_t km_blank(uint8_t hi, uint8_t mid)
{
	LDR_FL_PORT_AT3(hi, mid, 0u);
	for (km_i = 0u; km_i < (uint16_t)UPDL_SECTOR; km_i++) {
		if (LDR_FL_PORT_RD() != FL_ERASED) {
			LDR_FL_PORT_END();
			return 0;
		}
	}
	LDR_FL_PORT_END();
	return 1;
}
#endif

/*
 * KM.ALLOW: the one erase of the tool: D, or S once VERIFIED is in P (KM.ORDER); every other
 * sector is refused. KM.BLOCK: IN erases D alone, OUT nothing
 */
#ifndef KM_BLOCK_ONLY
static uint8_t km_erase(bool8_t src)
{
	wdt_kick();
	if (!src)
		return ldr_fl_erase(KM_D);
	if (km_state != KM_K_VERIFIED)
		return E_FLASH;
	return ldr_fl_erase(KM_S);
}
#endif
#ifdef SILMA_KM_IN
static uint8_t km_erase(void)
{
	wdt_kick();
	return ldr_fl_erase(KM_D);
}
#endif

/* byte km_i of S into the same offset of D, through the accumulator only (KM.CHIP) */
static uint8_t km_move1(void)
{
	uint8_t v;

	KM_PORT_S(km_i);
	v = LDR_FL_PORT_RD();
	LDR_FL_PORT_END();
	if (v == FL_ERASED)
		return E_OK;
	LDR_FL_PROG_BEGIN();
	KM_PORT_D(km_i);
	LDR_FL_PORT_WR(v);
	LDR_FL_PORT_END();
	LDR_FL_PROG_END();
	return ldr_fl_idle();
}

/*
 * S into the erased D, the KSV last (KM.KSV): a copy cut short never shows a valid KSV at D, so
 * a place that reads valid holds a whole sector
 */
static uint8_t km_copy(void)
{
	if (ldr_fl_ready() != E_OK)
		return E_FLASH;
	for (km_i = KM_FIRST; km_i < KM_END; km_i++) {
		if (km_i >= (uint16_t)UPDL_KSV_AT && km_i < (uint16_t)(UPDL_KSV_AT + UPDL_KSV_LEN))
			continue;
		wdt_kick();
		if (km_move1() != E_OK)
			return E_FLASH;
	}
	for (km_i = (uint16_t)UPDL_KSV_AT; km_i < (uint16_t)(UPDL_KSV_AT + UPDL_KSV_LEN); km_i++)
		if (km_move1() != E_OK)
			return E_FLASH;
	return E_OK;
}

/* does km_rec hold a committed record of this direction with a matching check */
static bool8_t km_rec_valid(void)
{
	static uint32_t XDATA c;

	if (km_rec[KM_OFF_COMMIT] != KM_COMMIT || km_rec[KM_OFF_DIR] != KM_DIR ||
	    km_rec[KM_OFF_FORMAT] != KM_FORMAT)
		return 0;
	c = CRC32_FINAL(crc32_buf(CRC32_INIT, km_rec, KM_CHECKED));
	if (km_rec[KM_OFF_CHECK] != HI8_24(c >> 8) || km_rec[KM_OFF_CHECK + 1u] != HI8_24(c) ||
	    km_rec[KM_OFF_CHECK_ML] != HI8((uint16_t)c) || km_rec[KM_OFF_CHECK_L] != LO8(c))
		return 0;
	return 1;
}

/* record km_i of P into km_rec; is it erased */
static bool8_t km_rec_read(void)
{
	uint8_t k;
	bool8_t blank = 1;

	KM_PORT(KM_P, km_i);
	for (k = 0u; k < KM_REC_SIZE; k++) {
		km_rec[k] = LDR_FL_PORT_RD();
		if (km_rec[k] != FL_ERASED)
			blank = 0;
	}
	LDR_FL_PORT_END();
	return blank;
}

/*
 * KM.REC: the records of P. Records are only appended: the newest VERIFIED or DONE of this
 * direction is the state, the newest record of this direction the last report; a torn record
 * (no commit byte) is used space; the first free record follows the last used one
 */
static void km_scan(void)
{
	km_state = KM_K_NONE;
	km_last = KM_K_NONE;
	km_last_step = KM_ST_START;
	km_free = 0u;
	for (km_i = 0u; km_i < KM_P_FULL; km_i += KM_REC_SIZE) {
		if (km_rec_read())
			continue;
		km_free = (uint16_t)(km_i + KM_REC_SIZE);
		if (!km_rec_valid())
			continue;
		km_last = km_rec[KM_OFF_KIND];
		km_last_step = km_rec[KM_OFF_STEP];
		if (km_last == KM_K_VERIFIED || km_last == KM_K_DONE)
			km_state = km_last;
	}
}

/* program bytes @k0..@k1 - 1 of km_rec at record km_free of P (KM.ALLOW: P only) */
static uint8_t km_rec_prog(uint8_t k0, uint8_t k1)
{
	if (km_free >= KM_P_FULL || ldr_fl_ready() != E_OK)
		return E_FLASH;
	km_i = (uint16_t)(km_free + k0);
	LDR_FL_PROG_BEGIN();
	KM_PORT(KM_P, km_i);
	for (; k0 < k1; k0++)
		LDR_FL_PORT_WR(km_rec[k0]);
	LDR_FL_PORT_END();
	LDR_FL_PROG_END();
	return ldr_fl_idle();
}

/* append the record @kind @step to P: bytes 0-14, then the commit byte alone (UP.B.REC1) */
static uint8_t km_put(uint8_t kind, uint8_t step)
{
	static uint32_t XDATA c;
	uint8_t k;
	uint8_t r;

	for (k = 0u; k < KM_REC_SIZE; k++)
		km_rec[k] = FL_ERASED;
	km_rec[KM_OFF_KIND] = kind;
	km_rec[KM_OFF_DIR] = KM_DIR;
	km_rec[KM_OFF_STEP] = step;
	km_rec[KM_OFF_FORMAT] = KM_FORMAT;
	c = CRC32_FINAL(crc32_buf(CRC32_INIT, km_rec, KM_CHECKED));
	km_rec[KM_OFF_CHECK] = HI8_24(c >> 8);
	km_rec[KM_OFF_CHECK + 1u] = HI8_24(c);
	km_rec[KM_OFF_CHECK_ML] = HI8((uint16_t)c);
	km_rec[KM_OFF_CHECK_L] = LO8(c);
	r = km_rec_prog(0u, KM_OFF_COMMIT);
	km_rec[KM_OFF_COMMIT] = KM_COMMIT;
	if (r == E_OK)
		r = km_rec_prog(KM_OFF_COMMIT, KM_REC_SIZE);
	/* read back: a record that does not read as written counts as used, not as written */
	km_i = km_free;
	km_free = (uint16_t)(km_free + KM_REC_SIZE);
	if (r != E_OK || km_rec_read() || !km_rec_valid() || km_rec[KM_OFF_KIND] != kind)
		return E_FLASH;
	km_last = kind;
	km_last_step = step;
	if (kind == KM_K_VERIFIED || kind == KM_K_DONE)
		km_state = kind;
	return E_OK;
}

/* KM.REPORT: the result as a record, unless the newest record says the same already */
static uint8_t km_report(uint8_t kind, uint8_t step)
{
	if (km_last != kind || km_last_step != step)
		(void)km_put(kind, step);
	return kind;
}

#ifndef KM_BLOCK_ONLY
/* VERIFIED is in P: erase S, check it reads erased, DONE (KM.ORDER) */
static uint8_t km_finish(void)
{
	if (!km_blank(KM_HI(KM_S), KM_MID(KM_S, 0u)) && km_erase(1) != E_OK)
		return km_report(KM_K_FAIL, KM_ST_ERASE_S);
	if (!km_blank(KM_HI(KM_S), KM_MID(KM_S, 0u)))
		return km_report(KM_K_FAIL, KM_ST_BLANK_S);
	if (km_put(KM_K_DONE, KM_ST_END) != E_OK)
		return km_report(KM_K_FAIL, KM_ST_REC);
	return KM_K_DONE;
}

/* a failed copy: D erased again so the next run starts clean (S untouched) */
static uint8_t km_fail_copy(uint8_t step)
{
	(void)km_erase(0);
	return km_report(KM_K_FAIL, step);
}

/* the move from the flash alone (keys.md "The move, from the flash alone") */
static uint8_t km_run(void)
{
	km_scan();
	km_s_ok = km_ksv_ones(KM_HI(KM_S), KM_MID(KM_S, 0u)) == (uint8_t)UPDL_KSV_ONES;
	km_d_ok = km_ksv_ones(KM_HI(KM_D), KM_MID(KM_D, 0u)) == (uint8_t)UPDL_KSV_ONES;
	if (km_state == KM_K_DONE && km_d_ok)
		return KM_K_DONE;
	/* KM.STALE: VERIFIED counts only while D holds a key sector and S is gone or equals D */
	if (km_state != KM_K_NONE && km_d_ok && (!km_s_ok || km_same())) {
		km_state = KM_K_VERIFIED;
		return km_finish();
	}
	km_state = KM_K_NONE;
	if (!km_s_ok)
		return km_report(km_d_ok ? KM_K_ALREADY : KM_K_LOST, KM_ST_START);
	if (km_d_ok && km_same()) {
		if (km_put(KM_K_VERIFIED, KM_ST_CMP) != E_OK)
			return km_report(KM_K_FAIL, KM_ST_REC);
		return km_finish();
	}
	/* KM.BOTH: D holds another key sector; a keys-only place is never erased */
	if (km_d_ok && KM_D_ONLYKEY)
		return km_report(KM_K_BOTH, KM_ST_START);
	if (km_erase(0) != E_OK)
		return km_report(KM_K_FAIL, KM_ST_ERASE_D);
	if (km_copy() != E_OK)
		return km_fail_copy(KM_ST_COPY);
	if (!km_same())
		return km_fail_copy(KM_ST_CMP);
	if (km_put(KM_K_VERIFIED, KM_ST_CMP) != E_OK)
		return km_report(KM_K_FAIL, KM_ST_REC);
	return km_finish();
}
#else
/*
 * the block alone (keys.md KM.BLOCK): S is never written, so the end is D equal to S, whatever
 * the records say; OUT programs into the erased bytes that the writer left for the block
 */
static uint8_t km_run(void)
{
	km_scan();
	km_s_ok = km_ksv_ones(KM_S_BANK, (uint16_t)(KM_S + UPDL_KSV_AT)) == (uint8_t)UPDL_KSV_ONES;
	km_d_ok = km_ksv_ones(KM_D_BANK, (uint16_t)(KM_D + UPDL_KSV_AT)) == (uint8_t)UPDL_KSV_ONES;
	if (!km_s_ok)
		return km_report(KM_K_LOST, KM_ST_START);
	if (!km_d_ok || !km_same()) {
#ifdef SILMA_KM_IN
		/* KM.BOTH: D holds another key sector; a keys-only place is never erased */
		if (km_d_ok && KM_D_ONLYKEY)
			return km_report(KM_K_BOTH, KM_ST_START);
		if (km_erase() != E_OK)
			return km_report(KM_K_FAIL, KM_ST_ERASE_D);
#endif
		if (km_copy() != E_OK)
			return km_report(KM_K_FAIL, KM_ST_COPY);
		if (!km_same())
			return km_report(KM_K_FAIL, KM_ST_CMP);
	}
	if (km_state != KM_K_DONE && km_put(KM_K_DONE, KM_ST_END) != E_OK)
		return km_report(KM_K_FAIL, KM_ST_REC);
	return KM_K_DONE;
}
#endif

/* the LEDs (chip/rl6492/gpio.c gpio_leds(), 0 = on): LED2 then LED1 */
static void km_leds(uint8_t led2, uint8_t led1)
{
	reg_wr(BOARD_PIN_LED2_REG, led2 & BOARD_PIN_LED2_MASK);
	reg_wr(BOARD_PIN_LED1_REG, led1 & BOARD_PIN_LED1_MASK);
}

void ldr_main(void)
{
	uint8_t r;

	/* the LEDs off and push-pull as gpio_safe_init() leaves them; the flash /WP pin low */
	km_leds(1u, 1u);
	reg_wr(BOARD_PIN_LED1_FN_REG, BOARD_PIN_LED1_FN);
	reg_wr(BOARD_PIN_LED2_FN_REG, BOARD_PIN_LED2_FN);
	ldr_fl_init();
	r = km_run();
	ldr_fl_close();
	/* KM.REPORT on the LEDs: DONE LED2, ALREADY both, FAIL / LOST / BOTH LED1 (red) */
	if (r == KM_K_DONE)
		km_leds(0u, 1u);
	else if (r == KM_K_ALREADY)
		km_leds(0u, 0u);
	else
		km_leds(1u, 0u);
	for (;;) /* the ISP slave answers: the bench reads P */
		wdt_kick();
}
