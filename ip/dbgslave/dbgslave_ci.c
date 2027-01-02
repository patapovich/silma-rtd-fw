// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DDC/CI 0x37 on slave 0 by turns with the debug protocol (ip/dbgslave/dbgslave_ci.h,
 * spec/ddcci/README.md "Which slave"). The switch verbs run from main context and never inside a
 * transfer; in mode CI the slave interrupts stay off (FF28 = 0), so the INT1 handler, which serves
 * the debug protocol only, never runs for a DDC/CI byte and this file owns the flags and the
 * buffer. code bank 6.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/kshared.h"
#include "lib/input_image.h"
#include "lib/mccs.h"
#include "lib/records.h"
#include "ip/dbgslave/dbgslave_ci.h"

/*
 * w0c clear of one status flag: 0 into it, 1 into the other clearable flags (no effect), the
 * register's FIXED value into its reserved / read-only bits (kernel/isr_exint1.c)
 */
#define STATUS_W0C(flag)                                                                   \
	reg_wr(DDC_DBG_STATUS_REG,                                                         \
	       (uint8_t)(DDC_DBG_STATUS_FIXED |                                            \
			 ((DDC_DBG_STATUS_DDC_128VS0_I_MASK | DDC_DBG_STATUS_STOP_I_MASK | \
			   DDC_DBG_STATUS_SUB_I_MASK | DDC_DBG_STATUS_SLV_I_MASK) &        \
			  (uint8_t)~(flag))))
/* AND mask clearing the over/underflow flags (w0c), keeping the rest */
#define ST2_KEEP ((uint8_t)~(DDC_DBG_STATUS2_IIC_BUF_OV_MASK | DDC_DBG_STATUS2_IIC_BUF_UN_MASK))

static bool XDATA have; /* a first byte came: the write's rest waits for STOP */
static bool XDATA rd;   /* a write was taken; the STOP of the host read after it is not seen yet */
static bool XDATA late; /* the last poll cleared a STOP that may be this write's own */
static bool XDATA used; /* a DDC/CI host wrote or read in this CI turn: the buffer holds its bytes
			 */
static uint8_t XDATA got; /* its bytes in dbgslave_ci_buf so far */
uint8_t XDATA dbgslave_ci_sub;
uint8_t XDATA dbgslave_ci_buf[DBGSLAVE_CI_DEPTH];

/*
 * flags and the poll state cleared. The buffer is not touched: a 0x35 reply loaded before a CI
 * turn with no DDC/CI traffic is still there for the host's read after it
 */
static void flags_clear(void)
{
	reg_wr(DDC_DBG_STATUS_REG, REG_FIELDS_OFF); /* w0c: 0 clears every flag */
	reg_wr_byte(DDC_DBG_STATUS2, REG_FIELDS_OFF);
	have = false;
	rd = false;
	late = false;
}

/*
 * The images with the DP receiver serve two DDC/CI hosts (spec/ddcci/README.md "Channel"): the AUX
 * block passes the I2C messages of a source on the USB-C input to DDC0, and the chip's own channel
 * switch takes the slave from DDC1 to the host that writes there. It does not bring it back, so
 * the firmware does; and it holds the channel while a request is served, so that a message of the
 * other host does not take the answer. Only while 0x37 is in force: the debug protocol stays on
 * the HDMI DDC: a laptop's commands to it raise no flag.
 * The images with the analog input do the same for the host on its DDC channel (belief: the chip
 * switches to that one too, OF-VGA-DDCCI), those with a second HDMI connector for the host on DDC3
 */
#if SILMA_CI_TWO
#if SILMA_THREE_IN
/* the slave has left DDC1 for one of the two others */
#define CH_AWAY() (reg_rd(DDC_DBG_CH_SEL_REG) != DDC_DBG_CH_SEL_CH_SEL_DDC1)
#elif SILMA_VGA_IN
#define CH_AWAY() (reg_rd(DDC_DBG_CH_SEL_REG) == DDC_DBG_CH_SEL_CH_SEL_ADC)
#elif HDMI2_IMAGE
#define CH_AWAY() (reg_rd(DDC_DBG_CH_SEL_REG) == DDC_DBG_CH_SEL_CH_SEL_DDC3)
#else
#define CH_AWAY() (reg_rd(DDC_DBG_CH_SEL_REG) == DDC_DBG_CH_SEL_CH_SEL_DDC0)
#endif

