; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Tick reads for the main loop, without masking Timer2 (spec/watchdog.md, tick reads).
;
; uint16_t k_now16(void)               -> DPH:DPL = tick bits 15..0
; void k_now32(uint8_t XDATA *out4)    DPTR = out4: 4 bytes, big-endian
;
; The Timer2 handler advances the 32-bit tick _k_tick (big-endian) by one with carry. A carry out of
; the low byte comes once per 256 ms and one call takes far less (an INT1 reply included), so a call
; sees at most one carry.
; Byte 2 (the carry byte) is read before and after the low byte. Unchanged: the low byte belongs to
; it, and bytes 0 and 1, read after the first byte-2 read, too. Changed: the low byte wrapped
; between the two reads, and the result is (new bytes 0..2):00, the value the tick held at the
; carry; bytes 0 and 1 are read again after the second byte-2 read, so they are past the carry. Each
; result is a value that the tick held during the call.
;
; Assembly, not C: SDCC 4.6.5 bug 17339 moved the first volatile byte-2 read of the C version to the
; comparison, after the low-byte read (gate maskwin, REREAD-ORDER). Gate maskwin checks the read
; order (tools/gates/maskwin.allow); tests/sim/ucsim_tick.py lands a tick at every instruction of
; both functions. Uses A, R3-R7 and DPTR only.
	.module	tick
	.globl	_k_now16
	.globl	_k_now32
	.globl	_k_tick
	.area	CSEG	(CODE)
_k_now16:
	mov	r7,(_k_tick + 0x0002)	; carry byte, first read
	mov	dpl,(_k_tick + 0x0003)	; low byte
	mov	a,(_k_tick + 0x0002)	; carry byte, second read
	mov	dph,a
	xrl	a,r7
	jz	00001$
	mov	dpl,#0x00		; the low byte wrapped between the two reads
00001$:
	ret

_k_now32:
	mov	r7,(_k_tick + 0x0002)	; carry byte, first read
	mov	r3,(_k_tick + 0x0003)	; low byte
	mov	r4,_k_tick		; byte 0
	mov	r5,(_k_tick + 0x0001)	; byte 1
	mov	a,(_k_tick + 0x0002)	; carry byte, second read
	mov	r6,a
	xrl	a,r7
	jz	00011$
	mov	r4,_k_tick		; the carry came between the two reads: bytes 0 and 1 again,
					; past it
	mov	r5,(_k_tick + 0x0001)
	mov	r3,#0x00
00011$:
	mov	a,r4
	movx	@dptr,a
	inc	dptr
	mov	a,r5
	movx	@dptr,a
	inc	dptr
	mov	a,r6
	movx	@dptr,a
	inc	dptr
	mov	a,r3
	movx	@dptr,a
	ret
