// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DDC/CI service (spec/ddcci/README.md): shares slave 0 between the debug protocol (0x35, mode
 * DBG, the default) and DDC/CI (0x37, mode CI) by turns ("Silma's share rule"); in CI it polls the
 * slave every DDCCI_POLL_MS, checks a request with lib/mccs and loads the reply; a value goes
 * through the settings store (BLD.DDC: live only, never saved). One request per handler call
 * (L6). Slave 1 is never written (m3-3i 2026-12-16: slave 1 on DDC1 silenced 0x35). Layout
 * L1b builds hand the update messages to the image's updater (svc/svc_upd.c, spec/update/
 * protocol.md), which also holds CI while its session is armed; other builds compile no updater.
 * code bank 6.
 */
#include "lib/records.h"
#include "lib/mccs.h"
#include "lib/settings_values.h"
#include "ip/colour/colour_presets.h" /* COLOUR_TEMP_INC, COLOUR_PRESETS */
#include "ip/dbgslave/dbgslave_ci.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "svc/svc.h"
#include "svc/svc_calib.h"
#include "svc/svc_mon.h"
#include "svc/svc_upd.h"
#include "svc/svc_vcp.h"

/*
 * poll period: a host waits at least 40 ms between a request and its read (DDC/CI 1.1), so
 * a 5 ms poll answers well inside it (the 50 ms reply rule of the hand-off)
 */
#define DDCCI_POLL_MS 5u
/*
 * (open fact OF-DDCCI-SHARE, spec/ddcci/README.md "Silma's share rule"): a CI window opens
 * every DDCCI_PROBE_MS and lasts DDCCI_WINDOW_MS; a host write or read at 0x37 keeps CI until
 * DDCCI_QUIET_MS after the last one. A 0x35 client must retry a NACK for longer than one window
 * (spec/ddcci/README.md "between transfers", OF-DDCCI-SHARE): d800-eio 2026-12-18, release
 * images read by a client with 2 tries 10 ms apart met a window (burst D800+12 NACKed, errno 5) in
 * every rest image run; with the retry over the window every read passed (m3-4d 2026-12-17:
 * 5-6 NACKed tries before a read)
 */
#define DDCCI_PROBE_MS  200u
#define DDCCI_WINDOW_MS 50u
#define DDCCI_QUIET_MS  500u
/* DBG time between two windows: a window starts every DDCCI_PROBE_MS while no host talks */
#define DDCCI_DBG_MS (DDCCI_PROBE_MS - DDCCI_WINDOW_MS)
/*
 * (spec/ddcci/README.md "No 0x35 host"): the times above need a 0x35 host in sight. Without
 * a 0x35 transfer for DDCCI_BENCH_TURNS windows (about 10 s), and in a release image from the boot
 * on, 0x37 has the slave: a desktop host makes one try, or all its tries within a few ms, and reads
 * no EDID first. 0x35 gets a look of DDCCI_LOOK_MS when a host knocks: SCL moved for
 * DDCCI_KNOCK_TICKS polls, never still for more than DDCCI_KNOCK_GAP of them, with no transfer at
 * 0x37 and no EDID read. The bench client's tries, 10 ms apart, are a knock after 40-50 ms; one
 * transfer to another address (HDCP, SCDC) is none. A look that no 0x35 host used is followed by
 * DDCCI_ALONE_MS at 0x37, whatever else the bus carries
 */
#define DDCCI_ALONE_MS    800u
#define DDCCI_LOOK_MS     30u
#define DDCCI_KNOCK_TICKS 8u
#define DDCCI_KNOCK_GAP   4u
#define DDCCI_BENCH_TURNS 50u
STATIC_ASSERT(DDCCI_KNOCK_TICKS - 1u > DDCCI_KNOCK_GAP, "one transfer is no knock");
/*
 * INT1 entries in the first two ticks of a DBG turn are no 0x35 host: the switch may have
 * cut a DDC/CI write, and its STOP comes then
 */
#define DDCCI_CUT_TICKS 2u
STATIC_ASSERT(DDCCI_PROBE_MS > DDCCI_WINDOW_MS, "a probe period holds its window");
/*
 * a write still open at the quiet time gets this long to send its STOP (a 16-byte write
 * takes 2 ms at 81 kHz): a write that began just before is not cut, a write that never ends
 * still is
 */
