; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; What the start of the frame memory keeps from one step to the next (svc/svc_mem.c,
; lib/phase_window.c), at a fixed address below the linker's XRAM window, whose E800-F6FF is full in
; the DEBUG image of the RL6432 with FRAMEMEM=1 (kernel/kshared.h, the fixed XDATA map; as
; kernel/work_arena_abs.s). Nothing at boot clears this memory: the first step of svc_mem_pass()
; and phase_window_start() write every value before it is read; svc_fields_init() of the same first
; step does it for the two fields of an interlaced picture (svc/svc_fields.c, ip/scaler/scaler.c),
; with the path of the picture (scaler_store) and the window of variable refresh (svc/svc_vrr.c:
; svc_vrr_win), and store_pic is written with every set-up of the scalers. The state itself,
; svc_mem_state, is in the window: it has to be 0 at boot.
	.module	mem_state_abs
	.globl	_svc_mem
	.globl	_phase_window
	.globl	_svc_fields
	.globl	_scaler_fields
	.globl	_store_pic
	.globl	_scaler_store
	.globl	_scaler_store_lead
	.globl	_svc_vrr_win

	.area	XABS	(ABS,XDATA)
	.org	0xDDEC
_store_pic:
	.ds	8
_svc_vrr_win:
	.ds	8
	.org	0xDEF0
_scaler_fields:
	.ds	12
_scaler_store:
	.ds	1
_scaler_store_lead:
	.ds	1
	.ds	2
	.org	0xDFC0
_svc_mem:
	.ds	24
_phase_window:
	.ds	8
_svc_fields:
	.ds	32
