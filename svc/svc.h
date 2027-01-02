/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* Service entry points: one per service, called by the kernel only (kernel/sched.c). */
#ifndef SILMA_SVC_H
#define SILMA_SVC_H

#include "port/compiler.h"
#include "chip/chip.h"         /* CHIP_DPLL_STEPS */
#include "kernel/k.h"          /* SILMA_BL_SYNC */
#include "ip/core/core_test.h" /* CORE_TEST_IMAGE, core_test_run(): the svc_dbg_core() hooks */
#include "lib/colour_image.h"  /* SILMA_HDR_IN */
#include "lib/extras_image.h"  /* SILMA_EXTRAS */
#include "lib/hdmi2_image.h"   /* HDMI2_IMAGE */
#include "lib/input_image.h"   /* SILMA_VGA_IN */
#include "lib/study_image.h"   /* SILMA_STUDY */
#include "lib/deep_image.h"    /* SVC_DEEP_IMAGE */
#include "lib/video_timing.h"  /* struct svc_in_timing */
#include "lib/disp_plan.h"     /* struct svc_disp_stream */

/**
 * svc_boot_run() - boot service: uptime into the boot record, stable-run count clear
 * @ev: the kernel event (EV_*)
 *
 * Context: main context, kernel event loop.
 */
void svc_boot_run(uint8_t ev);

/**
 * svc_led_run() - LED service: the status LEDs from the mode
 * @ev: the kernel event (EV_*)
 *
 * Context: main context, kernel event loop.
 */
void svc_led_run(uint8_t ev);

/*
 * spec/led_menu.md "Stored values": the look of a user state in one byte = level + 4 x
 * colour (spec/settings/values.tsv led_picture / led_nosignal). The menu makes Green, Red and Off
 * at 100, 50 and 20 % only; the rest of the range are the values of older records, which the load
 * turns into these (svc/svc_set.c led_unite())
 */
#define LED_V_LEVELS         4u /* 100, 50, 25, 20 % */
#define LED_V_COLOURS        4u /* Green, Red, Both, Off */
#define LED_V(level, colour) ((uint8_t)((level) + LED_V_LEVELS * (colour)))
#define LED_V_LEVEL(v)       ((uint8_t)((v) % LED_V_LEVELS))
#define LED_V_COLOUR(v)      ((uint8_t)((v) / LED_V_LEVELS % LED_V_COLOURS))

enum led_level {
	LED_LV_100,
	LED_LV_50,
	LED_LV_25, /* older records only */
	LED_LV_20
};

enum led_colour {
	LED_COL_GREEN,
	LED_COL_RED,
	LED_COL_BOTH, /* the fixed looks (hold-off, reset blink) and older records only */
	LED_COL_OFF
};

/* the factory looks (spec/led_menu.md "States the user sets"; the values.tsv defaults) */
#define LED_V_FACTORY_PICTURE  LED_V(LED_LV_100, LED_COL_GREEN)
#define LED_V_FACTORY_NOSIGNAL LED_V(LED_LV_100, LED_COL_RED)

/**
 * svc_led_values() - the LED settings (spec/led_menu.md, spec/settings/values.tsv)
 * @pic: led_picture: the look while the picture is on (LED_V())
 * @nosig: led_nosignal: the look without one, searching and in power saving
 *
 * The shown state follows at once. Called by the settings store (svc_set, code bank 6) at its
 * start, its load and every change. The values are not checked here: the store's load is the only
 * gate.
 * Context: main context (bank 0: safe mode).
 */
void svc_led_values(uint8_t pic, uint8_t nosig);

/* svc_led_look: the state whose look the LEDs show (index of the looks) */
#define SVC_LED_PICTURE    0u
#define SVC_LED_NO_PICTURE 1u
#define SVC_LED_OWN        0xFFu /* the state the monitor is in */

/**
 * svc_led_look() - show the look of another state while the menu is on its row
 * @look: SVC_LED_PICTURE, SVC_LED_NO_PICTURE, or SVC_LED_OWN to end it
 *
 * A fixed look (boot, hold-off, SAFE) stays. The same @look again does nothing.
 * Context: main context.
 */
void svc_led_look(uint8_t look);

/**
 * svc_bl_brightness() - the one boundary from a brightness in per cent to the backlight
 * @pct: 0-100, the lightness L* (BLD.CURVE: 0 = the lowest steady light, not off; 100 = steady on)
 *
 * Called by the firmware menu (svc/svc_menu.c) and the settings store (svc_set) at every
 * Brightness change; its start value 100 is the PWM's own value after a boot. The light is the
 * CIE luminance of the lightness, as a level of the usable band (bl_pwm_level()): finer steps at
 * the dark end, no dead steps under the ON limit or over the OFF limit. With the backlight on the
 * light gets there in a ramp of BL_RAMP_MS (BLD.RAMP), from where it is when a ramp runs; with it
 * off the value is taken at once. Images without the backlight PWM keep the value only.
 * Context: main context; BANKED: code bank 5.
 */
void svc_bl_brightness(uint8_t pct) BANKED;

#if SILMA_BL_PWM
/**
 * svc_bl_now() - as svc_bl_brightness(), the light at once, a running ramp ends
 * @pct: 0-100
 *
 * For a caller that needs the PWM's state right after the call (svc/svc_upd.c: steady on before
 * the flash stalls the MCU).
 * Context: main context; BANKED: code bank 5.
 */
void svc_bl_now(uint8_t pct) BANKED;

/**
 * svc_bl_frame() - one step of the brightness ramp (BLD.RAMP)
 *
 * Called by svc_osd (EV_OSD_RAMP) in the pass after a display enable stop, or every 75 ms when no
 * frame comes: the step follows the time since the last one.
 * Context: main context; BANKED: code bank 5.
 * Return: nonzero while more steps follow.
 */
uint8_t svc_bl_frame(void) BANKED;
#else
/* no PWM in the image: the value is kept, nothing ramps */
#define svc_bl_now(pct) svc_bl_brightness(pct)
#define svc_bl_frame()  0u
#endif

#if SILMA_BL_SYNC
/**
 * svc_bl_sync() - debug: the backlight PWM against the display frames (C5 4D, spec/backlight.md
 * "Frame lock")
 * @mode: DBG_BL_SYNC_OFF, _MEASURE (free-running, its phase logged) or _LOCK
 *
 * The log is svc_bl_sync_log (svc/svc_bl_sync_dbg.c), read by a RAM peek.
 * Context: main context; BANKED: code bank 6.
 */
void svc_bl_sync(uint8_t mode) BANKED;

/**
 * svc_bl_sync_tick() - debug: the next phase sample, and the next period while locked
 *
 * EV_BL_SYNC of the debug service. Context: main context; BANKED: code bank 6.
 */
void svc_bl_sync_tick(void) BANKED;
#else
#define svc_bl_sync(mode) ((void)(mode))
#define svc_bl_sync_tick() \
	do {               \
	} while (0)
#endif

/**
 * svc_panel_bl_lit() - the backlight is on now (pnl_bl_on() .. pnl_bl_off())
 *
 * Return: true while lit. Context: main context.
 */
bool svc_panel_bl_lit(void);

/**
 * svc_panel_none() - no picture for the whole run: the panel's data in the image are bad
 *
 * True without the RUN clock too (E_PANEL_DATA, E_CLK). No size or limit of the panel may be
 * counted with then: an input gets no plan. Known before a receiver has a timing.
 * Context: main context.
 * Return: not 0 = no panel.
 */
uint8_t svc_panel_none(void);

#if CHIP_DPLL_STEPS
/**
 * svc_panel_gap() - ask for a time without the display clock (svc/svc_panel_stream.c)
 *
 * Sets svc_stream.gap. A panel that shows frames gets the backlight off and the idle pattern first,
 * as before its supply goes; ask again in the next passes until the answer is true.
 * With svc_stream.gap false again the panel service puts the frames back, with the stream of
 * svc_stream.
 *
 * Return: true = the display clock may stop now. Context: main context, svc/svc_disp_boot.c.
 */
bool svc_panel_gap(void);
#endif

/**
 * svc_clk_run() - clock service: the internal oscillator check and the MCU clock profile
 * @ev: the kernel event (EV_*)
 *
 * Context: main context, kernel event loop.
 */
void svc_clk_run(uint8_t ev);
#ifndef SILMA_CLK_RUN
#define SILMA_CLK_RUN 1 /* as hal/clk.h */
#endif
#if !SILMA_CLK_RUN
#define svc_clk_sleep() ((void)0)
#define svc_clk_wake()  true
#else
/**
 * svc_clk_sleep() - block clocks and MCU on the crystal, M2PLL off (spec/power/power.md P10)
 *
 * Nothing when the MCU runs on the crystal already or listens to HDMI CEC. The receiver's power
 * groups are off and the panel is held off by the power saving. Context: main only
 * (svc/svc_hdmi.c).
 */
void svc_clk_sleep(void) BANKED;

/**
 * svc_clk_wake() - M2PLL on, the MCU and the block clocks from it again (P10)
 *
 * About 1.3 ms of busy wait when the PLL was stopped, else nothing.
 * Context: main only (svc/svc_hdmi.c, svc/svc_disp_sleep.c).
 * Return: true = the RUN clock is there; false = abnormal PLL, still on the crystal (ERR_M2PLL).
 */
bool svc_clk_wake(void) BANKED;
#endif
/* debug commands: DEBUG builds link svc/svc_dbg.c; release has no debug service (no-op hook below)
 */
#if SILMA_DEBUG
void svc_dbg_run(uint8_t ev) BANKED;
#endif
/*
 * the frame memory in the package of the RTD2556T (svc/svc_mem.c, spec/board/rtd2556t_97.md "Frame
 * memory"): only images with SILMA_FRAMEMEM start it
 */
