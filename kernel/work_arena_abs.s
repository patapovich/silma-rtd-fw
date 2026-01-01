; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; The shared XDATA work arena (lib/work_arena.h) at a fixed address below the linker's XRAM window:
; RL6432 images, whose window E800-F6FF has no room for it (kernel/kshared.h, the fixed XDATA map).
; Here and not in C: SDCC compiles every access through an object with __at as a pointer access,
; 1.2 KB more code in bank 4. The size is WORK_ARENA_BYTES.
	.module	work_arena_abs
	.globl	_work_arena

	.area	XABS	(ABS,XDATA)
	.org	0xDBC0
_work_arena:
	.ds	448