/*
 * polls until an answer that its host does not read is given up, 200 ms and more: a host
 * waits 40-50 ms before it reads (DDC/CI 1.1)
 */
#define CH_ANSWER_POLLS 40u

/*
 * Polls a host keeps the channel after a write that has no answer. Its next message comes within
 * 50 ms (DDC/CI 1.1), one of the update tool 12 ms later (UP.T.GAP). Given back sooner, the channel
 * moved while that message was on the wire, and it was lost
 */
#if HDMI2_IMAGE
/*
 * at once: the time of the host at a second HDMI connector is limited (CH_FAR_POLLS), and
 * no update goes on there
 */
#define CH_WRITE_POLLS 1u
#else
/* 60 ms and more */
#define CH_WRITE_POLLS 12u
#endif

/* polls left until the channel is free for the next host; 0 = it is free */
static uint8_t XDATA ch_hold;

#if HDMI2_IMAGE
/*
 * ticks the second connector may keep the slave with none at rest between, 120 to 300 ms
 * (a tick is 2 ms while a write is open, else 5): longer than CH_ANSWER_POLLS, so only a write
 * whose STOP does not come, or a host that makes no pause between its messages, meets it (DDC/CI
 * 1.1 asks for 50 ms). At the first connector the share's quiet time ends those
 */
#define CH_FAR_POLLS 60u
/* ticks it is shut then, 60 ms: several tries of a host at the first connector */
#define CH_REST_POLLS 12u

bool XDATA dbgslave_ci_far;
static bool XDATA ch_first;   /* the first connector alone: no switch */
static uint8_t XDATA ch_left; /* ticks left for the request at the second connector */
static uint8_t XDATA ch_rest; /* ticks it stays shut after a request that took too long */
static bool XDATA ch_wrote;   /* the host there wrote since the last tick */
#define CH_FIRST() (ch_first || ch_rest != 0u)
/* whose write is it? */
#define CH_WHO() (dbgslave_ci_far = ch_wrote = CH_AWAY())
#else
#define CH_FIRST() false
#define CH_WHO()   ((void)0)
#endif

/* free: on DDC1, and the chip may switch to the other one */
static void channel_free(void)
{
	ch_hold = 0u;
	reg_wr(DDC_DBG_CH_SEL_REG, DDC_DBG_CH_SEL_CH_SEL_DDC1);
	if (!CH_FIRST())
		reg_set(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DDC_CH_AUTO_SWITCH_EN_ON);
}

#if HDMI2_IMAGE
bool dbgslave_ci_far_busy(void) BANKED
{
	bool busy = dbgslave_ci_far && (have || ch_hold != 0u);

	if (ch_rest != 0u) {
		ch_rest--;
		if (ch_rest == 0u && ch_hold == 0u)
			channel_free();
		return false;
	}
	/* served at once, a message may leave no trace at the tick but this */
	if (!busy && !ch_wrote) {
		ch_left = CH_FAR_POLLS;
		return false;
	}
	ch_wrote = false;
	if (ch_left != 0u) {
		ch_left--;
		return busy;
	}
	/* the first connector alone for a while: time for a request or a knock there */
	have = false;
	ch_left = CH_FAR_POLLS;
	ch_rest = CH_REST_POLLS;
	channel_free();
	return false;
}

void dbgslave_ci_first(bool on) BANKED
{
	if (on == ch_first)
		return;
	ch_first = on;
	reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DDC_CH_AUTO_SWITCH_EN_MASK);
	if (ch_hold == 0u)
		channel_free();
}
#endif

