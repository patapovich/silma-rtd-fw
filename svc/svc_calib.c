// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The stored calibration table (spec/ddcci/README.md "Calibration table", spec/settings/README.md
 * "Calibration sectors"): 256 points of three 16-bit values in one of two flash sectors. An upload
 * always goes into the sector whose table is not in use, and its head, with the commit byte last,
 * is written only after every point was read back, so a power cut at any place leaves the old
 * table. Without an upload nothing here writes or erases, at a boot neither. Main context only.
 * Code bank 7.
 *
 * The state sits in the DDC/CI state block, and the slave's request buffer is the scratch for
 * flash reads: the linker XRAM of the DP release image is full.
 */
#include <stddef.h>
#include "lib/records.h"
#include "lib/mccs.h"
#include "lib/settings_values.h"
#include "ip/colour/colour_presets.h" /* COLOUR_PRESET_CALIBRATED */
#include "ip/dbgslave/dbgslave_ci.h"
#include "ip/flash/flash.h"
#include "hal/bl_pwm.h"
#include "hal/led_soft.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "svc/svc.h"
#include "svc/svc_calib.h"
#include "svc/svc_cec.h"
#include "svc/svc_upd.h"

#if SILMA_CALIB

/* the sector (spec/settings/README.md "Calibration sectors") */
#define CAL_SECTORS   2u
#define CAL_NONE      0xFFu  /* no sector */
#define CAL_ERASED    0xFFu  /* an erased byte */
#define CAL_H_BYTES   16u    /* the head */
#define CAL_H_FORMAT  2u     /* after two magic bytes */
#define CAL_H_SEQ     3u     /* 2 bytes, big-endian */
#define CAL_H_SUM     5u     /* 2 bytes, big-endian: CRC-16 of the points */
#define CAL_H_MX_SUM  7u     /* 2 bytes, big-endian: CRC-16 of the matrix rows */
#define CAL_H_MX      9u     /* CAL_DONE_V: the table has a matrix */
#define CAL_H_CRC     12u    /* 2 bytes, big-endian: CRC-16 of the bytes before it */
#define CAL_H_COMMIT  15u    /* written last */
#define CAL_MAGIC0_V  0x53u  /* 'S' */
#define CAL_MAGIC1_V  0x43u  /* 'C' */
#define CAL_FORMAT_V  1u     /* format number */
#define CAL_DONE_V    0x00u  /* the commit byte and a point's mark */
#define CAL_POINTS_AT 0x100u /* offset of point 0 */
#define CAL_PT_SHIFT  3u     /* 8 bytes a point: R, G, B big-endian, the mark, FF */
#define CAL_PT_MARK   6u     /* three values of 2 bytes, then the mark */
#define CAL_SUM_BYTES 2048u  /* 256 points of 8 bytes */
#define CAL_MX_ROWS   3u     /* matrix rows, stored as the points after the last */
STATIC_ASSERT(CAL_H_BYTES <= DBGSLAVE_CI_DEPTH, "the head fits the request buffer");
STATIC_ASSERT((1u << CAL_PT_SHIFT) <= FLASH_PIECE_BYTES, "a point is one program piece");
STATIC_ASSERT(CAL_H_BYTES - FLASH_PIECE_BYTES == FLASH_PIECE_BYTES, "a head is two pieces");
STATIC_ASSERT(CAL_POINTS_AT + CAL_SUM_BYTES + (CAL_MX_ROWS << CAL_PT_SHIFT) <= FLASH_SECTOR_BYTES,
	      "the points fit the sector");

/* CRC-16/CCITT-FALSE, as the settings log: both bytes start with this */
#define CAL_CRC_INIT 0xFFu
/* serial-number arithmetic, as rule SL.NEWEST */
#define CAL_SEQ_HALF 0x8000u

