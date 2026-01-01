/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The stream side of the DP receiver (DP build only; ip/dp_rx/dp_stream.c): between
 * ip/dp_rx/dp_rx.c, which trains the link, and the mode record dprx_mode (ip/dp_rx/dp_rx.h).
 */
#ifndef SILMA_IP_DP_STREAM_H
#define SILMA_IP_DP_STREAM_H

#include "port/compiler.h"

/**
 * dprx_stream_poll() - one pass of the stream side, after the training answer of the pass
 *
 * Reads the source's stream attributes, and brings the picture of an accepted description to the
 * scaler's input. A busy wait of about 7 ms in the pass that starts the stream clock. Context:
 * main.
 */
void dprx_stream_poll(void) BANKED;

/**
 * dprx_stream_drop() - the link ends: no stream, the video output off
 *
 * Context: main.
 */
void dprx_stream_drop(void) BANKED;

#endif /* SILMA_IP_DP_STREAM_H */
