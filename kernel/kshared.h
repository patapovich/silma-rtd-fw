/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * State shared between the main loop and the interrupt handlers. Every object here has one writer
 * per field (named in the comment); multi-byte values are read by the other side with the writer's
 * interrupt masked, or for the tick by the re-read rule (coding rule 6). Target only.
 */
#ifndef SILMA_KERNEL_KSHARED_H
#define SILMA_KERNEL_KSHARED_H

#include "port/compiler.h"
#include "lib/extras_image.h" /* SILMA_EXTRAS */
#include "lib/input_image.h"  /* SILMA_VGA_IN */
#include "lib/records.h"

#ifndef SILMA_LAB
#define SILMA_LAB 0 /* LAB build (spec/edp/lab.md): DEBUG only, set by the Makefile */
#endif
#ifndef SILMA_DP
#define SILMA_DP 0 /* DP build, release or DEBUG (spec/dp/README.md): set by the Makefile */
#endif
#ifndef SILMA_BL_PWM
#define SILMA_BL_PWM \
	0 /* backlight PWM (spec/backlight.md): DEBUG without LAB, set by the Makefile */
#endif
#ifndef SILMA_BL_HW
#define SILMA_BL_HW 0 /* 1: by a PWM of the chip, not by Timer1 (hal/bl_hw.c) */
#endif

/*
 * ---- Timer2 handler -> main. Read only by k_now16 and k_now32, without masking Timer2: byte 2
 * before and after the low byte (spec/watchdog.md, tick reads; gate maskwin checks the order,
 * tools/gates/maskwin.allow)
 */
/* ms since the Timer2 start, big-endian; + 1 with carry per tick */
extern volatile uint8_t DATA k_tick[4];
/*
 * the mapped code bank, kept by the bank trampoline (kernel/bankcall.s): FFFF reads 0 under bank 1
 * (spec/image.md BK7), so nothing reads FFFF
 */
extern volatile uint8_t XDATA k_pbank;
/* ---- main -> Timer2 handler (bit: atomic SETB/CLR) */
extern volatile __bit k_checkin; /* main loop alive; the Timer2 handler consumes it */
/* ---- INT2 handler -> Timer2 handler */
extern volatile __bit k_wdt_stop; /* no more kicks */
/* ---- Timer2 handler only (INT2 reads it after the crash) */
extern volatile uint16_t DATA k_age; /* ms since the last check-in */
/*
 * ---- main -> Timer2 handler: the green LED's software PWM (spec/led.md "Green LED",
 * design:led-soft-pwm). Written only by the LED driver hal/led_soft.c with Timer2 masked; the
 * handler counts k_led_s. Defined in the images of hal/led_soft.h LED_SOFT_IMAGE only, which every
 * user tests as a constant
 */
extern volatile uint8_t XDATA k_led_p; /* period in slots (ticks), 0 = no software PWM */
extern volatile uint8_t XDATA k_led_n; /* lit slots: the pin is lit at slot 0, dark at slot n */
extern volatile uint8_t XDATA k_led_s; /* the slot of the next tick, 0 .. p - 1 */
/* the pins of the slots, LED_SOFT_PIN_*; defined in the images of LED_SOFT_RED only */
extern volatile uint8_t XDATA k_led_pins;

/* ---- raw events: handlers set bits (ORL direct, atomic), the kernel takes them with EA masked */
extern volatile uint8_t DATA k_raw;
#define K_RAW_DBG  0x01u /* INT1 posted a debug command for the main loop */
#define K_RAW_PNL  0x02u /* INT1 posted a panel command (C5 10/11/12) */
#define K_RAW_A0   0x04u /* INT1 posted a deferred AUX read (A0) */
#define K_RAW_TMDS 0x08u /* INT0 acknowledged a TMDS clock detector interrupt (k_tmds_irq) */
/* the next free raw bit; INT1 posted a LAB sweep command (k_lab_req, LAB builds) */
#define K_RAW_LAB1D 0x10u
/* the next free raw bit; INT0 masked an on-line timing watch source (design:events E1) */
#define K_RAW_MEAS    0x20u
#define K_RAW_POST(m) ((void)(k_raw |= (uint8_t)(m)))