/* reads of CAL_H_BYTES a tick while a table is summed: 32 ticks for a whole one */
#define CAL_READS 4u
/* bytes of the erase read-back in one engine call */
#define CAL_CHECK_BYTES 128u
STATIC_ASSERT(FLASH_SECTOR_BYTES % CAL_CHECK_BYTES == 0u, "the read-back ends at the sector end");
/* BLD.FLASH: 100 % = steady on, no PWM edge for a stall to delay (as svc/svc_upd.c) */
#define CAL_STEADY_PCT 100u
/* the PWM stops at the end of its period after the 100 % set: 3.2 ms at the dark end */
#define CAL_STEADY_MS 4u
/* the longest erase and a margin: past it the flash is stuck */
#define CAL_BUSY_MS (FLASH_ERASE_MAX_MS + 50u)
/* this long without a flash write the light goes back to the user's brightness */
#define CAL_LIGHT_MS 10000u

/* the request in dbgslave_ci_buf (DDC/CI 1.1 and MCCS 2.2, table messages) */
#define RQ             dbgslave_ci_buf
#define RQ_LEN         0u
#define RQ_OP          1u
#define RQ_VCP         2u
#define RQ_OFF_HI      3u
#define RQ_OFF_LO      4u
#define RQ_SUB         5u /* 01 write a point, 02 name the point to read */
#define RQ_AT_HI       6u /* the point's number */
#define RQ_AT_LO       7u
#define RQ_RGB         8u /* three 16-bit values */
#define OP_TABLE_WRITE 0xE7u
#define OP_TABLE_READ  0xE2u
#define OP_TABLE_REPLY 0xE4u
#define SUB_WRITE      1u
#define SUB_READ       2u
#define LEN_WRITE      13u /* opcode, code, offset, 01, number, three values */
#define LEN_NAME       7u  /* opcode, code, offset, 02, number */
#define LEN_READ       4u  /* opcode, code, offset */
#define REQ_EXTRA      2u  /* bytes beside the payload: length byte, checksum */
#define REPLY_HEAD     2u  /* bytes before the opcode of a reply */
#define RGB_BYTES      6u  /* three 16-bit values */
STATIC_ASSERT(RQ_RGB + (1u << CAL_PT_SHIFT) == DBGSLAVE_CI_DEPTH, "a point piece in the buffer");
STATIC_ASSERT(LEN_WRITE + REQ_EXTRA <= DBGSLAVE_CI_DEPTH, "a point message fits the slave");

#define LUT_ENTRIES 256u /* points of a curve */
#define LUT_BITS    16u  /* bits of a value */
#define LUT_REPLY   9u   /* VCP 0x73: 2 bytes of entries a curve, then its bits */

enum cal_phase {
	CAL_PH_IDLE,
	CAL_PH_BOOT,   /* the heads are read at the next tick */
	CAL_PH_FIRST,  /* the newest table is summed */
	CAL_PH_SECOND, /* the other one, after the newest failed */
	CAL_PH_COMMIT, /* the uploaded table is summed, then its head written */
};

/**
 * struct cal_svc - the table's state
 * @phase: enum cal_phase
 * @have: the sector of the table in use, CAL_NONE without one
 * @up: the sector of a started upload, CAL_NONE without one
 * @lit: the backlight is held steady for flash writes
 * @sec: the sector being summed
 * @seq: sequence number of the table in @have (at a boot: of the head in @sec)
 * @off: bytes summed so far
 * @crc_hi: running CRC-16, high byte
 * @crc_lo: low byte
 * @want_hi: the CRC-16 of the points in the head of @sec, high byte
 * @want_lo: low byte
 * @t0: k_now16() at the last flash write
 * @at: flash address of the step, its low 16 bits (AT)
 * @rd: the point a host reads next
 * @pt: at_point(): the point
 * @from: piece_put(): the first byte in the request buffer; svc_calib_points(): the part
 *
 * The last two in place of arguments: those cost linker XRAM for good.
 */
struct cal_svc {
	uint8_t phase;
	uint8_t have;
	uint8_t up;
	uint8_t lit;
	uint8_t sec;
	uint16_t seq;
	uint16_t off;
	uint8_t crc_hi;
	uint8_t crc_lo;
	uint8_t want_hi;
	uint8_t want_lo;
	uint16_t t0;
	uint16_t at;
	uint8_t rd;
	uint8_t pt;
	uint8_t from;
};

