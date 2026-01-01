/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Bit engine of the CEC line, run by the Timer2 handler (kernel/isr_timer2.c; spec/cec/README.md
 * "Bit engine"). Between frames it looks at the line once per kernel tick. A falling edge or a
 * frame to send makes Timer2 overflow every CEC_TICK_US; CEC_TICK_DIV of these steps are one kernel
 * tick, so the kernel's time goes on. Sending and receiving walk the same bit cells: a sender that
 * loses the arbitration goes on as the receiver of the frame that won.
 *
 * Inline text for the handler: no calls, no runtime helpers.
 */
#ifndef SILMA_HAL_CEC_ISR_H
#define SILMA_HAL_CEC_ISR_H

#include "hal/cec_bit.h"
#include "hal/clk.h"

#if CEC_SOFT_IMAGE
/* CEC_TICK_US at the RUN clock in counts of Timer2; the crystal clock is too slow for it
 */
#define CEC_T2_STEP   ((uint16_t)((T2_PERIOD(T2_RELOAD_RUN) + (CEC_TICK_DIV >> 1)) / CEC_TICK_DIV))
#define CEC_T2_RELOAD ((uint16_t)(0u - CEC_T2_STEP))
/* cec_b_late in units of 4 counts (0.55 us): a whole step fits the byte */
#define CEC_LATE(hi, lo) ((uint8_t)((uint8_t)((hi) << 6) | ((lo) >> 2)))
STATIC_ASSERT((CEC_T2_STEP >> 2) < U8_MAX, "a step fits cec_b_late");
STATIC_ASSERT((CEC_RX_FRAMES & (CEC_RX_FRAMES - 1u)) == 0u, "the ring counters wrap at 256");
STATIC_ASSERT(CEC_FRAME_MAX - CEC_AT_MASK == 1u, "a place in cec_b_buf holds one frame");

/* the reload of the kernel tick at the RUN clock is set */
#define CEC_T2_IS_RUN() ((uint8_t)(RCAP2H ^ HI8(T2_RELOAD_RUN)) == 0u)

/* the reload of the overflow after the next one: the period that runs already stays as it is */
#define CEC_T2_NEXT(reload)           \
	do {                          \
		RCAP2L = LO8(reload); \
		RCAP2H = HI8(reload); \
	} while (0)

/**
 * cec_b_tick() - the look at the line in a kernel tick without a frame
 *
 * Starts the frame that begins on the line, or the one main asked for once the line was free long
 * enough. The steps begin with the next kernel tick. Context: the Timer2 handler, engine on and
 * idle.
 */
inline void cec_b_tick(void)
{
	if (BOARD_CEC_HIGH()) {
		if (cec_b_free != U8_MAX)
			cec_b_free++;
		if (cec_b_req == 0u || cec_b_free < cec_b_need)
			return;
	} else if (cec_b_free < CEC_FREE_START_MS) {
		cec_b_free = 0u;
		return; /* held, or the middle of a frame */
	}
	cec_b_t = 0u;
	if (cec_b_fast == 0u) {
		if (!CEC_T2_IS_RUN())
			return; /* not the RUN clock: no steps of 0.1 ms */
		CEC_T2_NEXT(CEC_T2_RELOAD);
		cec_b_fast = 1u;             /* the next overflow is a kernel tick: */
		cec_b_t = CEC_TICK_DIV - 1u; /* its step counts for all of it */
	}
	cec_b_lo = 0u;
	cec_b_slip = 0u;
	cec_b_one = 0u;
	cec_b_short = 0u;
	cec_b_hdr = 1u;
	cec_b_st = CEC_ST_LOW;
	cec_b_bit = CEC_BIT_START;
	if (cec_b_free != 0u && BOARD_CEC_HIGH()) {
		cec_b_sending = 1u; /* before the request goes: main reads them the other way */
		cec_b_req = 0u;
		cec_b_at = CEC_AT_TX;
		cec_b_keep = 1u;
		cec_b_ack = CEC_ONE_LOW_TICKS;
		cec_b_lo = CEC_START_LOW_TICKS;
		BOARD_CEC_PULL();
	}
	cec_b_free = 0u;
}

