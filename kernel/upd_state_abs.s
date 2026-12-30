; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; What the image's updater keeps from one message to the next, at a fixed address below the
; linker's XRAM window: layout L1b images of the RL6432, whose window E800-F6FF has no room for
; it (kernel/kshared.h, the fixed XDATA map; as kernel/work_arena_abs.s). The addresses are
; X_UPD_LG and X_UPD_CI, the sizes those of the two structs, which svc/svc_upd.c checks. The
; loader links its own objects (lib/upd_log.c). Nothing at boot clears this memory:
; svc_upd_start() and the start of the log's scan do.
	.module	upd_state_abs
	.globl	_upd_lg
	.globl	_upd_ci

	.area	XABS	(ABS,XDATA)
	.org	0xDF00
_upd_lg:
	.ds	96
	.org	0xDF60
_upd_ci:
	.ds	96
