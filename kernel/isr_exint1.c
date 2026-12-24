// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * INT1 handler (vector 0x13, low priority): debug slave 0x35, protocol v1 (spec/debug_slave.md).
 * Every command is served completely here, so the slave answers while the main loop is stuck or
 * held. Interrupt sources: SUB_I (command byte) and STOP_I; the argument bytes wait in the 16-byte
 * buffer and are read at STOP_I. Rules: no calls, no runtime helpers, no generic pointers, DPS
 * untouched, the scaler indirect address (MCU_SCA_IND_ADDR) saved and restored, every enabled flag
 * cleared before the return (INT1 is level triggered). A read command is checked first (its
 * arguments, then its whole range against the peek allowlist, spec/debug_peek_allow.tsv); only an
 * accepted read holds SCL (FF2E = 0x19) while it reads and loads the reply, so a reply read that
 * starts early is stretched, never answered with stale bytes, and no read outside the allowlist (a
 * dead power domain could stall it) ever runs with SCL held. Every path from the hold to the return
 * releases it (gate NW-HOLD). Release builds are read-only (peek, burst); DEBUG=1 adds poke
 * (allowlist spec/debug_poke_allow.tsv), hold and the C5 tests (refused while held or while one is
 * pending: spec/QUESTIONS.md Q26). M1a (spec/edp/debug_panel.md): allowlist entries carry a gate
 * (GA, TX, DCLK); the gate bits are read once per command, before the range check, and an entry
 * whose gate is closed is not in force (refused like an address outside the list). A0 posts a
 * deferred AUX read to the panel service (release and DEBUG; with no panel service, PS_A0 = 0, the
 * handler answers "not available" itself); C5 10/11/12 (DEBUG) go to the panel service, refused by
 * panel state here. LAB builds (spec/edp/lab.md): C5 20-23 are checked here (argument count and
 * ranges, the panel state, GA_UP, and for C5 23 the address, value and gate against the generated
 * LAB write table) and handed to the panel service, which checks its own copy again; the handler
 * writes no register for them and nothing in the LAB block.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/cec_bit.h"
#include "hal/reg.h"
#include "ip/dbgslave/dbgslave_ch.h"
#include "kernel/kshared.h"
#include "dbg_tables.h" /* generated: peek_tab (and poke_tab in DEBUG builds) */

/* data buffer bytes: (spec/debug_slave.md "buffer"; open fact OF-IICBUF) */
#define IIC_BUF_DEPTH 16u
/* AND mask clearing the over/underflow flags (w0c), keeping the rest */
#define IIC_ST2_KEEP ((uint8_t)~(DDC_DBG_STATUS2_IIC_BUF_OV_MASK | DDC_DBG_STATUS2_IIC_BUF_UN_MASK))
/*
 * w0c clear of one IIC status flag: writes 0 into that flag, 1 into the other clearable flags
 * (no effect) and the FIXED value of the register into its reserved / read-only bits
 */
#define IIC_STATUS_W0C(flag)                                                               \
	reg_wr(DDC_DBG_STATUS_REG,                                                         \
	       (uint8_t)(DDC_DBG_STATUS_FIXED |                                            \
			 ((DDC_DBG_STATUS_DDC_128VS0_I_MASK | DDC_DBG_STATUS_STOP_I_MASK | \
			   DDC_DBG_STATUS_SUB_I_MASK | DDC_DBG_STATUS_SLV_I_MASK) &        \
			  (uint8_t)~(flag))))
/* DDC1 control 2: ISP + DDC/CI path; with SCL hold while a reply is built */
#define DDC1_CTRL2_RUN  (DDC_CH1_CTRL2_ISP_EN_ON | DDC_CH1_CTRL2_DDCCI_EN_ON)
#define DDC1_CTRL2_HOLD (DDC1_CTRL2_RUN | DDC_CH1_CTRL2_FORCE_SCL_L_ON)
/* reply start: reset the data buffer, the MCU writes it */
#define IIC_BUF_REPLY (DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON | DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MCU)

#define CMD_PEEK    0x3Au
#define CMD_POKE    0x3Bu
#define CMD_BURST   0xBBu
#define CMD_HOLD    0x80u
#define CMD_TEST    0xC5u
#define CMD_AUXREAD 0xA0u
#define GATE_GA     0x01u /* allowlist gate bits (tools/gen_debug_tables.py) */
#define GATE_TX     0x02u
#define GATE_DCLK   0x04u
#define GATE_TC     0x08u /* DEBUG DP builds only (spec/dp/debug_peek_allow_dp.tsv) */
#if SILMA_DP && SILMA_DEBUG
/* the gate TC in force for this command: k_tc_up (svc/svc_dp.c) */
#define GATE_TC_TAKE()                  \
	do {                            \
		if (k_tc_up)            \
			s_g |= GATE_TC; \
	} while (0)
