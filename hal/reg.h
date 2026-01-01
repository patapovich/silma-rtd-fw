/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Register access. The SDCC rules of CONTRIBUTING.md are built into these helpers:
 *  - every access is one byte through an __xdata pointer (no generic pointers, no MOVX @Ri);
 *  - reg_upd() is exactly one read and one write;
 *  - multi-byte registers are accessed byte by byte, most significant byte at the lowest address,
 * in ascending address order, the value evaluated once. The address argument should be a
 * compile-time constant (chip/rl6492/fields.h): the never-write gate reads the constant addresses
 * from the generated assembly.
 */
#ifndef SILMA_HAL_REG_H
#define SILMA_HAL_REG_H

#include "port/compiler.h"

/* a host test may give its own register model first (tests/host/test_osd_player.c) */
#ifndef REG8
#define REG8(a) (*(volatile uint8_t XDATA *)(uint16_t)(a))
#endif

#define reg_rd(a) (REG8(a))
/* Expression macros (no do/while wrapper, so the AST gates see no loop). */
#define reg_wr(a, v) ((void)(REG8(a) = (uint8_t)(v)))
/* (a) = ((a) & ~m) | (v & m): one read, one write */
#define reg_upd(a, m, v)                                                                   \
	((void)(REG8(a) = (uint8_t)((uint8_t)(REG8(a) & (uint8_t)(0xFFu ^ (uint8_t)(m))) | \
				    (uint8_t)((uint8_t)(v) & (uint8_t)(m)))))
/*
 * reg_upd() values that name no field: every field of the mask cleared / set (reg_upd ands v with
 * m)
 */
#define REG_FIELDS_OFF 0u
#define REG_FIELDS_ON  0xFFu
#define reg_set(a, m)  ((void)(REG8(a) |= (uint8_t)(m)))
#define reg_clr(a, m)  ((void)(REG8(a) &= (uint8_t)(0xFFu ^ (uint8_t)(m))))

/**
 * reg_wr16be() - write a 16-bit value to two neighbour registers, high byte first
 * @a: address of the high byte
 * @v: value
 *
 * Context: main context only.
 */
void reg_wr16be(uint16_t a, uint16_t v);

/**
 * reg_rd16be() - read a 16-bit value from two neighbour registers, high byte first
 * @a: address of the high byte
 *
 * Context: main context only.
 * Return: the value.
 */
uint16_t reg_rd16be(uint16_t a);

/* Plain XDATA byte at a run-time address (debug slave peek, copies). */
#define XBYTE(a) (*(volatile uint8_t XDATA *)(uint16_t)(a))

/*
 * Field access through the generated register model (chip/<chip>/fields.h, spec/chip/README.md). F
 * is a field name of fields.h (P9D_63_PSM, MCU_FFEA_CLR_WDT, ...), R a register name (P9D_63,
 * MCU_FFEA, ...). Access is enforced by token pasting: fields.h defines F_WR_OK only for writable
 * fields (RW, WO, RW4) and F_W1C_OK only for write-1-to-clear fields, so writing an RO field, or a
 * W1C field through reg_fwr(), does not compile. A constant value outside the field does not
 * compile either (reg_fval: the array size of the check is not a constant then, which SDCC 4.6.5
 * rejects; a negative array size it accepts silently). Run-time values: reg_fval_rt() masks. All
 * are expression macros (no do/while: the AST gates see no loop) and macros, never functions (they
 * are used in handlers; the threads gate forbids functions shared by main and handlers).
 */