#define DDCCI_GRACE_MS 20u
/* the mode clock stops here: every limit of the share lies below it */
#define DDCCI_MS_CAP (DDCCI_ALONE_MS + DDCCI_GRACE_MS)
STATIC_ASSERT(DDCCI_ALONE_MS > DDCCI_QUIET_MS, "the longest limit but the grace");
STATIC_ASSERT(DDCCI_QUIET_MS > DDCCI_WINDOW_MS && DDCCI_QUIET_MS > DDCCI_DBG_MS,
	      "the quiet time is the longest limit with a 0x35 host in sight");
#define SHARE_DBG 0u /* slave 0 at 0x35: the debug protocol, INT1 (the boot mode) */
#define SHARE_CI  1u /* slave 0 at 0x37: DDC/CI, polled here */

STATIC_ASSERT(DBGSLAVE_CI_DEPTH >= MCCS_VCP_REPLY_SIZE, "the reply buffer takes every reply");
STATIC_ASSERT(DBGSLAVE_CI_DEPTH >= MCCS_NULL_REPLY_SIZE, "the reply buffer takes the null message");

/**
 * struct ddcci_svc - DDC/CI service state
 * @mode: SHARE_DBG or SHARE_CI
 * @held: CI: a host write or read came in this turn, or an EDID read before it (CI ends at the
 *        quiet time, not the window)
 * @t0: k_now16() at the start of this mode (CI with @held: at the last host write or read)
 * @ms: ms since @t0 at this tick, at most DDCCI_MS_CAP (@t0 trails the tick there: no wrap). The
 *      kernel tick, not a count of polls: a soft timer runs at least its time, so 5 ms polls come
 * every 5-6 ms (m3-3k share_run: 60 ms windows from a poll count)
 * @edid: DBG: a host read the EDID, its DDC/CI request is likely next (CI opens at the next tick
 *        with no 0x35 traffic)
 * @int1: the low byte of the INT1 entry count (status block ST_INT1) at the last tick
 * @i1: scratch: that byte now
 * @bench: windows left of the time after a 0x35 transfer; 0 = no 0x35 host in sight
 * @windows: CI turns opened since boot
 * @busy: switches to CI put off by an open 0x35 command or a C5 05 pause
 * @n: bytes of the last host write in dbgslave_ci_buf
 * @out: the reply, never longer than the slave's buffer (capabilities: MCCS_CAPS_CHUNK_FOR())
 * @req: the checked request
 * @reqs: requests answered or applied since boot
 * @drops: requests dropped (checksum, length, unknown opcode, too long)
 * @st: scratch: the result of the request check, the status of the timing report
 * @h: line rate (10 Hz)
 * @v: frame rate (0.01 Hz)
 * @vf: the frame rate inputs and scratch of mccs_vfreq() (vf.tot = h_total x v_total); after it
 *      vf.num is the pixel rate product of the line rate
 * @knock: CI: polls since a host began to clock the DDC with no transfer at 0x37; 0 = none
 * @still: CI: polls since SCL moved last
 * @turn: DBG: ticks of this turn, at most DDCCI_CUT_TICKS + 1
 * @unused: the last look brought no 0x35 host: the next one waits for DDCCI_ALONE_MS
 *
 * XDATA scratch fields, no locals: the DEBUG LAB link has no overlay RAM left.
 */
struct ddcci_svc {
	uint8_t mode;
	uint8_t held;
	uint16_t t0;
	uint16_t ms;
	uint8_t edid;
	uint8_t int1;
	uint8_t i1;
	uint8_t bench;
	uint16_t windows;
	uint16_t busy;
	uint8_t n;
	uint8_t out[DBGSLAVE_CI_DEPTH];
	struct mccs_req req;
	uint16_t reqs;
	uint16_t drops;
	uint8_t st;
	uint16_t h;
	uint16_t v;
	struct mccs_vf vf;
	uint8_t knock;
	uint8_t still;
	uint8_t turn;
	uint8_t unused;
};

/* fixed XDATA X_DDCCI_SVC (spec/settings/README.md "State block"): EV_START clears it first */
static struct ddcci_svc XDATA __at(X_DDCCI_SVC) ddcci;
/* the low byte of the kernel's ms at the last tick; the block above is full */
static uint8_t XDATA last_tick;
STATIC_ASSERT(sizeof(struct ddcci_svc) <= X_CALIB_SVC - X_DDCCI_SVC, "DDC/CI state fits its block");