#ifndef SILMA_FRAMEMEM
#define SILMA_FRAMEMEM 0
#endif
#if SILMA_FRAMEMEM
#define MEM_READY  0xFEu /* proven, the picture may go through it */
#define MEM_FAILED 0xFFu /* no memory answers; off until the next start of the MCU */
/* MEM_READY, MEM_FAILED or a step of svc/svc_mem.c; the debug slave peeks it */
extern uint8_t XDATA svc_mem_state;
/**
 * struct svc_mem - the values of the memory's start; the debug slave peeks them
 * @which: delay that is searched, FRAME_MEM_* of ip/mem/frame_mem.h
 * @at: step of the sweep, block of the proof
 * @end: steps of the sweep
 * @half: steps of the delay line in half a clock, as the chip measured them last
 * @twice: 1: the search ran a second time
 * @delay: the delays found
 * @t0: start of the wait that runs
 * @wait: its ms, 0: none
 * @more: 1: the running step table has waited, go on behind it
 * @kept: 1: @delay holds delays that were proven before a sleep
 */
struct svc_mem {
	uint8_t which;
	uint8_t at;
	uint8_t end;
	uint8_t half;
	uint8_t twice;
	uint8_t delay[7]; /* FRAME_MEM_DELAYS */
	uint16_t t0;
	uint8_t wait;
	uint8_t more;
	uint8_t kept;
};

extern struct svc_mem XDATA svc_mem;
/**
 * svc_mem_turn() - the menu's Turn picture: how pictures go to the panel from now on
 * @on: 1: turned by 180 degrees, out of the memory; 0: as they come
 *
 * Kept until the memory is ready; a picture that is there is planned again then. An interlaced one
 * is turned field by field. A picture that is too large or has a rate of the panel's own is shown
 * as it comes.
 * Context: main (svc/svc_menu.c, main bank)
 */
void svc_mem_turn(uint8_t on) BANKED;
/* how an interlaced picture is shown (svc/svc_fields.c); the states, software codes */
#define FIELDS_OFF   0u /* no interlaced picture in the memory */
#define FIELDS_ONE   1u /* one field at a time (bob) */
#define FIELDS_BOTH  2u /* both together, the capture runs */
#define FIELDS_KEEP  3u /* the capture stands, not shown together yet */
#define FIELDS_KEPT  4u /* both together, the capture stands */
#define FIELDS_LEAVE 5u /* the display goes back to one field, the capture still stands */
#define FIELDS_LATE  6u /* one field at a time, the one before the one that comes in */
#define FIELDS_AGAIN 7u /* the capture has just started again */
/*
 * what comes first when a still picture starts to move. FAST: the new field at once, for a
 * display frame or two between the lines of an old one. CLEAN: never lines of two pictures, the
 * first field or two of the motion are not shown
 */
#define FIELDS_WAY_FAST  0u
#define FIELDS_WAY_CLEAN 1u
#endif
/*
 * the way as the store has it (spec/settings/values.tsv fields_way): 1 = fast, 2 = clean; a 0 is of
 * a record from before the value and means fast
 */
#define SVC_FIELDS_STORE_FAST 1u
#define SVC_FIELDS_WAY(x)     ((x) > SVC_FIELDS_STORE_FAST ? 1u : 0u)
#if SILMA_FRAMEMEM
/**
 * struct svc_fields - the judge of a still picture; the debug slave peeks it
 * @state: FIELDS_*
 * @way: FIELDS_WAY_*
 * @turns: times motion took the whole picture apart, modulo 256
 * @last: which of @crc the input has now
 * @tick: low byte of the last look's tick
 * @t0: tick of the last motion or of the last change of state
 * @late: tick of the last change of state
 * @crc: the two CRCs of the input known last
 * @flip: low byte of the tick at which @block changed last
 * @block: the block of the memory that is written
 */
struct svc_fields {
	uint8_t state;
	uint8_t way;
	uint8_t turns;
	uint8_t last;
	uint8_t tick;
	uint16_t t0;
	uint16_t late;
	uint8_t crc[2][6]; /* a field each */
	uint8_t flip;
	uint8_t block;
};

extern struct svc_fields XDATA svc_fields;
void svc_fields_init(void);
void svc_fields_pass(void);
void svc_mem_pass(void) BANKED;
/**
 * svc_mem_sleep() - the frame memory to sleep, its controller, pads and clock off (power.md P11)
 *
 * Asked again until a start or a search under way has ended; then 1 ms. The display has no picture
 * then; one that went through the memory is taken out of it, its plan enters again after the wake.
 * Context: main (svc/svc_disp_sleep.c).
 * Return: true = asleep, or there is none.
 */
bool svc_mem_sleep(void) BANKED;
/**
 * svc_mem_wake() - the memory again, with the delays found before, as soon as the display's power
 * group is up; the proof over all of it decides, and without it the delays are searched again
 *
 * Nothing when it is awake. Context: main (svc/svc_disp_sleep.c).
 */
void svc_mem_wake(void) BANKED;
/**
 * svc_mem_returns() - is the memory on its way back from a sleep, with the delays of before?
 *
 * Context: main loop.
 * Return: true from svc_mem_wake() to the end of its proof; false once it is proven, or once the
 * proof has failed and the delays are searched again.
 */
bool svc_mem_returns(void) BANKED;
/**
 * svc_disp_undecided() - would a frame memory that is ready now change what the display does?
 *
 * Context: main loop.
 * Return: true when an input was refused, when its plan is under way, when it is interlaced, or
 * when its picture has a border on all four sides (a long V blank may be the reason).
 */
bool svc_disp_undecided(void) BANKED;
#else
#define svc_mem_pass() \
	do {           \
	} while (0)
#define svc_mem_sleep() true
#define svc_mem_wake()  ((void)0)
#endif
/*
 * Images with a second HDMI connector (lib/hdmi2_image.h): the select in force (SVC_INPUT_AUTO,
 * SVC_INPUT_HDMI or SVC_INPUT_HDMI2; auto after every restart) and the connector whose picture is
 * shown, or was last (SVC_NAMED_HDMI or SVC_NAMED_HDMI2). Written by svc/svc_hdmi.c (rx_port()) and
 * by svc_input_select() below. Main context
 */
#if HDMI2_IMAGE
extern uint8_t XDATA svc_hdmi_sel;
extern uint8_t XDATA svc_hdmi_named;
#endif
/*
 * the 8051 core test C5 41 t a (BL-145, spec/core_test.md) inside svc_dbg_run() and its block setup
 * at boot: the builds of ip/core/core_test.h CORE_TEST_IMAGE link ip/core/core_test_dbg.c; the
 * others get empty hooks, as INT1 refuses C5 41 there (kernel/int1.h INT1_CORE_IMAGE)
 */
#if CORE_TEST_IMAGE
#define svc_dbg_core(req, t, a)                  \
	do {                                     \
		if ((req) == DBG_CMD_CORE_TEST)  \
			core_test_run((t), (a)); \
	} while (0)
#define svc_dbg_core_init() core_test_run(CORE_TEST_T_INIT, 0u)
/* end of a main loop pass: one idle entry while a T8 soak runs (C5 41 8 2 until C5 41 8 0) */
#define svc_core_pass()                        \
	do {                                   \
		if (core_test_soak != 0u)      \
			core_test_idle_pass(); \
	} while (0)
#else
#define svc_core_pass() \
	do {            \
	} while (0)
#define svc_dbg_core(req, t, a) \
	do {                    \
		(void)(req);    \
		(void)(t);      \
		(void)(a);      \
	} while (0)
#define svc_dbg_core_init() \
	do {                \
	} while (0)
#endif
/*
 * the eFuse dump C5 4C t a (BL-159, spec/edp/efuse_dump.md) inside svc_dbg_run(): DEBUG builds
 * link ip/edp/edp_efuse_dbg.c; LAB builds (main area) and DP builds (XDATA) have no room, do not
 * link it and get an empty hook, as INT1 refuses C5 4C there (kernel/int1.h). The spread spectrum
 * sampler C5 4E s (BL-178, ip/edp/edp_ssc_dbg.c) has the same builds and the same hook.
 */
#if SILMA_EXTRAS
#define svc_dbg_efuse(req, t, a)                    \
	do {                                        \
		if ((req) == DBG_CMD_EFUSE_DUMP)    \
			edptx_efuse_dump((t), (a)); \
		if ((req) == DBG_CMD_SSC_SAMPLE)    \
			edptx_ssc_sample(t);        \
	} while (0)
#else
#define svc_dbg_efuse(req, t, a) \
	do {                     \
		(void)(req);     \
		(void)(t);       \
		(void)(a);       \
	} while (0)
#endif
/*
 * the audio debug command C5 48 o v (spec/audio/README.md S8) inside svc_dbg_run(): the DEBUG
 * images with the audio output (lib/audio_image.h) link svc/svc_audio_dbg.c; the others get an
 * empty hook, as INT1 refuses C5 48 there (kernel/int1.h INT1_AUDIO_IMAGE)
 */
#if SILMA_DEBUG && SILMA_AUDIO_OUT
void svc_audio_dbg(uint8_t op, uint8_t v) BANKED;
#else
#define svc_audio_dbg(op, v) \
	do {                 \
		(void)(op);  \
		(void)(v);   \
	} while (0)
#endif
/**
 * svc_status_run() - status service: stack high-water mark and the status block
 * @ev: the kernel event (EV_*)
 *
 * Context: main context, kernel event loop.
 */
void svc_status_run(uint8_t ev);
/**
 * svc_panel_run() - the panel service (svc/svc_panel*.c, spec/edp): bring-up, link training,
 * power-off and side jobs, one step per event
 * @ev: the event (EV_*)
 */
void svc_panel_run(uint8_t ev);
void svc_hdmi_run(uint8_t ev);

/**
 * svc_hdmi_ddcci_state() - what the DDC/CI timing report says of the input beside its rates
 *
 * Here for the receiver's state, and because the code bank of svc_ddcci.c is full in the release
 * DP image. An input outside what the HDMI receiver takes (RXS_OOR) was not measured.
 *
 * Return: MCCS_TIMING_* bits: UNSTABLE = svc_in has no measured timing (its fields are old ones),
 * OUT_OF_RANGE = an input is there and refused: by the mode policy, or by its receiver.
 * Context: main context.
 */
