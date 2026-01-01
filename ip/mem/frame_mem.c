// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Supply, delay lines and test port of the frame memory (ip/mem/frame_mem.h; steps and values of
 * the search, proven on the board). The port moves one block of 32
 * bytes a command, 16 addresses of 16 bits: a shorter write puts old bytes into the block behind
 * it, and a command at the last 8 addresses stops the controller.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "ip/mem/frame_mem.h"

#define BLOCK_BYTES 32u

/*
 * block n is at address n << 14, so 256 blocks are spread over the 22 address bits; the last one is
 * clear of the end.
 */
#define BLOCK_HIGH_SHIFT 2u
#define BLOCK_MID_SHIFT  6u

/* belief: longer than a command takes, as the proven test waits; it is over when its code is gone
 */
#define PORT_US    300u
#define PORT_LOOKS (PORT_US / HAL_DELAY_STEP_US)
#define STEP_US    5u /* between two looks at the measure */

/* the chip measures a delay line while commands run: so many of them */
#define MEASURE_COMMANDS 270u
#define MEASURE_US       1000u /* the clock's line needs only time */
#define RESTART_US       300u  /* controller set up; dividers in step */

/* the pattern of a block, a shift register that starts at the block's number, never at 0 */
#define PATTERN_START 0x5Au
#define PATTERN_TAPS  0xB8u

/* what the functions below work on, one place for all of them: XDATA is short */
static struct {
	uint8_t block; /* the block under test */
	uint8_t v;     /* the next byte of its pattern; the steps of a delay line */
} XDATA work;

/**
 * frame_mem_supply() - the supply of the memory on
 *
 * The level first, then the driver, so the line is never low. It is never let go or driven low
 * again: that is no way this firmware goes (rule MEM.SUPPLY). The memory needs 50 ms from here.
 * Context: main.
 */
void frame_mem_supply(void)
{
	reg_wr_byte(SYS_PIN_PORT77, SYS_PIN_PORT77_LEVEL_HIGH);
	reg_wr_byte(SYS_PINFN_PORT77, SYS_PINFN_PORT77_FN_PUSH_PULL);
}

/**
 * frame_mem_ready() - has the controller come out of its reset?
 *
 * That says nothing about a memory behind it.
 * Context: main.
 * Return: 0: no
 */
uint8_t frame_mem_ready(void)
{
	return reg_ftest(MEM_DRAM_STATUS_READY);
}

/* the port at the block, its buffer index at 0; the first byte of the pattern */
static void block_at(void)
{
	work.v = work.block ^ PATTERN_START;
	if (work.v == 0u)
		work.v = PATTERN_START;
	reg_wr(MEM_DRAM_PORT_ADDR_H_REG, work.block >> BLOCK_HIGH_SHIFT);
	reg_wr(MEM_DRAM_PORT_ADDR_M_REG, (uint8_t)(work.block << BLOCK_MID_SHIFT));
	reg_wr(MEM_DRAM_PORT_ADDR_L_REG, REG_FIELDS_OFF);
	reg_wr(MEM_DRAM_PORT_CMD_REG, MEM_DRAM_PORT_CMD_CMD_NONE);
}

/* the byte after @v in the pattern; in a register of the MCU: the proof is 16384 of them */
#define PATTERN_NEXT(v)                                             \
	do {                                                        \
		if ((v) & 1u)                                       \
			(v) = (uint8_t)(((v) >> 1) ^ PATTERN_TAPS); \
		else                                                \
			(v) >>= 1;                                  \
	} while (0)

/* the command of the port has ended, or PORT_US are over */
static void port_wait(void)
{
	uint8_t i;

	for (i = PORT_LOOKS; i != 0u && reg_ftest(MEM_DRAM_PORT_CMD_CMD); i--)
		hal_delay_us(HAL_DELAY_STEP_US);
}

/**
 * frame_mem_put() - write the pattern of a block
 * @block: 0 to 255, spread over the memory
 *
 * Context: main; 0.3 ms at most.
 */