/* crt0 does not clear the state block: every boot starts from zero */
static void state_clear(void)
{
	uint8_t i;

	for (i = 0u; i < sizeof(ddcci); i++)
		((uint8_t XDATA *)&ddcci)[i] = 0u;
}

/* the mode clock from now */
static void clock_zero(void)
{
	ddcci.t0 = k_now16();
	ddcci.ms = 0u;
}

/* the table row of a VCP code, or VCP_COUNT */
static uint8_t vcp_row(uint8_t code)
{
	uint8_t i;

	for (i = 0u; i < VCP_COUNT; i++)
		if (sv_vcp[i].code == code)
			break;
	return i;
}

/*
 * the largest value of row r. With two code lists a loop over the row keeps its address in IRAM,
 * where these images have no byte left: a function of its own. The DP images have no XDATA byte
 * left for its argument
 */
#if SILMA_AUDIO_OUT
static uint8_t vcp_max(uint8_t r)
{
	return sv_vcp[r].max;
}
#else
#define vcp_max(r) (sv_vcp[r].max)
#endif

#if SILMA_VGA_IN
/* a code of the analog input: the length of its reply, 0 when it is none or has no picture */
static uint8_t get_vga(void)
{
	ddcci.st = svc_vga_get(ddcci.req.vcp);
	if (ddcci.st == SV_NONE)
		return 0u;
	return mccs_reply_vcp(ddcci.out, ddcci.req.vcp, true, MCCS_TYPE_SET,
			      svc_vga_max(ddcci.req.vcp), ddcci.st);
}

/* true: a code of the analog input, and it is set */
static bool set_vga(void)
{
	uint8_t v = svc_vga_max(ddcci.req.vcp);

	if (v == 0u)
		return false;
	svc_vga_put(ddcci.req.vcp, (uint8_t)mccs_clamp(ddcci.req.value, v));
	return true;
}
#else
#define set_vga() false
#endif

#if SILMA_STATUS_CODES
/* a status code: the length of its reply, else 0 */
static uint8_t get_status(void)
{
	if ((uint8_t)(ddcci.req.vcp - VCP_STATUS_FIRST) >= VCP_STATUS_COUNT)
		return 0u;
	return mccs_reply_vcp(ddcci.out, ddcci.req.vcp, true, MCCS_TYPE_SET, VCP_STATUS_MAX,
			      svc_mon_get(ddcci.req.vcp));
}
#endif

static uint8_t get_vcp(void)
{
	uint8_t r = vcp_row(ddcci.req.vcp);
	uint16_t cur = 0u;

	if (SILMA_COLOUR_USER && ddcci.req.vcp == VCP_GAMMA)
		return mccs_reply_vcp(ddcci.out, VCP_GAMMA, true, MCCS_TYPE_SET, 0u,
				      svc_vcp_gamma_get(svc_set_get(SV_GAMMA)));
	if (SILMA_COLOUR_USER && ddcci.req.vcp == VCP_COLOUR_TEMPERATURE_INCREMENT)
		return mccs_reply_vcp(ddcci.out, VCP_COLOUR_TEMPERATURE_INCREMENT, true,
				      MCCS_TYPE_SET, COLOUR_TEMP_INC, COLOUR_TEMP_INC);
	if (r == VCP_COUNT) /* this image has no such code */
		return mccs_reply_vcp(ddcci.out, ddcci.req.vcp, false, MCCS_TYPE_SET, 0u, 0u);
	if (sv_vcp[r].index != SV_NONE)
		cur = svc_set_get(sv_vcp[r].index);
	else if (!SILMA_HDMI_ONLY && sv_vcp[r].code == VCP_INPUT_SOURCE)
		cur = svc_input_named(); /* the place of its code in the list */
	/* under a preset the user colours answer what it has */
	if (SV_IS_USER(sv_vcp[r].index) && svc_set_get(SV_COLOUR) != COLOUR_PRESET_USER)
		cur = svc_vcp_preset(sv_vcp[r].index, svc_set_get(SV_COLOUR));
	if (SV_VCP_LISTED(sv_vcp[r].code))
		cur = SV_VCP_CODE(sv_vcp[r].code, cur); /* the stored value is in its range */
	else if (sv_vcp[r].code == VCP_POWER_MODE)
		cur = MCCS_D6_ON; /* on while the MCU answers (report only, USER) */
	else if (sv_vcp[r].code == VCP_VCP_VERSION)
		cur = MCCS_VERSION_22;
	return mccs_reply_vcp(ddcci.out, ddcci.req.vcp, true, MCCS_TYPE_SET, sv_vcp[r].max, cur);
}