uint8_t svc_hdmi_ddcci_state(void) BANKED;

/* struct svc_in_timing.hdr (interface codes; 0 = the zeroed record is SDR) */
#define SVC_HDR_NONE 0u
#define SVC_HDR_PQ   1u
#define SVC_HDR_HLG  2u
#define SVC_HDR_BITS 2u /* the width of the field */

/*
 * struct svc_in_timing.fmt (the bits of the picture's conversions, ip/colour/csc.h, so
 * svc_disp hands them on; 0 = the zeroed record is full-range RGB)
 */
#define SVC_FMT_LIMITED  0x01u
#define SVC_FMT_YCC      0x0Cu /* YCbCr by the matrix of one of the three below, else RGB */
#define SVC_FMT_YCC_601  0x04u
#define SVC_FMT_YCC_709  0x08u
#define SVC_FMT_YCC_2020 0x0Cu
#define SVC_FMT_HALF     0x10u /* YCbCr 4:2:2 */
#define SVC_FMT_BITS     5u    /* the width of the field */

/* bit of @pixel_rep above the factors (1 to 16): @t still counts every repeated pixel */
#define SVC_REP_KEPT 0x80u

/**
 * struct svc_in_timing - input timing svc_hdmi publishes (INTERFACES L3: data, not a call)
 * @t: totals, starts, polarities and pixel clock, measured stable; on HDMI the polarities are
 * those of the syncs the MAC makes from DE (both positive), not the source's
 * @w: active window of @t
 * @pixel_rep: pixel repetition factor of the AVI infoframe, 1 = none (also without an AVI). The
 *             receiver takes the copies out: @t and @w are of the pixels of the picture, unless
 *             SVC_REP_KEPT is set beside it
 * @field: SVC_FIELD_*: NONE for a progressive input; else the input is interlaced (also in an image
 *         without bob, POLICY_BOB 0: svc_disp takes it for progressive, the OSD says it), @t holds
 *         one field (V total = the shorter field, V active = lines per field, design:interlace) and
 *         the value names the latch that saw the field toggle (it sets the sense of the bob
 *         compensation, spec/video/interlace.md D4)
 * @avmute: the source AV mute is on (seq/rx_pkt_watch.tsv): svc_disp keeps the background
 *          forced while it is true, also when a parked picture comes back; kept over a park
 *          and a new measure, cleared when the mute ends, on a loss and on a DVI input
 * @pic_aspect: picture aspect field of the AVI infoframe as read (POLICY_PIC_*: M1:M0 of CTA-861 in
 *              bits 5:4; POLICY_PIC_NONE without an AVI, on a DVI or DP input; design:aspect)
 * @fmt: SVC_FMT_*: what a pixel of the source means. SVC_FMT_LIMITED for RGB: the AVI Q1:Q0 field,
 *       else the default of the video format (CTA-861: every VIC but 0 and 1); on DP the range bit
 *       of the stream attributes; never on a DVI input (design:range; svc_disp expands it when the
 *       range setting is auto). For YCbCr (design:ycc): the AVI YQ1:YQ0 field, and the matrix by
 *       its colorimetry fields; on DP the matrix bit of the stream attributes, always limited
 * @hdr: SVC_HDR_*: the transfer function of the source's DRM InfoFrame while the setting HDR is On
 *       (design:hdr); it can change under a shown picture, without an input event: EV_SET_PICTURE
 * @hdr_held: DEBUG: C5 49 COLOUR_HDR_IN set @hdr, the receiver leaves it
 * @known: the record holds a published timing: set with it, cleared with the EV_IN_LOST that ends
 *         it (a loss, a re-measure, an input outside the mode list; in a DP build also no input
 *         shown). The other fields keep their last values (the HDMI receiver compares a timing
 *         that comes back with them); the OSD info rows show dashes without it
 *         (spec/osd/info_fields.tsv "No measured timing")
 * @src_polarity: the source's sync signs (VIDEO_*SYNC_POSITIVE): the HDMI MAC's stream view
 *                (hdmirx_mac_sync_signs()), read again at every good look at a locked input
 *                without an event, on DP the stream attributes (= @t's); the OSD polarity row
 *                and the DDC/CI timing report read it, the receivers compare @t
 *
 * @deep: images with SVC_DEEP_IMAGE: the source sends more than 8 bits a component: the line buffer
 *        then keeps ten (SVC_IN_DEEP())
 *
 * Written by svc_hdmi, before it posts EV_IN_TIMING (@t, @w, @pixel_rep, @field, @pic_aspect,
 * @fmt, @known, @src_polarity) or EV_IN_AVMUTE (@avmute) to SVC_DISP, @known also at
 * EV_IN_LOST. In a DP build the receivers write their own copies (svc_in_hdmi, svc_in_dp:
 * @pixel_rep 1, @avmute false) and the input service (svc/svc_input.c) copies the shown input's
 * into svc_in before it posts the event, and clears @known when nothing is shown. Read by svc_disp
 * in those events and when it shows the picture, by the OSD info pages. Main context only.
 */
struct svc_in_timing {
	struct video_timing t;
	struct video_window w;
	uint8_t pixel_rep;
	uint8_t field;
	bool avmute;
	uint8_t pic_aspect;
	uint8_t fmt : SVC_FMT_BITS;
	uint8_t hdr : SVC_HDR_BITS;
#if SILMA_STUDY
	uint8_t hdr_held : 1;
#endif
	bool known;
	uint8_t src_polarity;
#if SVC_DEEP_IMAGE
	bool deep;
#endif
};

/* struct svc_in_timing.field (interface codes; 0 = the zeroed record is progressive) */
#define SVC_FIELD_NONE 0u /* progressive */
#define SVC_FIELD_MAC \
	1u /* interlaced, seen by the MAC's even / odd latch (HS and VS in the stream) */
#define SVC_FIELD_CAPTURE 2u /* interlaced, seen by the capture's field latch (DE-only stream) */
#define SVC_FIELD_FLIP    4u /* or'ed in: the other sense of the compensation (interlace.md D5) */

/* the fields that make one picture */
#define SVC_FIELDS_OF_PICTURE 2u

extern struct svc_in_timing XDATA svc_in;

#if SILMA_DP || SILMA_VGA_IN
/* the receivers' own copies; svc/svc_input.c shows one of them in svc_in */
extern struct svc_in_timing XDATA svc_in_hdmi;
#if SILMA_DP
extern struct svc_in_timing XDATA svc_in_dp;
#endif
#if SILMA_VGA_IN
extern struct svc_in_timing XDATA svc_in_vga;
#endif
/* the HDMI receiver's published timing (svc_hdmi, svc_hdmi_glitch) */
#define SVC_IN_HDMI svc_in_hdmi
#else
#define SVC_IN_HDMI svc_in
#endif

/* more than 8 bits a component in the struct svc_in_timing @in */
#if SVC_DEEP_IMAGE
#define SVC_IN_DEEP(in) ((in).deep)
/*
 * two records of one timing that take the same plan: 10 and 12 bits have the same totals, but the H
 * sync made from DE lies elsewhere in the blank (start 72 and 73)
 */
#define SVC_IN_DEPTH_SAME(a, b) \
	((a).deep == (b).deep && (!(a).deep || (a).w.h_start == (b).w.h_start))
#else
#define SVC_IN_DEEP(in)         ((void)sizeof(in), false)
#define SVC_IN_DEPTH_SAME(a, b) ((void)sizeof(a), (void)sizeof(b), true)
#endif

/**
 * struct svc_disp_stream - eDP stream of a display plan, svc_disp -> svc_panel (data, not a call)
 * @s: written by svc_disp before it posts EV_DISP_STREAM to SVC_PANEL
 * @err: written by svc_panel before it answers EV_PNL_STREAM_OK: E_OK, or E_STREAM (no video link)
 * @gap: svc_panel_gap() was asked and the display clock is not back yet: no video before that
 * @beside: the boot clock runs beside the panel's start, which does not wait for its EV_STEP
 */
struct svc_disp_stream {
	struct dp_stream s;
	uint8_t err;
#if CHIP_DPLL_STEPS
	bool gap;
	bool beside;
#endif
};

#if CHIP_DPLL_STEPS
#define SVC_STREAM_GAP() (svc_stream.gap)
#else
#define SVC_STREAM_GAP() false
#endif

extern struct svc_disp_stream XDATA svc_stream;
/**
 * svc_disp_run() - the display path service (svc/svc_disp.c): the display parts of the panel boot
 * @ev: the event (EV_DISP_BOOT_TIMING, EV_DISP_BOOT_CLOCK)
 *
 * Context: main loop, kernel event loop.
 */
void svc_disp_run(uint8_t ev) BANKED;

/**
 * svc_disp_sleep() - stop the display clock in power saving (spec/power/power.md P7)
 *
 * Called at every receiver look of the saving: nothing when it is stopped already, and nothing yet
 * while the panel is not held off (pnl_psave_held()) or the OSD is not at rest (svc_osd_at_rest(),
 * an open menu closes by its idle time): what the display clock drives takes no write until
 * svc_disp_wake().
 * Context: main only (svc/svc_hdmi_pwr.c).
 * Return: true = the display clock is stopped.
 */
bool svc_disp_sleep(void) BANKED;

/**
 * svc_disp_wake() - the display clock again, with its last setting (spec/power/power.md P8)
 *
 * Nothing when it runs, or when the boot has set no clock yet.
 * Context: main only (svc/svc_hdmi_pwr.c).
 */
void svc_disp_wake(void) BANKED;

/**
 * svc_disp_aspect_set() - choose the aspect setting (design:aspect, spec/video/aspect.md)
 * @id: POLICY_ASPECT_* of lib/policy_limits.h
 *
 * Stores the setting; a new value posts EV_DISP_ASPECT to the display service, which plans a held
 * picture again without a receiver re-lock. Called by the menu, by the settings store at its load
 * and by the debug command C5 42. Context: main only.
 *
 * Return: E_OK; E_ARG when @id is not a setting (the setting is unchanged).
 */
