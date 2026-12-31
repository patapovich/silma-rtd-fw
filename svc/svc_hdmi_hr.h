/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Receiver states and the HR block of the debug view (DEBUG builds: XDATA DA00-DAFF, read through
 * the debug port, export only). svc_hdmi reports through the hooks below; DEBUG builds link
 * svc/svc_hdmi_hr.c, release builds get empty macros (gate ifbody: no #if in a function).
 * Every 16-bit HR value is big-endian; counters saturate; times are the 32-bit ms tick.
 */
#ifndef SILMA_SVC_SVC_HDMI_HR_H
#define SILMA_SVC_SVC_HDMI_HR_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */
#include "lib/video_timing.h"

/*
 * receiver states (HR byte 03; design state table, INTERFACES section 5).
 * the numbering of the design state table (debug-port contract)
 */
#define RXS_OFF      0u  /* waits for the board to run with display group A up */
#define RXS_PWR      1u  /* receiver power groups coming up */
#define RXS_INIT     2u  /* PHY, MAC, clock detector and interrupt routing set up */
#define RXS_HPD      3u  /* HPD low time, then terminations and HPD on */
#define RXS_WAIT_CLK 4u  /* waits for a stable TMDS clock */
#define RXS_PHY      5u  /* band chosen, PHY lock steps */
#define RXS_VERIFY   6u  /* lane check, signal kind, syncs, packets, video out */
#define RXS_MEASURE  7u  /* timing measure until equal results */
#define RXS_LOCKED   8u  /* timing published; watches the clock window (alpha end state) */
#define RXS_OOR      9u  /* input outside what M1b takes (rate, format) */
#define RXS_LOST     10u /* passing: video out off, detector restarted */
#define RXS_GLITCH   11u /* short source glitch, clock stable: picture parked, N_ok good pops */
#define RXS_SLEEP    12u /* power saving: receiver power groups off, a look every RX_NOSIGNAL_MS */

/* HR byte 07 flags (bit layout of the HR table of design:hr-block) */
#define HRF_INIT     0x01u
#define HRF_HPD      0x02u
#define HRF_CLOCK    0x04u
#define HRF_PHY      0x08u
#define HRF_LINK     0x10u
#define HRF_HDMI     0x20u /* 0 = DVI */
#define HRF_POLL     0x40u /* storm guard: polling, INT0 off */
#define HRF_NOSIGNAL 0x80u /* no timing PWR_NOSIGNAL_MS after HPD or a loss: saving */

/*
 * HR block layout (HR table of design:hr-block; bytes not listed stay 0 in alpha).
 * byte offsets of the HR table of design:hr-block (debug-port contract, read by the bench
 * tools)
 */
#define HR_SIZE         0x100u
#define HR_LAYOUT       0x02u /* HR_VERSION: layout version of this block */
#define HR_VERSION      2u    /* 2: display fields of spec/video/hr_disp.tsv */
#define HR_STATE        0x03u
#define HR_ERROR        0x05u /* last E_* of the receiver */
#define HR_FLAGS        0x07u
#define HR_LOCKS        0x08u /* 16-bit counters 08-0F */
#define HR_LOSSES       0x0Au
#define HR_PHY_FAILS    0x0Cu
#define HR_MEAS_FAILS   0x0Eu
#define HR_IRQS         0x10u /* EV_IRQ events taken by the service */
#define HR_MEAS_IRQS    0x12u /* 8-bit: EV_MEAS events (INT0 on-line timing watch) */
#define HR_PORT         0x13u /* images with a second HDMI connector: 1 = that one is received */
#define HR_STORM        0x14u /* 8-bit: storm guard trips */
#define HR_REARMS       0x15u /* 16-bit: INT0 re-arms */
#define HR_COUNT        0x18u /* detector count */
#define HR_PIXEL_KHZ    0x1Au /* 32-bit, from the TMDS rate */
#define HR_PIXEL_KHZ_LO 0x1Cu /* its low 16 bits */
#define HR_BAND         0x1Eu
#define HR_CDR_PATH     0x1Fu /* hdmirx_phy_cdr_path(): 0 = CMU path, 0x80 | VCO band = analog */
#define HR_LANE_R       0x20u /* 16-bit lane counts R, B, G (lane counter order) */
#define HR_LANE_CLK     0x26u /* 16-bit: clock-lane count, the lane check reference */
#define HR_SEEN         0x28u /* HDMIRX_SEEN_* bits */
#define HR_SIGNAL       0x29u /* HDMIRX_SIGNAL_* */
#define HR_COLOUR       0x2Au /* AVI colour format (data byte 1 bits 6:5) */
#define HR_BPC          0x2Bu
#define HR_REPEAT       0x2Cu /* AVI pixel repetition (data byte 5 bits 3:0) */
#define HR_AVI          0x2Du /* AVI data bytes 1-5 (2D-31) */
#define HR_AVI_BYTES    5u
#define HR_PKT          0x32u /* HR_PKT_AVI = AVI received */
#define HR_PKT_AVI      1u
#define HR_H_TOTAL      0x34u /* timing block 34-4F, 16-bit each */
#define HR_V_TOTAL_MIN  0x36u
#define HR_V_TOTAL_MAX  0x38u
#define HR_H_PERIOD     0x3Au
#define HR_V_PERIOD     0x3Cu
#define HR_H_SYNC       0x3Eu
#define HR_V_SYNC       0x40u
#define HR_POLARITY     0x42u /* 8-bit, VIDEO_*SYNC_POSITIVE */
#define HR_H_START      0x43u
#define HR_H_END        0x45u
#define HR_V_START      0x47u
#define HR_V_END        0x49u
#define HR_H_ACTIVE     0x4Bu
#define HR_V_ACTIVE     0x4Du
/* diagnosis bytes 50-59 (the run gave E_MEAS without a reason) */
#define HR_MEAS_STEP    0x50u /* RXM_* step of the last measure failure */
#define HR_MEAS_RESULT  0x51u /* MEASURE_* of that step (BUSY = waited out) */
#define HR_MEAS_H_TOTAL 0x52u /* 16-bit: newest measured H total, also when not locked */
#define HR_MEAS_V_TOTAL 0x54u /* 16-bit: newest measured V total (minimum) */
#define HR_COUNT_NOW    0x56u /* 16-bit: detector count before a WAIT_CLK restart */
#define HR_DET_RESTARTS 0x58u /* 8-bit: detector restarts in RXS_WAIT_CLK */
#define HR_DET_STATE    0x59u /* CLKDET_ST_* bits at the newest RXS_WAIT_CLK timeout */
#define HR_INT0_OTHER   0x5Au /* 8-bit: INT0 entries without a detector source */
#define HR_FALSE_ALARMS 0x5Bu /* 8-bit: unstable interrupts with the count inside its window */
#define HR_ALARM_COUNT  0x5Cu /* 16-bit: count at the newest unstable interrupt */
#define HR_ALARM_STATE  0x5Eu /* CLKDET_ST_* bits at the newest unstable interrupt */
#define HR_POLL_LOCKS   0x5Fu /* 8-bit: RXS_WAIT_CLK left by the count poll, no interrupt */
#define HR_T_HPD        0x98u /* 32-bit times 98-AF */
#define HR_T_CLOCK      0x9Cu
#define HR_T_PHY        0xA0u
#define HR_T_INPUT      0xA4u /* input_stable: video out on */
#define HR_T_MEASURE    0xA8u /* measure_done: timing published */
#define HR_T_LOSS       0xACu
#define HR_TIME_BYTES   4u /* each time: the 32-bit ms tick */

#if SILMA_DEBUG
#define HR_ON 1 /* the HR block is there: a register read made only for it is worth it */
/**
 * hr_init() - clear the HR block, write its header ('H' 'R' version)
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_init(void);
/**
 * hr_state() - receiver state and its last error
 * @state: RXS_*
 * @err: E_* (lib/records.h)
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_state(uint8_t state, uint8_t err);
/**
 * hr_flags() - set and clear HR flag bits (HRF_*)
 * @set: bits to set
 * @clr: bits to clear (before the set)
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_flags(uint8_t set, uint8_t clr);
/**
 * hr_put8() - write one HR byte
 * @off: HR offset (HR_*)
 * @v: value
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_put8(uint8_t off, uint8_t v);
/**
 * hr_put16() - write a 16-bit HR value, big-endian
 * @off: HR offset of the high byte
 * @v: value
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_put16(uint8_t off, uint16_t v);
/**
 * hr_inc8() - count up an 8-bit HR counter, saturating
 * @off: HR offset
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_inc8(uint8_t off);
/**
 * hr_det_state() - record the clock detector's flags and enables as they read now
 * @off: HR offset of the CLKDET_ST_* byte (HR_DET_STATE or HR_ALARM_STATE)
 *
 * Also copies the count of INT0 entries without a detector source to HR_INT0_OTHER.
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_det_state(uint8_t off);
/**
 * hr_inc16() - count up a 16-bit HR counter, saturating
 * @off: HR offset of the high byte
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_inc16(uint8_t off);
/**
 * hr_time() - store the 32-bit ms tick, big-endian
 * @off: HR offset of the first of HR_TIME_BYTES
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_time(uint8_t off);
/**
 * hr_count() - detector count, pixel clock (kHz) and band row
 * @count: clock detector count
 * @rate_100khz: TMDS rate in 100 kHz
 * @band: band row or TMDS_BAND_NONE
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_count(uint16_t count, uint16_t rate_100khz, uint8_t band);
/**
 * hr_avi() - AVI data bytes, colour format, pixel repetition, packet flag
 * @pb5: AVI data bytes 1-5
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_avi(const uint8_t XDATA *pb5);
/**
 * hr_timing() - published timing and active window; V total min / max since boot
 * @t: measured timing
 * @w: active window
 *
 * Context: main (svc_hdmi); DEBUG builds only, release builds get an empty macro.
 */
void hr_timing(const struct video_timing XDATA *t, const struct video_window XDATA *w);
/**
 * hr2_put8() - write one byte of the HR2 block (svc/hr2.h offsets)
 * @off: HR2_* byte offset
 * @v: value
 *
 * Context: main; DEBUG builds only, release builds get an empty macro.
 */
void hr2_put8(uint8_t off, uint8_t v) BANKED;
/**
 * hr2_inc16() - add one to a 16-bit big-endian HR2 counter, saturating
 * @off: HR2_* offset of the high byte
 *
 * Context: main; DEBUG builds only, release builds get an empty macro.
 */
void hr2_inc16(uint8_t off);
/**
 * hr2_flags() - set and clear HR2_FLAG_* bits of the HR2 flags byte
 * @set: bits to set
 * @clr: bits to clear (set wins)
 *
 * Context: main; DEBUG builds only, release builds get an empty macro.
 */
void hr2_flags(uint8_t set, uint8_t clr) BANKED;
/**
 * hr2_bad() - record the trigger and the pop of a glitch entry in HR2
 * @trig: HR2_TRIG_* code of the trigger
 * @pop: the newest watch pop
 *
 * Context: main (svc_hdmi_glitch); DEBUG builds only, release builds get an empty macro.
 */
void hr2_bad(uint8_t trig, const struct video_timing XDATA *pop) BANKED;
/**
 * hr2_glitch() - count a glitch entry in HR2 glitches and glitches_60s
 *
 * Context: main (svc_hdmi_glitch); DEBUG builds only, release builds get an empty macro.
 */
void hr2_glitch(void) BANKED;
/**
 * hr2_glitch_tick() - slide the HR2 glitches_60s window to now
 *
 * Context: main (svc_hdmi_lq, once a window); DEBUG builds only, release builds get an empty macro.
 */
void hr2_glitch_tick(void);
/**
 * hr2_clear_trial() - set bits of the HR2 clear_trial byte
 * @set: HR2_CLEAR_* bits to set
 *
 * The bits stay set for the counting span: svc_hdmi_lq_start() zeroes the byte with hr2_put8().
 *
 * Context: main (svc_hdmi_lq, a proxy re-arm); DEBUG builds only, release builds get an empty
 * macro.
 */
void hr2_clear_trial(uint8_t set);
/**
 * hr2_learn() - copy the learning state of svc_hdmi_learn.c into HR2
 *
 * design:cdr-learning HR2 export: state, pick score, cache hits / misses / entries, row and the
 * score map of the last search (spec/video/hr2.tsv).
 *
 * Context: main (svc_hdmi, at a learning begin and at the PHY lock end); DEBUG builds only,
 * release builds get an empty macro.
 */
void hr2_learn(void);
/**
 * hr2_black() - open (any park) or close (picture shown) the HR2 black period
 * @start: true at a park (glitch or quiet), false at the show
 *
 * Context: main (svc_disp_dbg); DEBUG builds only, release builds get an empty macro.
 */
void hr2_black(bool start);
#else
#define HR_ON              0
#define hr_init()          ((void)0)
#define hr_state(s, e)     ((void)(s), (void)(e))
#define hr_flags(s, c)     ((void)(s), (void)(c))
#define hr_put8(o, v)      ((void)(o), (void)(v))
#define hr_put16(o, v)     ((void)(o), (void)(v))
#define hr_inc8(o)         ((void)(o))
#define hr_det_state(o)    ((void)(o))
#define hr_inc16(o)        ((void)(o))
#define hr_time(o)         ((void)(o))
#define hr_count(c, r, b)  ((void)(c), (void)(r), (void)(b))
#define hr_avi(p)          ((void)(p))
#define hr_timing(t, w)    ((void)(t), (void)(w))
#define hr2_put8(o, v)     ((void)(o), (void)(v))
#define hr2_inc16(o)       ((void)(o))
#define hr2_flags(s, c)    ((void)(s), (void)(c))
#define hr2_bad(t, p)      ((void)(t), (void)(p))
#define hr2_glitch()       ((void)0)
#define hr2_glitch_tick()  ((void)0)
#define hr2_clear_trial(s) ((void)(s))
#define hr2_learn()        ((void)0)
#define hr2_black(s)       ((void)(s))
#endif

#endif /* SILMA_SVC_SVC_HDMI_HR_H */