/* fixed XDATA, the end of the DDC/CI state block (spec/settings/README.md "State block") */
static struct cal_svc XDATA __at(X_CALIB_SVC) cal;
STATIC_ASSERT(sizeof(struct cal_svc) <= X_HDMI_HR - X_CALIB_SVC,
	      "the table's state fits its place");

/*
 * the matrix: in linker XRAM, as the state block is full. The rows are the points 256 .. 258 of the
 * messages
 */
static uint8_t XDATA cal_mx;      /* the table in use has one */
static uint8_t XDATA cal_high;    /* cal.pt counts from 256, set in svc_calib_serve() alone */
static uint8_t XDATA cal_rd_high; /* cal.rd does */
#define PT_HIGH()     (cal_high != 0u)
#define pt_high(v)    (cal_high = (v))
#define pt_rd_high(v) (cal_rd_high = (v))
#define PT_RD_HIGH()  cal_rd_high
#define mx_put(v)     (cal_mx = (v))
#define TABLE_MX()    (cal_mx != 0u && cal.have != CAL_NONE ? CAL_SECTORS : 0u)
/* a point number: the table, or a row */
#define PT_WRONG(hi, lo) ((hi) > 1u || ((hi) == 1u && (lo) >= CAL_MX_ROWS))

/* the flash address of the step: both sectors lie in one 64 KB bank of the part */
#define AT_BANK(a) ((a) & 0xFF0000UL) /* the address without its low 16 bits */
#define AT_LOW(a)  ((uint16_t)(a))
#define AT         (AT_BANK(FLASH_CALIB_A_START) | cal.at)
STATIC_ASSERT(AT_BANK(FLASH_CALIB_A_START) == AT_BANK(FLASH_CALIB_B_START),
	      "one high byte for both");

/* one more byte into the running CRC: the polynomial 0x1021 for a whole byte at once */
static void crc_add(uint8_t v)
{
	v ^= cal.crc_hi;
	v ^= v >> 4;
	cal.crc_hi = cal.crc_lo ^ (uint8_t)(v << 4) ^ (v >> 3);
	cal.crc_lo = v ^ (uint8_t)(v << 5);
}

static void crc_start(void)
{
	cal.crc_hi = CAL_CRC_INIT;
	cal.crc_lo = CAL_CRC_INIT;
}

/* cal.at = point cal.pt of sector @s */
static void at_point(uint8_t s)
{
	cal.at = (uint16_t)cal.pt << CAL_PT_SHIFT;
	cal.at += s != 0u ? AT_LOW(FLASH_CALIB_B_START) + CAL_POINTS_AT :
			    AT_LOW(FLASH_CALIB_A_START) + CAL_POINTS_AT;
	/* cppcheck-suppress knownConditionTrueFalse ; images without the matrix */
	if (PT_HIGH())
		cal.at += CAL_SUM_BYTES;
}

/* cal.at = the start of sector @s */
static void at_sector(uint8_t s)
{
	cal.pt = 0u;
	at_point(s);
	cal.at -= CAL_POINTS_AT;
}

/* the CRC of the head in the request buffer */
static void head_sum(void)
{
	uint8_t i;

	crc_start();
	for (i = 0u; i < CAL_H_CRC; i++)
		crc_add(RQ[i]);
}

/* the head in the request buffer is complete */
static bool head_ok(void)
{
	if (RQ[0] != CAL_MAGIC0_V || RQ[1] != CAL_MAGIC1_V || RQ[CAL_H_FORMAT] != CAL_FORMAT_V ||
	    RQ[CAL_H_COMMIT] != CAL_DONE_V)
		return false;
	head_sum();
	if (cal.crc_hi != RQ[CAL_H_CRC] || cal.crc_lo != RQ[CAL_H_CRC + 1u])
		return false;
	return true;
}

/* the CRC of the matrix rows of sector @s; the count of rows there, their marks */
static uint8_t rows_sum(uint8_t s)
{
	uint8_t k;
	uint8_t i;
	uint8_t n = 0u;

	crc_start();
	for (k = 0u; k < CAL_MX_ROWS; k++) {
		cal.pt = k;
		at_point(s);
		cal.at += CAL_SUM_BYTES;
		flash_read(AT, RQ, 1u << CAL_PT_SHIFT);
		if (RQ[CAL_PT_MARK] == CAL_DONE_V)
			n++;
		for (i = 0u; i < 1u << CAL_PT_SHIFT; i++)
			crc_add(RQ[i]);
	}
	return n;
}