/* the codes without a row in sv_vcp[]: no image has both kinds */
#if SILMA_VGA_IN
#define get_rowless() get_vga()
#elif SILMA_STATUS_CODES
#define get_rowless() get_status()
#endif

#ifdef get_rowless
/* one of those, else one of the store */
static uint8_t get_any(void)
{
	uint8_t len = get_rowless();

	return len != 0u ? len : get_vcp();
}
#else
#define get_any() get_vcp()
#endif

#if SILMA_COLOUR_USER
/*
 * the colour codes without a row: the gamma, and the restore: the defaults of all colour values,
 * then the default preset (each default makes the user colours the preset)
 */
static void set_colour(void)
{
	uint8_t i;

	if (ddcci.req.vcp == VCP_GAMMA) {
		i = svc_vcp_gamma_choice(ddcci.req.value);
		if (i != SV_NONE)
			(void)svc_set_put(SV_GAMMA, i, SV_SRC_DDC);
	} else if (ddcci.req.vcp == VCP_RESTORE_COLOUR_DEFAULTS && ddcci.req.value != 0u) {
		for (i = SV_COLOUR_TEMP; i <= SV_GAMMA; i++)
			(void)svc_set_put(i, sv_default[i], SV_SRC_DDC);
		(void)svc_set_put(SV_COLOUR, sv_default[SV_COLOUR], SV_SRC_DDC);
	}
}
#else
#define set_colour() ((void)0)
#endif

#if !SILMA_HDMI_ONLY
/* the select of the second code in the list; the analog input has its own beside HDMI alone too */
#if SILMA_VGA_IN && !SILMA_THREE_IN
#define SEL_2ND SVC_INPUT_VGA
#else
#define SEL_2ND SVC_INPUT_DP
#endif

#if SILMA_THREE_IN
/* the third code in the list: the analog input beside the DP receiver */
static void set_input_3rd(void)
{
	if (ddcci.req.value == sv_input_source_code[SVC_NAMED_VGA])
		svc_input_select(SVC_INPUT_VGA);
}
#else
#define set_input_3rd() ((void)0)
#endif

/* VCP 0x60: the select of the menu's Input row (spec/ddcci/README.md "Input"), or nothing */
static void set_input(void)
{
	if (ddcci.req.value == sv_input_source_code[SVC_NAMED_HDMI])
		svc_input_select(SVC_INPUT_HDMI);
	else if (ddcci.req.value == sv_input_source_code[SVC_NAMED_DP])
		svc_input_select(SEL_2ND);
	else
		set_input_3rd();
}
#else
#define set_input() ((void)0)
#endif

static void set_vcp(void)
{
	uint8_t r = vcp_row(ddcci.req.vcp);
	uint8_t v;

	if (!SILMA_HDMI_ONLY && ddcci.req.vcp == VCP_INPUT_SOURCE) {
		set_input();
		return;
	}
	if (set_vga())
		return;
	if (r == VCP_COUNT) {
		set_colour();
		return;
	}
	/* a read-only code: the Set is ignored (spec/ddcci/vcp.tsv) */
	if (sv_vcp[r].rw == 0u || sv_vcp[r].index == SV_NONE)
		return;
	/* never louder than asked: a volume above the maximum is ignored (spec/ddcci/vcp.tsv) */
	if (SILMA_AUDIO_OUT && sv_vcp[r].code == VCP_AUDIO_SPEAKER_VOLUME &&
	    ddcci.req.value > vcp_max(r))
		return;
	v = (uint8_t)mccs_clamp(ddcci.req.value, vcp_max(r));
	if (v < sv_min[sv_vcp[r].index])
		v = sv_min[sv_vcp[r].index];
	if (SV_VCP_LISTED(sv_vcp[r].code)) {
		/* a code of the list; any other: past the maximum, svc_set_put() refuses it */
		for (v = 0u; v <= vcp_max(r); v++)
			if (SV_VCP_CODE(sv_vcp[r].code, v) == ddcci.req.value)
				break;
		/* only with a table: Get tells the host whether it was taken */
		if (SILMA_CALIB && sv_vcp[r].code == VCP_COLOUR_PRESET &&
		    v == COLOUR_PRESET_CALIBRATED && svc_calib_table() == 0u)
			return;
	}
	(void)svc_set_put(sv_vcp[r].index, v, SV_SRC_DDC);
}