/**
 * cec_b_step() - one step of a frame
 *
 * Context: the Timer2 handler, every CEC_TICK_US while cec_b_fast != 0.
 */
inline void cec_b_step(void)
{
	uint8_t t;
	uint8_t v;

	if (cec_b_st == CEC_ST_IDLE)
		return; /* the last of these steps runs with the reload of the kernel tick */
	v = (uint8_t)(CEC_LATE(TH2, TL2) - CEC_LATE(HI8(CEC_T2_RELOAD), LO8(CEC_T2_RELOAD)));
	if (v > cec_b_late && v <= (CEC_T2_STEP >> 2)) /* else TL2 wrapped between the two reads */
		cec_b_late = v;
	v = BOARD_CEC_HIGH() ? 1u : 0u;
	t = cec_b_t + 1u;
	cec_b_t = t;
	if (t == cec_b_lo)
		BOARD_CEC_FREE();
	if (cec_b_st == CEC_ST_REST) {
		/* two bits of it could look like a start bit, so it is watched step by step */
		if (v == 0u) {
			cec_b_t = 0u;
			cec_b_bit++;
			if (cec_b_bit != CEC_LOW_MAX_TICKS)
				return; /* else held: the looks go on */
		} else {
			cec_b_bit = 0u;
			if (t != CEC_FREE_REST_TICKS && cec_b_on != 0u)
				return;
			cec_b_free = CEC_FREE_START_MS;
		}
		cec_b_st = CEC_ST_IDLE;
		return;
	}
	if (cec_b_slip != 0u)
		goto cut;
	if (cec_b_st == CEC_ST_LOW) {
		if (v == 0u) {
			if (t == CEC_LOW_OWN_MAX_TICKS)
				cec_b_sending = 0u; /* a later start bit: that device goes first */
			if (t == CEC_LOW_MAX_TICKS)
				goto cut;
			return;
		}
		/* the high part ends like that of a bit */
		cec_b_t = CEC_RISE_TICKS;
		cec_b_st = CEC_ST_CELL;
		if (t < CEC_LOW_MIN_TICKS)
			goto cut;
		return;
	}
	if (t < CEC_HIGH_AGAIN_TICKS) {
		if (t != CEC_SAMPLE_TICKS)
			return;
		if (v == 0u && cec_b_one != 0u) {
			/* another device pulls: in the initiator address it wins the line */
			if (cec_b_hdr == 0u || cec_b_bit >= CEC_BITS_INITIATOR)
				goto cut;
			cec_b_sending = 0u;
		}
		cec_b_sh = (uint8_t)(cec_b_sh << 1) | v;
		if (cec_b_bit != CEC_BIT_EOM - 1u)
			return;
		if (cec_b_hdr != 0u) {
			cec_b_hdr = 0u;
			t = cec_b_sh & CEC_ADDR_MASK;
			cec_b_all = 0u;
			if (t == CEC_BROADCAST)
				cec_b_all = CEC_SEEN_ACK;
			if (cec_b_sending == 0u) {
				cec_b_keep = 0u;
				cec_b_ack = 0u;
				if (t == cec_b_own || t == CEC_BROADCAST) {
					cec_b_keep = 1u;
					cec_b_at = CEC_AT_RX(cec_b_head);
					if ((uint8_t)(cec_b_head - cec_b_tail) == CEC_RX_FRAMES) {
						cec_b_keep = 0u;
						cec_b_full++;
					} else if (t != CEC_BROADCAST) {
						cec_b_ack = CEC_ACK_LOW_TICKS;
					}
				}
			}
		} else if ((cec_b_at & CEC_AT_MASK) == 0u) {
			goto cut; /* longer than a frame can be */
		}
		if (cec_b_keep != 0u) {
			cec_b_buf[cec_b_at] = cec_b_sh; /* own bytes: as they were */
			cec_b_at++;
		}
		return;
	}
	if (t == CEC_HIGH_AGAIN_TICKS) {
		if (v == 0u)
			goto cut;
		if (cec_b_bit != CEC_BIT_ACK)
			return;
		if (cec_b_sending != 0u) {
			v = CEC_B_NACK;
			if (((cec_b_sh ^ cec_b_all) & CEC_SEEN_ACK) != 0u)
				goto end;
		}
		if ((cec_b_sh & CEC_SEEN_EOM) == 0u)
			return;
		if (cec_b_sending == 0u && cec_b_keep != 0u) {
			cec_b_rxend[cec_b_head % CEC_RX_FRAMES] = cec_b_at;
			cec_b_head++;
		}
		v = CEC_B_OK;
		goto end;
	}
	if (t == CEC_BIT_MAX_TICKS)
		goto cut;
	if (v != 0u && (t != CEC_BIT_TICKS || cec_b_sending == 0u))
		return;
	/* the falling edge of the next bit */
	v = 0u;
	if (t == CEC_BIT_SHORT_TICKS) { /* no legal start bit ends here */
		if (cec_b_short != 0u)
			goto cut; /* two in a row: the bits are shorter than the standard allows */
		v = 1u;
	}
	cec_b_short = v;
	/* pull for an own bit or an acknowledge */
	cec_b_t = 0u;
	cec_b_one = 0u;
	cec_b_lo = 0u;
	cec_b_bit++;
	if (cec_b_bit == CEC_BIT_ACK) {
		cec_b_lo = cec_b_ack;
	} else {
		if (cec_b_bit > CEC_BIT_ACK)
			cec_b_bit = 0u;
		if (cec_b_sending != 0u) {
			if (cec_b_bit == 0u)
				cec_b_sh = cec_b_buf[cec_b_at];
			v = cec_b_sh & CEC_BIT_TOP;
			if (cec_b_bit == CEC_BIT_EOM) {
				v = 0u;
				if (cec_b_at == cec_b_end)
					v = 1u;
			}
			cec_b_one = v;
			cec_b_lo = CEC_ONE_LOW_TICKS;
			if (v == 0u)
				cec_b_lo = CEC_ZERO_LOW_TICKS;
		}
	}
	if (cec_b_lo != 0u)
		BOARD_CEC_PULL();
	return;
cut:
	cec_b_bad++;
	v = CEC_B_LINE;
	cec_b_t = 0u;
	cec_b_bit = 0u;
	cec_b_st = CEC_ST_REST;
end:
	BOARD_CEC_FREE();
	if (cec_b_sending != 0u) {
		cec_b_res = v; /* before cec_b_sending goes: main reads them the other way */
		cec_b_sending = 0u;
	}
	if (cec_b_st != CEC_ST_REST)
		cec_b_st = CEC_ST_IDLE;
}

