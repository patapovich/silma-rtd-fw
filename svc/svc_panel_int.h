/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Private header of the panel service (svc/svc_panel*.c, spec/edp): times and limits, the step and
 * job numbers, the module state and the helpers that the panel files share, and the LAB / DEBUG
 * hooks. The module state is one struct accessed by member (docs/architecture.md L12); it is
 * extern here, not static, because the LAB and DEBUG files of the service use it (AUTO: static is
 * not possible across files). Only svc/svc_panel*.c include this header.
 */
#ifndef SILMA_SVC_SVC_PANEL_INT_H
#define SILMA_SVC_SVC_PANEL_INT_H

#include "chip/chip.h" /* CHIP_DPLL_STEPS */
#include "port/compiler.h"
#include "lib/records.h"

#ifndef SILMA_DEBUG
#define SILMA_DEBUG 0
#endif
#ifndef SILMA_LAB
#define SILMA_LAB 0
#endif

/* ---- times (ms) and limits of spec/edp that are not panel values */
#define REC_NONE      0xFFu /* record byte none (spec/edp/debug_panel.md, 0xFF = none) */
#define PARK_NO_ERROR 0xFFu /* lab_park reason byte when no error caused it */
/* bad results in a row that count as a fault */
#define AUX_STUCK_N 2u /* AUX transactions stuck: the AUX is stuck */
#define BC_HUNG_N   2u /* boots hung in the ready check */
#define MON_BAD_N   2u /* link monitor reads: link lost */
/* PL_EFUSE_ST (spec/edp/debug_panel.md); 0 = read and in range */
#define EFUSE_ST_EMPTY 1u
#define EFUSE_ST_RANGE 2u /* out of range: table drive */

/* spec/edp/power_domain.md group A power-up: 1 + 20 retries */
#define GA_READY_WRITES 21u
#define GA_SETTLE_MS    10u /* spec/edp/power_domain.md group A power-up, then 10 ms */
#define GA_RETRY_MS     1000u
/* wait >= 2 ms, spec/edp/edp_phy.md round-3 CMU rule (the poll after it is advisory) */
#define CMU_SETTLE_MS 2u
/* advisory poll: until the 3rd tick edge after the watchdog on (2-3 ms) */
#define CMU_POLL_MS 3u
/* PL_LINK_OFS: PL_LINK keeps DPCD 0x200-0x207, each byte at its own offset */
#define PL_DPCD(a) (PL_LINK + ((a) - DPCD_SINK_COUNT))
/*
 * panel power-on (seq/panel_on.tsv step 2b): after a transmitter clock restart, before
 * the HPD record
 */
#define HPD_SETTLE_MS 60u /* spec/edp/aux.md, seq/panel_on.tsv step 2b */
/* R3.AUXWIN: the first 0x600 write is repeated until 250 ms after FE21 = 1 */
#define AUXWIN_MS       250u /* spec/edp/aux.md R3.AUXWIN, panel T2 200 ms + 50 ms */
#define PHY_SETTLE_MS   10u  /* spec/edp/edp_phy.md wait >= 10 ms */
#define D0_WAKE_MS      10u  /* link_training.md D0; 1st attempt ok */
#define LT_READ_MS      1u   /* >= 400 us between a lane-set write and the status read */
#define ATTEMPT_GAP_MS  5u
#define ATTEMPTS_MAX    5u   /* spec/edp/link_training.md attempts */
#define TU_WAIT_MS      45u  /* spec/edp/display_timing.md, one frame at 23 Hz */
#define BLCHK_WINDOW_MS 70u  /* spec/edp/panel_power.md check window <= 70 ms */
#include "svc/disp_timing.h" /* BL_BOOT_HOLD_MS: spec/video/disp_timing.tsv bl_boot_hold */
#define DVS_TIMEOUT_MS 50u   /* spec/edp/debug_panel.md none in 50 ms */
#define CRC_SETTLE_MS  2u
#define PERIOD_MS      1000u /* spec/edp/link_training.md monitor every 1000 ms */
#define FAILS_MAX      4u    /* spec/edp/link_training.md; the 4th failed bring-up: FAULT */
#define RETRAIN_MAX    3u    /* spec/edp/link_training.md; retrains in any 60 s window */
#define WINDOW_S       60u   /* spec/edp/link_training.md 60 s window */
#define LIT_CLEAR_S    60u   /* s in LIT that clear PL_FAILS (spec/edp/debug_panel.md) */
#define EFUSE_REF      98u   /* spec/edp/edp_phy.md efuse scaling */
#define EFUSE_LO       78u   /* spec/edp/edp_phy.md 78 <= e <= 118 */
#define EFUSE_HI       118u  /* spec/edp/edp_phy.md 78 <= e <= 118 */
/* power-off: a running AUX transaction gets this long, then it is cancelled */
#define OFF_AUX_MAX_MS 100u /* spec/edp/aux.md at most 100 ms */