static void channel_both(void)
{
	/* a reply for the host on one channel is not left for the other one */
	reg_wr_byte(DDC_DBG_CH_CTRL, DDC_DBG_CH_CTRL_CH_SWITCH_AUTO_RST_EN_ON);
	channel_free();
}

/* a host writes: its channel stays until the request is served, a write alone or its answer */
static void channel_hold(void)
{
	reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DDC_CH_AUTO_SWITCH_EN_MASK);
	ch_hold = CH_WRITE_POLLS;
	CH_WHO();
}

/* a poll with no write open and no news */
static void channel_idle(void)
{
	if (ch_hold == 0u) {
		/* a switch for an address with no byte behind it: no request will end it */
		if (CH_AWAY())
			ch_hold = CH_ANSWER_POLLS;
		return;
	}
	ch_hold--;
	if (ch_hold == 0u)
		channel_free();
}

static void channel_hdmi(void)
{
	reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DDC_CH_AUTO_SWITCH_EN_MASK);
	reg_wr_byte(DDC_DBG_CH_CTRL, REG_FIELDS_OFF);
	reg_wr(DDC_DBG_CH_SEL_REG, DDC_DBG_CH_SEL_CH_SEL_DDC1);
}

/*
 * a reply goes in: its host has the channel until it reads it. A STOP with no write is the end of a
 * read before it (the null message, read while a sector CRC was reckoned, svc/svc_upd.c): the next
 * poll would take it for the read of this one and give the channel back, and the answer would be
 * lost
 */
static void channel_answer(void)
{
	ch_hold = CH_ANSWER_POLLS;
	if ((reg_rd(DDC_DBG_STATUS_REG) &
	     (DDC_DBG_STATUS_SUB_I_MASK | DDC_DBG_STATUS_STOP_I_MASK)) ==
	    DDC_DBG_STATUS_STOP_I_MASK)
		STATUS_W0C(DDC_DBG_STATUS_STOP_I_MASK);
}
#else
#define channel_free()   ((void)0)
#define channel_both()   ((void)0)
#define channel_hold()   ((void)0)
#define channel_idle()   ((void)0)
#define channel_hdmi()   ((void)0)
#define channel_answer() ((void)0)
#endif

uint8_t dbgslave_to_ci(void) BANKED
{
	/*
	 * a C5 05 pause parks the address (DEBUG): the pause owns the slave until its connect
	 * writes 0x35 again (spec/ddcci/README.md "C5 05 pause")
	 */
	if (reg_rd(DDC_DBG_ADDR_REG) != DDC_DBG_ADDR_IIC_ADDR_DEBUG)
		return E_BUSY;
	/*
	 * no INT1 entry for the slave from here: the 8051 takes an entry that was already asserted
	 * right after this write, before the checks below
	 */
	reg_wr_byte(DDC_DBG_IRQ_EN, REG_FIELDS_OFF);
	/*
	 * a 0x35 command between its command byte and its STOP, a command the handler queued for
	 * main (a C5 05 would park the slave while CI is in force), or a command byte or STOP that
	 * came after the write above (its entry waits for FF28): DBG stays, the pending flags enter
	 * INT1 as soon as FF28 is back
	 */
	if (k_dbg_open || k_dbg_req != 0u ||
	    (reg_rd(DDC_DBG_STATUS_REG) &
	     (DDC_DBG_STATUS_SUB_I_MASK | DDC_DBG_STATUS_STOP_I_MASK)) != 0u) {
		reg_wr(DDC_DBG_IRQ_EN_REG, DDC_DBG_IRQ_EN_STOPI_EN_ON | DDC_DBG_IRQ_EN_SUBI_EN_ON);
		return E_BUSY;
	}
	flags_clear();
	used = false;
	channel_both();
	/*
	 * 0x37, the last write: the slave answers DDC/CI from here; the auto reset of phase 05
	 * (FF2A) empties the buffer at the first DDC/CI host write
	 */
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_DDCCI);
	return E_OK;
}

