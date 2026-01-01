/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * DP receiver of the USB-C video input (DP build only, make DP=1; spec/dp/README.md): the AUX
 * channel with its DPCD memory and the link training answer. The hardware answers the source's AUX
 * reads from the DPCD memory; the driver fills that memory, notices the source's writes of the link
 * setting, the training pattern and the drive levels, and writes the status bytes that
 * lib/dp_sink decides; once the link is trained it reads the source's main stream attributes into
 * the input's mode record (check in lib/dp_msa). Main context only: nothing here runs in a
 * handler (the interrupt route of the AUX block is open), the service polls dprx_poll() once per
 * main loop pass.
 */
#ifndef SILMA_IP_DP_RX_H
#define SILMA_IP_DP_RX_H

#include "port/compiler.h"
#include "lib/records.h"       /* bool */
#include "lib/dp_msa.h"        /* struct dp_msa, DP_MSA_* */
#include "lib/policy_limits.h" /* POLICY_BOB */
#include "lib/video_timing.h"

/* struct dprx_mode.state */
#define DPRX_MODE_NONE     0u /* no trained link */
#define DPRX_MODE_NO_VIDEO 1u /* trained link, no video stream or no picture of it yet */
#define DPRX_MODE_BAD      2u /* a stream whose attributes fail the check: @why says which */
#define DPRX_MODE_OK       3u /* the stream is at the scaler's input: @t holds its timing */

/*
 * struct dprx_mode.field, images with bob: how the receiver tells the two fields of an interlaced
 * stream apart (the codes; spec/dp/README.md "Interlaced streams")
 */
#define DPRX_FIELD_NONE  0u /* progressive, or two fields of equal length: shown as such */
#define DPRX_FIELD_VBID  1u /* by the source's field bit in the VB-ID */
#define DPRX_FIELD_COUNT 2u /* by the receiver's own line count */

/**
 * struct dprx_mode - the DP input's mode as the source describes it
 * @t: the timing (DPRX_MODE_OK; DPRX_MODE_BAD with @why DP_MSA_BW or DP_MSA_MADE): totals, active
 * sizes, sync widths, polarity and the pixel clock from M / N; the measure periods are 0
 * @msa: the attributes as received (DPRX_MODE_BAD and DPRX_MODE_OK)
 * @vbid: the interlace bit of the VB-ID, 1 when every read that agreed on the attributes saw it
 * @link_bw: the trained link's rate code (DPCD 0x100)
 * @lanes: the trained lane count
 * @state: DPRX_MODE_*
 * @why: DP_MSA_* of lib/dp_msa.h, the first check that failed (DP_MSA_OK otherwise)
 * @err: E_OK, E_VIDEO (no trained link or no stream) or E_MEAS (attributes refused)
 * @gen: counts the changes of the record (wraps: compare for inequality only): a new state, every
 *       newly accepted stream, a refused one whose reason, sizes or format differ from the last
 *       record taken; the same refused stream read again and a held record do not count
 * @vary: not 0 = the V blank may change from frame to frame, the made syncs follow it
 * @field: images with bob: DPRX_FIELD_*; @t is then one field, its V total the shorter one's
 * @field_inv: images with bob: the field bit is 1 for the longer field
 * @less: images with bob: lines from the source's blank to the made V sync
 */
struct dprx_mode {
	struct video_timing t;
	struct dp_msa msa;
	uint8_t vbid;
	uint8_t link_bw;
	uint8_t lanes;
	uint8_t state;
	uint8_t why;
	uint8_t err;
	uint8_t gen;
	uint8_t vary;
#if POLICY_BOB
	uint8_t field;
	uint8_t field_inv;
	uint8_t less;
#endif
};

/**
 * dprx_aux_init() - set the AUX channel up and load the DPCD capabilities, replies still off
 *
 * Until dprx_aux_on() the hardware does not answer the source, which then sees no receiver (as
 * with the hot-plug line low). Needs the USB-C block's power group (chip_dp_pwr_up()) only.
 * Context: main.
 */
void dprx_aux_init(void) BANKED;

/**
 * dprx_aux_on() - turn the hardware replies and the DPCD write flags on
 *
 * After dprx_aux_init(), once the lanes can lock: the source trains as soon as it is answered,
 * and the lane logic needs the receive PHY's power group (the HDMI receiver's). Context: main.
 */