void frame_mem_put(uint8_t block)
{
	uint8_t i;
	uint8_t v;

	work.block = block;
	block_at();
	v = work.v;
	for (i = BLOCK_BYTES; i != 0u; i--) {
		reg_wr(MEM_DRAM_PORT_DATA_REG, v);
		PATTERN_NEXT(v);
	}
	reg_wr(MEM_DRAM_PORT_CMD_REG, MEM_DRAM_PORT_CMD_CMD_WRITE);
	port_wait();
}

/**
 * frame_mem_get() - read a block and compare it with its pattern
 * @block: 0 to 255
 *
 * The buffer is cleared first, so nothing old can pass for an answer.
 * Context: main; 0.3 ms at most.
 * Return: 1: the command ended and every byte is right
 */
uint8_t frame_mem_get(uint8_t block)
{
	uint8_t i;
	uint8_t v;

	work.block = block;
	block_at();
	v = work.v;
	for (i = BLOCK_BYTES; i != 0u; i--)
		reg_wr(MEM_DRAM_PORT_DATA_REG, REG_FIELDS_OFF);
	reg_wr(MEM_DRAM_PORT_CMD_REG, MEM_DRAM_PORT_CMD_CMD_READ);
	port_wait();
	if (reg_ftest(MEM_DRAM_PORT_CMD_CMD))
		return 0u;
	reg_wr(MEM_DRAM_PORT_CMD_REG, MEM_DRAM_PORT_CMD_CMD_NONE);
	for (i = BLOCK_BYTES; i != 0u; i--) {
		if (reg_rd(MEM_DRAM_PORT_DATA_REG) != v)
			return 0u;
		PATTERN_NEXT(v);
	}
	return 1u;
}

/* commands without end for the measure of a delay line: only the bus has to be busy */
static void port_busy(uint8_t cmd)
{
	uint16_t n;

	for (n = MEASURE_COMMANDS; n != 0u; n--) {
		reg_wr(MEM_DRAM_PORT_CMD_REG, cmd);
		reg_wr(MEM_DRAM_PORT_CMD_REG, MEM_DRAM_PORT_CMD_CMD_NONE);
	}
}

/**
 * frame_mem_half() - steps of a delay line in half a clock, measured by the chip
 * @which: FRAME_MEM_*, not FRAME_MEM_GATE
 *
 * For the clock's line it also makes new delays wait for frame_mem_load(), and the measure stays on
 * until frame_mem_clock_end(), as in the proven search.
 * Context: main; 1 to 3 ms.
 * Return: the steps
 */
uint8_t frame_mem_half(uint8_t which)
{
	if (which == FRAME_MEM_CLOCK) {
		frame_mem_hold();
		reg_wr(MEM_DRAM_CK_CAL_REG, MEM_DRAM_CK_CAL_ON_ON);
		hal_delay_us(MEASURE_US);
		work.v = reg_frd(MEM_DRAM_CK_STEPS_STEPS);
	} else if (which == FRAME_MEM_WRITE) {
		reg_fwr_name(MEM_DRAM_WR_CAL_ON, MEM_DRAM_WR_CAL_ON_ON);
		port_busy(MEM_DRAM_PORT_CMD_CMD_WRITE);
		work.v = reg_frd(MEM_DRAM_WR_STEPS_STEPS);
		reg_fwr_name(MEM_DRAM_WR_CAL_ON, MEM_DRAM_WR_CAL_ON_OFF);
	} else if (which == FRAME_MEM_DQS0_RISE || which == FRAME_MEM_DQS1_RISE) {
		reg_fwr_name(MEM_DRAM_RD_RISE_CAL_ON, MEM_DRAM_RD_RISE_CAL_ON_ON);
		port_busy(MEM_DRAM_PORT_CMD_CMD_READ);
		work.v = reg_frd(MEM_DRAM_RD_RISE_STEPS_STEPS);
		reg_fwr_name(MEM_DRAM_RD_RISE_CAL_ON, MEM_DRAM_RD_RISE_CAL_ON_OFF);
	} else {
		reg_fwr_name(MEM_DRAM_RD_FALL_CAL_ON, MEM_DRAM_RD_FALL_CAL_ON_ON);
		port_busy(MEM_DRAM_PORT_CMD_CMD_READ);
		work.v = reg_frd(MEM_DRAM_RD_FALL_STEPS_STEPS);
		reg_fwr_name(MEM_DRAM_RD_FALL_CAL_ON, MEM_DRAM_RD_FALL_CAL_ON_OFF);
	}
	return work.v;
}

