; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; The shared XDATA work arena (lib/work_arena.h) at a fixed address below the linker's XRAM window:
; RL6432 images, whose window E800-F6FF has no room for it (kernel/kshared.h, the fixed XDATA map).
; Here and not in C: SDCC compiles every access through an object with __at as a pointer access,
; 1.2 KB more code in bank 4. The size is WORK_ARENA_BYTES.
;
; Behind it, DD80-DDEB, the work structs with a place of their own (lib/work_arena.h WORK_ABS_*,
; which the modules check): the fine tune's (lib/disp_tune.c) and the slider bars'
; (ip/osd/osd_bar.c). Nothing at boot clears this memory: their modules write every value before
; they read it.
	.module	work_arena_abs
	.globl	_work_arena
	.globl	_tn
	.globl	_vr
	.globl	_br
	.globl	_bw

	.area	XABS	(ABS,XDATA)
	.org	0xDBC0
_work_arena:
	.ds	448
	.org	0xDD80
_tn:
	.ds	40
_vr:
	.ds	16
_br:
	.ds	24
_bw:
	.ds	28