/* the matrix of the table that was just checked: one that fails its CRC is left out */
static void rows_check(void)
{
	uint8_t n = rows_sum(cal.have);

	at_sector(cal.have);
	flash_read(AT, RQ, CAL_H_BYTES);
	mx_put(0u);
	if (n == CAL_MX_ROWS && RQ[CAL_H_MX] == CAL_DONE_V && RQ[CAL_H_MX_SUM] == cal.crc_hi &&
	    RQ[CAL_H_MX_SUM + 1u] == cal.crc_lo)
		mx_put(1u);
}

/* the CRC of the rows, just made, into the head in the request buffer */
static void rows_head(uint8_t n)
{
	if (n == 0u)
		return;
	RQ[CAL_H_MX_SUM] = cal.crc_hi;
	RQ[CAL_H_MX_SUM + 1u] = cal.crc_lo;
	RQ[CAL_H_MX] = CAL_DONE_V;
}

static void sum_start(uint8_t phase)
{
	cal.off = 0u;
	crc_start();
	cal.phase = phase;
}

/* the newest complete head of the sectors but @skip: its table is summed next, or none is there */
static void head_pick(uint8_t skip, uint8_t phase)
{
	uint8_t s;
	uint16_t q;

	cal.sec = CAL_NONE;
	for (s = 0u; s < CAL_SECTORS; s++) {
		if (s == skip)
			continue;
		at_sector(s);
		flash_read(AT, RQ, CAL_H_BYTES);
		if (!head_ok())
			continue;
		q = U16(RQ[CAL_H_SEQ], RQ[CAL_H_SEQ + 1u]);
		if (cal.sec != CAL_NONE && (uint16_t)(q - cal.seq) >= CAL_SEQ_HALF)
			continue;
		cal.sec = s;
		cal.seq = q;
		cal.want_hi = RQ[CAL_H_SUM];
		cal.want_lo = RQ[CAL_H_SUM + 1u];
	}
	if (cal.sec == CAL_NONE)
		cal.phase = CAL_PH_IDLE;
	else
		sum_start(phase);
}

/* the user's brightness again; an update session keeps the light steady for itself */
static void light_back(void)
{
	if (cal.lit == 0u || svc_upd_hold())
		return;
	cal.lit = 0u;
	svc_bl_brightness(svc_set_get(SV_BRIGHTNESS));
}

/* BLD.FLASH: the backlight steady, then the write window; false: refused, nothing open */
static bool win_open(void)
{
	cal.t0 = k_now16();
	/* cppcheck-suppress [knownConditionTrueFalse,duplicateExpression] ; constant without PWM */
	if (cal.lit == 0u || bl_pwm_quiet() != BL_PWM_QUIET_ALL)
		svc_bl_now(CAL_STEADY_PCT);
	cal.lit = 1u;
	/* cppcheck-suppress duplicateExpression ; bl_pwm_quiet() is constant without the PWM */
	while (bl_pwm_quiet() != BL_PWM_QUIET_ALL)
		if ((uint16_t)(k_now16() - cal.t0) > CAL_STEADY_MS)
			return false;
	/* a window the settings store holds is refused and stays its own */
	if (flash_open() != E_OK)
		return false;
	return true;
}

/* the started program or erase ends; the window closed; @e or a stuck flash */
static uint8_t win_close(uint8_t e)
{
	cal.t0 = k_now16();
	while (flash_busy()) {
		if ((uint16_t)(k_now16() - cal.t0) > CAL_BUSY_MS) {
			e = E_BUSY;
			break;
		}
	}
	flash_close();
	cal.t0 = k_now16();
	return e;
}

/* @n bytes of the request buffer from cal.from on to AT, one piece, read back; then past them */
static bool piece_put(uint8_t n)
{
	if (!win_open())
		return false;
	if (win_close(flash_program(AT, RQ + cal.from, n)) != E_OK)
		return false;
	if (flash_verify(AT, RQ + cal.from, n) != E_OK)
		return false;
	cal.at += n;
	cal.from += n;
	return true;
}

