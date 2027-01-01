/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Event kernel (design:kernel): 1 ms tick, soft timers, per-service event bits, check-in for the
 * watchdog. Services never call each other; they post events. Handlers run to completion and stay
 * under 5 ms.
 */
#ifndef SILMA_KERNEL_K_H
#define SILMA_KERNEL_K_H

#include "port/compiler.h"
#include "lib/audio_image.h" /* SILMA_AUDIO_OUT: TMR_AUDIO */
#include "lib/records.h"     /* bool */

/*
 * the DEBUG lock of the backlight PWM to the display frames (C5 4D, spec/backlight.md "Frame lock")
 * is in this image: needs the PWM of Timer1; DP images and a chip with a small XDATA
 * (lib/extras_image.h) have no XDATA for its log
 */
#if defined(SILMA_DEBUG) && SILMA_DEBUG && defined(SILMA_BL_PWM) && SILMA_BL_PWM && \
	!(defined(SILMA_DP) && SILMA_DP) && !defined(SILMA_NO_EXTRAS) &&            \
	!(defined(SILMA_BL_HW) && SILMA_BL_HW)
#define SILMA_BL_SYNC 1
#else
#define SILMA_BL_SYNC 0
#endif

/*
 * the main loop sleeps between its passes (design:idle) in this image: DEBUG DP images have no room
 * in the main area and in HICODE, they keep the loop without a sleep
 */
#if defined(SILMA_DEBUG) && SILMA_DEBUG && defined(SILMA_DP) && SILMA_DP
#define K_IDLE_IMAGE 0
#else
#define K_IDLE_IMAGE 1
#endif

/* kernel tick period (design:kernel: 1 ms tick; Timer2 reload of kernel/isr_timer2.c) */
#define K_TICK_US 1000u

/* ---- services (dispatch order) */
#define SVC_BOOT   0u
#define SVC_LED    1u
#define SVC_CLK    2u
#define SVC_DBG    3u
#define SVC_STATUS 4u
#define SVC_PANEL  5u  /* M1a: display group A, eDP panel (svc/svc_panel.c) */
#define SVC_HDMI   6u  /* M1b: HDMI receiver (svc/svc_hdmi.c) */
#define SVC_DISP   7u  /* M1b: display path (svc/svc_disp.c) */
#define SVC_OSD    8u  /* M3: on-screen display (svc/svc_osd.c) */
#define SVC_KEYS   9u  /* M3: key reading (svc/svc_keys.c) */
#define SVC_SET    10u /* M3: settings store and log (svc/svc_set.c) */
#define SVC_DDCCI  11u /* M3: DDC/CI by turns with 0x35 on slave 0 (svc/svc_ddcci.c) */
#define SVC_AUDIO  12u /* MA: audio output (svc/svc_audio_ev.c); not linked in LAB */
/* the same in every image */
#define SVC_COUNT  13u
#define SVC_KERNEL 0xFFu /* k_cur_svc while no service runs */

