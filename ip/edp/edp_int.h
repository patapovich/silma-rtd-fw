/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP transmitter, internal to ip/edp/edp_*.c: the run state the step tables of the four parts
 * share (one context, main context only, pure runs without WAIT steps).
 */
#ifndef SILMA_IP_EDP_INT_H
#define SILMA_IP_EDP_INT_H

#include "port/compiler.h"
#include "lib/seq.h"

extern struct seq_ctx XDATA edptx_seq_ctx; /* defined in edp_clk.c */

#endif /* SILMA_IP_EDP_INT_H */