/* sector cal.up erased and read back blank */
static bool blank(void)
{
	uint8_t e;
	uint8_t i;

	/* the core stands still in an erase: not with a CEC frame */
	if (!svc_cec_quiet() || !win_open())
		return false;
	at_sector(cal.up);
	k_checkin = 1; /* FL.DOG: the erase starts with a fresh check-in */
	/* a dimmed green LED dark over the erase stall (spec/led.md "Green LED") */
	led_soft_erase_begin();
	e = flash_erase(AT);
	led_soft_erase_end();
	if (win_close(e) != E_OK)
		return false;
	k_checkin = 1;
	for (i = 0u; i < FLASH_SECTOR_BYTES / CAL_CHECK_BYTES; i++) {
		if (flash_verify(AT, NULL, CAL_CHECK_BYTES) != E_OK)
			return false;
		cal.at += CAL_CHECK_BYTES;
	}
	return true;
}

/* does point @n of the upload have its mark */
static bool written(uint8_t n)
{
	cal.pt = n;
	at_point(cal.up);
	if (flash_verify(AT + CAL_PT_MARK, NULL, 1u) == E_OK)
		return false;
	return true;
}

/*
 * a point of an upload. Point 0 starts one; the same point 0 again before point 1 is a message sent
 * twice. A point that is there stays as it is: a host reads the points back before it commits
 */
static void point(void)
{
	uint8_t n = RQ[RQ_AT_LO];

	/* cppcheck-suppress knownConditionTrueFalse ; images without the matrix */
	if (n == 0u && !PT_HIGH() && (cal.up == CAL_NONE || written(1u))) {
		cal.up = cal.have == 0u ? 1u : 0u;
		if (!blank()) {
			cal.up = CAL_NONE;
			return;
		}
	}
	if (cal.up == CAL_NONE || written(n))
		return;
	/* over the checksum and the byte after it: the mark, programmed last */
	RQ[RQ_RGB + CAL_PT_MARK] = CAL_DONE_V;
	RQ[RQ_RGB + CAL_PT_MARK + 1u] = CAL_ERASED;
	cal.from = RQ_RGB;
	(void)piece_put(CAL_PT_MARK + 1u);
}

/*
 * a new table is in use: the preset that shows it, live as from any host, then saved as by a key:
 * without it the calibration would be gone at the next boot (CAL.SOURCE)
 */
static void preset_save(void)
{
	(void)svc_set_put(SV_COLOUR, COLOUR_PRESET_CALIBRATED, SV_SRC_DDC);
	(void)svc_set_put(SV_COLOUR, COLOUR_PRESET_CALIBRATED, SV_SRC_KEY);
	svc_disp_calib();
}

/* the head of the uploaded table, the commit byte alone and last; its sum is in the CRC */
static void head_write(void)
{
	uint8_t i;
	uint8_t rows;

	cal.want_hi = cal.crc_hi;
	cal.want_lo = cal.crc_lo;
	rows = rows_sum(cal.up);
	/* a part of a matrix is as a point that is missing: the upload goes on */
	/* cppcheck-suppress knownConditionTrueFalse ; images without the matrix */
	if (rows != 0u && rows != CAL_MX_ROWS)
		return;
	cal.off = 1u; /* the first number of a board */
	if (cal.have != CAL_NONE)
		cal.off += cal.seq;
	for (i = 0u; i < CAL_H_BYTES; i++)
		RQ[i] = CAL_ERASED;
	RQ[0] = CAL_MAGIC0_V;
	RQ[1] = CAL_MAGIC1_V;
	RQ[CAL_H_FORMAT] = CAL_FORMAT_V;
	RQ[CAL_H_SEQ] = HI8(cal.off);
	RQ[CAL_H_SEQ + 1u] = LO8(cal.off);
	RQ[CAL_H_SUM] = cal.want_hi;
	RQ[CAL_H_SUM + 1u] = cal.want_lo;
	rows_head(rows);
	head_sum();
	RQ[CAL_H_CRC] = cal.crc_hi;
	RQ[CAL_H_CRC + 1u] = cal.crc_lo;
	RQ[CAL_H_COMMIT] = CAL_DONE_V;
	at_sector(cal.up);
	cal.from = 0u;
	if (piece_put(FLASH_PIECE_BYTES) && piece_put(FLASH_PIECE_BYTES - 1u) && piece_put(1u)) {
		cal.have = cal.up;
		cal.seq = cal.off;
		mx_put(rows);
		preset_save();
	}
	/* written or not: the next table starts with an erase */
	cal.up = CAL_NONE;
}