#else
#define GATE_TC_TAKE() ((void)0)
#endif
/* reply n + 3 <= 16 bytes, the IIC buffer depth (until OF-IICBUF is measured) */
#define BURST_MAX       13u
#define BURST_E_PARAM   0xE1u
#define BURST_E_SUM     0xE2u
#define BURST_E_REFUSED 0xE3u /* the range is not inside one entry of the peek allowlist */
#define PEEK_REFUSED    0xFFu /* peek reply of a refused or malformed peek */
/* argument count of a write that did not fit the buffer */
#define ARGS_TOO_MANY (IIC_BUF_DEPTH + 1u)

static uint8_t XDATA d_cmd;
static uint8_t XDATA d_n;
static uint8_t XDATA d_arg[IIC_BUF_DEPTH];
/* a command byte came, its STOP not yet: read by main (kernel/kshared.h, the DDC/CI share) */
volatile __bit k_dbg_open;

/* INT1 is the only writer of these status-block counters */
#define ST_INC16(off) ((++st_blk[(uint8_t)((off) + 1u)] == 0u) ? (void)(++st_blk[(off)]) : (void)0)

#define REPLY_BEGIN() \
	(DBGSLAVE_CTRL2_WR(DDC1_CTRL2_HOLD), reg_set(DDC_DBG_BUF_CTRL_REG, IIC_BUF_REPLY))
#define REPLY_PUT(v)                                                                 \
	(((reg_rd(DDC_DBG_STATUS2_REG) & DDC_DBG_STATUS2_IIC_BUF_FULL_MASK) == 0u) ? \
		 reg_wr(DDC_DBG_DATA_OUT_REG, (v)) :                                 \
		 (void)0)
#define REPLY_END()                                                        \
	(reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MCU), \
	 DBGSLAVE_CTRL2_WR(DDC1_CTRL2_RUN))
/* error replies: nothing is read, so no SCL hold */
#define REPLY_OPEN()  reg_set(DDC_DBG_BUF_CTRL_REG, IIC_BUF_REPLY)
#define REPLY_CLOSE() reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MCU)

#include "kernel/int1.h" /* after the command codes: the DEBUG / LAB hooks use them */

/* argument counts of the protocol v1 commands (spec/debug_slave.md) */
#define ARGS_PEEK    2u /* spec/debug_slave.md 3A: lo hi */
#define ARGS_BURST   5u /* spec/debug_slave.md BB: hi lo n inc sum */
#define ARGS_AUXREAD 5u /* spec/debug_slave.md A0: ah am al n sum */
/* DisplayPort AUX addresses are 20 bits: the high argument byte holds bits 19:16 */
#define AUX_ADDR_BITS   20u /* DisplayPort AUX address width (DP standard) */
#define AUX_ADDR_HI_MAX ((1u << (AUX_ADDR_BITS - 16u)) - 1u) /* bits 19:16 */
/* bytes of one deferred AUX read: the AR_DATA field of the request block (lib/records.h) */
#define AUX_READ_MAX AR_DATA_LEN

/*
 * Scratch of the handler and its inline parts below. XDATA statics, not locals: the handler
 * keeps internal RAM and the register banks free, and the parts share one command's values.
 */
static uint8_t XDATA s_sca_ind_addr_save;
static uint8_t XDATA s_st;
static uint8_t XDATA s_i;
static uint8_t XDATA s_j;
static uint8_t XDATA s_b;
static uint8_t XDATA s_n;
static uint8_t XDATA s_cs;
static uint8_t XDATA s_err;
static uint8_t XDATA s_ok;
static uint8_t XDATA s_inc;
static uint16_t XDATA s_a;
static uint16_t XDATA s_e;
static uint8_t XDATA s_g;
static const uint8_t CODE *s_p;
/* the peek_tab entry of the last accepted range, 0 before the first (XRAM cleared by crt0) */
static const uint8_t CODE *s_hit;

/*
 * The parts of the handler are plain C99 inline (as kernel/int1_dbg.h), not static inline: SDCC
 * inlines a plain inline part into isr_exint1() and emits no body, so the handler makes no call;
 * static inline made SDCC emit bodies (lib/edid_gen.c trial: release +2247 B), and gcc
 * host builds take the parts only through this file. Context of each: INT1 handler only.
 *
 * Shared scratch contract: the parts run one after another for one command and pass values
 * through the s_* statics above. s_i, s_j and s_b are loop / byte scratch: every part may
 * overwrite them (int1_auxread and int1_peek_reply both reuse s_b and s_i), so no part expects
 * them kept across a part. s_a, s_n, s_inc and s_err carry the parsed range from
 * int1_peek_parse() through int1_peek_check() to int1_peek_reply(); s_g (gates) and s_ok
 * (accepted) are set by the handler and read or set by the parts. s_hit is the only scratch kept
 * across commands: int1_peek_check() alone reads and sets it.
 */