uint8_t svc_disp_aspect_set(uint8_t id) BANKED;

/**
 * svc_disp_aspect() - the aspect setting in use (POLICY_ASPECT_*)
 *
 * Context: main only.
 */
uint8_t svc_disp_aspect(void) BANKED;

/**
 * svc_disp_range_set() - choose the input RGB range setting (design:range, spec/colour/range.tsv)
 * @id: RANGE_AUTO, RANGE_LIMITED or RANGE_FULL of ip/colour/colour_range.h
 *
 * Stores the setting; while the picture shows the expansion follows in the next vertical blank,
 * else at the next show. Called by the debug command C5 4A before the store is loaded. Context:
 * main only.
 *
 * Return: E_OK; E_ARG when @id is not a setting (the setting is unchanged).
 */
uint8_t svc_disp_range_set(uint8_t id) BANKED;

/**
 * svc_disp_values() - the picture's values from the settings store: Contrast, the colour preset,
 *                     Sharpness, the input range, the user colours, saturation, hue and gamma
 *                     (design:colour, design:range)
 * @live: the live values of the store by SV_* index, each in its range of
 *        spec/settings/values.tsv
 *
 * Keeps the settings; one that differs from the kept one is written in the next vertical
 * blank while the picture shows, else at the next show. A Contrast above unity clips the brightest
 * input levels to white. Before the first call the preset is Native, the exact picture. A Sharpness
 * step puts the picture through YCbCr with 8 bits per lane (colours move by up to 2.8 codes, greys
 * do not). Called by the settings store (menu, DDC/CI, load, reset); it ends what
 * svc_disp_range_set() and svc_disp_setting() set. Context: main only.
 */
void svc_disp_values(const uint8_t XDATA *live) BANKED;

/**
 * svc_disp_calib() - the stored calibration table (svc/svc_calib.h) is another one now
 *
 * A picture with the preset Calibrated takes it as any change of the preset, others stay as they
 * are. In the images of lib/calib_image.h. Context: main only.
 */
void svc_disp_calib(void) BANKED;

#if SILMA_STUDY
/**
 * svc_disp_setting() - debug: one setting of svc_disp_values() alone, before the store is loaded
 * @id: SV_CONTRAST, SV_COLOUR, SV_SHARPNESS or SV_GAIN_RED .. SV_GAMMA
 * @v: its value, in its range of spec/settings/values.tsv
 *
 * For the C5 49 settings of a DEBUG image without the read arm (SL.ARM). Context: main only.
 */
void svc_disp_setting(uint8_t id, uint8_t v) BANKED;
#endif

/**
 * svc_disp_pic_sync() - one pass of the seek for the vertical blank of a changed picture setting
 *
 * Waits a few ms for the end of the active region and writes the changed settings there (range and
 * Sharpness together, Contrast and colour preset), else posts EV_SET_PICTURE again; at once after
 * CONTRAST_SEEK_PASSES passes without one. The tables of the preset sRGB go first, one part a pass;
 * while no picture shows only they are written, for the next show, which writes the settings.
 * Context: main only, EV_SET_PICTURE of the settings service.
 */
void svc_disp_pic_sync(void) BANKED;

/**
 * svc_disp_dither_set() - choose the D-dither setting (design:dither, spec/colour/dither.tsv)
 * @id: DITHER_ON (the default) or DITHER_OFF of ip/colour/colour_dither.h
 *
 * Stores the setting. Off takes effect at once in any state (a steady display CRC for the
 * proofs); on at once while the picture shows, else at the next show. Called by the debug
 * command C5 4B. Context: main only.
 *
 * Return: E_OK; E_ARG when @id is not a setting (the setting is unchanged).
 */
uint8_t svc_disp_dither_set(uint8_t id) BANKED;

/**
 * svc_disp_running() - tell whether the display runs: timing generator on and DPLL powered
 *
 * Checks (seq/backlight_on.tsv step 2). Context: main context.
 * Return: true when both hold.
 */
bool svc_disp_running(void);

/**
 * svc_disp_sync_clocks() - the frame-sync delay the display path wrote for the picture on screen
 *
 * Return: display V sync after input V sync in input pixel clocks, as scaler_sync_delay() got it
 * on the last set-up that succeeded; 0 before the first picture and after EV_IN_LOST. Read by the
 * info page (lib/info_calc.h info_scaler_delay()). Context: main context.
 */
uint32_t svc_disp_sync_clocks(void) BANKED;

struct mode_decision;

/**
 * svc_disp_refusal() - the last decision of the mode policy, or the DP receiver's own refusal in
 * its place, for the refused card (design:refusal-card)
 *
 * Return: the decision; after a refusal its reason, unit, lim_lo and lim_hi are the refusal facts
 * (design:refusal-facts), valid until the next decision. Context: main context.
 */
const struct mode_decision XDATA *svc_disp_refusal(void) BANKED;

/**
 * svc_disp_refused() - the mode policy or the DP receiver refused the input that is there now
 *
 * Return: true from the refusal to the next timing or the loss. Context: main context.
 */
bool svc_disp_refused(void) BANKED;

/**
 * svc_disp_shown() - true while the picture shows (DS_ACTIVE)
 *
 * Context: main context, svc/svc_disp_pic.c.
 */
bool svc_disp_shown(void) BANKED;

/**
 * svc_disp_oor_card() - ask for the refused card of an input its receiver cannot measure
 *
 * For the HDMI receiver's RXS_OOR (rate or format outside the mode list): no timing and no range to
 * name, so the card's range row says `Timing` and a dash (design:refusal-card).
 *
 * Return: true = asked for; false = not now (the backlight is off, or the display path holds
 * another refusal or fault), ask again. Context: main context.
 */
bool svc_disp_oor_card(void) BANKED;

struct panel_facts;

/**
 * svc_panel_facts() - what the panel reported, for the info page "About"
 *
 * Return: the panel service's cached facts (lib/panel_facts.h): the trained link while the video
 * runs; EDID and DPCD "not read yet" (have bits clear) until the panel identification reads land
 * (BL-098). Context: main context.
 */
const struct panel_facts XDATA *svc_panel_facts(void) BANKED;

/**
 * svc_osd_run() - the OSD service (svc/svc_osd.c, spec/osd/): owner of ip/osd
 * @ev: EV_START (block off), EV_OSD_SHOW, EV_OSD_HIDE, EV_OSD_STEP, EV_OSD_SIGNAL, EV_OSD_NOSIG,
 * EV_OSD_RESET, EV_OSD_KEYWAKE, EV_OSD_UNSUPP, EV_TIMER, EV_OSD_FADE (a frame edge is due),
 * EV_OSD_RAMP (a brightness ramp: its start or a step), EV_OSD_PARK (svc_disp parked the picture
 * black: an input gap, a new plan)
 *
 * Builds the chosen page on the first show and keeps it in SRAM. Only the DEBUG command posts
 * EV_OSD_SHOW; EV_OSD_SIGNAL (svc_disp, a new lock or mode change) shows the signal card when the
 * setting "Notifications" is On (at boot OSD_CARD_DEFAULT, spec/osd/driver.tsv card_default_*);
 * EV_OSD_NOSIG (svc_hdmi, spec/power/power.md P2a) the no signal card, with the same setting;
 * EV_OSD_RESET (svc_set_reset()) its settings reset form, whatever the setting; EV_OSD_UNSUPP
 * (svc_disp, the mode policy refused a new lock or mode) the refused card, with the setting. The no
 * signal and the refused card stay until a picture or a dark panel (looked at twice a second).
 * Context: main context; BANKED: code bank 1.
 */
void svc_osd_run(uint8_t ev) BANKED;

/**
 * svc_keys_run() - the keys service (svc/svc_keys.c, spec/keys/): owner of ip/sar_adc
 * @ev: EV_START (ADC on, tables checked, first sample timer; the clock service posts it when the
 *      board reaches RUN, spec/keys/README.md), EV_TIMER (one sample)
 *
 * Context: main context; BANKED: code bank 1.
 */
void svc_keys_run(uint8_t ev) BANKED;

/**
 * svc_osd_orient() - set the panel orientation of the OSD (Amendment 3: only the OSD turns)
 * @o: 0..3 = 0, 90, 180, 270 degrees
 *
 * 90 / 270 use the chip's map remap and font library turn (bench-proven 2026-12-15, spec/osd/
 * README.md "Rotation"); a value above 3 keeps the orientation and leaves E_ARG in the service
 * state (err). Return: E_OK or E_ARG. Context: main context; BANKED: code bank 1.
 */
uint8_t svc_osd_orient(uint8_t o) BANKED;

/**
 * svc_osd_choice() - the colour preset the first page names (the row OSD_PG_LOAD_ROW)
 * @choice: choice index (spec/osd/menu.tsv menu / Colour mode)
 *
 * The next build and the end of a compact card load the name; the row's own card draws it with
 * svc_osd_redraw_value(). A built list page with another name is built again, as in
 * svc_osd_orient() (a change over DDC/CI, or a reset).
 * Return: 1 when the page is built again (in its list state), else 0. Context: main context;
 * code bank 1, called by the firmware menu in bank 4 (svc/svc_menu.c).
 */
uint8_t svc_osd_choice(uint8_t choice) BANKED;

/**
 * svc_osd_page() - choose the page of the OSD (a menu page or a card)
 * @p: OSD_PG_PAGE_* of ip/osd/osd_tiles.h
 *
 * A built page set is built again: hidden at the next show; shown as a fade-through (the old page
 * fades out with its id kept, the new page builds with the overlay off and fades in;
 * spec/osd/README.md "Fade-through"). A page the stream does not hold keeps the page and leaves
 * E_ARG in the service state (err).
 * Return: E_OK or E_ARG. Context: main context; BANKED: code bank 1.
 */
uint8_t svc_osd_page(uint8_t p) BANKED;

/**
 * svc_osd_at_rest() - nothing shown, wanted or fading, and no build or page step running
 *
 * Context: main context; BANKED: code bank 1.
 * Return: true = the OSD writes nothing until its next request.
 */
