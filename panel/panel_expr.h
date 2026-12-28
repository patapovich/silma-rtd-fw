/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * panel_expr.h - formula helpers of the generated panel profiles (tools/gen_panel.py writes
 * panel_profile.c from spec/edp/panel_profile.tsv). The generated formulas are unsigned long long
 * constant expressions, folded by the compiler; gen_panel checks that every intermediate fits, and
 * each formula carries a STATIC_ASSERT against the generator's value.
 */
#ifndef SILMA_PANEL_PANEL_EXPR_H
#define SILMA_PANEL_PANEL_EXPR_H

#define PANEL_BYTE_BITS 8ull /* bits in a byte (C language) */
#define PANEL_BYTE_MASK ((1ull << PANEL_BYTE_BITS) - 1ull)

/**
 * PANEL_B0() - byte 0 (bits 7:0) of a formula value
 * @x: unsigned long long constant expression
 */
#define PANEL_B0(x) ((x) & PANEL_BYTE_MASK)

/**
 * PANEL_B1() - byte 1 (bits 15:8) of a formula value
 * @x: unsigned long long constant expression
 */
#define PANEL_B1(x) (((x) >> PANEL_BYTE_BITS) & PANEL_BYTE_MASK)

/**
 * PANEL_B2() - byte 2 (bits 23:16) of a formula value
 * @x: unsigned long long constant expression
 */
#define PANEL_B2(x) (((x) >> (PANEL_BYTE_BITS + PANEL_BYTE_BITS)) & PANEL_BYTE_MASK)

/**
 * PANEL_RDIV() - division rounded to the nearest integer, halves up
 * @a: dividend, unsigned long long constant expression
 * @b: divisor, not 0
 *
 * (2a + b) / 2b, written with sums so that no number but 0 and 1 appears.
 */
#define PANEL_RDIV(a, b) (((a) + (a) + (b)) / ((b) + (b)))

/**
 * PANEL_CDIV() - division rounded up
 * @a: dividend, unsigned long long constant expression
 * @b: divisor, not 0
 */
#define PANEL_CDIV(a, b) (((a) + (b) - 1ull) / (b))

#endif /* SILMA_PANEL_PANEL_EXPR_H */
