; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; The shared XDATA work arena (lib/work_arena.h) at a fixed address below the linker's XRAM window:
; layout L1b images of the RL6492 with the USB-C input, whose window E800-FCFF has no room for the
; arena and the updater (kernel/kshared.h, the fixed XDATA map: X_WORK_DP). Here and not in C for
; the reason of kernel/work_arena_abs.s. The size is WORK_ARENA_BYTES. Nothing at boot clears this
; memory: the arena's users write every value before they read it.
	.module	work_arena_dp_abs
	.globl	_work_arena

	.area	XABS	(ABS,XDATA)
	.org	0xDE00
_work_arena:
	.ds	448
