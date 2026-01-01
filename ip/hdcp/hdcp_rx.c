// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * HDCP 1.4 receiver: the board's key block into the receiver (spec/hdcp/README.md, design:hdcp).
 * The block's place is a board fact (build/board/pcb800869/hdcp_cfg.h from
 * hw/boards/pcb800869.conf). Every key and KSV byte goes from the flash read port straight
 * into a receiver port: one register read, one register write, no buffer, no variable, no
 * parameter, no log (S3). The KSV check counts bits while the bytes pass. Code bank 1, DEBUG bank 5
 * (cold: runs once per receiver init).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "chip_sfr.h"
#include "lib/records.h"
#include "hdcp_cfg.h"
#include "ip/hdcp/hdcp_irq.h"
#include "ip/hdcp/hdcp_rx.h"

/* a valid KSV has exactly 20 ones in its 40 bits (H12) */
#define KSV_ONES 20u

/*
 * quiet polls before HDCP_AUTH_ENC drops: 48 polls of 2-5 ms = 96-240 ms, more than two
 * frames at 24 Hz (H5 compares two frames)
 */
#define ENC_HOLD_POLLS 48u

/* the three address bytes of a flash address of the read port (H13) */
#define FLASH_HI(a)  ((uint8_t)((a) >> 16))
#define FLASH_MID(a) HI8((uint16_t)(a))
#define FLASH_LO(a)  LO8((uint16_t)(a))
/* the key bytes follow the KSV in the block (H14) */
#define KEYS_START (HDCP_KEY_BLOCK_START + HDCP_KSV_LEN)

/* the authentication status bits exported (H4) */
#define AUTH_BITS (HDCP_P_AUTH_ST_AST_MASK | HDCP_P_AUTH_ST_AKM_MASK | HDCP_P_AUTH_ST_ADNE_MASK)

STATIC_ASSERT(((HDCP_AUTH_STARTED ^ HDCP_P_AUTH_ST_AST_MASK) |
	       (HDCP_AUTH_KM ^ HDCP_P_AUTH_ST_AKM_MASK) |
	       (HDCP_AUTH_DONE ^ HDCP_P_AUTH_ST_ADNE_MASK)) == 0u,
	      "hdcp_st.auth keeps the status port's bit places");
STATIC_ASSERT((HDCP_AUTH_ENC & AUTH_BITS) == 0u, "the software bit is free in the status port");

struct hdcp_status XDATA hdcp_st;

/* the flash read port at address hi:mid:lo, auto increment on (the factory order) */
static void hdcp_flash_at(uint8_t hi, uint8_t mid, uint8_t lo)
{
	reg_wr_byte(MCU_FLASH_PORT_CTRL,
		    MCU_FLASH_PORT_CTRL_FLASH_PORT_EN_ON | MCU_FLASH_PORT_CTRL_B1_ON);
	reg_wr(MCU_FLASH_PORT_ADDR_HI_REG, hi);
	reg_wr(MCU_FLASH_PORT_ADDR_MID_REG, mid);
	reg_wr(MCU_FLASH_PORT_ADDR_LO_REG, lo);
}

/* the read port off (bit 1 kept as the factory firmware leaves it) */
static void hdcp_flash_end(void)
{
	reg_wr_byte(MCU_FLASH_PORT_CTRL, MCU_FLASH_PORT_CTRL_B1_ON);
}

/* the masks of the parallel bit count of a byte (a standard method) */
#define BITS_ODD   0x55u /* every second bit */
#define BITS_PAIRS 0x33u /* the low bit pair of each nibble */
#define BITS_NIB   0x0Fu /* the low nibble */

/*
 * ones of the next byte of the read port: pair sums, nibble sums, byte sum. The byte stays in
 * registers (no variable, no table: S3)
 */
static uint8_t hdcp_next_ones(void)
{
	uint8_t x = reg_rd(MCU_FLASH_PORT_DATA_REG);

	x = (uint8_t)(x - (uint8_t)((uint8_t)(x >> 1) & BITS_ODD));
	x = (uint8_t)((uint8_t)(x & BITS_PAIRS) + (uint8_t)((uint8_t)(x >> 2) & BITS_PAIRS));
	return (uint8_t)((uint8_t)(x + (uint8_t)(x >> 4)) & BITS_NIB);
}