bool svc_osd_at_rest(void) BANKED;

#if CHIP_SLEEP_DISPLAY
/**
 * svc_osd_lost() - the OSD's memories and registers are gone with their power group
 *
 * The next page is built and uploaded from the start; what the service knows of cards and of the
 * menu stays. Context: main, with the OSD at rest (svc_osd_at_rest()); BANKED as its neighbours.
 */
void svc_osd_lost(void) BANKED;
#endif

/**
 * svc_osd_prebuild() - have a menu page ready before it is asked for
 * @p: OSD_PG_PAGE_* the menu opens with
 *
 * Builds @p hidden when the OSD shows nothing and the last built page was a card's (or none was
 * built yet), so the menu appears at the key press, not a tile upload later (spec/osd/README.md
 * "Menu page ready"). Called at every key sample with the menu closed; one try per page set that
 * was thrown away.
 * Context: main context; code bank 1, called by the firmware menu in bank 4 (svc/svc_menu.c).
 */
void svc_osd_prebuild(uint8_t p) BANKED;

/**
 * svc_osd_redraw_value() - show another value of a range item of the built page (slider + number)
 * @row: menu row number of the item (title = 0, spec/osd/menu.tsv order)
 * @value: the value in the item's unit (spec/menu/values.tsv)
 *
 * Rewrites only the map cells that change; the result also stays in the service state (err). A
 * running page fade goes on (USER Amendment 17 ends a fade on a key press only): a caller that
 * answers a key calls svc_osd_key() first.
 * Return: E_OK, E_ORDER before the page is built, E_ARG for an unknown row or a value off the grid.
 * Context: main context; code bank 1, called by the firmware menu in bank 4 (svc/svc_menu.c).
 */
uint8_t svc_osd_redraw_value(uint8_t row, uint8_t value) BANKED;

/* @on of svc_osd_redraw_edit(): list page, value-edit state, compact card (USER Amendment 15) */
enum svc_osd_edit_mode {
	SVC_OSD_EDIT_OFF,
	SVC_OSD_EDIT_ON,
	SVC_OSD_EDIT_COMPACT,
	SVC_OSD_EDIT_MODES, /* count: the debug command's argument range */
};

/**
 * svc_osd_redraw_edit() - put a range item of the built page into value-edit state or back
 * @row: menu row number of the item (title 0; first page: Brightness 1)
 * @on: enum svc_osd_edit_mode as a byte (the debug argument): 0 = the list page, 1 = value-edit
 *       state in place, 2 = the compact one-row card of a picture item at the quick-card position
 *
 * The state change plays in bounded steps; value changes are refused (E_ORDER) until it ends.
 * Return: E_OK, E_ORDER before the page is built, while a change plays or for the list state of
 * another row while a compact card is up, E_ARG for a row without an edit record (ip/osd
 * osd_page_edit()) or with the compact bit OSD_PG_ROW_COMPACT (the service sets it). A running page
 * fade goes on (svc_osd_redraw_value()).
 * Context: main context; code bank 1, called by the firmware menu in bank 4 (svc/svc_menu.c).
 */
uint8_t svc_osd_redraw_edit(uint8_t row, uint8_t on) BANKED;

/**
 * svc_osd_select() - the menu cursor: show menu row @row of the built page selected
 * @row: menu row number of the item (title 0; spec/osd/menu.tsv order)
 *
 * The row is kept: a build of the page (an orientation change) selects it during the engine wait,
 * before the page appears, and the end of a value-edit or compact list (which draw the built
 * selection) selects it again before a fade-through fades in; a new page (svc_osd_page) opens with
 * its built row. On a built page a cursor move: the rows made ready in this call, the lists in the
 * next step, map words and the pill window written in one go after a display enable stop (hidden:
 * in the next step); a row asked during a move follows when it ends (spec/osd/README.md "Cursor
 * move").
 * Return: E_OK (also when kept for the end of a build, state change or move), E_ARG for a row
 * without a select record of the page (spec/osd/README.md "Select records"); the row is then
 * forgotten.
 * Context: main context; code bank 1, called by the firmware menu in bank 4 (svc/svc_menu.c).
 */
uint8_t svc_osd_select(uint8_t row) BANKED;

/**
 * svc_osd_press() - the pill of the shown page lights up while a key is down that acts at its
 * release: the answer to the press itself (spec/osd/README.md "Pressed row")
 * @on: 1 = the key is down, 0 = not, or its long event came; every key sample
 *
 * Written at the next frame edge. Context: main.
 */
void svc_osd_press(uint8_t on) BANKED;

/**
 * svc_osd_key() - a key press reached the menu: a running page fade goes to its end state
 *
 * USER Amendment 17 (no queued animations). The firmware menu calls it for every key event, so
 * its redraws can use the svc_osd_redraw_*() verbs.
 * Context: main context; code bank 1, called by the firmware menu in bank 4 (svc/svc_menu.c).
 */
void svc_osd_key(void) BANKED;

/**
 * svc_osd_blend() - how much of the video shows through the panel-colour windows
 * @how: SVC_OSD_BLEND_*, the stored value osd_blend; any other value = off
 *
 * A built page switches at once (registers only), else the next build uses it. The caller saves the
 * setting (svc_set_put(), as for svc_osd_place()).
 * Context: main context; BANKED: code bank 1.
 */
void svc_osd_blend(uint8_t how) BANKED;
#define SVC_OSD_BLEND_OFF  0u /* spec/settings/values.tsv osd_blend, opaque */
#define SVC_OSD_BLEND_HIGH 1u /* OSD_BLEND_LEVEL, the default */
#define SVC_OSD_BLEND_LOW  2u /* OSD_BLEND_LEVEL_LOW */

/**
 * svc_osd_sram_read() - debug: read OSD SRAM words from @word into the read-back buffer
 * @word: first SRAM word (osd_sram_read(); OF-OSD-READBACK)
 *
 * Only on a built page; DEBUG builds only. Context: main context; BANKED: code bank 1.
 */
void svc_osd_sram_read(uint16_t word) BANKED;

/**
 * svc_osd_dbg_poke() - debug: OSD poke step @op (osd_dbg_poke()) with @a, @b
 * @op: 0 pointer, 1 stage, 2 write, 3 register poke (OSD_WREG), 4 colour entry (OSD_WLUT),
 *      5 blend level and what (OSD_WLEVEL), SVC_OSD_POKE_FADE_MS the fade step time @a ms
 *      (OSD_FADE_MS; 0 = the style's, any phase)
 * @a: first argument byte
 * @b: second argument byte
 *
 * Only on a built page (but the fade step time); DEBUG builds only. Context: main context;
 * BANKED: code bank 1.
 */
void svc_osd_dbg_poke(uint8_t op, uint8_t a, uint8_t b) BANKED;
#define SVC_OSD_POKE_FADE_MS 6u /* OSD_FADE_MS - OSD_WPTR */

/**
 * svc_osd_dbg_place() - debug: the OSD position preset, saved as the menu row Position saves it
 * @p: see svc_osd_place()
 *
 * DEBUG builds only. Context: main context; BANKED: code bank 1.
 */
void svc_osd_dbg_place(uint8_t p) BANKED;

/**
 * svc_osd_dbg_blend() - debug: the blend, saved as the menu row Transparency saves it
 * @how: see svc_osd_blend(); a value above SVC_OSD_BLEND_LOW is not saved
 *
 * DEBUG builds only. Context: main context; BANKED: code bank 1.
 */
void svc_osd_dbg_blend(uint8_t how) BANKED;

/**
 * svc_osd_place() - set the OSD position preset (spec/osd/STYLE.md "Position", Amendment 9)
 * @p: 0..OSD_PG_PLACES - 1 = top-left, top, top-right, left, centre, right, bottom-left, bottom,
 *     bottom-right in the viewer frame (they follow the orientation)
 *
 * A shown menu page fades out, moves and fades in (position registers only, ip/osd osd_page_move),
 * a hidden one moves at once; otherwise the next build uses it. The cards keep their own preset
 * (OSD_PG_PLACE_QUICK). The caller saves the setting. Context: main context; BANKED: code bank 1.
 * Return: E_OK, E_ARG for a preset out of range (also kept in the service state).
 */
uint8_t svc_osd_place(uint8_t p) BANKED;

/**
 * svc_osd_shift() - the OSD goes down with the display timing (ip/osd/osd.h osd_shift())
 * @lines: the plan's dv_shift
 *
 * For svc_disp, together with the timing. Context: main context; BANKED: code bank 1.
 */
void svc_osd_shift(uint8_t lines) BANKED;

/**
 * svc_osd_quick() - one quick-adjust step with the menu closed (Amendment 8: quick card)
 * @up: true one step up, false one step down (clamped to the value range)
 *
 * Shows the quick card (page OSD_PG_PAGE_QUICK, built first if needed), steps its brightness value
 * and restarts the auto-hide time KEY_QUICK_HIDE_MS (spec/keys/timing.tsv quick_hide); the card
 * hides itself after it. A card that is not built yet (another page was built last) shows only
 * after one build wait of the engine timer. Callers: the keys service (UP / DOWN with the menu
 * closed) and the DEBUG command. The backlight does not follow yet (the PWM is a DEBUG-image
 * feature, hal/bl_pwm.h). Context: main context; BANKED: code bank 1. Return: E_OK,
 * E_ORDER while a menu page is shown (also kept in the service state).
 */
uint8_t svc_osd_quick(bool up) BANKED;

/**
 * svc_osd_quick_show() - the quick card at the brightness of svc_osd_bright() (Amendment 8)
 *
 * Shows the quick card (built first if needed) or redraws its value, and restarts its auto-hide
 * time KEY_QUICK_HIDE_MS. Caller: the firmware menu in its quick state (svc/svc_menu.c).
 * Return: E_OK, E_ORDER while a menu page is shown (also kept in the service state).
 * Context: main context; BANKED: code bank 1.
 */
uint8_t svc_osd_quick_show(void) BANKED;