/*
 * the engine in the Timer2 handler, around the work of the kernel tick. While CEC_ISR_FAST(): one
 * step; CEC_ISR_MORE() after it = this overflow is no kernel tick. Without a frame the timer gets
 * its 1 ms back in the last step before a tick, so that tick begins it
 */
#define CEC_ISR_FAST() (cec_b_fast != 0u)
#define CEC_ISR_STEP()                                           \
	do {                                                     \
		cec_b_step();                                    \
		cec_b_fast--;                                    \
		if (cec_b_fast == 1u && cec_b_st == CEC_ST_IDLE) \
			CEC_T2_NEXT(T2_RELOAD_RUN);              \
	} while (0)
#define CEC_ISR_MORE() (cec_b_fast != 0u)
#define CEC_ISR_AGAIN()                            \
	do {                                       \
		if (!CEC_T2_IS_RUN())              \
			cec_b_fast = CEC_TICK_DIV; \
	} while (0)
#define CEC_ISR_TICK()                                         \
	do {                                                   \
		if (cec_b_on != 0u && cec_b_st == CEC_ST_IDLE) \
			cec_b_tick();                          \
	} while (0)
#else
#define CEC_ISR_FAST()  0
#define CEC_ISR_STEP()  ((void)0)
#define CEC_ISR_MORE()  0
#define CEC_ISR_AGAIN() ((void)0)
#define CEC_ISR_TICK()  ((void)0)
#endif

#endif /* SILMA_HAL_CEC_ISR_H */