/* ---- step machine: state numbers, (any distinct values) */
#define S_NONE 0u
/* display group A power-up, boot link clock (ga_up_step) */
#define S_GA_UP        1u
#define S_GA_UP_READY  2u
#define S_GA_UP_SETTLE 3u
#define S_GA_UP_RETRY  4u
#define S_CMU_SETTLE   5u
#define S_CMU_POLL     6u
/* state OFF (off_state_step) */
/* the OFF decision (CMU start when needed, T6, then the panel power-on) */
#define S_OFF     7u
#define S_OFFWAIT 8u
/* panel power-on (power_on_step) */
#define S_PHY       9u
#define S_PHY_CHECK 10u
#define S_HPD       11u
/* link configuration: sink D0 (link_config_d0_step) */
#define S_LC 12u
/* R3.AUXWIN: the 0x600 write again, 5 ms after a failure without a reply */
#define S_LC_D0W 13u
/* the end of a 0x600 write: the HPD record, the AUX window, the next step */
#define S_LC_D0END 14u
/* link configuration: receiver capabilities and T3 (link_caps_step) */
#define S_LC_D0CHK   15u
#define S_LC_CAPS    16u
#define S_LC_CAPSCHK 17u
/* link configuration failed: no end steps */
#define S_LC_FAIL 18u
#define S_T3      19u
/* is it the panel of this image, then its eDP version (id_step, svc/svc_panel_id.c) */
#define S_ID       20u
#define S_ID_PTR   21u
#define S_ID_READ  22u
#define S_ID_GOT   23u
#define S_ID_AGAIN 24u
#define S_ID_REV   25u
/* training set-up (link_train_setup_step) and clock recovery (link_train_cr_step) */
#define S_LT_BW_SET    26u
#define S_LT_LANE_SET  27u
#define S_LT_EDP_CFG   28u
#define S_LT_TX        29u
#define S_LT_SPREAD_RD 30u
#define S_LT_SPREAD_WR 31u
#define S_LT_TPS1      32u
#define S_LT_CRREAD    33u
#define S_LT_CRRD      34u
#define S_LT_CRCHK     35u
/* training: equalisation (link_train_eq_step) */
#define S_LT_TPS2   36u
#define S_LT_EQREAD 37u
#define S_LT_EQRD   38u
#define S_LT_EQCHK  39u
/* training end (link_train_end_step) */
#define S_LT_PASS    40u
#define S_LT_ASSR    41u
#define S_LT_ASSRR   42u
#define S_LT_ASSRCHK 43u
#define S_LT_ENDPASS 44u
/* 0x102 = 00 once, then the end steps */
#define S_LT_FAIL         45u
#define S_LT_FAIL_TPS_OFF 46u
#define S_LT_FAILEND      47u
#define S_ATT_NEXT        48u
/* video on (video_on_step) */
#define S_VID_SETUP 49u
#define S_VID_ON    50u
#define S_BLCHK     51u
#define S_BLCHK_DVS 52u
/* backlight check (backlight_check_step) */
#define S_BLCHK_FIFO 53u
#define S_BLCHK_LINK 54u
/* power-off (power_off_step) */
/* normal off: backlight off, T9 */
#define S_OFF1 55u
/* idle pattern, 40 ms */
#define S_OFF2 56u
/* transmitter off, VCC off */
#define S_OFF3 57u
/* outside the phase ranges (main_step) */
/* an AUX transaction of the step machine */
#define S_AUX 58u
/* GA_DOWN, FAULT, HELD_OFF: nothing to do */
#define S_REST 59u
/* the display parts of the boot, asked from svc_disp (its EV_STEP runs them): ga_up_step */
#define S_DISP_TIMING 60u
#define S_DISP_CLOCK  61u
/* LAB: LAB_PARK(PARK) in TRAINING, the training end steps (0x102 = 00, then idle) */
#define S_LAB_LTEND  62u
#define S_LAB_LTEND2 63u
/* a time without the display clock (CHIP_DPLL_STEPS): idle pattern, then until it is back
 */
#define S_GAP_IDLE 64u
#define S_GAP_END  65u

