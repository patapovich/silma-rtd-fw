; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Interrupt vector table (spec/irq.tsv). Every vector up to 0x63 is defined: the M0 handlers and
; the M1b INT0 handler jump to C, every other entry is a RETI (its source is disabled; a stray
; request returns at once).
	.module	vectors
	.globl	__crt0
	.globl	_isr_exint0
	.globl	_isr_exint1
	.globl	_isr_timer2
	.globl	_isr_int2_wdt
	; HOME_BANK: the image's home bank (build/<variant>/gen/layout.inc;
	; spec/update/layout.md)
	.include	"layout.inc"

	; code area order of the whole image (this module is linked first): crt0 in HOME at the code
	; start, then the compiled code and the constant tables. GSINIT/GSFINAL/XINIT stay empty (no
	; initialised RAM).
	.area	HOME	(CODE)
	.area	GSINIT0	(CODE)
	.area	GSINIT	(CODE)
	.area	GSFINAL	(CODE)
	.area	CSEG	(CODE)
	.area	CONST	(CODE)
	.area	XINIT	(CODE)
	; XDATA area order: the paged XDATA page (PDATA objects, one 256-byte page that MPAGE names,
	; crt0) at the linker XRAM start, the other linker XRAM after it
	.area	PSEG	(PAG,XDATA)
	.area	XSEG	(XDATA)

	.area	VECTOR	(ABS,CODE)
	.org	0x0000
	ljmp	__crt0			; reset
	.org	0x0003
	ljmp	_isr_exint0		; INT0: scaler class (M1b: TMDS clock detector)
	; 0x000B (Timer0): kernel/vec_core_test.s or kernel/vec_core_off.s
	.org	0x0013
	ljmp	_isr_exint1		; INT1: debug slave 0x35
	; 0x001B (Timer1): kernel/vec_timer1.s or kernel/vec_timer1_off.s
	.org	0x0023
	reti				; serial 0
	.org	0x002B
	ljmp	_isr_timer2		; Timer2: tick, watchdog kick
	.org	0x0033
	reti				; power fail
	.org	0x003B
	reti				; serial 1
	.org	0x0043
	ljmp	_isr_int2_wdt		; INT2: watchdog threshold (crash record)
	; 0x004B (INT3): kernel/vec_core_test.s or kernel/vec_core_off.s
	.org	0x0053
	reti				; INT4
	.org	0x005B
	reti				; INT5
	.org	0x0063
	reti				; core watchdog (not used on RL6492)
	.if	HOME_BANK
	; layout L1b: the hand-over from the loader (spec/update/boot.md UP.B.HAND). The loader
	; holds the same eight bytes here and enters them with A = the home bank and DPTR =
	; FFFF; once the switch maps this bank, the NOPs run here and crt0 follows at 0x0080.
	; tools/pack.py checks the bytes against the loader's.
	.org	0x0078
	movx	@dptr,a
	nop
	nop
	nop
	nop
	nop
	nop
	nop
	.endif
