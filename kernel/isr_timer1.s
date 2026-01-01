; SPDX-License-Identifier: GPL-2.0-or-later
; Copyright (C) 2026 The Silma authors
;
; Timer1 handler (vector 0x1B, high priority while it is enabled): the edges of the backlight PWM
; (spec/backlight.md, spec/seq/bl_pwm.tsv). DEBUG images without LAB only.
;
; code that is not in the cache takes about 3 us per line from the flash, and
; the cache rarely holds the handler. So the end of a pulse is made here, before anything else, and
; the loop that makes it writes the pin in every pass, with the old level until its time: the write
; that makes the edge runs from the cache like the ones before it. One pass takes 8 counts.
; Everything else is in bl_pwm_run() (kernel/bl_pwm_run.c), which nothing else calls. The handler is
; in assembler for this order, and because SDCC ends a C handler that calls a function with a jump
; into its run-time library.
	.module	isr_timer1
	.globl	_isr_timer1
	.globl	_bl_pwm_run
	.globl	_bl_edge_at
	.globl	_bl_edge_now
	.globl	_bl_pulse_short
	.globl	_bl_wake_set
	.globl	_k_bl_t
	.globl	_k_bl_made
	.globl	_k_bl_part
	.globl	_k_bl_slow
	.globl	_k_bl_dark
	.globl	_st_blk
	.globl	_k_bl_rest
	.globl	_k_bl_in_pulse
	.globl	_k_bl_to_off

; "Before the edge" = the low byte of Timer0 is 36 or more above that of the edge, and Timer1 has
; not counted past 255 since its overflow. So an edge is taken at most 220 counts ahead. An edge
; that is due for longer is made when Timer1 has run 256 counts: 12 us late, or at once when later
; than that.

; the board's pin and the level that switches the light on
	.include	"bl_pin.s"

	.area	CSEG	(CODE)
; void bl_edge_at(void): the edge at the Timer0 time k_bl_t.edge (its low byte comes first).
_bl_edge_at:
	mov	dptr,#(_k_bl_t + 6)
	movx	a,@dptr
	xch	a,b
	mov	dptr,#BOARD_BL_PIN	; backlight enable: 0 = on, 1 = released = off
	jb	_k_bl_to_off,00013$
00011$:
	mov	a,0x8A			; TL0
	mov	r7,a
	clr	c
	subb	a,b
	add	a,#220			; C = 1: before the edge
	mov	a,0x8D			; TH1
	jz	00021$
	clr	c
00021$:
	mov	a,#0x01
	jc	00012$
	mov	a,#BOARD_BL_ON
00012$:
	movx	@dptr,a
	jc	00011$
	sjmp	00015$
00013$:
	mov	a,0x8A			; TL0
	mov	r7,a
	clr	c
	subb	a,b
	add	a,#220			; C = 1: before the edge
	mov	a,0x8D			; TH1
	jz	00022$
	clr	c
00022$:
	mov	a,#BOARD_BL_ON
	jc	00014$
	mov	a,#0x01
00014$:
	movx	@dptr,a
	jc	00013$
00015$:
	mov	dptr,#_k_bl_made	; the low byte of the time of the edge as made, also in A
	xch	a,r7
	movx	@dptr,a
	ret

_isr_timer1:
	push	acc
	push	b
	push	dpl
	push	dph
	push	psw
	mov	psw,#0x00		; register bank 0
	push	0x07			; R7
	jnb	_k_bl_in_pulse,00051$
	lcall	_bl_edge_at		; the end of the pulse
00051$:
	push	0x06			; R6, R5, R4
	push	0x05
	push	0x04
	jb	_k_bl_slow,00054$
	jnb	_k_bl_in_pulse,00055$
	; a pulse has ended: late by A - B counts
	clr	c
	subb	a,b
	mov	r7,a
	add	a,#240			; 16 counts (2 us) and more: bl_pwm_run() counts it
	jc	00054$
	clr	_k_bl_in_pulse
	mov	dptr,#(_st_blk + 0x3B)	; largest delay, low byte (the high byte is 0: at most 255)
	movx	a,@dptr
	clr	c
	subb	a,r7
	jnc	00052$
	mov	a,r7
	movx	@dptr,a
00052$:
	mov	dptr,#(_st_blk + 0x3D)	; periods, low byte, then the high byte on a carry
	movx	a,@dptr
	inc	a
	movx	@dptr,a
	jnz	00053$
	mov	dptr,#(_st_blk + 0x3C)
	movx	a,@dptr
	inc	a
	movx	@dptr,a
00053$:
	mov	dptr,#_k_bl_t		; start = start + period, the next interrupt
	movx	a,@dptr
	mov	r6,a
	inc	dptr
	movx	a,@dptr
	xch	a,r7
	inc	dptr
	movx	a,@dptr
	add	a,r6
	mov	r6,a
	inc	dptr
	movx	a,@dptr
	addc	a,r7
	mov	r7,a
	mov	dptr,#_k_bl_t
	mov	a,r6
	movx	@dptr,a
	inc	dptr
	mov	a,r7
	movx	@dptr,a
	sjmp	00058$

	; the long way