void dbgslave_to_dbg(void) BANKED
{
	channel_hdmi();
	flags_clear();
	/* DDC/CI bytes in the buffer: reset it, auto reset on a new host write, the host writes */
	if (used)
		reg_wr(DDC_DBG_BUF_CTRL_REG,
		       DDC_DBG_BUF_CTRL_AUTO_RST_BUF_ON | DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON);
	/* the debug protocol's interrupt sources STOP_I, SUB_I (seq/debug_slave.tsv) */
	reg_wr(DDC_DBG_IRQ_EN_REG, DDC_DBG_IRQ_EN_STOPI_EN_ON | DDC_DBG_IRQ_EN_SUBI_EN_ON);
	/* 0x35, the last write (rule R4): the debug protocol answers from here */
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_DEBUG);
}

bool dbgslave_edid_read(void) BANKED
{
	uint8_t st = reg_rd(DDC_CH1_EDID_IRQ_REG);

	/* a NACK that phase 04 left on (a bad EDID copy) stays: the write below would end it */
	if ((st & DDC_CH1_EDID_IRQ_RD_ST_MASK) == 0u ||
	    (st & DDC_CH1_EDID_IRQ_FORCE_NACK_MASK) != 0u)
		return false;
	/* write 1 to clear; every other bit 0 as phase 04 leaves it: served, no interrupt */
	reg_wr_byte(DDC_CH1_EDID_IRQ, DDC_CH1_EDID_IRQ_RD_ST_MASK);
	/* still set (a new read, or a flag that does not clear): no news until it clears once */
	return (reg_rd(DDC_CH1_EDID_IRQ_REG) & DDC_CH1_EDID_IRQ_RD_ST_MASK) == 0u;
}

bool dbgslave_bus_seen(void) BANKED
{
	uint8_t st = reg_rd(DDC_CH1_EDID_IRQ_REG);

	/* as in dbgslave_edid_read(): the write below would end a NACK that phase 04 left on */
	if ((st & DDC_CH1_EDID_IRQ_SCL_IRQ_ST_MASK) == 0u ||
	    (st & DDC_CH1_EDID_IRQ_FORCE_NACK_MASK) != 0u)
		return false;
	/* write 1 to clear; a 0 leaves the EDID read flag as it is */
	reg_wr_byte(DDC_CH1_EDID_IRQ, DDC_CH1_EDID_IRQ_SCL_IRQ_ST_MASK);
	return true;
}

/* the write in dbgslave_ci_buf is as long as its own length byte says (DDC/CI 1.1) */
static bool whole(void)
{
	return got >= MCCS_LEN_EXTRA &&
	       dbgslave_ci_buf[0] == (uint8_t)(MCCS_LEN_FLAG | (uint8_t)(got - MCCS_LEN_EXTRA));
}

/* a write began: its first byte, and the host writes the buffer */
static void write_open(void)
{
	channel_hold();
	dbgslave_ci_sub = reg_rd(DDC_DBG_SUB_IN_REG);
	have = true;
	used = true;
	got = 0u;
	STATUS_W0C(DDC_DBG_STATUS_SUB_I_MASK);
	reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MASK);
}

/*
 * the bytes of the write that are there. false: the host began the next write meanwhile, which
 * emptied the buffer, and the byte read last may be one of that
 */
static bool bytes_take(void)
{
	while (got < DBGSLAVE_CI_DEPTH) {
		if ((reg_rd(DDC_DBG_STATUS2_REG) & DDC_DBG_STATUS2_IIC_BUF_EMPTY_MASK) != 0u)
			break;
		dbgslave_ci_buf[got] = reg_rd(DDC_DBG_DATA_IN_REG);
		if ((reg_rd(DDC_DBG_STATUS_REG) & DDC_DBG_STATUS_SUB_I_MASK) != 0u)
			return false;
		got++;
	}
	return true;
}

/* the write is handed over: what came after its last byte is too much */
static uint8_t write_close(void)
{
	have = false;
	late = false;
	rd = true;
	if (got < DBGSLAVE_CI_DEPTH ||
	    (reg_rd(DDC_DBG_STATUS2_REG) & DDC_DBG_STATUS2_IIC_BUF_EMPTY_MASK) != 0u)
		return got;
	reg_set(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON);
	return DBGSLAVE_CI_DEPTH + 1u;
}