extern uint8_t silma_field_value_out_of_range; /* never defined: named only inside sizeof() */
#define REG_CONST_CHECK(e) (0u * sizeof(char[(e) ? silma_field_value_out_of_range : 1u]))
#define reg_fval(F, v)                                                          \
	((uint8_t)((uint8_t)((uint8_t)((uint8_t)(v) << F##_SHIFT) & F##_MASK) + \
		   (uint8_t)REG_CONST_CHECK((v) > (F##_MASK >> F##_SHIFT))))
/*
 * Run-time value. A shift-0 field is only masked: SDCC 4.6.5 keeps it in the accumulator, the
 * shift form costs a register move there (m1b-debt scripts/asm_cmp.sh); the condition is a
 * compile-time constant.
 */
#define reg_fval_rt(F, v)                                                                   \
	((uint8_t)(F##_SHIFT ? (uint8_t)((uint8_t)((uint8_t)(v) << F##_SHIFT) & F##_MASK) : \
			       (uint8_t)((uint8_t)(v) & F##_MASK)))
/*
 * Field read: the field value, shifted down. One read.
 */
#define reg_frd(F) ((uint8_t)((uint8_t)(REG8(F##_REG) & F##_MASK) >> F##_SHIFT))
/*
 * Field test: non-zero when a bit of the field is set (not the field value). One read, a bit test
 * for a one-bit field, where reg_frd(F) != 0 costs a mask and a compare.
 */
#define reg_ftest(F) ((uint8_t)(REG8(F##_REG) & F##_MASK))
/*
 * Largest value of field F (all its bits set), a compile-time constant: a count or a clamp limit
 * taken from the field width instead of a typed number.
 */
#define REG_FMAX(F) (F##_MASK >> F##_SHIFT)
/*
 * Field F of a byte v read before (shifted down): no register access. Shift, then mask: the form
 * SDCC 4.6.5 keeps in the accumulator (m1b-debt scripts/asm_cmp.sh, logs/asm-trim.log).
 */
#define REG_VGET(F, v) ((uint8_t)((uint8_t)((uint8_t)(v) >> F##_SHIFT) & REG_FMAX(F)))
/*
 * Run-time value v placed into field F, the bits above the field width dropped first (mask, then
 * shift); no register access. Use reg_fval_rt() where v is known to fit.
 */
#define REG_VPUT(F, v) ((uint8_t)((uint8_t)((v) & REG_FMAX(F)) << F##_SHIFT))
/*
 * Run-time value v placed into field F without a mask: the caller's expression cannot exceed the
 * field (for example a byte shifted right by the width of the fields below it).
 */
#define REG_VPLACE(F, v) ((uint8_t)((uint8_t)(v) << F##_SHIFT))
/*
 * Part of a value that spans several fields (a base address or a position cut over registers):
 * the bits of v from bit lo up, as a byte; the field write keeps the bits of its own width
 * (reg_fwr_rt masks). lo = the sum of the widths (F_WIDTH) of the fields that hold the bits below.
 * No register access.
 */
#define REG_VFROM(v, lo) ((uint8_t)((uint16_t)(v) >> (lo)))
/*
 * Field test of a value read before (v, a byte of register R of field F): non-zero when a bit of
 * the field is set. No read and no register access (upper case: not a reg_*() call of the layer
 * count); the same code as the test written out.
 */
#define REG_VTEST(F, v) ((v) & F##_MASK)
/*
 * Field write, one read and one write: the bits of the other writable fields are kept (F_KEEP), the
 * RO, reserved, W1C and write-only bits of the register get their write value (F_FIXED: normally 0
 * = no effect), so a field write never clears a W1C flag by writing back a 1 it read. No read at
 * all when nothing is kept.
 */
#define reg_fwr(F, v)                                                                              \
	((void)F##_WR_OK,                                                                          \
	 (void)(REG8(F##_REG) =                                                                    \
			(uint8_t)((F##_KEEP ? (uint8_t)(REG8(F##_REG) & F##_KEEP) : (uint8_t)0u) | \
				  F##_FIXED | reg_fval(F, v))))
#define reg_fwr_rt(F, v)                                                                           \
	((void)F##_WR_OK,                                                                          \
	 (void)(REG8(F##_REG) =                                                                    \
			(uint8_t)((F##_KEEP ? (uint8_t)(REG8(F##_REG) & F##_KEEP) : (uint8_t)0u) | \
				  F##_FIXED | reg_fval_rt(F, v))))
/**
 * reg_fwr_name() - write a named value of fields.h into its field
 * @F: field name of fields.h (writable: F_WR_OK)
 * @n: named value <FIELD>_<NAME> of fields.h, already in its place in the byte; a compile-time
 *     constant (the check below takes no other), so its second expansion in the write has no
 *     side effect
 *
 * The same write as reg_fwr() of the field value. The name must lie inside the field (no bit
 * outside F_MASK; compile-time check), so the caller needs no hand shift by <FIELD>_SHIFT.
 */
#define reg_fwr_name(F, n)                                        \
	((void)REG_CONST_CHECK(((n) & (uint8_t)~F##_MASK) != 0u), \
	 reg_fwr(F, (uint8_t)((uint8_t)(n) >> F##_SHIFT)))
/*
 * The only writer of a W1C field: writes 1 into this field only, 0 into the other W1C fields (no
 * effect), keeps the writable bits (F_KEEP; no read when there are none).
 */
#define reg_clear(F)                                                                               \
	((void)F##_W1C_OK,                                                                         \
	 (void)(REG8(F##_REG) =                                                                    \
			(uint8_t)((F##_KEEP ? (uint8_t)(REG8(F##_REG) & F##_KEEP) : (uint8_t)0u) | \
				  F##_FIXED | F##_CLEAR)))
/*
 * Read-and-write-back clear of every W1C flag that is set (register with W1C fields only): one
 * read, one write.
 */
#define reg_ack_rb(R) ((void)R##_ACKRB_OK, (void)(REG8(R##_REG) = REG8(R##_REG)))
/*
 * Byte composer: a whole-byte write of register R. v is built from field values (reg_fval(), named
 * values, F_CLEAR for a W1C bit to clear); an RO or reserved bit in v does not compile, those bits
 * get R_FIXED.
 */
#define reg_wr_byte(R, v)                                     \
	reg_wr(R##_REG, (uint8_t)((uint8_t)(v) | R##_FIXED) + \
				(uint8_t)REG_CONST_CHECK((v) & R##_NOWR_MASK))

#endif /* SILMA_HAL_REG_H */