/* ---- INT1 handler -> main */
extern volatile uint8_t DATA k_dbg_req; /* C5 sub-command, 0 = none */
extern volatile uint8_t DATA k_dbg_arg;
extern volatile uint8_t XDATA k_dbg_arg2; /* second argument byte (C5 0C r v: v) */
extern volatile __bit k_dbg_hold;         /* 80 01 / 80 00 */
/*
 * a 0x35 command byte came and its STOP has not: the DDC/CI share does not switch the slave's
 * address then (spec/ddcci/README.md "between transfers"); main reads it with the slave
 * interrupts off
 */
extern volatile __bit k_dbg_open;
/*
 * ---- INT1 handler -> main: panel commands (C5 10/11/12, DEBUG); refused while one is pending
 * (Q26)
 */
/* C5 sub-command 0x10-0x12 (LAB builds: 0x20-0x23), 0 = none */
extern volatile uint8_t DATA k_pnl_req;
extern volatile uint8_t DATA k_pnl_arg1;
extern volatile uint8_t DATA k_pnl_arg2;
extern volatile uint8_t DATA k_pnl_arg3;
/*
 * ---- INT0 handler -> main (M1b receiver). Written by INT0 only while EX0 = 1; the INT0 handler
 * leaves EX0 = 0, and main reads and clears them before it sets EX0 = 1 again
 */
/* CLKDET_IRQ_* bits acknowledged since main last cleared it (ip/hdmi_rx/clkdet.h) */
extern volatile uint8_t XDATA k_tmds_irq;
/* INT0 entries with no enabled source pending (saturates at 0xFF) */
extern volatile uint8_t XDATA k_int0_other;
/* HDCP 1.4 Aksv interrupts answered (saturates at 0xFF; a count, no key material) */
extern volatile uint8_t XDATA k_hdcp_aksv;
/* ---- main -> INT1 handler */
extern volatile __bit k_safe; /* safe mode: debug slave read-only */
/*
 * M1a peek gates (spec/edp/debug_panel.md): written by the panel service with INT1 masked, read
 * once per command by the INT1 handler before its range check; crt0 clears them (bit area)
 */
/* GA: display group A powered and out of reset (group-A power-up passed) */
extern volatile __bit k_ga_up;
extern volatile __bit k_tx_up; /* TX: eDP transmitter clock on (P01_C8 bit 1) as last written */
/* DCLK: the DPLL runs (from its start in the display free-run sequence until a DPLL power-down) */
extern volatile __bit k_dclk_up;
#if SILMA_DP && SILMA_DEBUG
/*
 * TC (DEBUG DP builds, spec/dp/README.md "Debug peek"): the USB-C group and the receive PHY group
 * are up and the receiver answers (svc_dp enters its run phase); written once by svc_dp, never
 * cleared (no Silma path powers either group down); gates the peek rows of the pages 66, 7F, B7, 1C
 */
extern volatile __bit k_tc_up;
#endif
extern volatile __bit k_pnl_aux_ok; /* the panel service runs and takes AUX reads (command A0) */
extern volatile __bit k_pnl_eclk;   /* FAULT with E_CLK: C5 11 refused */
extern volatile __bit k_pnl_stale;  /* GA_DOWN with E_GA_STALE: C5 11 01 closes the breadcrumb */
/* panel state (PS_* in lib/records.h) for the C5 refusals */
extern volatile uint8_t DATA k_pnl_state;

#if SILMA_BL_PWM && !SILMA_BL_HW
/*
 * ---- main <-> Timer1 handler: the backlight PWM (hal/bl_pwm.c, kernel/bl_pwm_run.c). Phase
 * lengths and edge times are counts of Timer0, which runs free while the PWM runs
 */