/* the whole table is summed: at a boot it is taken or the other one tried, else committed */
static void sum_done(void)
{
	if (cal.phase == CAL_PH_COMMIT) {
		cal.phase = CAL_PH_IDLE;
		head_write();
		light_back();
	} else if (cal.crc_hi == cal.want_hi && cal.crc_lo == cal.want_lo) {
		cal.have = cal.sec;
		cal.phase = CAL_PH_IDLE;
		rows_check();
		svc_disp_calib();
	} else if (cal.phase == CAL_PH_FIRST) {
		head_pick(cal.sec, CAL_PH_SECOND);
	} else {
		cal.phase = CAL_PH_IDLE;
	}
}

/* the next CAL_H_BYTES bytes of the points; false: a point is missing */
static bool sum_part(void)
{
	uint8_t i;

	cal.pt = 0u;
	at_point(cal.sec);
	cal.at += cal.off;
	flash_read(AT, RQ, CAL_H_BYTES);
	for (i = 0u; i < CAL_H_BYTES; i++) {
		if ((i & (FLASH_PIECE_BYTES - 1u)) == CAL_PT_MARK && RQ[i] != CAL_DONE_V)
			return false;
		crc_add(RQ[i]);
	}
	cal.off += CAL_H_BYTES;
	return true;
}

void svc_calib_start(void) BANKED
{
	uint8_t i;

	/* crt0 does not clear the state block */
	for (i = 0u; i < sizeof(cal); i++)
		((uint8_t XDATA *)&cal)[i] = 0u;
	cal.have = CAL_NONE;
	cal.up = CAL_NONE;
	cal.phase = CAL_PH_BOOT;
	mx_put(0u);
	pt_high(0u);
	pt_rd_high(0u);
}

void svc_calib_tick(void) BANKED
{
	uint8_t k;

	if (cal.phase == CAL_PH_IDLE) {
		if (cal.lit != 0u && (uint16_t)(k_now16() - cal.t0) >= CAL_LIGHT_MS)
			light_back();
		return;
	}
	if (cal.phase == CAL_PH_BOOT) {
		head_pick(CAL_NONE, CAL_PH_FIRST);
		return;
	}
	for (k = 0u; k < CAL_READS; k++) {
		if (!sum_part()) {
			/* an upload goes on: the host sends the missing point and commits again */
			if (cal.phase == CAL_PH_COMMIT) {
				cal.phase = CAL_PH_IDLE;
				return;
			}
			cal.crc_hi = (uint8_t)~cal.want_hi;
			cal.off = CAL_SUM_BYTES;
		}
		if (cal.off == CAL_SUM_BYTES) {
			sum_done();
			return;
		}
	}
}

/* a table write: a point, or the number of the point to read */
static void table_write(void)
{
	if (RQ[RQ_VCP] != VCP_LUT_POINT || RQ[RQ_OFF_HI] != 0u || RQ[RQ_OFF_LO] != 0u)
		return;
	if (PT_WRONG(RQ[RQ_AT_HI], RQ[RQ_AT_LO]))
		return;
	if (RQ[RQ_SUB] == SUB_READ && RQ[RQ_LEN] == (MCCS_LEN_FLAG | LEN_NAME)) {
		cal.rd = RQ[RQ_AT_LO];
		pt_rd_high(RQ[RQ_AT_HI]);
		/* one that comes while a table is summed is dropped: the host sends it again */
	} else if (RQ[RQ_SUB] == SUB_WRITE && RQ[RQ_LEN] == (MCCS_LEN_FLAG | LEN_WRITE) &&
		   cal.phase == CAL_PH_IDLE) {
		pt_high(RQ[RQ_AT_HI]);
		point();
		pt_high(0u);
	}
}