/**
 * svc_osd_quick_end() - hide the quick card now (BACK, or the menu's quick idle time); nothing
 * else hides with it
 *
 * Context: main context; BANKED: code bank 1.
 */
void svc_osd_quick_end(void) BANKED;

/**
 * svc_osd_start() - a card of the first start (svc/svc_start.c)
 * @p: its page OSD_PG_PAGE_START1..3, 0: the shown one goes, unless something else took its place
 *
 * It has no time of its own; the events of other cards leave it alone, the menu and the quick card
 * take its place.
 * Context: main context; BANKED: code bank 1.
 */
void svc_osd_start(uint8_t p) BANKED;

/**
 * svc_osd_bright() - the brightness value the quick card shows
 * @v: in the Brightness unit (spec/menu/values.tsv), brought to the nearest grid step
 *
 * A shown quick card shows it at once. The backlight follows through svc_bl_brightness().
 * Context: main context; BANKED: code bank 1.
 */
void svc_osd_bright(uint8_t v) BANKED;

/**
 * svc_osd_card() - the setting "Notifications" and its choice On + delay (spec/osd/menu.tsv page
 * settings)
 * @how: SVC_OSD_CARD_*, the choice index of the row: no cards of the signal, or the signal card
 *       after a new lock or mode change, without or with its scaler delay row
 *
 * The next card takes them; a shown card keeps its look until it hides.
 * Context: main context; BANKED: code bank 1.
 */
#define SVC_OSD_CARD_OFF   0u
#define SVC_OSD_CARD_ON    1u
#define SVC_OSD_CARD_DELAY 2u /* the order of the row's choices */
void svc_osd_card(uint8_t how) BANKED;

/**
 * svc_menu_start() - the firmware menu (svc/svc_menu.c, spec/keys/README.md "Menu in the
 * firmware"): the board's page table, start values and quick row
 *
 * Called by the keys service at its EV_START. Context: main context; BANKED: code bank 1.
 */
void svc_menu_start(void) BANKED;

/**
 * svc_menu_key() - one logical key event (KEV_* with KEV_REPEAT) to the menu
 * @ev: the event of lib/key_event
 *
 * Context: main context (the keys service's sample); BANKED: code bank 1.
 */
void svc_menu_key(uint8_t ev) BANKED;

/**
 * svc_menu_early() - whether a press may act before its release (key_event_early())
 *
 * Context: main.
 * Return: KEY_EARLY_ALL with the menu closed (neither a page nor the quick card is up),
 * KEY_EARLY_BACK on a row that goes back or closes, as a held press does, else KEY_EARLY_NO.
 */
uint8_t svc_menu_early(void) BANKED;

/**
 * svc_menu_draws() - whether the page the menu shows still waits for a value or a state change
 *
 * Context: main.
 * Return: nonzero while it does: a new page waits with its text for them (svc_osd).
 */
uint8_t svc_menu_draws(void) BANKED;

/**
 * svc_menu_tick() - the menu's time at every key sample: idle close, quick card hide, and the
 * OSD drawing that waited for a built page
 * @now_ms: k_now16()
 *
 * Context: main context (the keys service's sample); BANKED: code bank 1.
 */
void svc_menu_tick(uint16_t now_ms) BANKED;

/**
 * svc_menu_values() - the menu takes the settings store's values (svc_set_get())
 *
 * At the store's load and at a DDC/CI change (EV_OSD_VALUES, svc_osd values_take()), and once
 * after svc_menu_start() (the same event): every value slot with a store row takes the store value;
 * a changed one goes to its consumer (never back to the store: a DDC/CI value is not saved,
 * BLD.DDC) and the shown page draws it at the next key sample (svc_menu_tick()). A consumer's
 * refusal keeps the old menu value (the store keeps its own; the next call tries again).
 *
 * Context: main context; code bank 1, called from bank 1 only (svc/svc_osd.c): not BANKED.
 */
void svc_menu_values(void) BANKED;

/**
 * svc_disp_dvs_clear() - clear the display V sync start event (seq/link_monitor.tsv step 9)
 *
 * Context: main context.
 */
void svc_disp_dvs_clear(void);

/**
 * svc_disp_dvs_seen() - tell whether a display V sync started since svc_disp_dvs_clear()
 *
 * Context: main context.
 * Return: true when the event is set.
 */
bool svc_disp_dvs_seen(void);

/**
 * svc_disp_crc_read() - copy the six bytes of the display CRC, high byte first
 * (seq/link_monitor.tsv step 12)
 * @out6: six bytes of XDATA for the result
 *
 * Context: main context.
 * Return: E_OK, or the E_* code of the scaler (then @out6 is not valid).
 */
uint8_t svc_disp_crc_read(uint8_t XDATA *out6);

/**
 * svc_disp_background() - set the background colour (DEBUG panel command)
 * @r: red, the upper 8 of 10 bits
 * @g: green, the upper 8 of 10 bits
 * @b: blue, the upper 8 of 10 bits
 *
 * Context: main context.
 */
void svc_disp_background(uint8_t r, uint8_t g, uint8_t b);

/**
 * svc_disp_error() - E_* code of the last boot clock part (EV_DISP_BOOT_CLOCK)
 *
 * Context: main context, after the EV_STEP answer.
 * Return: E_OK, or E_ARG when the DPLL had no code for the panel clock (DCLK gate down).
 */
uint8_t svc_disp_error(void);

/**
 * svc_clk_set_holdoff() - hold the clock service back before the first event
 * @on: 1 = hold off
 *
 * Context: boot (kernel/init.c).
 */
void svc_clk_set_holdoff(uint8_t on);
/*
 * boot holdoff (recovery rule R5): DEBUG builds (svc/svc_dbg.c) wait 2 s after a cold boot
 * before the clock work; release starts the clock work at once
 */
#if SILMA_DEBUG
void svc_dbg_boot_holdoff(void) BANKED;
/**
 * svc_colour_dbg() - debug: colour stage proof operation @op with @v (C5 49, design:colour)
 * @op: COLOUR_OFF .. COLOUR_MAX of spec/debug_cmds.tsv (DBG_COLOUR_*)
 * @v: channel (COLOUR_INVERT_CH), the code byte (COLOUR_GAIN, COLOUR_OFFSET), the form
 * (COLOUR_PROBE), background forced 1 / released 0 (COLOUR_BG), the curve (COLOUR_CURVE,
 * COLOUR_HDR, COLOUR_HDR_LIN) or the input gamma table + 1, 0 = off (COLOUR_IG)
 *
 * DEBUG builds only. Context: main context; BANKED: code bank 6.
 */
void svc_colour_dbg(uint8_t op, uint8_t v) BANKED;
/**
 * svc_colour_sync() - debug: the colour stage writes C5 49 left for the vertical blank (BL-255)
 *
 * EV_COLOUR_SYNC of the debug service: one bounded wait for the display enable stop, the writes
 * after it (or at once when no stop came for a while), the event again while a write is left.
 * DEBUG builds only. Context: main context; BANKED: code bank 6.
 */
void svc_colour_sync(void) BANKED;
#else
/**
 * svc_dbg_run() - release hook: no debug service, the event is dropped
 * @ev: the kernel event (unused)
 *
 * Context: main context (kernel/sched.c).
 */
inline void svc_dbg_run(uint8_t ev)
{
	(void)ev;
}

/**
 * svc_dbg_boot_holdoff() - release hook: no boot holdoff, the clock work starts at once
 *
 * Context: main context, before the first event (kernel/init.c).
 */
inline void svc_dbg_boot_holdoff(void)
{
	svc_clk_set_holdoff(0u);
}
#endif
/* the LAB block D8C0-D8FF (spec/edp/lab.md): LAB builds link svc/svc_lab.c; release no-op */
#if SILMA_LAB
void svc_lab_blk_init(void);
#else
/**
 * svc_lab_blk_init() - release hook: no LAB block
 *
 * Context: boot (kernel/init.c), before phase 05.
 */
inline void svc_lab_blk_init(void)
{
}
#endif
/*
 * the inputs beside HDMI and the input service that shares the display path between them
 * (svc/svc_input.c): DP builds (make DP=1) link svc/svc_dp.c (spec/dp/README.md), images with the
 * analog input (VGA=1) svc/svc_vga.c, both with svc/svc_input.c; other builds keep svc_hdmi ->
 * svc_disp direct (the macros below fold to the same code)
 */
/*
 * svc_input_hdmi_path results (spec/dp/README.md "Input select"): HDMI = the receive path
 * is the HDMI receiver's, also at its last look; DP = the DP input holds it (the measure and the
 * watch would see the DP stream); BACK = the HDMI receiver's again after it was the DP input's,
 * and the display feed moved meanwhile (a new plan, or the HDMI input not shown): look again;
 * KEEP = the same, but the HDMI input stayed shown without a new plan (a parked picture returns
 * by the glitch class); ANEW = the analog input had the capture input meanwhile: measure anew
 */
#define SVC_PATH_HDMI 0u
#define SVC_PATH_DP   1u
#define SVC_PATH_BACK 2u
#define SVC_PATH_KEEP 3u
#define SVC_PATH_ANEW 4u
/*
 * results of svc_input_named(): the input the OSD's Input lines name, as the
 * choice index of the DP stream's input names (svc/svc_input.c checks them against
 * OSD_PG_INPUT_*, tools/gen_osd_page.py input_name_defs)
 */
#define SVC_NAMED_HDMI 0u
#define SVC_NAMED_DP   1u
/* the analog input's place in sv_input_source_code, behind every other input */
#if SILMA_DP
#define SVC_NAMED_VGA 2u
#else
#define SVC_NAMED_VGA 1u
#endif
/* input select of svc_input_select (spec/dp/README.md "Input select") */
#define SVC_INPUT_AUTO 0u /* the input that reached an accepted description last (default) */
#define SVC_INPUT_HDMI 1u /* the HDMI input only */
#if SILMA_VGA_IN && !SILMA_DP
#define SVC_INPUT_VGA 2u /* the analog input only, the place of its name in the menu */
#define SVC_INPUT_DP  3u /* no such input here, never asked for */
#else
#define SVC_INPUT_DP  2u /* the DP input only */
#define SVC_INPUT_VGA 3u /* the analog input only (images with VGA=1), behind the DP input */
#endif
/*
 * the input beside HDMI has these two codes whatever it is, the place of its name in the menu's
 * lists: a second HDMI connector in the images that have one
 */