static uint8_t timing(void)
{
	/* one 32-bit step per statement in XDATA scratch: no SDCC spill bytes in IRAM */
	ddcci.st = svc_hdmi_ddcci_state();
	ddcci.h = 0u;
	ddcci.v = 0u;
	if ((ddcci.st & MCCS_TIMING_UNSTABLE) == 0u) {
		ddcci.vf.tot = svc_in.t.h_total;
		ddcci.vf.tot *= svc_in.t.v_total;
		ddcci.vf.num = svc_in.t.pixel_khz;
		ddcci.v = mccs_vfreq(&ddcci.vf);
		ddcci.vf.num = svc_in.t.pixel_khz;
		ddcci.vf.num *= MCCS_HZ10_PER_KHZ;
		ddcci.h = (uint16_t)(ddcci.vf.num / svc_in.t.h_total);
		/* the source's signs, not @t's: over HDMI those are the DE-made syncs' */
		if ((svc_in.src_polarity & VIDEO_HSYNC_POSITIVE) != 0u)
			ddcci.st |= MCCS_TIMING_HSYNC_POS;
		if ((svc_in.src_polarity & VIDEO_VSYNC_POSITIVE) != 0u)
			ddcci.st |= MCCS_TIMING_VSYNC_POS;
	}
	return mccs_reply_timing(ddcci.out, ddcci.st, ddcci.h, ddcci.v);
}

/* one finished host write: check it, then the reply or the change */
static void serve(void)
{
	uint8_t len = 0u;

	ddcci.st = E_ARG;
	if (ddcci.n <= DBGSLAVE_CI_DEPTH)
		ddcci.st = mccs_parse(dbgslave_ci_sub, dbgslave_ci_buf, ddcci.n, &ddcci.req);
	if (ddcci.st == E_OPCODE) {
		/* a message of the calibration table (spec/ddcci/README.md "Calibration table") */
		len = svc_calib_serve();
		if (len != SVC_CALIB_NOT_MINE) {
			ddcci.reqs++;
			if (len != 0u)
				dbgslave_ci_reply(dbgslave_ci_buf, len);
			return;
		}
	}
	if (ddcci.st != E_OK) {
		/*
		 * layout L1b: a well-formed request of no lib/mccs opcode may be an update message;
		 * those are taken at the first connector only
		 */
		if (!dbgslave_ci_far && svc_upd_serve(ddcci.n))
			return;
		ddcci.drops++;
		/* the software null message (spec/ddcci/README.md "SCL", the factory way) */
		dbgslave_ci_reply(ddcci.out, mccs_reply_null(ddcci.out));
		return;
	}
	ddcci.reqs++;
	switch (ddcci.req.op) {
	case MCCS_OP_GET_VCP:
		len = get_any();
		break;
	case MCCS_OP_SET_VCP:
		set_vcp();
		break;
	case MCCS_OP_TIMING:
		len = timing();
		break;
	case MCCS_OP_CAPS:
		len = mccs_reply_caps(ddcci.out, ddcci.req.offset,
				      MCCS_CAPS_CHUNK_FOR(DBGSLAVE_CI_DEPTH));
		break;
	default:
		/*
		 * MCCS_OP_SAVE: accepted; no value is saved (BLD.DDC: the OSD saves), an uploaded
		 * calibration table is committed
		 */
		svc_calib_commit();
		break;
	}
	if (len != 0u)
		dbgslave_ci_reply(ddcci.out, len);
}