/**
 * int1_args_read() - take the argument bytes of the command from the IIC buffer into d_arg
 *
 * Sets d_n to the count, or ARGS_TOO_MANY when the buffer held more than IIC_BUF_DEPTH bytes.
 */
inline void int1_args_read(void)
{
	/*
	 * the argument bytes: read the buffer to empty, at most its depth. D_IN_I
	 * is not an interrupt source, so a byte is never taken for an overflow and
	 * nothing waits on the chip clearing D_IN_I. A write of more than
	 * IIC_BUF_DEPTH argument bytes is a wrong count for every command (protocol v1 has at
	 * most 5).
	 */
	for (s_i = 0u; s_i < IIC_BUF_DEPTH; s_i++) {
		if ((reg_rd(DDC_DBG_STATUS2_REG) & DDC_DBG_STATUS2_IIC_BUF_EMPTY_MASK) != 0u)
			break;
		d_arg[s_i] = reg_rd(DDC_DBG_DATA_IN_REG);
	}
	d_n = s_i;
	if ((reg_rd(DDC_DBG_STATUS2_REG) & DDC_DBG_STATUS2_IIC_BUF_EMPTY_MASK) == 0u) {
		/* a deeper buffer than IIC_BUF_DEPTH (OF-IICBUF): too long */
		reg_set(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON);
		d_n = ARGS_TOO_MANY;
	}
}

/**
 * int1_peek_parse() - read the range of a 3A peek or a BB burst from its arguments
 *
 * Sets s_a (first address), s_n (bytes), s_inc (address step) and s_err (0 or BURST_E_*).
 */
inline void int1_peek_parse(void)
{
	/*
	 * 1. the arguments give the range a..e of n bytes; no SCL hold yet
	 */
	if (d_cmd == CMD_PEEK) {
		/*
		 * 3A lo hi -> 1 byte. Any other argument count gets 0xFF
		 * too: every read command gets a reply, so the host never
		 * reads the reply of an earlier command.
		 */
		s_a = U16(d_arg[1], d_arg[0]);
		s_n = 1u;
		s_inc = 0u;
		s_err = (d_n == ARGS_PEEK) ? 0u : BURST_E_PARAM;
	} else {
		/* BB hi lo n inc sum -> BB n d0..d(n-1) cs, or BB Ex */
		s_a = U16(d_arg[0], d_arg[1]);
		s_n = d_arg[2];
		s_inc = d_arg[3];
		s_err = 0u;
		if (d_n != ARGS_BURST || s_n == 0u || s_n > BURST_MAX || s_inc > 1u)
			s_err = BURST_E_PARAM;
		else if ((uint8_t)(d_arg[0] + d_arg[1] + s_n + s_inc) != d_arg[4])
			s_err = BURST_E_SUM;
	}
}

#include "kernel/int1_peek.h" /* int1_peek_check(): after the scratch, it uses it */

/**
 * int1_peek_reply() - load the reply of a peek or burst into the IIC buffer
 *
 * Reads the range only when s_err is 0; sets s_ok to 1 then.
 */
inline void int1_peek_reply(void)
{
	__bit et2;

	/* 3. the reply */
	if (s_err == 0u) {
		/* SCL held from here to the end of the reply load */
		REPLY_BEGIN();
		if (d_cmd == CMD_BURST) {
			REPLY_PUT(CMD_BURST);
			REPLY_PUT(s_n);
		}
		s_cs = 0u;
		et2 = ET2;
		if (s_n != 1u) {
			/*
			 * multi-byte status fields stay consistent; the
			 * only Timer2-masked section (spec/watchdog.md,
			 * halt evidence); a 1-byte read needs none
			 */
			ET2 = 0;
		}
		for (s_i = 0u; s_i < s_n; s_i++) {
			s_b = XBYTE(s_a);
			s_cs = (uint8_t)(s_cs + s_b);
			REPLY_PUT(s_b);
			if (s_inc != 0u)
				s_a++;
		}
		ET2 = et2;
		if (d_cmd == CMD_BURST)
			REPLY_PUT(s_cs);
		REPLY_END();
		s_ok = 1u;
	} else {
		/* refused or malformed: nothing is read, SCL is not held */
		REPLY_OPEN();
		if (d_cmd == CMD_BURST) {
			REPLY_PUT(CMD_BURST);
			REPLY_PUT(s_err);
		} else {
			REPLY_PUT(PEEK_REFUSED);
		}
		REPLY_CLOSE();
	}
}