#define SVC_NAMED_HDMI2 SVC_NAMED_DP
#define SVC_INPUT_HDMI2 SVC_INPUT_DP
#if SILMA_DP
void svc_dp_pass(void) BANKED;
void svc_dp_rx_up(void) BANKED;
#if SILMA_DEBUG
void svc_dp_rx_off(void) BANKED;
#else
#define svc_dp_rx_off() ((void)0) /* only the debug slave's peek gate needs it */
#endif
void svc_dp_replug(void) BANKED; /* images with the audio output */
#if SILMA_HDR_IN
void svc_dp_hdr(uint8_t st) BANKED;
#else
#define svc_dp_hdr(st) ((void)(st))
#endif
void svc_dp_long(void) BANKED;
uint8_t svc_dp_idle(void) BANKED;
uint8_t svc_dp_trains(void) BANKED;
struct mode_decision;
void svc_dp_refusal(struct mode_decision XDATA *d) BANKED;
/*
 * 1 once a pass has seen nothing attached to the USB-C port until one sees a source, and while the
 * DP input stays off: no DP source waits for an answer (the kernel's idle, design:idle). Written by
 * svc/svc_dp.c only; main context
 */
extern uint8_t XDATA svc_dp_away;
void svc_input_dp(uint8_t ev) BANKED;
uint8_t svc_input_dp_refused(void) BANKED;
void svc_input_dp_plug(void) BANKED;
void svc_input_dp_quiet(void) BANKED;
uint8_t svc_input_dp_retrain(void) BANKED;
void svc_input_dp_deaf(void) BANKED;
#else
/*
 * svc_dp_away - build without the DP receiver: never a DP source that waits (a constant, so the
 * kernel's test of it compiles to nothing)
 */
#define svc_dp_away 1u

/**
 * svc_dp_pass() - build without the DP receiver: nothing to do
 *
 * Context: main (the kernel's pass).
 */
inline void svc_dp_pass(void)
{
}

/**
 * svc_dp_long() - build without the DP receiver: no source to hold
 *
 * Context: main.
 */
inline void svc_dp_long(void)
{
}

/**
 * svc_dp_rx_up() - build without the DP receiver: nobody waits for the HDMI receiver's init
 *
 * Context: main.
 */
inline void svc_dp_rx_up(void)
{
}

/**
 * svc_dp_rx_off() - build without the DP receiver: no peek gate to close
 *
 * Context: main.
 */
inline void svc_dp_rx_off(void)
{
}
#endif

/* the menu page of the analog input (spec/osd/menu_vga.tsv): its value rows in their order */
#define SVC_VGA_ROW_AUTO   0u                        /* the action rows first */
#define SVC_VGA_ROW_COLOUR (SVC_VGA_ROW_AUTO + 1u)   /* the levels */
#define SVC_VGA_ROW_H      (SVC_VGA_ROW_COLOUR + 1u) /* left and right */
#define SVC_VGA_ROW_V      (SVC_VGA_ROW_H + 1u)      /* up and down */
#define SVC_VGA_ROW_CLOCK  (SVC_VGA_ROW_V + 1u)      /* samples of a line */
#define SVC_VGA_ROW_PHASE  (SVC_VGA_ROW_CLOCK + 1u)  /* when a pixel is sampled */
#define SVC_VGA_ROWS       (SVC_VGA_ROW_PHASE + 1u)  /* as many */

#if SILMA_VGA_IN
/*
 * the analog input (spec/vga/README.md, in the emulator only so far), svc/svc_vga.c: its pass, and
 * the power of the input group, which it shares with the HDMI receiver
 */
void svc_vga_pass(void) BANKED;
void svc_vga_rx_up(void) BANKED;
void svc_vga_rx_off(void) BANKED;
/*
 * 1 while no source sends syncs: the HDMI receiver may sleep with the input group (power.md P9)
 * and the kernel idles. Written by svc/svc_vga.c only; main context
 */
extern uint8_t XDATA svc_vga_away;
struct mode_decision;
void svc_vga_refusal(struct mode_decision XDATA *d) BANKED;
uint8_t svc_vga_get(uint8_t code) BANKED;
uint8_t svc_vga_max(uint8_t code) BANKED;
void svc_vga_put(uint8_t code, uint8_t v) BANKED;
uint8_t svc_vga_page(void) BANKED;
uint8_t svc_vga_row(uint8_t row) BANKED;
uint8_t svc_vga_row_put(uint8_t row, uint8_t v) BANKED;
void svc_input_vga(uint8_t ev) BANKED;
void svc_input_vga_refused(void) BANKED;
void svc_input_vga_pass(void) BANKED;
void svc_input_vga_start(void) BANKED;
#else
/* build without the analog input: nothing to do, and no source that waits */
#define svc_vga_pass()   ((void)0)
#define svc_vga_rx_up()  ((void)0)
#define svc_vga_rx_off() ((void)0)
#define svc_vga_away     1u
#endif

/* neither input beside HDMI has a source: the chip may sleep between two looks */
#define SVC_INPUTS_AWAY (svc_dp_away != 0u && svc_vga_away != 0u)

#if SILMA_DP || SILMA_VGA_IN
/* the input service, svc/svc_input.c */
void svc_input_hdmi(uint8_t ev) BANKED;
void svc_input_hdmi_idle(uint8_t err) BANKED;
uint8_t svc_input_hdmi_free(void) BANKED;
uint8_t svc_input_hdmi_still(uint16_t held) BANKED;
uint8_t svc_input_refused(struct mode_decision XDATA *d) BANKED;
uint8_t svc_input_glitch_old(void) BANKED;
void svc_input_armed(void) BANKED;
uint8_t svc_input_nosig(uint16_t XDATA *t_nosig) BANKED;
uint8_t svc_input_nopic(void) BANKED;
uint8_t svc_input_hdmi_counts(void) BANKED;
uint8_t svc_input_hdmi_path(void) BANKED;
uint8_t svc_input_hdmi_park(void) BANKED;
void svc_input_select(uint8_t sel) BANKED;
uint8_t svc_input_asked(void) BANKED;
uint8_t svc_input_named(void) BANKED;
void svc_input_pass(void) BANKED;
/* the HDMI receiver's power look asked by the input service (EV_IN_PWR) */
#define svc_input_pwr_look(ev) ((ev) == EV_IN_PWR)
#else
/*
 * svc_input_hdmi() - build without the DP receiver: the HDMI receiver's event goes to the display
 * path directly
 */
#define svc_input_hdmi(ev)         k_post(SVC_DISP, (ev))

/* svc_input_hdmi_idle() - build without the DP receiver: no receive path to give (nothing) */
#define svc_input_hdmi_idle(err)   ((void)(err))

/* svc_input_hdmi_free() - build without the DP receiver: the path has no clock of its own */
#define svc_input_hdmi_free()      0u

/* svc_input_hdmi_still() - build without the DP receiver: never asked (no such clock) */
#define svc_input_hdmi_still(held) ((void)(held), 0u)

/* svc_input_armed() - build without the DP receiver: EV_DISP_ARMED to the HDMI receiver */
#define svc_input_armed()          k_post(SVC_HDMI, EV_DISP_ARMED)

/*
 * svc_input_glitch_old() - build without the DP receiver: every glitch is the HDMI receiver's (a
 * constant, so the display service's test of it compiles to nothing)
 */
#define svc_input_glitch_old()     0u

/*
 * svc_input_refused() - build without the DP receiver: the mode policy alone refuses an input
 * (compiles to nothing)
 */
#define svc_input_refused(d)       ((void)(d), 0u)

/*
 * svc_input_nosig() - build without the DP receiver: never a DP input shown, the no-signal origin
 * untouched (a constant, so the HDMI receiver's test of it compiles to nothing)
 */
#define svc_input_nosig(t_nosig)   ((void)(t_nosig), 0u)

/* svc_input_nopic() - build without the DP receiver: no select to leave (compiles to nothing) */
#define svc_input_nopic()          0u

/*
 * svc_input_hdmi_counts() - build without the DP receiver: the HDMI input is the only one, always
 * counted (a constant, so the HDMI receiver's tests of it compile to nothing)
 */
#define svc_input_hdmi_counts()    1u

/*
 * svc_input_hdmi_path() - build without the DP receiver: the receive path is always the HDMI
 * receiver's (a constant, so the HDMI receiver's tests of it compile to nothing)
 */
#define svc_input_hdmi_path()      SVC_PATH_HDMI

/* svc_input_hdmi_park() - build without the DP receiver: never asked (the path is never DP) */
#define svc_input_hdmi_park()      1u

/* svc_input_pwr_look() - build without the DP receiver: never asked (compiles to nothing) */
#define svc_input_pwr_look(ev)     ((void)(ev), 0u)

#if HDMI2_IMAGE
/*
 * two HDMI connectors on one receiver service: the select, taken by svc/svc_hdmi.c at its next
 * event (EV_RX_PORT), and the name of the connector in use
 */
#define svc_input_select(sel) (svc_hdmi_sel = (sel), k_post(SVC_HDMI, EV_RX_PORT))
#define svc_input_asked()     svc_hdmi_sel
#define svc_input_named()     svc_hdmi_named
#else
/*
 * svc_input_select() - build without the DP receiver: one input, nothing to select (the menu's
 * call is a constant-false branch there: MENU_USE_INPUT_SEL = MENU_USE_ABSENT)
 */
#define svc_input_select(sel) ((void)(sel))

/*
 * svc_input_asked() - build without the DP receiver: auto, the one input (the menu's sync is a
 * constant-false branch there: MENU_USE_INPUT_SEL = MENU_USE_ABSENT)
 */
#define svc_input_asked()     SVC_INPUT_AUTO