/*
 * DBG turn: open a CI window when the DBG time is over and no 0x35 transfer can be cut
 * (spec/ddcci/README.md "between transfers": no INT1 entry over the last tick; dbgslave_to_ci()
 * refuses while a command is open or queued for main, a command byte or STOP waits, or a C5 05
 * pause parks the slave). The DBG time counts from the last 0x35 transfer: a 0x35 host that
 * talks keeps the slave, as a DDC/CI host keeps CI (rule "DBG time from the last 0x35 transfer";
 * m3-red: E0.2 read commands 21 ms apart met a window after the second one).
 * A host that read the EDID gets CI at once and for the quiet time: ddcutil makes all its tries
 * within 3 ms, 14 ms or more after its EDID read, and so met a window in 8 of 30 runs only
 * (rule "EDID read")
 */
static void dbg_turn(void)
{
	if (ddcci.turn <= DDCCI_CUT_TICKS)
		ddcci.turn++;
	ddcci.i1 = st_blk[ST_INT1 + 1u];
	if (ddcci.i1 != ddcci.int1) {
		ddcci.int1 = ddcci.i1; /* 0x35 traffic in the last tick */
		ddcci.unused = 0u;
		if (ddcci.turn > DDCCI_CUT_TICKS)
			ddcci.bench = DDCCI_BENCH_TURNS;
		clock_zero();
		return;
	}
	if (ddcci.edid == 0u && ddcci.ms < (ddcci.bench != 0u ? DDCCI_DBG_MS : DDCCI_LOOK_MS))
		return;
	if (dbgslave_to_ci() != E_OK) {
		/* a command open or queued, a pause: the next tick tries again */
		if (ddcci.busy != UINT16_MAX)
			ddcci.busy++;
		return;
	}
	if (ddcci.bench != 0u)
		ddcci.bench--;
	ddcci.mode = SHARE_CI;
	ddcci.held = ddcci.edid;
	if (ddcci.edid != 0u)
		ddcci.unused = 0u;
	ddcci.edid = 0u;
	ddcci.knock = 0u;
	clock_zero();
	if (ddcci.windows != UINT16_MAX)
		ddcci.windows++;
}

/*
 * does a host knock that gets no answer at 0x37? The tries of a 0x35 host move SCL again and again
 * (rule "No 0x35 host"); a transfer at 0x37 or an EDID read starts the count anew: the poll may
 * have seen its first clocks before its flag. The SCL is that of the first connector, so a transfer
 * at the second one says nothing about it
 */
static void knock_poll(void)
{
	if (dbgslave_bus_seen())
		ddcci.still = 0u;
	else if (ddcci.knock != 0u)
		ddcci.still++;
	else
		return;
	if ((ddcci.n != 0u && !dbgslave_ci_far) || ddcci.still > DDCCI_KNOCK_GAP)
		ddcci.knock = 0u;
	else if (ddcci.knock < DDCCI_KNOCK_TICKS)
		ddcci.knock++;
}

#if HDMI2_IMAGE
/*
 * the host at the second connector: served like the other one, but the turn is not held for it,
 * so a computer there that asks all the time does not keep a 0x35 host at the first one waiting
 * (spec/ddcci/README.md "Second connector")
 */
static void far_host(void)
{
	if (ddcci.n == 0u || !dbgslave_ci_far)
		return;
	if (ddcci.n == DBGSLAVE_CI_AGAIN)
		k_timer_start(TMR_DDCCI, DBGSLAVE_CI_AGAIN_MS);
	else if (ddcci.n != DBGSLAVE_CI_READ)
		serve();
}

/* the updater's host is at the first connector: during a session nobody else is served */
static void far_shut(void)
{
	dbgslave_ci_first(svc_upd_hold());
}
#else
#define far_host() ((void)0)
#define far_shut() ((void)0)
#endif

/*
 * CI turn: serve the host. With a 0x35 host in sight back to DBG at the window's end when no host
 * talked, else at the quiet time after the last host write or read; without one only for a knock,
 * not inside the quiet time. A write still open does not reset the clock, so a host that never
 * sends its STOP cannot keep 0x35 silent
 */