/* ---- events: bit numbers 0..15, each service its own */
#define EV_START   0u /* every service: begin */
#define EV_TIMER   1u /* the service's soft timer expired */
#define EV_RUN     2u /* SVC_BOOT, SVC_LED: the board reached RUN */
#define EV_DBG_CMD 2u /* SVC_DBG: a debug command from INT1 */
#define EV_SAFE    3u /* SVC_LED: safe mode */
#define EV_BL_SYNC 3u /* SVC_DBG: TMR_BL_SYNC, the next phase sample of the backlight PWM */
#define EV_HOLDOFF 4u /* SVC_LED: DEBUG cold-boot hold-off */
#define EV_STABLE  3u /* SVC_BOOT: 30 s in RUN */
#define EV_PERIOD  2u /* SVC_STATUS: periodic work */
#define EV_GA_DONE 2u /* SVC_CLK: the group-A power-up has its final result, phase 08 may run */
#define EV_STEP    2u /* SVC_PANEL: continue the step machine in the next pass */
#define EV_MON     3u /* SVC_PANEL: 1000 ms period (link monitor, D CRC copy, seconds) */
/* SVC_PANEL: a C5 10/11/12 (LAB: 20-23) command from INT1; LAB builds: the LAB timer */
#define EV_CMD    4u
#define EV_RUNCLK 5u /* SVC_PANEL: phase 08 has its result (k_get_clock) */
#define EV_A0     6u /* SVC_PANEL: a deferred AUX read was posted by INT1 */
#define EV_JOB    7u /* SVC_PANEL: side job step (its timer or the next pass) */
#define EV_HOST   2u /* SVC_DDCCI: a transfer at 0x37 ended (svc_ddcci_pass) */
#define EV_IRQ    2u /* SVC_HDMI: INT0 acknowledged a clock detector interrupt (k_tmds_take) */
/* SVC_HDMI, posted by SVC_DISP: the picture is on, its latched faults cleared and armed */
#define EV_DISP_ARMED 3u
/*
 * SVC_HDMI, posted by the DP build's input service (svc/svc_input.c): the DP input became shown,
 * look at the power state now (the next free SVC_HDMI bit)
 */
#define EV_IN_PWR 4u
/*
 * SVC_HDMI: INT0 masked an on-line timing watch source (design:events E1): the glitch look now
 * (the next free SVC_HDMI bit, below the display events)
 */
#define EV_MEAS 5u
/*
 * SVC_HDMI, posted by SVC_KEYS: a press in the dark or a key event (spec/power/power.md KW1): a
 * saving panel wakes, a key-woken one stays on (the next free SVC_HDMI bit)
 */
#define EV_KEY 6u
/*
 * SVC_HDMI, posted by SVC_KEYS (svc/svc_cec.c, images with HDMI CEC): a source asks for its picture
 * or sends the display to sleep; svc_cec_sleep says which (the next free SVC_HDMI bit)
 */
#define EV_CEC 7u
/*
 * SVC_HDMI, posted by SVC_KEYS on a board with a POWER key (svc/power_key.h): the display off until
 * a key (spec/power/power.md OF1; the next free SVC_HDMI bit)
 */
#define EV_POWER_KEY 8u
/*
 * SVC_HDMI, posted by SVC_SET (images with SVC_RX_REPLUG, svc/svc.h): variable refresh or
 * Turn picture switched, serve the EDID again with a hot-plug pulse (design:vrr; the next
 * free SVC_HDMI bit). By SVC_MEM too, once, when no frame memory answers (svc/svc_mem.c)
 */
#define EV_REPLUG 9u
/*
 * SVC_HDMI, posted by svc_input_select() (svc/svc.h; images with a second HDMI connector): the
 * select svc_hdmi_sel is another one (the next free SVC_HDMI bit)
 */
#define EV_RX_PORT 10u
/* SVC_DBG: seek the display blank for a colour stage write (BL-255; the next free bit) */
#define EV_COLOUR_SYNC 4u
/* SVC_DISP event bits (its own space; 0/1 = EV_START/EV_TIMER, so the first free is 2) */
/*
 * SVC_DISP: the panel boot asks for the display free-run sequence; the answer is EV_STEP to
 * SVC_PANEL
 */
#define EV_DISP_BOOT_TIMING 2u
#define EV_DISP_BOOT_CLOCK  3u
/* SVC_DISP, posted by SVC_HDMI; DP builds: svc_input for both inputs (svc_in first for TIMING) */
#define EV_IN_STABLE 4u /* the input clock is stable: the picture stays black until a plan runs */
#define EV_IN_TIMING 5u /* svc_in holds a timing measured stable three times */
#define EV_IN_LOST   6u /* the input left: background forced, display path held */
/* SVC_DISP, posted by SVC_PANEL: the stream of svc_stream is written (svc_stream.err) */
#define EV_PNL_STREAM_OK 7u
/* SVC_PANEL, posted by SVC_DISP (bits above the M1a eight) */
#define EV_DISP_STREAM 8u /* write the stream of svc_stream; answer EV_PNL_STREAM_OK */
#define EV_DISP_SHOW \
	9u /* the picture is on: the backlight may come on (boot hold of design:boot-hold) */
