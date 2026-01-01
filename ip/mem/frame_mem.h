/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The frame memory in the package of the RTD2556T (spec/board/rtd2556t_97.md "Frame memory"): its
 * supply, the step tables that start and stop it, its delay lines and its test port. Only images
 * with SILMA_FRAMEMEM have it. svc/svc_mem.c calls it: the verbs share its code bank, but for
 * frame_mem_seq(); ip/scaler/scaler.c calls frame_mem_restart(). Yes and no are bytes. Main context
 * only.
 */
#ifndef SILMA_IP_MEM_FRAME_MEM_H
#define SILMA_IP_MEM_FRAME_MEM_H

#include "port/compiler.h"

/* the step tables of seq/tables_mem.tsv (software codes) */
#define FRAME_MEM_SEQ_CLOCK 0u
#define FRAME_MEM_SEQ_CTRL  1u
#define FRAME_MEM_SEQ_RESET 2u
#define FRAME_MEM_SEQ_OFF   3u

/* the delay lines in the order of the search (software codes) */
#define FRAME_MEM_CLOCK     0u /* the clock of the memory */
#define FRAME_MEM_WRITE     1u /* both write strobes */
#define FRAME_MEM_GATE      2u /* the window in which read strobes count */
#define FRAME_MEM_DQS0_RISE 3u /* the four read strobes */
#define FRAME_MEM_DQS0_FALL 4u
#define FRAME_MEM_DQS1_RISE 5u
#define FRAME_MEM_DQS1_FALL 6u
#define FRAME_MEM_DELAYS    7u

/**
 * frame_mem_seq() - play a step table to its end or its next wait (ip/mem/mem_seq.c)
 * @n: FRAME_MEM_SEQ_*
 * @first: 1: from the first step, 0: behind the last wait
 *
 * Context: main.
 * Return: ms to wait before the next call, 0: the table has ended
 */
uint8_t frame_mem_seq(uint8_t n, uint8_t first) BANKED;

void frame_mem_supply(void);
uint8_t frame_mem_ready(void);
uint8_t frame_mem_half(uint8_t which);
void frame_mem_delay(uint8_t which, uint8_t steps);
void frame_mem_load(uint8_t which);
void frame_mem_hold(void);
void frame_mem_clock_end(void);
void frame_mem_put(uint8_t block);
uint8_t frame_mem_get(uint8_t block);
void frame_mem_restart(void) BANKED;

#endif /* SILMA_IP_MEM_FRAME_MEM_H */
