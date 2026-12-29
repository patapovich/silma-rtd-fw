; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; What the start of the frame memory keeps from one step to the next (svc/svc_mem.c,
; lib/phase_window.c), at a fixed address below the linker's XRAM window, whose E800-F6FF is full in
; the DEBUG image of the RL6432 with FRAMEMEM=1 (kernel/kshared.h, the fixed XDATA map; as
; kernel/work_arena_abs.s). Nothing at boot clears this memory: the first step of svc_mem_pass()
; and phase_window_start() write every value before it is read. The state itself, svc_mem_state, is
; in the window: it has to be 0 at boot.
	.module	mem_state_abs
	.globl	_svc_mem
	.globl	_phase_window

	.area	XABS	(ABS,XDATA)
	.org	0xDFC0
_svc_mem:
	.ds	24
_phase_window:
	.ds	8