00054$:
	push	0x03			; R3-R0
	push	0x02
	push	0x01
	push	0x00
	mov	dptr,#0xFFF4		; scaler index of the interrupted code
	movx	a,@dptr
	push	acc
	lcall	_bl_pwm_run
	pop	acc
	mov	dptr,#0xFFF4
	movx	@dptr,a
	pop	0x00
	pop	0x01
	pop	0x02
	pop	0x03
	sjmp	00059$

	; a pulse starts; its end is counted from the real start
00055$:
	mov	c,_k_bl_dark
	mov	_k_bl_to_off,c
	lcall	_bl_edge_now		; A = low byte of the start
	cpl	_k_bl_to_off
	setb	_k_bl_in_pulse
	mov	r6,a
00056$:
	mov	r7,0x8C			; TH0, again when TL0 has wrapped meanwhile
	mov	b,0x8A			; TL0
	mov	a,r7
	cjne	a,0x8C,00056$
	mov	a,b
	clr	c
	subb	a,r6
	jnc	00057$
	dec	r7			; TL0 has wrapped since the start
00057$:
	mov	dptr,#(_k_bl_t + 4)	; edge = start + pulse
	movx	a,@dptr
	add	a,r6
	mov	r6,a
	inc	dptr
	movx	a,@dptr
	addc	a,r7
	mov	r7,a
	inc	dptr
	mov	a,r6
	movx	@dptr,a
	inc	dptr
	mov	a,r7
	movx	@dptr,a
	mov	a,r6			; the next interrupt BL_PWM_LEAD counts before it
	clr	c
	subb	a,#170			; BL_PWM_LEAD
	mov	r6,a
	jnc	00058$
	dec	r7
00058$:
	lcall	bl_wake_at
00059$:
	pop	0x04
	pop	0x05
	pop	0x06
	pop	0x07
	pop	psw
	pop	dph
	pop	dpl
	pop	b
	pop	acc
	reti

; void bl_edge_now(void): the edge a few counts from now (the low byte of k_bl_t.edge is
; overwritten).
; Stops Timer1 at 0: it has no say here
_bl_edge_now:
	clr	0x8E			; TR1
	mov	0x8D,#0x00		; TH1
	mov	dptr,#(_k_bl_t + 6)
	mov	a,0x8A			; TL0
	add	a,#30			; 4 us: the first pass only fills the cache
	movx	@dptr,a
	ljmp	_bl_edge_at

; void bl_pulse_short(void): a whole pulse, k_bl_part[0] + [1] + k_bl_rest counts long, each at most
; 200. The level of its start in k_bl_to_off, which is the level of its end afterwards. The low byte
; of k_bl_t.edge is the time its end was due
_bl_pulse_short:
	lcall	_bl_edge_now		; A = low byte of the real start
	mov	b,a
	mov	dptr,#_k_bl_part
	movx	a,@dptr
	jz	00032$
	mov	r6,#0x02
00030$:
	movx	a,@dptr
	inc	dptr
	add	a,b
	mov	b,a
00031$:
	mov	a,0x8A			; TL0: wait for the end of this part
	clr	c
	subb	a,b
	add	a,#200
	jc	00031$
	djnz	r6,00030$
00032$:
	mov	dptr,#_k_bl_rest
	movx	a,@dptr
	add	a,b
	mov	dptr,#(_k_bl_t + 6)
	movx	@dptr,a
	cpl	_k_bl_to_off
	ljmp	_bl_edge_at

; void bl_wake_set(void): Timer1 overflows at the Timer0 time k_bl_t.wake, and shows the counts
; since then afterwards. When that has passed, the interrupt comes at once. The second round runs
; from the cache, so nothing comes between the read of Timer0 and the start of Timer1
_bl_wake_set:
	mov	dptr,#(_k_bl_t + 8)
	movx	a,@dptr
	xch	a,r6
	inc	dptr
	movx	a,@dptr
	xch	a,r7
bl_wake_at:				; the time in R7:R6
	mov	r5,#0x02
00041$:
	clr	0x8E			; TR1
00042$:
	mov	r4,0x8C			; TH0, again when TL0 has wrapped meanwhile
	mov	b,0x8A			; TL0
	mov	a,r4
	cjne	a,0x8C,00042$
	mov	a,b
	clr	c
	subb	a,r6
	mov	0x8B,a			; TL1
	mov	a,r4
	subb	a,r7
	mov	0x8D,a			; TH1
	setb	0x8E			; TR1
	djnz	r5,00041$
	clr	0x8F			; TF1
	mov	a,0x8D			; TH1: still negative = the time lies ahead
	jb	acc.7,00043$
	setb	0x8F			; TF1
00043$:
	ret