/* the next duty: written by main while k_bl_new is 0, read by the handler while it is 1 */
extern volatile uint16_t XDATA k_bl_next_pulse; /* the shorter phase */
extern volatile uint16_t XDATA k_bl_next_period;
extern volatile __bit k_bl_next_dark; /* the shorter phase is OFF */
extern volatile __bit k_bl_next_full; /* 100 %: steady on */
/* the duty in force and the next edges: the handler's; main writes them while the PWM is stopped */
extern volatile __bit k_bl_dark;
extern volatile __bit k_bl_full;
/* counts and Timer0 times; kernel/isr_timer1.s knows the order of the members */
struct bl_times {
	uint16_t start;  /* time of the next pulse start */
	uint16_t period; /* length of a period */
	uint16_t pulse;  /* length of the pulse, the shorter phase */
	uint16_t edge;   /* time of the end of the pulse */
	uint16_t wake;   /* time of the next interrupt (bl_wake_set()) */
};

extern volatile struct bl_times PDATA k_bl_t;
/* low byte of the time the newest edge was made (kernel/isr_timer1.s) */
extern volatile uint8_t XDATA k_bl_made;
/*
 * the length of a pulse that bl_pulse_short() makes: two parts and the rest, each at most 200
 * counts. A first part of 0: the rest only
 */
extern volatile uint8_t XDATA k_bl_part[2];
extern volatile uint8_t XDATA k_bl_rest;
/* level of the edge made next: 1 = off */
extern volatile __bit k_bl_to_off;
extern volatile __bit k_bl_in_pulse;
/* the next run is one for bl_pwm_run(): a new duty, a short pulse, 100 % */
extern volatile __bit k_bl_slow;
extern volatile __bit k_bl_new; /* main sets it last, the handler takes it at a period start */
extern volatile __bit k_bl_run; /* the PWM runs; the handler clears it when it ends at 100 % */
#if SILMA_BL_SYNC
/* the handler's, main clears them (svc_bl_sync()): the latest start of a pulse on the long way in
 * counts, and the starts so late that the pulses after them moved as well (wraps).
 * Read by the bench over the debug slave
 */
extern volatile uint16_t XDATA k_bl_start_max;
extern volatile uint8_t XDATA k_bl_moved;
#define BL_START_NOTE(over)                    \
	do {                                   \
		if ((over) > k_bl_start_max)   \
			k_bl_start_max = over; \
	} while (0)
#define BL_START_MOVED() (k_bl_moved++)
#else
#define BL_START_NOTE(over) ((void)(over))
#define BL_START_MOVED()    ((void)0)
#endif
#endif

/* ---- main -> INT2 handler (what the main loop is running) */
extern volatile uint8_t DATA k_cur_svc;
extern volatile uint8_t DATA k_cur_ev;

/* ---- XDATA records (no-init D700-D7FF) and the status block (D800) */
#define X_REC_BOOT         0xD700u
#define X_REC_CRASH        0xD720u
#define X_REC_BC_IDX       0xD740u
#define X_SNAPSHOT_SCRATCH 0xD760u /* crt0 snapshot D760-D769, written before the RAM clear */
#define X_REC_BC           0xD780u
#define X_GA_BC            0xD750u /* group-A breadcrumb D750-D752 (spec/edp/power_domain.md) */
#define X_PANEL_SNAP       0xD76Au /* crt0: FE21, P10_31, P10_33 at reset */
#define X_STATUS           0xD800u
#define X_STATUS_M1A       0xD840u /* M1a status block D840-D89F (spec/edp/debug_panel.md) */
#define X_AUX_REQ          0xD8A0u /* A0 request block D8A0-D8BF */
#define X_PANEL_ID         0xD8D0u /* panel id record D8D0-D8DE (not LAB, spec/edp/panel_id.md) */
/*
 * M3 state block D900-D9FF (spec/settings/README.md "State block"): the settings service state at
 * X_SET_SVC, the DDC/CI service state at X_DDCCI_SVC, behind it the calibration table's at
 * X_CALIB_SVC (svc/svc_calib.c). Outside the linker XRAM (the DEBUG DP build
 * filled it); not cleared by crt0: each service clears its part at EV_START. No poke (PO.NO.M3)
 */