/* SVC_DISP, posted by SVC_HDMI: the glitch class (design:glitch) */
#define EV_IN_GLITCH 10u /* short glitch, clock stable: park black, nothing else */
#define EV_IN_RESUME 11u /* N_ok good frames on the stored plan after EV_IN_GLITCH */
#define EV_IN_QUIET  12u /* link-quality level 2 starts: park black like EV_IN_GLITCH */
#define EV_IN_SHOW   13u /* link-quality level 2 done: return like EV_IN_RESUME */
/* the next free event bit; SVC_HDMI: INT1 posted a LAB sweep command (k_lab_req, LAB) */
#define EV_LAB 14u
/*
 * SVC_DISP, posted by SVC_HDMI: the source AV mute started or ended (svc_in.avmute holds the
 * state); background only (bit 14, free in SVC_DISP; EV_LAB is SVC_HDMI's)
 */
#define EV_IN_AVMUTE 14u
/*
 * SVC_DISP, posted by SVC_PANEL: the video stream runs again (PS_VIDEO: boot, retrain); a plan
 * whose stream the panel refused (E_STREAM) is set up again (bit 15, free in SVC_DISP)
 */
#define EV_PNL_VIDEO 15u
/*
 * SVC_DISP, posted by svc_disp_aspect_set(): a new aspect setting, a held picture is planned again
 * (design:aspect; bit 8, free in SVC_DISP; EV_DISP_STREAM is SVC_PANEL's)
 */
#define EV_DISP_ASPECT 8u
/*
 * SVC_DISP, posted by itself: the next step of the policy decision (design:mode-policy cost;
 * bit 9, free in SVC_DISP; EV_DISP_SHOW is SVC_PANEL's)
 */
#define EV_DISP_PLAN 9u
/*
 * M2 power (spec/power/power.md), the next free bits of each service; in DP builds the
 * input service (svc/svc_input.c) also posts EV_LED_ACTIVE for a DP picture
 */
#define EV_LED_SAVE   5u  /* SVC_LED, posted by SVC_HDMI: power saving (no signal) */
#define EV_LED_ACTIVE 6u  /* SVC_LED, posted by SVC_HDMI: the picture is on */
#define EV_PNL_SAVE   10u /* SVC_PANEL, posted by SVC_HDMI: no signal, panel power-off and hold */
#define EV_PNL_WAKE   11u /* SVC_PANEL, posted by SVC_HDMI: a stable TMDS clock ends power saving */
/*
 * SVC_PANEL, posted by SVC_HDMI: a key ends power saving (power.md KW3: as EV_PNL_WAKE, no boot
 * backlight hold; the next free SVC_PANEL bit)
 */
#define EV_PNL_KEYWAKE 12u
/*
 * SVC_PANEL, posted by itself in svc_panel_gap() on a chip with CHIP_DPLL_STEPS: the display clock
 * is to stop, idle pattern first (the next free bit)
 */
#define EV_DISP_GAP 13u
/*
 * SVC_LED, posted by svc_set_reset(): the settings went back to their defaults, blink once
 * (spec/led_menu.md "Reset blink"; bit 7, the next free bit of SVC_LED)
 */
#define EV_LED_WINK 7u
/* SVC_OSD (spec/osd/), its own event bits, the first free is 2 */
#define EV_OSD_SHOW 2u /* show the info page (built on the first show) */
#define EV_OSD_HIDE 3u /* hide it; SRAM and settings stay */
#define EV_OSD_STEP 4u /* the next font upload step in the next pass */
/* posted by SVC_DISP when a planned picture goes on (new lock or mode): the signal-info card */
#define EV_OSD_SIGNAL 5u
/* posted by SVC_SET: a value of the store changed from another side or was loaded (OSD shows it) */
#define EV_OSD_VALUES 6u
/* TMR_OSD_FADE: the next level step of a page fade (USER Amendment 17) */
#define EV_OSD_FADE 7u
/* posted by svc_bl_brightness(), a brightness ramp began, and by SVC_OSD at a frame edge: its step
 */