/**
 * int1_auxread() - take an A0 deferred native AUX read request into aux_req
 *
 * A request that is pending or running leaves the block unchanged; sets s_ok to 1 when taken.
 */
inline void int1_auxread(void)
{
	/*
	 * A0 ah am al n sum: a deferred native AUX read; no reply is
	 * loaded, no SCL hold. A request that is pending or running leaves
	 * the block unchanged
	 */
	s_b = aux_req[AR_STATE];
	if (s_b != ARS_PENDING && s_b != ARS_RUNNING) {
		if (d_n != ARGS_AUXREAD ||
		    (uint8_t)(d_arg[0] + d_arg[1] + d_arg[2] + d_arg[3]) != d_arg[4] ||
		    d_arg[0] > AUX_ADDR_HI_MAX || d_arg[3] == 0u || d_arg[3] > AUX_READ_MAX) {
			aux_req[AR_STATE] = ARS_BAD;
		} else {
			aux_req[AR_ADDR] = d_arg[0];
			aux_req[AR_ADDR + 1u] = d_arg[1];
			aux_req[AR_ADDR + 2u] = d_arg[2];
			aux_req[AR_N] = d_arg[3];
			aux_req[AR_EVENT] = 0u;
			aux_req[AR_REPLY] = 0u;
			aux_req[AR_ATTEMPTS] = 0u;
			aux_req[AR_ERR] = 0u;
			for (s_i = 0u; s_i < AUX_READ_MAX; s_i++)
				aux_req[(uint8_t)(AR_DATA + s_i)] = 0u;
			aux_req[AR_SEQ]++;
			if (k_pnl_aux_ok) {
				/*
				 * last: the panel service takes it from
				 * here
				 */
				aux_req[AR_STATE] = ARS_PENDING;
				K_RAW_POST(K_RAW_A0);
			} else {
				/* no panel service: not available */
				aux_req[AR_STATE] = ARS_NA;
			}
			s_ok = 1u;
		}
	}
}

/**
 * isr_exint1() - INT1 handler: serve one command of the debug slave (protocol v1)
 *
 * Saves and restores the scaler indirect address, counts the entry, clears the buffer
 * over/underflow and the SUB_I / STOP_I flags it serves (w0c), and at STOP_I reads the
 * arguments and serves the command (peek, burst, A0 AUX read, DEBUG / LAB hooks).
 *
 * Context: interrupt (INT1, low priority); no calls, see the head comment.
 */
void isr_exint1(void) __interrupt(VEC_INT1)
{
	s_sca_ind_addr_save = reg_rd(MCU_SCA_IND_ADDR_REG);
	ST_INC16(ST_INT1);
	/* clear buffer over/underflow */
	reg_wr(DDC_DBG_STATUS2_REG, reg_rd(DDC_DBG_STATUS2_REG) & IIC_ST2_KEEP);
	s_st = reg_rd(DDC_DBG_STATUS_REG);

	/* a new command byte; its argument bytes wait in the buffer */
	if ((s_st & DDC_DBG_STATUS_SUB_I_MASK) != 0u) {
		d_cmd = reg_rd(DDC_DBG_SUB_IN_REG);
		d_n = 0u;
		k_dbg_open = 1;
		/* w0c clear of SUB_I */
		IIC_STATUS_W0C(DDC_DBG_STATUS_SUB_I_MASK);
		reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MCU);
	}
	if ((s_st & DDC_DBG_STATUS_STOP_I_MASK) != 0u) {
		/* w0c clear of STOP_I */
		IIC_STATUS_W0C(DDC_DBG_STATUS_STOP_I_MASK);
		if (k_dbg_open) {
			k_dbg_open = 0;
			int1_args_read();
			s_ok = 0u;
			st_blk[ST_LAST_CMD] = d_cmd;
			st_blk[ST_LAST_LEN] = (uint8_t)(d_n + 1u);
			/* the gates in force for this command, read once (debug_panel.md) */
			s_g = 0u;
			if (k_ga_up)
				s_g |= GATE_GA;
			if (k_tx_up)
				s_g |= GATE_TX;
			if (k_dclk_up)
				s_g |= GATE_DCLK;
			GATE_TC_TAKE();

			if (d_cmd == CMD_PEEK || d_cmd == CMD_BURST) {
				int1_peek_parse();
				int1_peek_check();
				int1_peek_reply();
			} else if (d_cmd == CMD_AUXREAD) {
				int1_auxread();
			} else if (int1_dbg_cmd(s_g)) {
				s_ok = 1u;
			}
			if (s_ok)
				ST_INC16(ST_CMDS);
			else
				ST_INC16(ST_REFUSED);
		}
	}
	reg_wr(MCU_SCA_IND_ADDR_REG, s_sca_ind_addr_save);
	CEC_ISR_SLIP();
}