/* ---- side jobs: job numbers, (any distinct values) */
#define J_NONE        0u
#define J_MON         1u
#define J_MONCHK      2u
#define J_AUX_REQ     3u
#define J_AUX_REQ_END 4u
#define J_CRC         5u
#define J_CRCPOLL     6u
#define J_CRCCOPY     7u
#define J_AUX         8u

/*
 * Module state (docs/architecture.md L12): one struct in XDATA, accessed by member
 * (pnl.step); no variable here is shared with an interrupt handler. The LAB state lives with
 * the LAB code.
 */
struct panel_state {
	uint8_t state; /* panel state (PS_*) */
	uint8_t step;
	uint8_t idle;     /* 1: the step machine waits at a point where side jobs may run */
	uint8_t main_due; /* the step machine's timer came while a job ran */
	uint8_t job;
	uint8_t mon_due;
	uint8_t crc_due;
	/* AUX continuations of the step machine and of the jobs */
	uint8_t aux_ok_step;
	uint8_t aux_fail_step;
	uint8_t aux_res;
	uint8_t aux_job_next;
	uint8_t stuck_n;
	/* group A power-up */
	uint8_t ga_try;
	uint8_t ga_writes;
	uint8_t ga_ok;
	uint8_t bc_n;
	/*
	 * 1: safe mode, only the group A power-up and the transmitter off
	 * (seq/fault_paths.tsv)
	 */
	uint8_t safe_run;
	/* CMU start */
	/* CMU programmed: the CMU start ran since the last CMU off or LAB CMU restart (VCC_ON) */
	uint8_t cmu_prog;
#if CHIP_SLEEP_DISPLAY
	uint8_t gone;   /* 1: group A went off in the power saving: its next power-up is a wake */
	uint16_t t_clk; /* the transmitter clock on, at that wake */
#endif
	uint8_t cmu_locked; /* bit 7 of the last P38_D4 read: information only */
	uint8_t cmu_boot;   /* 1: CMU start inside the display free run (boot), 0: in state OFF */
	/* 1: the watchdog is on for this poll (LAB option bit 5 runs it without) */
	uint8_t cmu_wd;
	/* first ready read, 100 us units after the watchdog on (0xFF = not seen) */
	uint8_t cmu_first;
	uint8_t cmu_wdog;
	uint16_t cmu_t; /* tick of the CMU watchdog on (seq/dptx_cmu.tsv step 19) */
	/* round 3: the HPD record and the AUX window of the first 0x600 write */
	/* 1: record 0x59-0x5C after the next 0x600 transaction (once per bring-up) */
	uint8_t lc_rec;
	uint8_t auxwin;     /* 1: the first 0x600 write may be repeated (R3.AUXWIN) */
	uint8_t rep_open;   /* 1: status 0x5E/0x5F not yet set in this bring-up */
	uint16_t auxwin_t0; /* FE21 = 1, or LAB_PARK(GO) (LAB) */
	/* group A power-up found P80_06 bit 4 = 1 (seq/display_power.tsv step 29) */
	uint8_t gdi_kept;
	/* AUX and HPD set-up */
	uint8_t drive;
	/* power sequence */
	uint8_t vcc;     /* FE21 as last written */
	uint16_t t6_ref; /* tick of the last FE21 = 0 (phase 02: tick 0) */
	uint16_t t_vcc_on;
	uint16_t t_hpd;  /* HPD high, or the T2 timeout */
	uint16_t t_wait; /* start of the current poll */
	uint16_t video_t;
	uint16_t chk_t0;
	bool bl_free;     /* true: boot backlight hold over (design:boot-hold) */
	bool plan_stream; /* true: svc_stream (a display plan) is the stream in force */
#if CHIP_DPLL_STEPS
	bool gap_req; /* svc_panel_gap(): takes effect between two steps, like rt_req */
#endif
	uint16_t backoff;   /* ms after the last FE21 = 0 */
	uint8_t fails;      /* failed bring-ups */
	uint8_t fault_path; /* 1: the running off is a fault off */
	bool bl_lit;        /* backlight enabled by pnl_bl_on(), cleared by pnl_bl_off() */
	uint8_t fault_err;
	uint8_t last_err;
	uint8_t held;
	uint8_t err_clk;    /* not 0: no RUN clock, or bad data of the panel (PANEL_BAD_*) */
	uint8_t off_aux_ms; /* power-off: ms waited for a running AUX transaction */
	/* link */
	uint8_t attempts;
	uint8_t need_t3;
	uint8_t retraining;
	uint8_t framing_change; /* sink: framing change (0x00D bit 1) */
	uint8_t assr;           /* sink: alternate scrambler reset (0x00D bit 0) */
	uint8_t enh_frame;      /* sink: enhanced framing (0x002 bit 7) */
	uint8_t msa_ok;         /* sink: MSA timing may be ignored (0x007 bit 6) */
	uint16_t rt_sec[RETRAIN_MAX];
	uint8_t rt_n;
	uint8_t rt_i;
	uint8_t mon_bad;
	/* commands */
	uint8_t off_req;
	uint8_t rt_req;
	uint8_t cmd_arg0;
	uint8_t cmd_arg1;
	uint8_t cmd_arg2;
	/* time */
	uint16_t sec; /* seconds since the period started */
	uint8_t lit_sec;
	uint8_t crc_seq;
	uint8_t crc_armed; /* the display free run armed the D CRC (P36_2C = 0x08) */
	uint8_t job_res;
	uint8_t req_n; /* bytes of the debug AUX request (debug_panel.md) */
	uint8_t mon_hpd;
	uint16_t job_t0;
};