#define EV_OSD_RAMP 8u
/* posted by SVC_DISP when it parks the picture black: the overlay of a shown page on again */
#define EV_OSD_PARK 9u
/* posted by SVC_HDMI: no picture for PWR_NOSIGNAL_CARD_MS, the no signal card */
#define EV_OSD_NOSIG 10u
/*
 * posted by svc_set_reset(): the settings went back to their defaults, the no signal card in its
 * settings reset form (spec/keys/README.md "Settings reset at power-on")
 */
#define EV_OSD_RESET 11u
/*
 * posted by SVC_HDMI: a key woke the panel without a source, the no signal card whatever the
 * setting (spec/power/power.md KW4; the next free SVC_OSD bit)
 */
#define EV_OSD_KEYWAKE 12u
/*
 * posted by SVC_DISP with the backlight on: the mode policy or the receiver refused a new lock or
 * mode, the refused card (design:refusal-card; the next free SVC_OSD bit)
 */
#define EV_OSD_UNSUPP 13u
/*
 * SVC_SET, posted by svc/svc_disp_pic.c for a changed picture setting and by the seek itself: it
 * looks for the vertical blank, svc_disp_pic_sync (design:colour "Contrast"; a bit of the
 * service that owns the values: SVC_DISP has none left). Below EV_SET_STEP: a pass runs the lowest
 * bit only, and a save posts its step every pass; the seek ends by itself (CONTRAST_SEEK_PASSES)
 */
#define EV_SET_PICTURE 2u
/* SVC_SET: the next step of a load, save or tidy in the next pass */
#define EV_SET_STEP 3u
/* SVC_DDCCI: EV_TIMER = the share tick and the CI poll (spec/ddcci/README.md) */
/* 16 event bits per service (M1b: the panel service needs more than 8; sched.c) */
#define EV_BITS 16u
STATIC_ASSERT(EV_DISP_SHOW < EV_BITS, "an event bit number is above the pending mask width");
STATIC_ASSERT(EV_IN_SHOW < EV_BITS, "an event bit number is above the pending mask width");
STATIC_ASSERT(EV_LAB < EV_BITS, "an event bit number is above the pending mask width");
STATIC_ASSERT(EV_IN_AVMUTE < EV_BITS, "an event bit number is above the pending mask width");
STATIC_ASSERT(EV_PNL_VIDEO < EV_BITS, "an event bit number is above the pending mask width");
STATIC_ASSERT(EV_CEC < EV_BITS, "an event bit number is above the pending mask width");
STATIC_ASSERT(EV_JOB < EV_BITS, "an event bit number is above the pending mask width");
STATIC_ASSERT(EV_PNL_WAKE < EV_BITS, "an event bit number is above the pending mask width");
STATIC_ASSERT(EV_PNL_KEYWAKE < EV_BITS, "an event bit number is above the pending mask width");
STATIC_ASSERT(EV_DISP_GAP < EV_BITS, "an event bit number is above the pending mask width");
STATIC_ASSERT(EV_OSD_UNSUPP < EV_BITS, "an event bit number is above the pending mask width");

/*
 * ---- soft timers: owner and event fixed at build time (kernel/sched.c); the panel
 * service owns three
 */