/* the board's KSV has 20 ones (H12): counted as the 5 bytes pass, no byte kept */
static bool hdcp_ksv_valid(void)
{
	uint8_t ones = 0u;
	uint8_t n;

	hdcp_flash_at(FLASH_HI(HDCP_KEY_BLOCK_START), FLASH_MID(HDCP_KEY_BLOCK_START),
		      FLASH_LO(HDCP_KEY_BLOCK_START));
	for (n = 0u; n < HDCP_KSV_LEN; n++)
		ones += hdcp_next_ones();
	hdcp_flash_end();
	if (ones != KSV_ONES)
		return false;
	return true;
}

/* the 320 key bytes into the download port, then the 5 KSV bytes into HDCP ports 0x00-0x04 */
static void hdcp_stream_block(void)
{
	uint16_t n;
	uint8_t i;

	/*
	 * interrupts off for the stream (well under a millisecond): no handler pushes the
	 * accumulator, which holds a key byte, onto the stack, where a watchdog crash record could
	 * copy it (S3). Main context runs with EA = 1
	 */
	EA = 0;
	hdcp_flash_at(FLASH_HI(KEYS_START), FLASH_MID(KEYS_START), FLASH_LO(KEYS_START));
	/* one byte at a time to the same address: the port does not increment (H6) */
	for (n = 0u; n < HDCP_KEYS_LEN; n++)
		reg_wr(HDCP_RX_KEY_PORT_DKAP_REG, reg_rd(MCU_FLASH_PORT_DATA_REG));
	hdcp_flash_at(FLASH_HI(HDCP_KEY_BLOCK_START), FLASH_MID(HDCP_KEY_BLOCK_START),
		      FLASH_LO(HDCP_KEY_BLOCK_START));
	for (i = 0u; i < HDCP_KSV_LEN; i++) {
		reg_wr(HDCP_PORT_ADDR_REG, (uint8_t)(HDCP_P_BKSV0_INDEX + i));
		reg_wr(HDCP_PORT_DATA_REG, reg_rd(MCU_FLASH_PORT_DATA_REG));
	}
	hdcp_flash_end();
	EA = 1;
}

/**
 * hdcp_rx_load() - load the board's key block and arm the HDCP 1.4 receiver
 *
 * Checks the board's KSV first (20 ones, H12); a KSV that fails leaves the block as the receiver
 * init wrote it (HDCP enables 0) and HDCP "not available". Else the reference order of H7: key
 * ready off, manual key memory access, the block and its download port on, the clock gating
 * selects, the 320 key bytes, the KSV, the download port off, Bcaps 0x81, automatic key memory
 * access with the Aksv flag cleared, the Aksv interrupt on. The receive path is HDMI already
 * (P0B.00 bit 0, receiver init) and the Km clock is the MCU clock (P02.AC bit 4 = 0, receiver
 * init writes 0xE0). Run after every receiver init: it writes the HDCP enables 0
 * (OF-HDCP-CLR).
 *
 * Context: main; EX0 = 0 or the receiver's INT0 sources off (the receiver init state).
 * Return: true = HDCP available (hdcp_st.state HDCP_ST_ARMED).
 */
bool hdcp_rx_load(void) BANKED
{
	if (hdcp_st.loads != UINT8_MAX)
		hdcp_st.loads++;
	hdcp_st.auth = 0u;
	if (!hdcp_ksv_valid()) {
		hdcp_st.state = HDCP_ST_NOKEY;
		return false;
	}
	reg_wr_byte(HDCP_RX_KEY_CTRL, HDCP_RX_KEY_CTRL_AUTHST_MODE_SEL_ON);
	/* manual key memory access; the W1C flags written 0 (kept), slave-hit and watchdog off */
	reg_wr(HDCP_RX_FLAGS_REG, REG_FIELDS_OFF);
	/* the block on for the load: advanced cipher, download port, HDCP enable (H7) */
	reg_set(HDCP_RX_CTRL_REG,
		HDCP_RX_CTRL_AC_MOD_ON | HDCP_RX_CTRL_DKAPDE_ON | HDCP_RX_CTRL_ENABLE_ON);
	/* key memory and HDCP clock gating selects (H7); the W1C encryption toggle flag written 0
	 */
	reg_upd(HDCP_RX_CLK_CTRL_REG,
		HDCP_RX_CLK_CTRL_DKAP_CLK_GATING_MASK | HDCP_RX_CLK_CTRL_HDCP_CLK_GATING_MASK |
			HDCP_RX_CLK_CTRL_ENC_TOG_MASK,
		HDCP_RX_CLK_CTRL_DKAP_CLK_GATING_ON | HDCP_RX_CLK_CTRL_HDCP_CLK_GATING_ON);
	hdcp_stream_block();
	reg_clr(HDCP_RX_CTRL_REG, HDCP_RX_CTRL_DKAPDE_MASK);
	reg_wr(HDCP_PORT_ADDR_REG, HDCP_P_BCAPS_INDEX);
	/* Bcaps of a plain HDMI receiver: HDMI_RESERVED + FAST_REAUTHENTICATION, no repeater (H3)
	 */
	reg_wr(HDCP_PORT_DATA_REG,
	       HDCP_P_BCAPS_HDCP_HDMI_RESERVED_ON | HDCP_P_BCAPS_HDCP_FAST_REAUTHEN_ON);
	hdcp_flags_ack();
	reg_set(HDCP_RX_IRQ_EN_REG, HDCP_RX_IRQ_EN_IRQ_AKSV_EN_ON);
	hdcp_st.state = HDCP_ST_ARMED;
	return true;
}