#define X_SET_SVC   0xD900u
#define X_DDCCI_SVC 0xD9A8u
#define X_CALIB_SVC 0xD9EAu
#define X_HDMI_HR   0xDA00u /* DEBUG builds: receiver block DA00-DAFF (svc/svc_hdmi_hr.h) */
/* DEBUG builds: HR2 glitch and link-quality block DB00-DB3F (svc/hr2.h, spec/video/hr2.tsv) */
#define X_HDMI_HR2 0xDB00u
/* LAB builds: TMDS CRC-48 export block DB40-DB4F (svc/lab_tcrc.h, spec/video/lab_tcrc.tsv) */
#define X_LAB_TCRC 0xDB40u
/*
 * DEBUG builds: the settings power-cut hook DB60-DB7F of bench B3.2 with the arm bytes DB65 / DB66
 * (spec/settings/README.md SL.ARM); DB50-DB5F stay free so the LAB export block above can grow
 */
#define X_SET_CUT 0xDB60u
/*
 * DEBUG builds (not LAB): the result window DB80-DBA5 of the audio command C5 48
 * (spec/audio/README.md "Debug window", svc/svc_audio_dbg.c); not cleared at boot
 */
#define X_AUDIO_DBG   0xDB80u
#define AUDIO_DBG_LEN 38u /* 3 + a look + the packet store bytes (svc/svc_audio_dbg.c) */
/*
 * the audio output (lib/audio_image.h), DBA6-DBFF, behind the window (the linker area of a DEBUG
 * L1b image has no room): the last poll of the receiver (ip/hdmi_rx/mac_audio.h), what the service
 * sees and its state (svc/svc_audio.h), the run state with its log (svc/svc_audio_run.c). Not
 * cleared at boot: the start of the output sets it up, nothing reads it before
 */
#define X_AUDIO_RX     0xDBA6u
#define AUDIO_RX_LEN   4u /* bytes of struct rxaud_state */
#define X_AUDIO_VIEW   0xDBAAu
#define AUDIO_VIEW_LEN 7u /* bytes of struct audio_view */
#define X_AUDIO_SVC    0xDBB1u
#define AUDIO_SVC_LEN  7u /* bytes of the service state */
#define X_AUDIO_RUN    0xDBB8u
#define AUDIO_RUN_LEN  72u /* the rest up to the core test block at DC00 */
/*
 * DEBUG builds (not LAB, not DP): 8051 core test export block DC00-DC4F of C5 41
 * (spec/core_test.md, ip/core/core_test_blk.h); cleared and tagged at boot, no poke (PO.NO.CORE)
 */
#define X_CORE_TEST 0xDC00u
/*
 * DEBUG builds with the backlight PWM: its frame lock log DC90-DD24 (svc/svc_bl_sync.h,
 * spec/backlight.md), between the marker bytes DC80 and DD80 of core test 3; not cleared at boot
 */
#define X_BL_SYNC   0xDC90u
#define BL_SYNC_LEN 149u /* bytes of struct bl_sync_log */
/*
 * DEBUG builds (not LAB): the live values of the OSD info pages (svc/svc_osd_live.c), here because
 * the linker area has no room. DP builds DC90-DD7F: these images have neither the core test nor the
 * frame lock log; the others DE00-DEEF. Not cleared at boot: svc_osd_live_reset() clears it with
 * every page it opens. The release image with the USB-C input and the updater (layout L1b) has them
 * there too
 */