#define TMR_BOOT        0u  /* SVC_BOOT: 1 s uptime update */
#define TMR_BOOT_STABLE 1u  /* SVC_BOOT: 30 s stable -> boot_count = 0 */
#define TMR_LED         2u  /* SVC_LED: blink */
#define TMR_CLK         3u  /* SVC_CLK: hold-off, waits and poll period */
#define TMR_DBG         4u  /* SVC_DBG: slave pause */
#define TMR_STATUS      5u  /* SVC_STATUS: 100 ms period */
#define TMR_PNL         6u  /* SVC_PANEL: step machine waits and polls */
#define TMR_PNL_JOB     7u  /* SVC_PANEL: side jobs (monitor, A0, D CRC copy) */
#define TMR_PNL_PER     8u  /* SVC_PANEL: 1000 ms period */
#define TMR_HDMI        9u  /* SVC_HDMI: receiver state waits and polls */
#define TMR_DISP        10u /* SVC_DISP: frame waits of the handover, 1000 ms monitor in D_ACTIVE */
#define TMR_OSD         11u /* SVC_OSD: the engine start wait; in READY the quick card auto-hide */
#define TMR_KEYS        12u /* SVC_KEYS: the key sample period (KEY_DEBOUNCE_PERIOD_MS) */
#define TMR_OSD_FADE    13u /* SVC_OSD (event EV_OSD_FADE): the level steps of a page fade */
#define TMR_SET         14u /* SVC_SET: save debounce (SL.DEBOUNCE), retries of a save */
#define TMR_DDCCI       15u /* SVC_DDCCI: the slave poll period */
#if defined(SILMA_LAB) && SILMA_LAB
#define TMR_PNL_LAB 16u /* SVC_PANEL (event EV_CMD): the running LAB command (spec/edp/lab.md) */
#define TMR_COUNT   17u
#else
#if SILMA_BL_SYNC
#define TMR_BL_SYNC 16u /* SVC_DBG (event EV_BL_SYNC): the display edge of a phase sample */
#endif
/* SVC_AUDIO: the step of the audio output, the last timer where it is linked */
#define TMR_AUDIO (16u + SILMA_BL_SYNC)
#define TMR_COUNT (16u + SILMA_BL_SYNC + SILMA_AUDIO_OUT)
#endif

/**
 * k_init() - clear the kernel state: timers, pending events, the pass statistics
 *
 * Context: boot, main context, before interrupts are on.
 */
void k_init(void);
/**
 * k_timer_start() - start (or restart) a soft timer
 * @id: TMR_*; owner and event fixed in kernel/sched.c
 * @ms: at least this many ms until the event: it comes at tick @ms + 1 from now (0 = the next tick)
 *
 * Context: main.
 */
void k_timer_start(uint8_t id, uint16_t ms);
/**
 * k_timer_stop() - stop a soft timer; its event does not come
 * @id: TMR_*
 *
 * Context: main.
 */
void k_timer_stop(uint8_t id);
/**
 * k_post() - post an event to a service
 * @svc: SVC_*
 * @ev: EV_* bit number 0..15 of that service
 *
 * Context: main only (interrupts use K_RAW_POST).
 */
void k_post(uint8_t svc, uint8_t ev);
/**
 * k_now16() - the low 16 bits of the millisecond tick
 *
 * Read without masking Timer2: the main loop never masks it (spec/watchdog.md, tick reads).
 * Context: main loop.
 * Return: the tick, wraps after 65.5 s.
 */
uint16_t k_now16(void);
/*
 * k_now16() at the start of the running main-loop pass: a bounded busy wait counts from it, so the
 * services that ran earlier in the pass shorten the wait and not the pass bound (design:events).
 * Written by the kernel only. Context: main loop.
 */
extern uint16_t XDATA k_pass_tick;
/**
 * k_pass_from() - where the time of a handler that repeats short steps starts
 * @late: ms of the pass before the handler that do not count
 *
 * What the services before the handler took of the pass past @late comes off its time, so the sum
 * stays under the 5 ms of a pass.
 * Context: main loop.
 * Return: the low byte of k_now16(), or of k_pass_tick + @late when that is earlier.
 */
uint8_t k_pass_from(uint8_t late);
/*
 * 1 = an event may be pending: set by every k_post(), cleared by the kernel before it looks at all
 * services. Written by the kernel only, read by k_idle(). Context: main loop.
 */
