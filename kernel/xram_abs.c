// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Fixed XDATA objects (design memory map). D700-D7FF is never cleared by crt0 (no-init records); of
 * D800-DFFF crt0 clears the status blocks, the A0 request block and the panel id record D800-D8DF
 * only (LAB builds clear their LAB block D8C0-D8FF in kernel/init.c, the M3 services their state
 * block D900-D9FF). Nothing else in Silma may place an object below E800 (gate_image.py checks the
 * map), but the static M3 service states: svc/svc_set.c (X_SET_SVC, X_SET_CUT) and svc/svc_ddcci.c
 * (X_DDCCI_SVC), whose types are private to those files; they clear their blocks at EV_START. The
 * audio output does the same: svc/svc_audio.c (X_AUDIO_SVC) and svc/svc_audio_run.c (X_AUDIO_RUN),
 * and so does the cell search: svc/svc_hdmi_learn.c (X_HDMI_LEARN).
 */
#include "hal/cec_bit.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#if SILMA_AUDIO_OUT
#include "ip/hdmi_rx/mac_audio.h" /* struct rxaud_state */
#include "svc/svc_audio.h"        /* struct audio_view */
#endif
#if SILMA_BL_SYNC
#include "svc/svc_bl_sync.h" /* struct bl_sync_log */
#endif

volatile uint8_t XDATA __at(X_REC_BOOT) rec_boot[REC_SIZE];
volatile uint8_t XDATA __at(X_REC_CRASH) rec_crash[REC_SIZE];
volatile uint8_t XDATA __at(X_REC_BC_IDX) rec_bc_idx;
volatile uint8_t XDATA __at(X_SNAPSHOT_SCRATCH) rec_snap[CRT0_SNAP_LEN];
volatile uint8_t XDATA __at(X_REC_BC) rec_bc[BC_ENTRIES * 4u];
volatile uint8_t XDATA __at(X_STATUS) st_blk[ST_SIZE];
volatile uint8_t XDATA __at(X_STATUS_M1A) st_m1a[PL_SIZE];
volatile uint8_t XDATA __at(X_AUX_REQ) aux_req[AR_SIZE];
#if !SILMA_LAB
volatile uint8_t XDATA __at(X_PANEL_ID) st_pid[PID_SIZE];
#endif
volatile uint8_t XDATA __at(X_GA_BC) ga_bc[3];
volatile uint8_t XDATA __at(X_PANEL_SNAP) rec_psnap[CRT0_PANEL_SNAP_LEN];
#if SILMA_DEBUG && !SILMA_LAB
uint8_t XDATA __at(X_AUDIO_DBG) svc_audio_win[AUDIO_DBG_LEN]; /* main context only */
#endif
#if SILMA_AUDIO_OUT
/* the audio output (svc/svc_audio_run.c), main context only; its start sets it up */
struct rxaud_state XDATA __at(X_AUDIO_RX) rxaud;
struct audio_view XDATA __at(X_AUDIO_VIEW) aud_view;
#endif
#if SILMA_EXTRAS
uint8_t XDATA __at(X_SSC_WIN) edptx_ssc_win[SSC_WIN_LEN]; /* main context only */
#endif
#if CEC_SOFT_IMAGE
uint8_t XDATA __at(X_CEC_BUF) cec_b_buf[CEC_BUF_SIZE]; /* the frames of hal/cec_bit.h */
STATIC_ASSERT(X_BL_SYNC + BL_SYNC_LEN <= X_CEC_BUF, "the frames lie behind the frame lock log");
STATIC_ASSERT(X_CEC_BUF + CEC_BUF_SIZE <= X_HDMI_LEARN - 1u, "and before the marker byte DD80");
#endif
#if SILMA_BL_SYNC
struct bl_sync_log XDATA __at(X_BL_SYNC) svc_bl_sync_log; /* main context only */
#endif
#if SILMA_LAB
/* no-init: kept over C5 03, the crash path, ISP halts */
volatile uint8_t XDATA __at(X_LAB_REC) lab_rec[3];
volatile uint8_t XDATA __at(X_LAB_BLK) lab_blk[LAB_SIZE]; /* cleared at boot (kernel/init.c) */
/* the LAB sweep hand-over (kernel/kshared.h); plain XDATA, cleared by crt0 */
volatile uint8_t XDATA k_lab_req;
volatile uint8_t XDATA k_lab_arg1;
volatile uint8_t XDATA k_lab_arg2;
volatile uint8_t XDATA k_lab_st;
#endif
#if SILMA_DP || SILMA_VGA_IN
/* the input select hand-over beside HDMI (kernel/kshared.h); plain XDATA, cleared by crt0 */
volatile uint8_t XDATA k_in_req;
#endif

/* DATA objects shared with the handlers */
volatile uint8_t DATA k_tick[4];
volatile __bit k_checkin;
volatile __bit k_wdt_stop;
volatile uint16_t DATA k_age;
volatile uint8_t DATA k_raw;
volatile uint8_t DATA k_dbg_req;
volatile uint8_t XDATA k_tmds_irq;
volatile uint8_t XDATA k_int0_other;
volatile uint8_t XDATA k_hdcp_aksv;
volatile uint8_t DATA k_dbg_arg;
volatile uint8_t XDATA k_dbg_arg2;
volatile __bit k_dbg_hold;
volatile __bit k_safe;
volatile uint8_t DATA k_pnl_req;
volatile uint8_t DATA k_pnl_arg1;
volatile uint8_t DATA k_pnl_arg2;
volatile uint8_t DATA k_pnl_arg3;
volatile __bit k_ga_up;
volatile __bit k_tx_up;
volatile __bit k_dclk_up;
#if SILMA_DP && SILMA_DEBUG
volatile __bit k_tc_up;
#endif
volatile __bit k_pnl_aux_ok;
volatile __bit k_pnl_eclk;
volatile __bit k_pnl_stale;
volatile uint8_t DATA k_pnl_state;
volatile uint8_t DATA k_cur_svc;
volatile uint8_t DATA k_cur_ev;