#if defined(SILMA_DP) && SILMA_DP
#define X_OSD_LIVE 0xDC90u
#else
#define X_OSD_LIVE 0xDE00u
#endif
#define OSD_LIVE_LEN 240u /* the room up to the cell search (DP) */

/*
 * DEBUG builds (not LAB): the state of the cell search DD81-DDFF (svc/svc_hdmi_learn.c), behind the
 * marker byte DD80 of core test 3, here because the linker area has no room beside the audio output
 * (DEBUG DP) and the image updater (L1b); svc_hdmi_learn_init() clears it
 */
#define X_HDMI_LEARN   0xDD81u
#define HDMI_LEARN_LEN 127u /* the room up to the LAB event ring */

/* LAB builds: receiver event ring DE00-DEFF (svc/lab_ring.h, spec/video/lab_ring.tsv) */
#define X_LAB_RING 0xDE00u
/*
 * DEBUG builds (not LAB, not DP): the frames of the CEC bit engine DD28-DD77 (hal/cec_bit.h),
 * between the frame lock log and the marker byte DD80 of core test 3; not cleared at boot, read
 * only after a frame was written
 */
#define X_CEC_BUF 0xDD28u
/*
 * DEBUG builds (not LAB, not DP): the window of the spread spectrum sampler DF00-DF83 (C5 4E,
 * ip/edp/edp_ssc_dbg.c), at a page start: a one-byte index never leaves the page. Not cleared at
 * boot, valid after a sample. In layout L1b the linker area has no room for it beside the updater
 */
#define X_SSC_WIN   0xDF00u
#define SSC_WIN_LEN 132u /* 64 pairs and 4 status bytes (ip/edp/edp.h) */
/*
 * RL6432, whose linker window has no room for it: the work arena (lib/work_arena.h) DBC0-DD7F,
 * kernel/work_arena_abs.s, and behind it the work structs of the fine tune and the slider bars
 * DD80-DDEB (lib/work_arena.h WORK_OWN). They lie over the audio output, the core test, the frame
 * lock log, the CEC frames and the cell search above, which no image of that chip has. Its layout
 * L1b images have the state of the updater (kernel/upd_state_abs.s) at DF00-DFBF, over the sampler
 * window; its images with the frame memory have the values of the memory's start and of interlaced
 * pictures at DFC0-DFFF, DEF0-DEFF and DDEC-DDF3 and the window of variable refresh at DDF4-DDFB
 * (kernel/mem_state_abs.s). Free there: DDFC-DDFF, in the other images those places too. Not
 * cleared at boot
 */
#define X_UPD_LG        0xDF00u /* struct upd_log */
#define X_UPD_CI        0xDF60u /* struct upd_ci_state */
#define UPD_ST_LEN      96u     /* the room of each */
#define X_MEM_ST        0xDFC0u /* struct svc_mem */
#define X_MEM_ST_LEN    24u     /* its room; struct phase_window behind it */
#define X_FIELDS_ST_LEN 32u     /* struct svc_fields at DFE0, behind both */
#define X_FIELDS_UP_LEN 12u     /* struct scaler_fields at DEF0, scaler_store behind it */
#define X_STORE_PIC_LEN 8u      /* struct scaler_pic at DDEC */
#define X_VRR_WIN_LEN   8u      /* struct svc_vrr_win at DDF4, behind it */
/*
 * Layout L1b images of the RL6492 with the USB-C input: the work arena DE00-DFBF
 * (kernel/work_arena_dp_abs.s), whose place in the linker's window the updater has. These images
 * have none of the other users of the two pages. Not cleared at boot
 */