extern uint8_t IDATA k_posted;
/**
 * k_idle() - sleep until the next interrupt when the pass has left nothing to do (design:idle)
 *
 * Returns at once with an event, a raw bit or a new tick waiting; else the core idles for at most
 * one tick. kernel/idle.s, in the K_IDLE_IMAGE builds only.
 *
 * Context: main, the end of the kernel's pass; EA = 1.
 */
void k_idle(void);
/**
 * k_now32() - all 32 bits of the millisecond tick
 * @out4: four bytes for the tick, big-endian
 *
 * Read without masking Timer2, like k_now16(). Context: main loop.
 */
void k_now32(uint8_t XDATA *out4);
/* k_now32: bytes of the 32-bit tick */
#define K_NOW32_BYTES 4u

/**
 * k_now_ms() - the 32-bit tick as a number of milliseconds
 *
 * kernel/now_ms_dbg.c checks at compile time that the tick is 1 ms (K_TICK_US).
 *
 * Return: ms since the tick started; wraps after 2^32 ms.
 *
 * Context: main; DEBUG builds only (release does not link kernel/now_ms_dbg.c).
 */
uint32_t k_now_ms(void);

/**
 * k_run() - the kernel loop: deliver events to the services; never returns
 *
 * Context: main context.
 */
void k_run(void);

/**
 * k_set_mode() - set the mode shown in the status block
 * @mode: MODE_* of lib/records.h
 *
 * Context: main loop only.
 */
void k_set_mode(uint8_t mode);

/**
 * k_get_mode() - read the mode shown in the status block
 *
 * Context: main context.
 * Return: a MODE_* value of lib/records.h.
 */
uint8_t k_get_mode(void);

/**
 * k_set_clock() - record the MCU clock profile
 * @profile: CLK_PROFILE_* of hal/clk.h
 *
 * Written by the clock service only; read by the panel service (the system clock sequence needs the
 * RUN clock, seq/sysclk_txoff.tsv step 12). Context: main context.
 */
void k_set_clock(uint8_t profile);

/**
 * k_get_clock() - read the MCU clock profile recorded by k_set_clock()
 *
 * Context: main context.
 * Return: a CLK_PROFILE_* value of hal/clk.h.
 */
uint8_t k_get_clock(void);

/*
 * INT0 (the receiver's clock detector, kernel/isr_exint0.c). k_tmds_take() returns and clears the
 * CLKDET_IRQ_* bits the handler acknowledged since the last call; k_int0_arm() sets EX0 again
 * after the service re-armed the detector. k_display_up(): display group A is up (M1a group-A
 * power-up passed). Main context.
 */
/**
 * k_tmds_take() - take the clock detector interrupt bits
 *
 * Context: main (svc_hdmi).
 * Return: the CLKDET_IRQ_* bits INT0 acknowledged since the last call; cleared.
 */
uint8_t k_tmds_take(void);
/**
 * k_int0_arm() - enable INT0 again (EX0) after the service re-armed the detector
 *
 * Context: main (svc_hdmi, storm guard).
 */
void k_int0_arm(void);
/**
 * k_display_up() - display group A is up (M1a group-A power-up passed)
 *
 * Context: main.
 * Return: true when the group is up.
 */
bool k_display_up(void);

/**
 * st_put8() - write one byte of the status block
 * @off: offset in the status block (ST_*)
 * @v: value
 *
 * Context: main context.
 */
void st_put8(uint8_t off, uint8_t v);

/**
 * st_put16() - write a 16-bit value into the status block, high byte first
 * @off: offset in the status block (ST_*)
 * @v: value
 *
 * Context: main context.
 */
void st_put16(uint8_t off, uint16_t v);

/**
 * st_set_error() - set an error bit of the status block
 * @bit: ERR_* mask
 *
 * Context: main context.
 */
void st_set_error(uint8_t bit);

#endif /* SILMA_KERNEL_K_H */