extern struct panel_state PDATA pnl;
/* the D CRC bytes of crc_copy(), not in pnl: an XDATA pointer takes their address */
extern uint8_t XDATA pnl_crc[PL_CRC_LEN];

/**
 * pnl_video_running() - the video stream runs: link trained and video on done (PS_VIDEO or PS_LIT)
 *
 * Return: true while the panel shows the stream (backlight off or on).
 * Context: any main-loop code of the panel service.
 */
bool pnl_video_running(void);

/**
 * pnl_bl_hold() - boot backlight hold of S_BLCHK (design:boot-hold, spec/video/disp_timing.tsv
 * bl_boot_hold)
 *
 * The first backlight-on waits for the picture (EV_DISP_SHOW) or BL_BOOT_HOLD_MS after video on, so
 * the free-run black never flashes; later checks (retrain, window over) run at once as in M1a.
 * svc/svc_panel_stream.c.
 *
 * Return: true when the step machine waits (S_BLCHK again later), false when the check goes on.
 * Context: main loop, step machine (S_BLCHK).
 */
bool pnl_bl_hold(void);

/**
 * pnl_disp_show() - EV_DISP_SHOW: the picture is on, the boot backlight hold ends now
 *
 * Clears the eDP pixel FIFO flags of the handover first, on every call. A held S_BLCHK runs
 * again at once (the EXT --> S_BLCHK move of docs/panel_states.md). svc/svc_panel_stream.c.
 * Context: main (svc_panel_run).
 */
void pnl_disp_show(void);

/**
 * pnl_stream_replay() - write the plan stream again after the video-on sequence when a display plan
 * is in force
 *
 * Context: main loop, step S_VID_SETUP after edptx_video_setup(); nothing before the first plan.
 */
void pnl_stream_replay(void);

#if CHIP_DPLL_STEPS
/**
 * pnl_gap() - the request of svc_panel_gap(): take the panel off its frames
 *
 * Backlight off and its time T9, then S_GAP_IDLE; the light comes back with the picture
 * (EV_DISP_SHOW). BANKED: pnl_divert() is reached from banked code, svc/svc_panel_stream.c lies in
 * HICODE. Context: main loop, pnl_divert().
 * Return: true when the step machine was diverted; false = no request, or no frames on the link.
 */
bool pnl_gap(void) BANKED;

/**
 * pnl_gap_step() - S_GAP_IDLE and S_GAP_END: idle pattern, its time, then the video-on steps when
 * the clock is back
 *
 * Context: main loop, step machine.
 */
void pnl_gap_step(void);
#else
#define pnl_gap()      false
#define pnl_gap_step() ((void)0)
#endif

/**
 * pnl_disp_stream() - EV_DISP_STREAM: write svc_stream to the eDP transmitter, answer svc_disp
 *
 * svc/svc_panel_stream.c. Context: main (svc_panel_run).
 */
void pnl_disp_stream(void);

/**
 * pnl_st_flags() - write the flag bytes PL_FLAGS and PL_FLAGS2 of the status block from the
 * service state
 */
void pnl_st_flags(void);

/**
 * pnl_set_state() - enter a panel state; k_pnl_state and the status block follow
 * @s: the new panel state (PS_*)
 */
void pnl_set_state(uint8_t s);

/**
 * pnl_error() - record an error in the status block and count it
 * @e: the error (E_*)
 */
void pnl_error(uint8_t e);