uint8_t svc_calib_serve(void) BANKED
{
	uint8_t n = RQ_SUB;
	uint8_t i;

	if (RQ[RQ_VCP] != VCP_LUT_SIZE && RQ[RQ_VCP] != VCP_LUT_POINT)
		return SVC_CALIB_NOT_MINE;
	if (RQ[RQ_OP] == OP_TABLE_WRITE) {
		table_write();
		return 0u;
	}
	if (RQ[RQ_OP] != OP_TABLE_READ || RQ[RQ_LEN] != (MCCS_LEN_FLAG | LEN_READ))
		return SVC_CALIB_NOT_MINE;
	/*
	 * the reply over the request: its offset stays; a read at any other offset gets no data,
	 * the end of the table value
	 */
	if ((RQ[RQ_OFF_HI] | RQ[RQ_OFF_LO]) == 0u) {
		if (RQ[RQ_VCP] == VCP_LUT_SIZE) {
			for (; n < RQ_SUB + RGB_BYTES; n += sizeof(uint16_t)) {
				RQ[n] = HI8(LUT_ENTRIES);
				RQ[n + 1u] = LO8(LUT_ENTRIES);
			}
			for (; n < RQ_SUB + LUT_REPLY; n++)
				RQ[n] = LUT_BITS;
		} else {
			/* a point that is not there: the null message, not a value */
			i = cal.up != CAL_NONE ? cal.up : cal.have;
			if (i == CAL_NONE)
				return SVC_CALIB_NOT_MINE;
			cal.pt = cal.rd;
			pt_high(PT_RD_HIGH());
			at_point(i);
			pt_high(0u);
			flash_read(AT, RQ + RQ_SUB, CAL_PT_MARK + 1u);
			if (RQ[RQ_SUB + CAL_PT_MARK] != CAL_DONE_V)
				return SVC_CALIB_NOT_MINE;
			n += RGB_BYTES;
		}
	}
	RQ[0] = MCCS_DISPLAY_ADDR;
	RQ[1] = MCCS_LEN_FLAG | (uint8_t)(n - REPLY_HEAD);
	RQ[RQ_VCP] = OP_TABLE_REPLY;
	RQ[n] = MCCS_REPLY_CS_SEED;
	for (i = 0u; i < n; i++)
		RQ[n] ^= RQ[i];
	return n + 1u;
}

void svc_calib_commit(void) BANKED
{
	if (cal.up == CAL_NONE || cal.phase != CAL_PH_IDLE)
		return;
	cal.sec = cal.up;
	sum_start(CAL_PH_COMMIT);
}

uint8_t svc_calib_table(void) BANKED
{
	STATIC_ASSERT((uint8_t)(CAL_NONE + 1u) == 0u, "no sector = 0");
	return (uint8_t)(cal.have + 1u + TABLE_MX());
}

STATIC_ASSERT(SVC_CALIB_PART_POINTS * sizeof(uint16_t) == DBGSLAVE_CI_DEPTH,
	      "a part fills the request buffer");

const uint8_t XDATA *svc_calib_points(uint8_t part) BANKED
{
	uint8_t i;

	cal.from = part;
	cal.pt = (uint8_t)(cal.from * SVC_CALIB_PART_POINTS);
	at_point(cal.have);
	cal.at += cal.from / SVC_CALIB_PARTS * sizeof(uint16_t); /* the channel */
	for (i = 0u; i < DBGSLAVE_CI_DEPTH; i += sizeof(uint16_t)) {
		flash_read(AT, RQ + i, sizeof(uint16_t));
		cal.at += 1u << CAL_PT_SHIFT;
	}
	return RQ;
}

const uint8_t XDATA *svc_calib_row(uint8_t row) BANKED
{
	cal.pt = row;
	at_point(cal.have);
	cal.at += CAL_SUM_BYTES;
	flash_read(AT, RQ, RGB_BYTES);
	return RQ;
}

#endif /* SILMA_CALIB */
