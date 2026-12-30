; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Reset entry (seq/crt0.tsv). Runs before the C code; uses DPTR, A and R0-R7 only, and
; the stack for the calls of phase 01 and of the clear routine (two bytes at 0x80).
; Silma has no initialised RAM data (gate_image.py: XINIT and GSINIT are empty), so crt0 only
; clears, and only what is used: IRAM, the status blocks D800-D8BF and the linker XRAM (the paged
; XDATA page s_PSEG, l_PSEG and s_XSEG, l_XSEG from the linker). It sets MPAGE, the page of
; MOVX @R0 / @R1 on this core, to the paged XDATA page once; nothing else changes it (coding
; rule 7). The M3 state block D900-D9FF is cleared by its services at EV_START
; (spec/settings/README.md "State block"); D8C0-D8FF and DA00-DFFF hold nothing.
;
; XDATA map: D700-D7FF no-init records (never cleared; D760-D76C = this snapshot, D750-D752 the
; group-A breadcrumb), D800-D83F status block, D840-D89F M1a status block, D8A0-D8BF A0 request
; block (cleared), E000-E7FF DDC RAM (never touched here), E800-FCFF SDCC linker XRAM (the used part
; cleared).
	.module	crt0
	.globl	__crt0
	.globl	_silma_main
	.globl	_clk_xtal_init
	.globl	s_XSEG
	.globl	l_XSEG
	.globl	s_PSEG
	.globl	l_PSEG
	.globl	s_ISEG
	; HOME_BANK: the image's home bank, 0 or 1 in layout L1b (build/<variant>/gen/layout.inc,
	; made by the Makefile from LAYOUT; spec/update/layout.md)
	.include	"layout.inc"
	; the board's pins: four macros
	.include	"crt0_pins.s"
	.if	HOME_BANK
	.globl	_k_pbank
	.endif

	.area	HOME	(CODE)