/**
 * pnl_bl_off() - backlight off: FE23 = 1 (rule M1A.BL.FIRST)
 */
void pnl_bl_off(void);

/**
 * pnl_go() - run a step at the next pass; no timer event of an older step follows
 * @next: the next step (S_*)
 */
void pnl_go(uint8_t next);

/**
 * pnl_rest() - stop the step machine at S_REST, an idle point where side jobs may run
 */
void pnl_rest(void);

/**
 * pnl_aux_w1() - write one DPCD byte through the step machine
 * @addr: DPCD address
 * @v: the byte
 * @ok: the next step when the write succeeded
 * @fail: the next step when it failed
 */
void pnl_aux_w1(uint16_t addr, uint8_t v, uint8_t ok, uint8_t fail);

/**
 * pnl_divert() - a held-off or retrain request takes effect at a point between steps
 *
 * Context: main loop.
 * Return: true when the step machine was diverted.
 */
bool pnl_divert(void);

/**
 * pnl_jobs_kick() - start the due side job (link monitor, debug AUX read, D CRC copy) when the
 * step machine is idle
 */
void pnl_jobs_kick(void);

/**
 * pnl_wait_ms() - run step @next after @ms milliseconds
 * @next: the step (S_*)
 * @ms: the wait, by the timer TMR_PNL
 *
 * A new step supersedes an event of the old step that came while a side job ran (main_due): it is
 * cleared here, so that job_end never runs a step twice. Context: main loop.
 */
void pnl_wait_ms(uint8_t next, uint16_t ms);

/**
 * pnl_aux_go() - AUX transfer through the step machine; pnl.aux_res holds its result
 * @cmd: the request (AUX_NATIVE_*, AUX_I2C_* of ip/edp/aux.h): a read into aux_rbuf, a write of
 *       aux_wbuf
 * @addr: DPCD address (below 0x10000), or the I2C address
 * @n: number of bytes (1..AUX_MAX)
 * @timed: 1 = measure the time to done (dp_aux_start(), DEBUG)
 * @ok: next step (S_*) when the transfer passed
 * @fail: next step when it failed
 *
 * Context: main loop.
 */
void pnl_aux_go(uint8_t cmd, uint16_t addr, uint8_t n, uint8_t timed, uint8_t ok, uint8_t fail);

/**
 * pnl_since() - ms since a tick of the 16-bit kernel clock (wraps after 65 s)
 * @t: the tick (k_now16)
 */
uint16_t pnl_since(uint16_t t);

/**
 * pnl_fault_off() - failed bring-up path, no waits (seq/fault_paths.tsv)
 * @err: the error (E_*)
 */
void pnl_fault_off(uint8_t err);

/**
 * pnl_link_config_d0_step() - link configuration: the sink to D0
 * (seq/link_training.tsv steps 2-3, R3.AUXWIN)  Context: main loop, step machine
 * (pnl_main_step()); runs the current state once.
 * BANKED: code bank 5, called through the bank trampoline.
 */
void pnl_link_config_d0_step(void) BANKED;

/**
 * pnl_link_caps_step() - link configuration: D0 check, receiver
 * capabilities, T3 (seq/link_training.tsv steps 4-6)  Context: main loop, step
 * machine (pnl_main_step()); runs the current state once.
 * BANKED: code bank 5, called through the bank trampoline.
 */
void pnl_link_caps_step(void) BANKED;

/**
 * pnl_data_check() - are the image's data of the panel whole and within bounds
 *
 * Reads the block at PANEL_BLOCK_AT only; a bad one is named in the panel id record too.
 * Context: main, once at start before any of the data is used.
 * BANKED: svc/svc_panel_data.c (spec/build/modules.tsv has its bank).
 * Return: 0, or PANEL_BAD_* of lib/panel.h.
 */
uint8_t pnl_data_check(void) BANKED;

/**
 * pnl_id_step() - is it the panel this image was made for (spec/edp/panel_id.md)
 *
 * Reads the panel's EDID once per panel power-on, before the training. Another panel: supply off,
 * no second try (E_PANEL_ID). A panel that gives no readable EDID goes on.
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 * BANKED: svc/svc_panel_id.c (spec/build/modules.tsv has its bank).
 */
void pnl_id_step(void) BANKED;

/**
 * pnl_link_train_setup_step() - training set-up: rate, lanes, framing, spread
 * (seq/link_training.tsv steps 7-29)
 *
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 * BANKED: code bank 5, called through the bank trampoline.
 */
void pnl_link_train_setup_step(void) BANKED;