uint8_t dbgslave_ci_poll(void) BANKED
{
	uint8_t st;

	/*
	 * overflow and underflow are cleared each pass and not used: a host that reads more than
	 * the reply (common for DDC/CI hosts) raises the underflow; a write longer than the
	 * buffer is caught by its length byte (mccs_parse) or by write_close()
	 */
	reg_wr(DDC_DBG_STATUS2_REG, reg_rd(DDC_DBG_STATUS2_REG) & ST2_KEEP);
	st = reg_rd(DDC_DBG_STATUS_REG);
	if ((st & DDC_DBG_STATUS_SUB_I_MASK) != 0u) {
		/* the write before is whole, its STOP was not certain; the next poll has this one
		 */
		if (have && whole())
			return write_close();
		write_open();
		/*
		 * one STOP flag for every transfer: this STOP may be that of a read or a write
		 * before this one, with the write still coming (spec/ddcci/README.md "stale STOP";
		 * E3.3 2026-12-15 and 2026-12-20). The bytes that are there are taken
		 * at once, before a further write can empty the buffer; the next poll ends the
		 * write
		 */
		late = (st & DDC_DBG_STATUS_STOP_I_MASK) != 0u;
		if (!late)
			return DBGSLAVE_CI_AGAIN;
		STATUS_W0C(DDC_DBG_STATUS_STOP_I_MASK);
		rd = false;
		if (!bytes_take() || !whole() || dbgslave_ci_buf[1] != MCCS_OP_SET_VCP)
			return DBGSLAVE_CI_AGAIN;
		/*
		 * a Set has no answer: its own STOP, if that is still to come, ends no read that
		 * anything waits for, so the next Set may be on the wire while this one is served
		 */
		return write_close();
	}
	if ((st & DDC_DBG_STATUS_STOP_I_MASK) != 0u) {
		STATUS_W0C(DDC_DBG_STATUS_STOP_I_MASK);
		used = true;
	} else if (!late) {
		if (!have)
			channel_idle();
		return have ? DBGSLAVE_CI_AGAIN : 0u; /* a write began: its STOP is still to come */
	}
	late = false; /* a new STOP, or none: the cleared one was the write's own */
	if (!have) {
		/*
		 * the end of a host read. One with no write before it in this turn is not DDC/CI
		 * traffic: a 0x35 reply read already on the bus at the switch ends here (its STOP
		 * comes after the address changed)
		 */
		if (!rd)
			return 0u;
		rd = false;
		channel_free();
		return DBGSLAVE_CI_READ;
	}
	if (!bytes_take())
		return DBGSLAVE_CI_AGAIN;
	/*
	 * too short: no message, or the next write has emptied the buffer and its first byte is
	 * still on the bus. The next poll knows which
	 */
	if ((st & DDC_DBG_STATUS_STOP_I_MASK) != 0u && !whole()) {
		late = true;
		return DBGSLAVE_CI_AGAIN;
	}
	return write_close();
}

void dbgslave_ci_reply(const uint8_t XDATA *buf, uint8_t n) BANKED
{
	uint8_t i;

	/*
	 * the host writes again already: that write is in the buffer, and nobody will read this
	 * answer
	 */
	if ((reg_rd(DDC_DBG_STATUS_REG) & DDC_DBG_STATUS_SUB_I_MASK) != 0u)
		return;
	channel_answer();
	/* reset the buffer, the MCU writes it, then the host may read it (kernel/isr_exint1.c) */
	reg_set(DDC_DBG_BUF_CTRL_REG,
		DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON | DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MCU);
	for (i = 0u; i < n; i++) {
		if ((reg_rd(DDC_DBG_STATUS2_REG) & DDC_DBG_STATUS2_IIC_BUF_FULL_MASK) != 0u)
			break;
		reg_wr(DDC_DBG_DATA_OUT_REG, buf[i]);
	}
	reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MASK);
}