#define X_WORK_DP 0xDE00u
/* LAB builds: options record D753-D755 (no-init; spec/edp/lab.md) */
#define X_LAB_REC 0xD753u
/* LAB builds: LAB block D8C0-D8FF (cleared at boot; spec/edp/lab.md) */
#define X_LAB_BLK 0xD8C0u
#if SILMA_EXTRAS
extern uint8_t XDATA __at(X_SSC_WIN) edptx_ssc_win[SSC_WIN_LEN]; /* main context only */
#endif
extern volatile uint8_t XDATA __at(X_REC_BOOT) rec_boot[REC_SIZE];
extern volatile uint8_t XDATA __at(X_REC_CRASH) rec_crash[REC_SIZE];
extern volatile uint8_t XDATA __at(X_REC_BC_IDX) rec_bc_idx;
extern volatile uint8_t XDATA __at(X_SNAPSHOT_SCRATCH) rec_snap[CRT0_SNAP_LEN];
extern volatile uint8_t XDATA __at(X_REC_BC) rec_bc[BC_ENTRIES * 4u];
extern volatile uint8_t XDATA __at(X_STATUS) st_blk[ST_SIZE];
extern volatile uint8_t XDATA __at(X_STATUS_M1A) st_m1a[PL_SIZE];
extern volatile uint8_t XDATA __at(X_AUX_REQ) aux_req[AR_SIZE];
#if !(defined(SILMA_LAB) && SILMA_LAB)
extern volatile uint8_t XDATA __at(X_PANEL_ID) st_pid[PID_SIZE];
#endif
extern volatile uint8_t XDATA __at(X_GA_BC) ga_bc[3];
extern volatile uint8_t XDATA __at(X_PANEL_SNAP) rec_psnap[CRT0_PANEL_SNAP_LEN];
#if SILMA_DEBUG && !SILMA_LAB
extern uint8_t XDATA __at(X_AUDIO_DBG) svc_audio_win[AUDIO_DBG_LEN];
#endif
#if SILMA_LAB
extern volatile uint8_t XDATA __at(X_LAB_REC) lab_rec[3];
extern volatile uint8_t XDATA __at(X_LAB_BLK) lab_blk[LAB_SIZE];
/*
 * ---- INT1 handler -> main: the LAB sweep commands C5 30 / 33 / 34 / 35 (design:lab-sweep,
 * design:cdr-learning). k_lab_req is written by INT1 only while it is 0 and cleared by the receiver
 * service; k_lab_st is written by the receiver service only and read by INT1 for the checks. Four
 * plain volatile bytes, not one struct, like k_pnl_req / k_pnl_arg1-arg3: the handler may make no
 * call and no runtime helper (rule M1A.ISR), so each byte is one direct MOVX it reads or writes,
 * and gate_isrshared lists every INT1-shared name with its one writer
 */
extern volatile uint8_t XDATA k_lab_req; /* a DBG_CMD_TO_HDMI() code, 0 = none */
extern volatile uint8_t XDATA k_lab_arg1;
extern volatile uint8_t XDATA k_lab_arg2;
extern volatile uint8_t XDATA k_lab_st; /* K_LAB_* bits */
/* (bit layout of k_lab_st): C5 33 armed the sweep: C5 34 / 35 taken, 80 01 refused */
#define K_LAB_ARMED 0x01u
/* (bit layout of k_lab_st): a re-search after a disarm runs: C5 33 refused until it ends */
#define K_LAB_RESEARCH 0x02u
#endif
#if SILMA_DP || SILMA_VGA_IN
/*
 * ---- INT1 handler -> main: the input select C5 40 s of DP builds (spec/dp/README.md "Input
 * select"). k_in_req = s + 1 (0 = none) is written by INT1 only while it is 0 and taken (cleared)
 * by the input service's pass (svc/svc_input.c), which main context asks the same way (the only
 * way in an image without the DP receiver); one plain volatile byte, one direct MOVX in the
 * handler (rule M1A.ISR)
 */
extern volatile uint8_t XDATA k_in_req;
#endif
#if defined(SILMA_FRAMEMEM) && SILMA_FRAMEMEM
/* the same for the picture's path C5 4F s, taken by svc/svc_mem.c. Images with FRAMEMEM=1 only */
extern volatile uint8_t XDATA k_mem_req;
/* from this value on it is the connector of C5 50 p, K_MEM_REQ_PORT + p */
#define K_MEM_REQ_PORT 4u
#endif