/**
 * pnl_link_train_cr_step() - training clock recovery: TPS1, status, drive adjust
 * (seq/link_training.tsv steps 30-35)
 *
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 * BANKED: code bank 5, called through the bank trampoline.
 */
void pnl_link_train_cr_step(void) BANKED;

/**
 * pnl_link_train_eq_step() - link training channel equalisation
 * (seq/link_training.tsv steps 36-41)  Context: main loop, step machine
 * (pnl_main_step()); runs the current state once.
 * BANKED: code bank 5, called through the bank trampoline.
 */
void pnl_link_train_eq_step(void) BANKED;

/**
 * pnl_link_train_end_step() - link training end: pass, ASSR, fail,
 * next attempt (seq/link_training.tsv steps 42-49)  Context: main loop, step machine
 * (pnl_main_step()); runs the current state once.
 * BANKED: code bank 5, called through the bank trampoline.
 */
void pnl_link_train_end_step(void) BANKED;
/**
 * pnl_st_hpd() - record the HPD level in the status block
 * @h: HPD level, 0 or 1
 */
void pnl_st_hpd(uint8_t h);

/**
 * pnl_gate_ga() - set the GA_UP gate bit of the INT1 handler (INT1 masked for the write)
 * @on: 1 = display group A up
 */
void pnl_gate_ga(uint8_t on);

/**
 * pnl_gate_tx() - set the TX_UP gate bit of the INT1 handler (INT1 masked for the write)
 * @on: 1 = transmitter up
 */
void pnl_gate_tx(uint8_t on);

/**
 * pnl_gate_ps() - set the PS_A0 gate bit of the INT1 handler (INT1 masked for the write)
 * @on: 1 = debug AUX requests answered
 */
void pnl_gate_ps(uint8_t on);

/**
 * pnl_vcc_on() - panel VCC on (seq/panel_on.tsv step 3, rule M1A.VCC.ON) and its time
 * stamp
 */
void pnl_vcc_on(void);

/**
 * pnl_vcc_off() - backlight off, then panel VCC off (seq/panel_off.tsv step 15, rule
 * M1A.BL.FIRST), time stamp
 */
void pnl_vcc_off(void);

/**
 * pnl_wait_idle() - a wait at which side jobs may run
 * @next: state after the wait
 * @ms: wait time in ms
 */
void pnl_wait_idle(uint8_t next, uint16_t ms);

/**
 * pnl_off_end() - the end of a power-off: state OFF, HELD_OFF after an off request, or FAULT
 *
 * Context: main context only, a step of the panel service.
 * BANKED: svc/svc_panel_id.c (spec/build/modules.tsv has its bank).
 */
void pnl_off_end(void) BANKED;

/**
 * pnl_tx_power_up() - transmitter bring-up after phase 08 (EV_RUNCLK): clock and eDP pins, AUX and
 * HPD set-up, display free run with the CMU start inside (round 3, R3.ORDER;
 * seq/sysclk_txoff.tsv, seq/dptx_init.tsv,
 * seq/display_freerun.tsv)
 */
void pnl_tx_power_up(void);

/**
 * pnl_ga_up_step() - display group A power-up and the boot link clock
 * (seq/display_power.tsv, seq/dptx_cmu.tsv)
 *
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 */
void pnl_ga_up_step(void);

/**
 * pnl_off_state_step() - state OFF: the power-on decision and the back-off wait
 * (seq/panel_on.tsv step 1)
 *
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 */
void pnl_off_state_step(void);

/**
 * pnl_power_on_step() - panel power-on: PHY on, link clock check, HPD poll
 * (seq/panel_on.tsv steps 5-25)
 *
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 */
void pnl_power_on_step(void);

/**
 * pnl_power_off_step() - normal and fault power-off: idle pattern, transmitter off, VCC off
 * (seq/panel_off.tsv)
 *
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 */
void pnl_power_off_step(void);
/**
 * pnl_aux_note() - count AUX_STUCK results (aux.md)
 * @r: result of the AUX transaction
 *
 * Return: 1 after two AUX_STUCK results in a row, else 0.
 */
uint8_t pnl_aux_note(uint8_t r);

/**
 * pnl_retrain() - link lost in VIDEO or LIT: retrain or power off (seq/link_monitor.tsv
 * steps 5-8)
 * @hpd_low: 1 = HPD went low, 0 = link status bad
 */
void pnl_retrain(uint8_t hpd_low);