__crt0:
	; the board's pins that cannot wait for the bank control (build/board/<board>/crt0_pins.s)
	board_pins_first
	; code bank 0, the first XDATA write after reset; in layout L1b the home bank, which the
	; loader's hand-over has mapped already (spec/update/boot.md UP.B.HAND): bank 0 is the
	; loader there
	mov	dptr,#0xFFFF
	.if	HOME_BANK
	mov	a,#HOME_BANK
	.else
	clr	a
	.endif
	movx	@dptr,a
	; bank control: scaler pages in XDATA, global XFR/XRAM, bank by FFFF, banking on;
	; XDATA bank 0
	mov	dptr,#0xFFFC
	mov	a,#0x1F
	movx	@dptr,a
	inc	dptr			; FFFD
	clr	a
	movx	@dptr,a
	inc	dptr			; FFFE
	movx	@dptr,a
	board_pins_mapped
	; DDC1 control 2 as found (into the snapshot, R1), then released to 0x18: a warm
	; reset may keep the SCL hold (bit 0) of a debug-slave reply that never ended (open fact
	; OF-SOFRST)
	mov	dptr,#0xFF2E
	movx	a,@dptr
	mov	r1,a
	mov	a,#0x18
	movx	@dptr,a
	; reset-cause snapshot before any watchdog write, into no-init D760-D769:
	; FFEA FFEB FFAA FFAB FFAC FFAD FFE9 FFED FFEE, then FF2E from the DDC1 control read above
	mov	dptr,#0xFFEA
	movx	a,@dptr
	mov	r2,a
	inc	dptr			; FFEB
	movx	a,@dptr
	mov	r3,a
	mov	dptr,#0xFFAA
	movx	a,@dptr
	mov	r4,a
	inc	dptr			; FFAB
	movx	a,@dptr
	mov	r5,a
	inc	dptr			; FFAC
	movx	a,@dptr
	mov	r6,a
	inc	dptr			; FFAD
	movx	a,@dptr
	mov	r7,a
	mov	dptr,#0xD760
	mov	a,r2
	movx	@dptr,a
	inc	dptr
	mov	a,r3
	movx	@dptr,a
	inc	dptr
	mov	a,r4
	movx	@dptr,a
	inc	dptr
	mov	a,r5
	movx	@dptr,a
	inc	dptr
	mov	a,r6
	movx	@dptr,a
	inc	dptr
	mov	a,r7
	movx	@dptr,a
	mov	dptr,#0xFFE9
	movx	a,@dptr
	mov	r2,a
	mov	dptr,#0xFFED
	movx	a,@dptr
	mov	r3,a
	inc	dptr			; FFEE
	movx	a,@dptr
	mov	r4,a
	mov	dptr,#0xD766
	mov	a,r2
	movx	@dptr,a
	inc	dptr
	mov	a,r3
	movx	@dptr,a
	inc	dptr
	mov	a,r4
	movx	@dptr,a
	inc	dptr			; D769
	mov	a,r1
	movx	@dptr,a
	; (M1a) three pin registers of the board as the reset left them, into D76A-D76C, before
	; anything below changes them: open facts OF-VCCGLITCH, OF-SCALER-RESET. Reads only.
	.if	BOARD_SNAP
	mov	dptr,#BOARD_SNAP_A
	movx	a,@dptr
	mov	r2,a
	mov	dptr,#BOARD_SNAP_B
	movx	a,@dptr
	mov	r3,a
	mov	dptr,#BOARD_SNAP_C
	movx	a,@dptr
	mov	r4,a
	mov	dptr,#0xD76A
	mov	a,r2
	movx	@dptr,a
	inc	dptr
	mov	a,r3
	movx	@dptr,a
	inc	dptr
	mov	a,r4
	movx	@dptr,a
	.endif
	; (rule M1A.CRT0.PINS) the board's pins safe a few microseconds after any reset
	board_pins_safe
	; watchdog clear, N = 8 (within 500 ms of reset)
	mov	dptr,#0xFFEA
	mov	a,#0x47
	movx	@dptr,a
	; interrupts off, register bank 0, data pointer 0, stack pointer
	mov	0xA8,#0x00		; IE
	mov	0xE8,#0x00		; EIE
	mov	0xD0,#0x00		; PSW: register bank 0
	mov	0x86,#0x00		; DPS: data pointer 0
	mov	0x81,#0x7F		; SP: stack 0x80 up to the IDATA area (s_ISEG, 0xE8)
	mov	0x92,#(s_PSEG >> 8)	; MPAGE: the paged XDATA page (PDATA), never changed after
	; phase 01 (crystal clock, cache, fast read) before the clears: they run at crystal / 1 with
	; the cache on instead of crystal / 2 from flash (seq/boot_order.md, 0x35 sooner after
	; a reset)
	lcall	_clk_xtal_init
	; stack canary 0x80 .. s_ISEG - 1 = 0xA5, then the IDATA area s_ISEG .. 0xFF = 0 (the
	; linker places ISEG at the Makefile's IDATA_LOC, budget.toml [idata] start)
	mov	r0,#0x80
	mov	a,#0xA5
00001$:
	mov	@r0,a
	inc	r0
	cjne	r0,#s_ISEG,00001$
	clr	a
00003$:
	mov	@r0,a
	inc	r0
	cjne	r0,#0x00,00003$
	; IRAM 0x7F..0x01 = 0, then R0 (address 0) ends at 0
	mov	r0,#0x7F
	clr	a
00002$:
	mov	@r0,a
	djnz	r0,00002$
	; status block D800-D83F, M1a status block D840-D89F, A0 request block D8A0-D8BF and the
	; panel id record D8D0-D8DE = 0 (D8C0-D8CF and D8DF hold nothing)
	mov	dptr,#0xD800
	mov	r6,#0xE0
	mov	r7,#0x00
	lcall	crt0_zero
	; paged XDATA s_PSEG .. s_PSEG + l_PSEG - 1 = 0 (the PDATA objects)
	mov	dptr,#s_PSEG
	mov	r6,#l_PSEG
	mov	r7,#(l_PSEG >> 8)
	lcall	crt0_zero
	; linker XRAM s_XSEG .. s_XSEG + l_XSEG - 1 = 0; this also sets the bank shadow _k_pbank
	; (kernel/bankcall.s) = 0 = the bank of the reset entry (BK7; no banked call before
	; here); in layout L1b it is set to the home bank right after
	mov	dptr,#s_XSEG
	mov	r6,#l_XSEG
	mov	r7,#(l_XSEG >> 8)
	lcall	crt0_zero
	.if	HOME_BANK
	; layout L1b: the bank shadow = the home bank, so a banked call made from home code
	; returns into the home bank (kernel/bankcall.s), never into the loader's bank 0
	mov	dptr,#_k_pbank
	mov	a,#HOME_BANK
	movx	@dptr,a
	.endif
	; the init phases: C (kernel/init.c), never returns
	ljmp	_silma_main

; crt0_zero: R7:R6 bytes from DPTR = 0 (R7:R6 = 0: nothing). Uses A, R6, R7, DPTR. A routine of its
; own, so the never-write gate sees crt0's register writes with known addresses and these loop
; writes apart.
crt0_zero:
	mov	a,r6
	orl	a,r7
	jz	00009$
	mov	a,r6
	jz	00007$
	inc	r7			; R6 != 0: R6 bytes, then R7 blocks of 256
00007$:
	clr	a
00008$:
	movx	@dptr,a
	inc	dptr
	djnz	r6,00008$
	djnz	r7,00008$
00009$:
	ret
