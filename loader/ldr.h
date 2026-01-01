/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The loader of bank 0 (spec/update/boot.md, layout L1 of spec/update/layout.md): its own link,
 * no code banking of its own, no interrupts. It decides with lib/upd (upd_boot()), installs when
 * the boot record log asks for it, and hands over to the live slot's home bank (UP.B.HAND). The
 * key move tool (spec/update/keys.md, loader/km_main.c) is the other program of bank 0: the same
 * vectors and crt0, its own ldr_main(). The flash primitives of both: loader/ldr_fl.h.
 */
#ifndef SILMA_LOADER_LDR_H
#define SILMA_LOADER_LDR_H

#include "port/compiler.h"

/**
 * ldr_handover() - map the home bank and run the image's crt0 (UP.B.HAND); never returns
 * @bank: the home bank
 *
 * loader/ldr_crt0.s: A = @bank, DPTR = FFFF, jump to the shared routine at 0x0078.
 * Context: loader, interrupts off, the clock back on the crystal.
 */
void ldr_handover(uint8_t bank);

/**
 * ldr_main() - the bank 0 program after crt0, never returns
 *
 * The loader (loader/ldr_main.c): clock, decision, install, hand-over or recovery. The key move
 * tool (loader/km_main.c): the move from the flash alone, its report.
 * Context: reset, from loader/ldr_crt0.s.
 */
void ldr_main(void);

#endif /* SILMA_LOADER_LDR_H */