/**
 * pnl_main_step() - run the current state of the step machine (docs/panel_states.md)
 *
 * Dispatch only: each phase is one contiguous range of S_* numbers and one step function.
 *
 * Context: main loop (svc_panel_run()), timer TMR_PNL or the next pass.
 */
void pnl_main_step(void);

/**
 * pnl_job_run() - run the current side job (link monitor, debug AUX read, D CRC copy) one step
 *
 * Context: main loop, timer TMR_PNL_JOB.
 */
void pnl_job_run(void);

/*
 * LAB hooks (spec/edp/lab.md): svc/svc_panel_lab.c in LAB builds; release has inline no-ops or
 * constant false, so it still checks the argument types (gate ifbody: no #if in a function body).
 */
#if SILMA_LAB
/**
 * pnl_lab_opt() - an option bit @b of this boot is in effect
 * @b: the option bit (LABO_*)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_opt(uint8_t b) BANKED;

/**
 * pnl_lab_is_dirty() - status PL_FLAGS2 bit 5: an option, a LAB_WRITE row or a LAB_CMU restart
 * changed this boot
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_is_dirty(void) BANKED;

/**
 * pnl_lab_aux_alone() - a LAB AUX probe or AUX write runs alone (no panel step may use AUX)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_aux_alone(void) BANKED;

/**
 * pnl_lab_park_req_clear() - forget a pending LAB_PARK(PARK) park request (LAB)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_park_req_clear(void) BANKED;

/**
 * pnl_lab_park_unset() - not parked: the park fields of the LAB block (spec/edp/lab.md)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_park_unset(void) BANKED;

/**
 * pnl_lab_fault_park() - option bit 6: park a failing bring-up instead of its fault off; return
 * true = parked
 * @e: the error code of the failing bring-up step (E_*)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_fault_park(uint8_t e) BANKED;

/**
 * pnl_lab_park_point() - LAB_PARK(PARK) in VCC_ON, LINK_CONFIG or TRAINING: true when the step
 * machine was diverted to the park. VCC_ON: after the panel HPD poll (the PHY is on in LAB_PARK;
 * seq/panel_on.tsv step 25);
 * LINK_CONFIG: at the next step that is not an AUX transaction; TRAINING: the training end steps
 * first (DPCD 0x102 = 00, idle), or after the end steps of a failed or passed attempt
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_park_point(void) BANKED;

/**
 * pnl_lab_cmd_busy() - runs the pending LAB command; return true = it still runs (the next panel
 * command waits)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_cmd_busy(void) BANKED;

/**
 * pnl_lab_after_event() - a LAB command that waits for a side job or the AUX engine is run again
 * after the next other panel event (review C1, m1b close)
 * @ev: the panel event just handled
 *
 * A self-posted EV_CMD would win every dispatch pass (lowest bit first) and starve EV_JOB, the
 * only event that ends a side job. Context: main context only; BANKED: LAB main area, called
 * through the bank trampoline (docs/banking.md), never from an ISR
 */
void pnl_lab_after_event(uint8_t ev) BANKED;

/**
 * pnl_lab_dbg_take() - LAB_PARK..LAB_WRITE (spec/edp/lab.md): a LAB command of the debug port;
 * other commands: nothing
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 * @cmd: the debug-port command byte
 */
void pnl_lab_dbg_take(uint8_t cmd) BANKED;

/**
 * pnl_lab_opts_take() - the options record, before any option step (rule M1A.LABOPT)
 * @run: 1 = the RUN clock profile is in use (seq/sysclk_txoff.tsv step 12), else 0
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_opts_take(uint8_t run) BANKED;

/**
 * pnl_lab_run_opt_steps() - option bits 2-4, after the SOG bias step, only with the RUN clock
 * @run: 1 = the RUN clock profile is in use (seq/sysclk_txoff.tsv step 12), else 0
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_run_opt_steps(uint8_t run) BANKED;

/**
 * pnl_lab_end_step() - LAB_PARK(PARK) in TRAINING: the training end steps, then LAB_PARK
 * @s: the panel step (S_LAB_LTEND or S_LAB_LTEND2)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_end_step(uint8_t s) BANKED;

/**
 * pnl_lab_park_tick() - the park timer of the 1000 ms period: 120 s without a LAB command, the
 * normal off, then HELD_OFF
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_park_tick(void) BANKED;

#else
static inline bool pnl_lab_opt(uint8_t b)
{
	(void)b;
	return false;
}

static inline bool pnl_lab_is_dirty(void)
{
	return false;
}

static inline bool pnl_lab_aux_alone(void)
{
	return false;
}

static inline void pnl_lab_park_req_clear(void)
{
}

static inline void pnl_lab_park_unset(void)
{
}

static inline bool pnl_lab_fault_park(uint8_t e)
{
	(void)e;
	return false;
}

static inline bool pnl_lab_cmd_busy(void)
{
	return false;
}

static inline void pnl_lab_after_event(uint8_t ev)
{
	(void)ev;
}

static inline void pnl_lab_dbg_take(uint8_t cmd)
{
	(void)cmd;
}

static inline void pnl_lab_opts_take(uint8_t run)
{
	(void)run;
}

static inline void pnl_lab_run_opt_steps(uint8_t run)
{
	(void)run;
}

static inline bool pnl_lab_park_point(void)
{
	return false;
}

static inline void pnl_lab_end_step(uint8_t s)
{
	(void)s;
}

static inline void pnl_lab_park_tick(void)
{
}
#endif

/*
 * Backlight PWM hooks (spec/backlight.md): the PWM runs only while the backlight is on and stops
 * before every backlight-off write (rule BLD.ORDER, gate neverwrite NW-BLPWM). Images without the
 * PWM get empty functions. Plain C99 inline: no body in the image.
 */
