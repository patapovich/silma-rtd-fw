; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Boot marker reserve (spec/image.md, rules BM1-BM3). The boot ROM runs bank 0 only if flash
; 0x07000-0x07001 holds 0x55 0xAA. This absolute code area keeps those two bytes free of code,
; constants and initialisers: the linker places no relocatable area over it. It holds no bytes in
; the linked image (.ds); tools/pack.py writes 55 AA into the packed bank 0 (it refuses anything at
; 0x7000-0x7001 other than nothing or 55 AA), and the image gates check the reserve (gate_image.py)
; and the packed bytes and sector list (gate_bootmark.py).
	.module	bootmark
	.globl	_silma_boot_marker

	.area	BOOTMARK	(ABS,CODE)
	.org	0x7000
_silma_boot_marker:
	.ds	2