void dprx_aux_on(void) BANKED;

/**
 * dprx_poll() - take the source's DPCD writes and answer the training
 *
 * Reads the write flags, hands the link setting, pattern and drive levels to lib/dp_sink, reads the
 * lane logic and writes the status bytes when they change. One read when no training runs and
 * nothing was written. Context: main, after dprx_aux_on().
 */
void dprx_poll(void) BANKED;

/**
 * dprx_defer() - without a trained link: every AUX request gets DEFER until the next dprx_poll()
 *
 * Before a long job of the pass: a source that trains asks again and does not read the
 * status bytes from before its last write. A trained link keeps the replies. That dprx_poll() may
 * wait 1 ms for the source's next write.
 * Context: main, after dprx_aux_on().
 */
void dprx_defer(void) BANKED;

/**
 * dprx_link_end() - the link ends by our own word, whatever its lanes say
 *
 * Before an HPD low: the next dprx_poll() writes status bytes of 0. A source that trains right
 * after the pulse, in a long pass, read "done" of the link before it and stopped.
 * Context: main, after dprx_aux_on().
 */
void dprx_link_end(void) BANKED;

/**
 * dprx_path_hdmi() - the shared receive path select back to HDMI
 *
 * A link setting the answer accepts takes the path to DP; this writes it back to HDMI, the value
 * of the HDMI receiver's MAC set-up (seq/rx_mac_init.tsv step 28). The next accepted setting
 * takes it again, and so does the next write of a training that goes on. A trained link ends with
 * it at the next dprx_poll(): its lanes run only on the DP path, and their alignment flag and the
 * VB-ID keep their last values, also with the cable out. Context: main.
 */
void dprx_path_hdmi(void) BANKED;

/**
 * dprx_path_hold() - whether a link setting may take the shared receive path
 * @held: 1 = the path stays HDMI (written now), 0 = an accepted setting takes it (now too, for a
 *        setting accepted while it was held)
 *
 * The input service decides which input owns the path (svc/svc_input.c). Context: main.
 */
void dprx_path_hold(uint8_t held) BANKED;

/* dprx_path_idle results */
#define DPRX_QUIET 0u /* no training write */
#define DPRX_IDLE  1u /* none, and the path is the DP input's without a link */
#define DPRX_WROTE 2u /* the source trains */

/* dprx_path_look results */
#define DPRX_PATH_HDMI 0u /* HDMI, and it was HDMI at the last look too */
#define DPRX_PATH_DP   1u /* the DP input's now */
#define DPRX_PATH_BACK 2u /* HDMI again: it was the DP input's since the last look */

/**
 * dprx_path_look() - the shared receive path for the HDMI receiver's measure and watch
 *
 * A switch to DP and back between two looks still answers DPRX_PATH_BACK once. Context: main.
 *
 * Return: DPRX_PATH_HDMI, DPRX_PATH_DP or DPRX_PATH_BACK.
 */
uint8_t dprx_path_look(void) BANKED;

/**
 * dprx_path_idle() - the source's training writes, and a path they left behind
 *
 * Context: main, after each dprx_poll().
 *
 * Return: DPRX_WROTE when the source wrote a link setting, pattern or drive level since the last
 *         call (also with the path held for HDMI); DPRX_IDLE when it did not and the path is DP
 *         without a trained link; else DPRX_QUIET.
 */
uint8_t dprx_path_idle(void) BANKED;

/**
 * dprx_trained() - the source finished a training and every lane is still locked
 *
 * Context: main.
 *
 * Return: true while the link is up.
 */
bool dprx_trained(void) BANKED;

/*
 * dprx_mode - the mode record of the DP input
 *
 * Kept by dprx_poll(). A description is taken when a trained link carries a video stream and three
 * reads of its attributes, 20 ms apart, agree; its state is DPRX_MODE_OK once the receiver sends
 * the picture to the scaler, about 0.2 s later. Held while the link and the stream stay and no five
 * reads agree on other sizes, another format or another M. Valid after the first dprx_poll(). Main
 * context; the readers (ip/dp_rx/in_dp.c) never write it.
 */
extern struct dprx_mode XDATA dprx_mode;

#endif /* SILMA_IP_DP_RX_H */