#if SILMA_BL_PWM
#include "hal/bl_pwm.h"
/**
 * pnl_bl_pwm_start() - start the backlight PWM for the duty set, right after the pin is on
 *
 * Context: main loop.
 */
inline void pnl_bl_pwm_start(void)
{
	bl_pwm_start();
}

/**
 * pnl_bl_pwm_stop() - stop the backlight PWM, before every backlight-off write
 *
 * Context: main loop.
 */
inline void pnl_bl_pwm_stop(void)
{
	bl_pwm_stop();
}

/**
 * pnl_bl_pwm_cmd() - run a backlight PWM command of the debug port (duty, frequency, limits)
 * @code: the command code (kernel/dbg_cmd.h), its arguments in pnl.cmd_arg0 and pnl.cmd_arg1
 *
 * Context: main loop.
 * Return: true when @code was one of them.
 */
bool pnl_bl_pwm_cmd(uint8_t code);
#else
/**
 * pnl_bl_pwm_start() - no backlight PWM in this image
 *
 * Context: main loop.
 */
inline void pnl_bl_pwm_start(void)
{
}

/**
 * pnl_bl_pwm_stop() - no backlight PWM in this image
 *
 * Context: main loop.
 */
inline void pnl_bl_pwm_stop(void)
{
}

/**
 * pnl_bl_pwm_cmd() - no backlight PWM in this image
 * @code: the command code
 *
 * Context: main loop.
 * Return: false.
 */
inline bool pnl_bl_pwm_cmd(uint8_t code)
{
	(void)code;
	return false;
}
#endif

/*
 * a board dimmed by a PWM of the chip (hal/bl_hw.c) has it on its pin before the backlight goes on
 * and after it is off (panel times T14, T15); a PWM on the enable pin itself has no such time
 */
#if SILMA_BL_HW
/**
 * pnl_bl_pwm_ready() - the brightness PWM on its pin; the backlight goes on 200 ms later
 *
 * Context: main loop, valid video started.
 */
inline void pnl_bl_pwm_ready(void)
{
	bl_pwm_ready();
}

/**
 * pnl_bl_pwm_end() - the brightness PWM off its pin
 *
 * Context: main loop, backlight and panel VCC off.
 */
inline void pnl_bl_pwm_end(void)
{
	bl_pwm_end();
}
#else
/**
 * pnl_bl_pwm_ready() - no brightness PWM beside the backlight's enable
 *
 * Context: main loop.
 */
inline void pnl_bl_pwm_ready(void)
{
}

/**
 * pnl_bl_pwm_end() - no brightness PWM beside the backlight's enable
 *
 * Context: main loop.
 */
inline void pnl_bl_pwm_end(void)
{
}
#endif

/* DEBUG hook: the panel commands of the debug port (svc/svc_panel_dbg.c in DEBUG builds) */
#if SILMA_DEBUG
/**
 * pnl_dbg_cmd() - run a panel command of the debug port (DEBUG code lives outside function bodies)
 * @code: the command code (kernel/dbg_cmd.h), its arguments in pnl.cmd_arg0..2
 *
 * Context: main loop.
 */
void pnl_dbg_cmd(uint8_t code);
#else
static inline void pnl_dbg_cmd(uint8_t code)
{
	(void)code;
}
#endif

#endif /* SILMA_SVC_SVC_PANEL_INT_H */