/* Interrupt vectors (irq.tsv) */
#define VEC_INT0   0 /* 0x03 */
#define VEC_TIMER0 1 /* 0x0B */
#define VEC_INT1   2 /* 0x13 */
#define VEC_TIMER2 5 /* 0x2B */
#define VEC_INT2   8 /* 0x43 */
#define VEC_INT3   9 /* 0x4B */

void isr_exint0(void) __interrupt(VEC_INT0);

/*
 * the core test images (ip/core/core_test.h CORE_TEST_IMAGE) link the Timer0 and INT3 handlers of
 * test 7 (kernel/isr_core_test_dbg.c, spec/core_test.md); the others link RETI vectors
 */
/**
 * isr_ct_timer0() - Timer0 handler of the core test images: test 7 entry log, clears TF0
 *
 * Context: interrupt (Timer0), enabled only inside a test 7 window.
 */
void isr_ct_timer0(void) __interrupt(VEC_TIMER0);

/**
 * isr_ct_int3() - INT3 handler of the core test images: test 7 entry log, EXIF.5 clear, guard
 *
 * Context: interrupt (INT3), enabled only inside a test 7 window.
 */
void isr_ct_int3(void) __interrupt(VEC_INT3);

/**
 * isr_exint1() - INT1 handler: the debug slave protocol (spec/debug_slave.md)
 *
 * Context: interrupt (INT1).
 */
void isr_exint1(void) __interrupt(VEC_INT1);

/**
 * isr_timer2() - Timer2 handler: the 1 ms kernel tick
 *
 * Context: interrupt (Timer2).
 */
void isr_timer2(void) __interrupt(VEC_TIMER2);

#if SILMA_BL_PWM && !SILMA_BL_HW
/* the Timer1 handler isr_timer1() and the pin loops are assembler: kernel/isr_timer1.s */
void bl_pwm_run(void);

/**
 * bl_edge_at() - write the backlight pin at the Timer0 time k_bl_t.edge, level k_bl_to_off
 *
 * At most 220 counts ahead, and Timer1 must not have passed 255 unless the edge is due. Leaves the
 * low byte of the time of the write in k_bl_made. Context: Timer1 handler only
 * (kernel/isr_timer1.s).
 */
void bl_edge_at(void);

/**
 * bl_edge_now() - write the backlight pin 4 us from now, level k_bl_to_off
 *
 * Leaves the low byte of the time of the write in k_bl_made.
 * Context: Timer1 handler only (kernel/isr_timer1.s).
 */
void bl_edge_now(void);

/**
 * bl_pulse_short() - make a whole pulse of both k_bl_part + k_bl_rest counts, from 4 us from now
 *
 * k_bl_to_off is the level of its start, and after the return the level of its end. Leaves the low
 * byte of the time its end was due in k_bl_t.edge, of the time it was made in k_bl_made.
 * Context: Timer1 handler only (kernel/isr_timer1.s).
 */
void bl_pulse_short(void);

/**
 * bl_wake_set() - let the Timer1 interrupt come at the Timer0 time k_bl_t.wake, or at once
 *
 * Context: Timer1 handler (kernel/isr_timer1.s).
 */
void bl_wake_set(void);
#endif

/**
 * isr_int2_wdt() - INT2 handler of the watchdog: jumps to int2_crash()
 *
 * Context: interrupt (INT2), naked.
 */
void isr_int2_wdt(void) __interrupt(VEC_INT2) __naked;

/* Entered from assembler: crt0 jumps to silma_main, the INT2 handler to int2_crash. */
void silma_main(void);

/**
 * int2_crash() - crash path of the watchdog: record the crash and reset; never returns
 *
 * Context: entered by LJMP from isr_int2_wdt(), interrupts off.
 */
void int2_crash(void);

#endif /* SILMA_KERNEL_KSHARED_H */
