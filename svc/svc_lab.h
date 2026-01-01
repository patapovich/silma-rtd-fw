/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB build (SILMA_LAB=1, DEBUG only, never a release image; spec/edp/lab.md): the options record,
 * the option steps, the CMU restart (C5 22) and the deferred LAB register write (C5 23), and the
 * LAB block D8C0-D8FF. The panel service (svc/svc_panel.c) owns the panel states, LAB_PARK, the
 * command checks and the AUX probe (ip/edp/aux.c); this module only runs what the service hands it.
 * Every function here is main context only and is compiled only into LAB images (gate image: no
 * _lab_ symbol in any other image).
 */
#ifndef SILMA_SVC_LAB_H
#define SILMA_SVC_LAB_H

#include "port/compiler.h"

#define LAB_BUSY 0xFFu /* lab_cmu_run: the restart still runs */
/* (spec/edp/lab.md): LAB_PARK ends with the normal off after 120 s without a LAB command */
#define LAB_PARK_S 120u
/* (spec/edp/lab.md): argument values of the LAB commands */
/* (spec/edp/lab.md): LAB_PARK_WHY when not parked */
#define LAB_PARK_WHY_NONE 0x00u
/* (spec/edp/lab.md): the LAB_REC magic byte of an invalidated record */
#define LAB_REC_CLEARED    0x00u
#define LAB_PARK_ARG_LEAVE 0x00u /* C5 LAB_PARK: leave the park by the normal off */
#define LAB_PARK_ARG_PARK  0x01u /* C5 LAB_PARK: park the panel powered */
#define LAB_PARK_ARG_GO    0x02u /* C5 LAB_PARK: leave the park, a normal bring-up */
#define LAB_AUX_ARG_ZERO   0x7Cu /* C5 LAB_AUX: argument bits that must be 0 */
#define LAB_CMU_V_NOWD     1u    /* C5 LAB_CMU variants: no watchdog */
#define LAB_CMU_V_R2       2u    /* the round-2 poll */
#define LAB_CMU_V_READ     3u    /* read only: no write, no flag change */
#define LAB_CMU_V_LATE     4u    /* the watchdog on late; the last variant */
/* (spec/edp/lab.md): LAB_W_RESULT of C5 23, and the gate bits of its table rows */
#define LAB_W_OK      0u
#define LAB_W_REFUSED 1u
#define LAB_W_NA      2u /* not available in this state */
#define LAB_GATE_GA   0x01u
#define LAB_GATE_TX   0x02u

/**
 * lab_options() - read the LAB options record D753-D755 once per boot
 * (spec/seq/sysclk_txoff.tsv, LAB builds)
 * @runclk: 1 when the MCU runs on the RUN clock
 *
 * Read after the RUN-clock check (RUN clock present) and before any option step. Takes effect only
 * at a boot with reset cause 2 and with the RUN clock; invalidated (D753 = 0) at any other cause;
 * LAB block 0x03 (options in effect) and 0x09 (outcome). Context: main context. Return: the options
 * in effect.
 */
uint8_t lab_options(uint8_t runclk);

/**
 * lab_opt_steps() - run option bits 2, 3 and 4 (rule M1A.LABOPT) after the SOG bias step of
 * spec/seq/sysclk_txoff.tsv
 * @opts: the options in effect (lab_options())
 *
 * Context: main context, only with the RUN clock and options in effect.
 */
void lab_opt_steps(uint8_t opts);

/**
 * lab_cmd_begin() - start a LAB command: seq + 1, the command, state 2 (running)
 * @cmd: the command code
 *
 * Context: main context.
 */
void lab_cmd_begin(uint8_t cmd);

/**
 * lab_cmd_end() - end a LAB command
 * @st: 3 done, 4 failed or no reply, 5 not available in this panel state, 6 refused at the
 *      second check
 *
 * Context: main context.
 */
void lab_cmd_end(uint8_t st);

/**
 * lab_cmu_start() - start the CMU restart of command C5 22
 * @v: the variant; v 3 writes nothing
 *
 * The caller checked the panel state and GA_UP and, for v 0-2 and 4, cleared its flags CMU
 * programmed and CMU locked. Then lab_cmu_run() on every EV_CMD until it returns the LAB state. The
 * watchdog always ends off. Uses the timer TMR_PNL_LAB and posts EV_CMD for its next pass.
 * Context: main context.
 */
void lab_cmu_start(uint8_t v) BANKED;

/**
 * lab_cmu_run() - one pass of the CMU restart started by lab_cmu_start()
 *
 * Context: main context, on EV_CMD.
 * Return: LAB_BUSY while running, else the LAB state (LABS_DONE or LABS_FAILED).
 */
uint8_t lab_cmu_run(void) BANKED;

/**
 * lab_write() - LAB register write of command C5 23 lo hi v
 * @lo: low byte of the register address
 * @hi: high byte of the register address
 * @v: value
 * @gates: the gate bits of the panel service
 * @gates), then the write from the generated LAB table (address taken from the table row).
 *
 * The second check on the service's own copy (row, value inside the row mask, the row's gate bit in
 * Context: main context.
 * Return: LABS_DONE (written) or LABS_REFUSED.
 */
uint8_t lab_write(uint8_t lo, uint8_t hi, uint8_t v, uint8_t gates);

#endif /* SILMA_SVC_LAB_H */