static void ci_turn(bool tick)
{
	far_shut();
	ddcci.n = dbgslave_ci_poll();
	far_host();
	if (dbgslave_ci_far) {
		/* served above; the turn's times are those of the first connector */
	} else if (ddcci.n == DBGSLAVE_CI_AGAIN) {
		/* the quiet time counts from the first traffic, not from the turn's start */
		if (ddcci.held == 0u)
			clock_zero();
		ddcci.held = 1u;
		k_timer_start(TMR_DDCCI, DBGSLAVE_CI_AGAIN_MS);
	} else if (ddcci.n != 0u) {
		ddcci.held = 1u;
		clock_zero();
		if (ddcci.n != DBGSLAVE_CI_READ)
			serve();
	}
	if (ddcci.edid != 0u) {
		ddcci.edid = 0u;
		ddcci.held = 1u;
		ddcci.knock = 0u;
		clock_zero();
		return;
	}
	/* a turn ends at a tick: the first ticks of the next one tell a 0x35 host from a cut */
	if (!tick)
		return;
	knock_poll();
	/* a request at the second connector is served to its end (the driver limits its time) */
	if (dbgslave_ci_far_busy())
		return;
	if (ddcci.held != 0u) {
		if (ddcci.ms < DDCCI_QUIET_MS)
			return;
		/* a write open at the quiet time: its STOP has the grace time */
		if (ddcci.n == DBGSLAVE_CI_AGAIN && ddcci.ms < DDCCI_QUIET_MS + DDCCI_GRACE_MS)
			return;
	} else if (ddcci.bench != 0u && ddcci.ms < DDCCI_WINDOW_MS) {
		return;
	}
	if (ddcci.bench == 0u && ddcci.n != DBGSLAVE_CI_AGAIN) {
		/* no 0x35 host in sight: 0x37 keeps the slave until one knocks */
		ddcci.held = 0u;
		if (ddcci.ms >= DDCCI_ALONE_MS)
			ddcci.unused = 0u;
		if (ddcci.knock < DDCCI_KNOCK_TICKS || ddcci.still != 0u || ddcci.unused != 0u)
			return;
	}
	/* an armed update session keeps 0x37 until it closes (its quiet time: svc_upd_tick()) */
	if (svc_upd_hold())
		return;
	dbgslave_to_dbg();
	ddcci.mode = SHARE_DBG;
	ddcci.turn = 0u;
	ddcci.unused = 1u;
	clock_zero();
}

/* ms since the start of this mode */
static void clock_read(void)
{
	ddcci.ms = (uint16_t)(k_now16() - ddcci.t0);
	if (ddcci.ms > DDCCI_MS_CAP) {
		ddcci.ms = DDCCI_MS_CAP;
		ddcci.t0 = (uint16_t)(k_now16() - DDCCI_MS_CAP);
	}
}

void svc_ddcci_run(uint8_t ev) BANKED
{
	if (ev == EV_START) {
		/* every boot starts in DBG (spec/ddcci/README.md "service context") */
		state_clear();
		ddcci.mode = SHARE_DBG;
		clock_zero();
		ddcci.int1 = st_blk[ST_INT1 + 1u];
		/* not last: a BANKED call there ends in sdcc_banked_jump (docs/banking.md) */
		svc_upd_start();
		svc_calib_start();
		k_timer_start(TMR_DDCCI, DDCCI_POLL_MS);
		return;
	}
	if (ev == EV_HOST) {
		if (ddcci.mode != SHARE_CI)
			return;
		/*
		 * between two ticks; the counts of ticks do not see it. A host that makes no pause
		 * puts the timer off with each message: the tick that is due is this one then
		 */
		if ((uint8_t)((uint8_t)k_now16() - last_tick) < DDCCI_POLL_MS) {
			clock_read();
			ci_turn(false);
			return;
		}
	} else if (ev != EV_TIMER) {
		return;
	}
	last_tick = (uint8_t)k_now16();
	clock_read();
	k_timer_start(TMR_DDCCI, DDCCI_POLL_MS);
	/*
	 * DEBUG: the arms and the B3.2 hook ride on this tick; the share starts with the read arm's
	 * last step (rule SL.ARM, spec/ddcci/README.md "when on"). Release: from the first tick.
	 */
	/* cppcheck-suppress [knownConditionTrueFalse,duplicateExpression] ; a constant */
	if (svc_set_cut_poll() < SET_ARM_STEPS)
		return;
	svc_upd_tick();
	svc_calib_tick();
	if (dbgslave_edid_read())
		ddcci.edid = 1u;
	if (ddcci.mode == SHARE_CI)
		ci_turn(true);
	else
		dbg_turn();
}