/**
 * frame_mem_delay() - set a delay line
 * @which: FRAME_MEM_*
 * @steps: its delay
 *
 * The clock and the write strobes take it only with frame_mem_load().
 * Context: main.
 */
void frame_mem_delay(uint8_t which, uint8_t steps)
{
	/* no switch: its jump table is no code for a bank (gate xbank) */
	if (which == FRAME_MEM_CLOCK) {
		reg_wr(MEM_DRAM_CK_DELAY_REG, steps);
	} else if (which == FRAME_MEM_WRITE) {
		reg_wr(MEM_DRAM_WR_DQS0_REG, steps);
		reg_wr(MEM_DRAM_WR_DQS1_REG, steps);
	} else if (which == FRAME_MEM_GATE) {
		reg_wr(MEM_DRAM_RD_GATE_REG, steps);
	} else if (which == FRAME_MEM_DQS0_RISE) {
		reg_wr(MEM_DRAM_RD_DQS0_RISE_REG, steps);
	} else if (which == FRAME_MEM_DQS0_FALL) {
		reg_wr(MEM_DRAM_RD_DQS0_FALL_REG, steps);
	} else if (which == FRAME_MEM_DQS1_RISE) {
		reg_wr(MEM_DRAM_RD_DQS1_RISE_REG, steps);
	} else {
		reg_wr(MEM_DRAM_RD_DQS1_FALL_REG, steps);
	}
}

/**
 * frame_mem_load() - the clock and the write strobes take their delays now
 * @which: the line that was set; the others act at once and need nothing
 *
 * A reset of the controller (FRAME_MEM_SEQ_RESET) has to follow. Without the pulse a bad write
 * delay stays in the way of every later read.
 * Context: main.
 */
void frame_mem_load(uint8_t which)
{
	if (which > FRAME_MEM_WRITE)
		return;
	reg_wr(MEM_DRAM_PHASE_LOAD_REG, MEM_DRAM_PHASE_LOAD_WRITE_NOW_ON |
						MEM_DRAM_PHASE_LOAD_WRITE_IDLE_ON |
						MEM_DRAM_PHASE_LOAD_HOLD_ON);
}

/**
 * frame_mem_hold() - new delays of the clock and the write strobes wait for frame_mem_load()
 *
 * Context: main.
 */
void frame_mem_hold(void)
{
	reg_wr(MEM_DRAM_PHASE_LOAD_REG,
	       MEM_DRAM_PHASE_LOAD_WRITE_IDLE_ON | MEM_DRAM_PHASE_LOAD_HOLD_ON);
}

/**
 * frame_mem_clock_end() - the chosen delay of the clock is set and stays
 *
 * Context: main.
 */
void frame_mem_clock_end(void)
{
	frame_mem_load(FRAME_MEM_CLOCK);
	reg_wr(MEM_DRAM_PHASE_LOAD_REG, REG_FIELDS_OFF);
	reg_wr(MEM_DRAM_CK_CAL_REG, REG_FIELDS_OFF);
}

/**
 * frame_mem_restart() - the controller through its reset, the delays stay
 *
 * What stands in the memory is lost. For a change of the clock of the FIFOs in front of it: a
 * transfer that was under way then leaves the arbiter hung.
 * Context: main; BANKED: code bank 7; 0.9 ms.
 */
void frame_mem_restart(void) BANKED
{
	reg_fwr_name(MEM_DRAM_CTRL_RESET, MEM_DRAM_CTRL_RESET_RESET);
	reg_fwr_name(MEM_DRAM_CTRL_RESET, MEM_DRAM_CTRL_RESET_RUN);
	hal_delay_us(RESTART_US);
	reg_fwr_name(MEM_DRAM_CLK_ALIGN_RESET, MEM_DRAM_CLK_ALIGN_RESET_RESET);
	hal_delay_us(RESTART_US);
	reg_fwr_name(MEM_DRAM_CLK_ALIGN_RESET, MEM_DRAM_CLK_ALIGN_RESET_RUN);
	hal_delay_us(RESTART_US);
}