/**
 * hdcp_rx_lost() - input lost: key ready off (H9)
 *
 * The next Aksv sets it again (INT0 handler or hdcp_rx_aksv()), so the hardware computes afresh.
 * Nothing when the block is not armed.
 *
 * Context: main.
 */
void hdcp_rx_lost(void) BANKED
{
	if (hdcp_st.state == HDCP_ST_ARMED)
		reg_wr_byte(HDCP_RX_KEY_CTRL, HDCP_RX_KEY_CTRL_AUTHST_MODE_SEL_ON);
	hdcp_st.auth = 0u;
}

/* an Aksv the INT0 handler did not answer: the same answer, counted in hdcp_st.late */
static void hdcp_aksv_late(void)
{
	/*
	 * both writes are whole bytes of the same values as the handler's, so a handler that runs
	 * between them changes nothing
	 */
	if (hdcp_aksv_pending()) {
		hdcp_aksv_ack_ready();
		if (hdcp_st.late != UINT8_MAX)
			hdcp_st.late++;
	}
}

/**
 * hdcp_rx_aksv() - answer an Aksv that came while INT0 was off
 *
 * The receiver service leaves EX0 0 from a detector interrupt until its state re-arms it (PHY
 * lock, CDR learning: up to seconds) and in its storm guard; the source reads R0' 100 ms after
 * Aksv (H8). The service calls this at every event, a few milliseconds apart. Nothing when the
 * block is not armed.
 *
 * Context: main (direct registers only).
 */
void hdcp_rx_aksv(void) BANKED
{
	if (hdcp_st.state == HDCP_ST_ARMED)
		hdcp_aksv_late();
}

/**
 * hdcp_rx_poll() - refresh the status export from the status and frame counter ports
 *
 * hdcp_st.auth = the started / Km / done bits of the status port (H4) plus HDCP_AUTH_ENC while the
 * frame counter moved within the last ENC_HOLD_POLLS polls (H5: encryption runs; the polls are
 * shorter than a frame); an Aksv still pending is answered here (hdcp_st.late). Called from the
 * receiver's watch of a locked input.
 *
 * Context: main (indirect port).
 */
void hdcp_rx_poll(void) BANKED
{
	uint8_t st;
	uint8_t fc;

	if (hdcp_st.state != HDCP_ST_ARMED)
		return;
	hdcp_aksv_late();
	reg_wr(HDCP_PORT_ADDR_REG, HDCP_P_AUTH_ST_INDEX);
	st = (uint8_t)(reg_rd(HDCP_PORT_DATA_REG) & AUTH_BITS);
	reg_wr(HDCP_PORT_ADDR_REG, HDCP_P_FRAME_CNT_INDEX);
	fc = (uint8_t)(reg_rd(HDCP_PORT_DATA_REG) & HDCP_P_FRAME_CNT_FC_MASK);
	/* polls are 2-5 ms apart, a frame up to 42 ms: the bit holds over ENC_HOLD_POLLS polls */
	if (fc != hdcp_st.fc)
		hdcp_st.quiet = 0u;
	else if (hdcp_st.quiet != UINT8_MAX)
		hdcp_st.quiet++;
	if (hdcp_st.quiet < ENC_HOLD_POLLS)
		st |= HDCP_AUTH_ENC;
	hdcp_st.fc = fc;
	hdcp_st.auth = st;
}
