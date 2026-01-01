/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The parts of the CEC bit engine (hal/cec_isr.h) declared without inline: the file that includes
 * this and then the engine emits them, as tests/host/test_cec.c. The target inlines them into the
 * Timer2 handler and has no such definitions.
 */
#ifndef SILMA_TESTS_CEC_ISR_HOST_H
#define SILMA_TESTS_CEC_ISR_HOST_H

void cec_b_tick(void);
void cec_b_step(void);

#endif /* SILMA_TESTS_CEC_ISR_HOST_H */