/*
 * svc_input_named() - build without the DP receiver: the one input (the OSD's input lines are
 * constant-false branches there: OSD_PG_ROW_*_INPUT = OSD_PG_ROW_ABSENT)
 */
#define svc_input_named()     SVC_NAMED_HDMI
#endif
#endif

/* ---- M3 settings store, settings log and DDC/CI (spec/settings/README.md, spec/ddcci/README.md)
 */

/* the side a value change comes from (SL.SOURCE, BLD.DDC) */
#define SV_SRC_KEY 0u /* a key or OSD change: saved to flash after SL.DEBOUNCE */
#define SV_SRC_DDC 1u /* a DDC/CI Set VCP: live only, never saved */

/**
 * svc_set_run() - settings service: load at boot, debounced saves, tidy steps of the settings log
 * @ev: the kernel event (EV_START, EV_TIMER, EV_SET_STEP)
 *
 * Context: main context, kernel event loop; BANKED: code bank 6.
 */
void svc_set_run(uint8_t ev) BANKED;

/**
 * svc_set_get() - the live value of a setting
 * @id: SV_* of lib/settings_values.h, or an LED menu row (SV_LED_MENU below)
 *
 * Return: the value (the default before the load ends), 0 for an unknown id.
 * Context: main context; BANKED: code bank 6.
 */
uint8_t svc_set_get(uint8_t id) BANKED;

/**
 * svc_set_put() - change a setting from one side; the other sides follow
 * @id: SV_* of lib/settings_values.h
 * @v: the new value, inside its range of spec/settings/values.tsv
 * @src: SV_SRC_KEY or SV_SRC_DDC
 *
 * The value takes effect at once (brightness: svc_bl_brightness(), LED settings:
 * svc_led_values(), audio: svc_audio_values(), CEC: svc_cec_setting()). A DDC/CI change tells the
 * OSD (EV_OSD_VALUES); a key change of a saved value starts the save debounce. Also the LED menu
 * rows (SV_LED_MENU below). Return: E_OK, E_ARG for an unknown id, a value out of range or an
 * unknown source, E_BUSY before the load at boot ends (the log's values would replace this one).
 * Context: main context; BANKED: code bank 6.
 */
uint8_t svc_set_put(uint8_t id, uint8_t v, uint8_t src) BANKED;

/**
 * svc_set_vga() - what the analog input keeps has changed: it is saved like a key change
 *
 * Only in images with that input; rule SL.VGA of spec/settings/README.md. Nothing before the load
 * at boot. Context: main context; BANKED: code bank 6.
 */
void svc_set_vga(void) BANKED;

/**
 * svc_set_reset() - every setting back to its default (spec/settings/README.md SL.RESET)
 *
 * The defaults of spec/settings/values.tsv become the live values and go to their consumers like
 * a load; the image is saved at once (no debounce) when it differs from the image saved last.
 * Return: E_OK, E_BUSY before the load at boot ends (ask again later).
 * Context: main context; BANKED: code bank 6.
 */
uint8_t svc_set_reset(void) BANKED;

/**
 * svc_set_defaults() - the values of a group of settings back to their defaults, as key changes
 * @from: first id, SV_* below SV_COUNT and not SV_BRIGHTNESS (the backlight follows svc_set_put())
 * @to: last id
 *
 * For the reset rows of the menu pages. Return: E_OK, or the refusal of the last one (E_BUSY
 * before the load at boot ends). Context: main context; BANKED: code bank 6.
 */
uint8_t svc_set_defaults(uint8_t from, uint8_t to) BANKED;

/**
 * svc_set_flush() - save now what still waits for its debounce, before a wanted reset
 *
 * Only in images with the updater (SILMA_UPD, rule SL.FLUSH of spec/settings/README.md). Asked
 * again every tick until it says 0: the save goes on in the service's own steps meanwhile.
 * Return: 1 = a save or another flash step is not over, 0 = nothing left to save (or the saves
 * have failed too often). Context: main context; BANKED: code bank 6.
 */
uint8_t svc_set_flush(void) BANKED;

/*
 * the audio settings (spec/audio/README.md S10): images with the audio output link
 * svc/svc_audio_set.c, the others keep the values in the store and get empty hooks
 */
#define AUD_SET_ON 2u /* spec/settings/values.tsv audio: On; every other value is Off */
#if SILMA_AUDIO_OUT
/**
 * svc_audio_values() - Audio On / Off, Volume, Audio mute and HDR from the settings store
 * @live: the live values of the store by SV_* index, each in its range of
 *        spec/settings/values.tsv
 *
 * On: the EDID with audio (the source reads it after a hot-plug pulse) and the output up with the
 * volume and the mute; Off: neither. HDR On: the EDID with the HDR blocks (design:hdr); variable
 * refresh On: with its block (design:vrr). The same values again: nothing done. Context: main only;
 * BANKED: code bank 5.
 */
void svc_audio_values(const uint8_t XDATA *live) BANKED;

/**
 * svc_set_writing() - the settings store reads, programs or erases the flash
 *
 * Context: main context; BANKED: code bank 6.
 * Return: 1 = yes, 0 = idle (a save may still wait for its time)
 */
uint8_t svc_set_writing(void) BANKED;

/**
 * svc_audio_ev() - audio service: one step of the served EDID and of the audio output
 * @ev: the kernel event (EV_TIMER, started by the setting Audio or C5 48)
 *
 * Context: main context, kernel event loop; BANKED: HICODE, where the display and receiver
 * queries and the hot-plug verb are.
 */
void svc_audio_ev(uint8_t ev) BANKED;
/*
 * SV_VOLUME, SV_AUDIO_MUTE, SV_AUDIO; SV_VRR, SV_FREESYNC and SV_HDR too: they change the served
 * EDID
 */
#define SVC_AUDIO_SETTING(id) (((id) >= SV_VOLUME && (id) <= SV_FREESYNC) || (id) == SV_HDR)
#else
#define svc_audio_values(live) ((void)(live))
#define svc_audio_ev(ev)       ((void)(ev))
#define SVC_AUDIO_SETTING(id)  0
#endif

/*
 * SVC_RX_REPLUG: variable refresh or Turn picture switched in an image that has their menu rows but
 * no audio service (the page Source with a frame memory, spec/osd/README.md): the receiver service
 * serves the EDID again and holds the hot-plug line low (EV_REPLUG, design:vrr). A host test sets
 * it for itself
 */
#ifndef SVC_RX_REPLUG
#define SVC_RX_REPLUG (SILMA_FRAMEMEM && !SILMA_AUDIO_OUT)
#endif
#if SVC_RX_REPLUG
#define SVC_REPLUG_SETTING(id) ((id) == SV_VRR || (id) == SV_FREESYNC || (id) == SV_PICTURE_TURN)
#else
#define SVC_REPLUG_SETTING(id) 0
#endif

/*
 * svc_set_get() / svc_set_put() id SV_LED_MENU + enum led_menu_field: a row of the page Status
 * lights (spec/led_menu.md "Page and rows"; no store value of its own, the store indexes end below
 * the values of a save, lib/settings_log.h). The value is the row's choice index: brightness 20 /
 * 50 / 100 % (enum led_bright), colour Green, Red, Off (enum led_choice). Put is a key change
 * whatever the source; a choice out of range is E_ARG.
 */
enum led_menu_field {
	LED_MF_BRIGHTNESS, /* of both states */
	LED_MF_NO_PICTURE,
	LED_MF_PICTURE,
	LED_MF_COUNT
};

enum led_bright {
	LED_BR_20,
	LED_BR_50,
	LED_BR_100,
	LED_BR_COUNT
};

enum led_choice {
	LED_CH_GREEN,
	LED_CH_RED,
	LED_CH_OFF,
	LED_CH_COUNT
};

#define SV_LED_MENU SLOG_VALUES
/*
 * Read-arm steps of the DEBUG hook (spec/settings/README.md DB65, rule SL.ARM; numbering):
 * 1 flash status read, 2 load, 3 the DDC/CI share of slave 0 starts (spec/ddcci/README.md "when
 * on"; slave 1 is never written: m3-3i 2026-12-16)
 */
#define SET_ARM_STATUS 1u
#define SET_ARM_LOAD   2u
#define SET_ARM_STEPS  3u /* the last step: the share starts */
#if SILMA_DEBUG
/**
 * svc_set_cut_poll() - the DEBUG power-cut hook of bench B3.2 (spec/settings/README.md "Power-cut
 * hook"): the arm bytes (rule SL.ARM: the read arm starts the flash status read and the load, the
 * write arm lets the log erase and program) and a trigger byte poked at X_SET_CUT that starts a
 * slow save of a known image
 *
 * Return: the read-arm steps taken so far, 0-SET_ARM_STEPS (at most one more per call); the
 * caller starts the DDC/CI share when SET_ARM_STEPS is reached.
 * Context: main context (the DDC/CI poll tick); BANKED: code bank 6.
 */
uint8_t svc_set_cut_poll(void) BANKED;
#else
#define svc_set_cut_poll() SET_ARM_STEPS
#endif

/**
 * svc_ddcci_run() - DDC/CI service: shares slave 0 between 0x35 and 0x37 by turns, polls it in
 * the DDC/CI turn and answers MCCS requests
 * @ev: the kernel event (EV_START, EV_TIMER, EV_HOST)
 *
 * Context: main context, kernel event loop; BANKED: code bank 6.
 */
void svc_ddcci_run(uint8_t ev) BANKED;

/*
 * svc_ddcci_pass() - a message at 0x37 is served in the pass that finds it, not at the next poll
 *
 * The slave has one buffer: the next write empties it (spec/ddcci/README.md "Fast messages").
 * Context: main context, the kernel's pass; the caller includes ip/dbgslave/dbgslave_ci.h.
 */
#define svc_ddcci_pass()                            \
	do {                                        \
		if (DBGSLAVE_CI_NEWS())             \
			k_post(SVC_DDCCI, EV_HOST); \
	} while (0)

#endif /* SILMA_SVC_H */
