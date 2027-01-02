// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * panel service: display group A power-up, transmitter bring-up, CMU, the OFF decision, panel
 * power-on and power-off steps
 */
#include "hal/reg.h"
#include "hal/clk.h"
#include "hal/delay.h"
#include "hal/gpio.h"
#include "ip/pwr/pwr_group.h"
#include "ip/edp/edp.h"
#include "ip/edp/aux.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "kernel/kirq.h"
#include "kernel/bootrec.h"
#include "kernel/dbg_cmd.h"
#include "lib/dpcd.h"
#include "lib/records.h"
#include "lib/panel.h"
#include "svc/svc.h"
#include "svc/svc_cmu.h"
#include "svc/svc_panel_int.h"

/* the power-up of group A is that of a wake (power.md P11): the clocks run, no phase 08 follows */
#if CHIP_SLEEP_DISPLAY
#define GROUP_GONE (pnl.gone != 0u)

/* group A is up again after a sleep: the transmitter follows at once; false: it is a start */
static bool group_back(void)
{
	if (pnl.gone == 0u)
		return false;
	pnl.t_clk = k_now16();
	pnl_tx_power_up();
	return true;
}

/* the wait for the HPD detector behind a wake, whose clock went on before the set-up */
static bool group_settles(void)
{
	uint16_t since;

	if (pnl.gone == 0u)
		return false;
	since = pnl_since(pnl.t_clk);
	if (since < HPD_SETTLE_MS) {
		pnl_wait_idle(S_OFF, (uint16_t)(HPD_SETTLE_MS - since));
		return true;
	}
	pnl.gone = 0u;
	return false;
}

/*
 * The display clock of a wake, beside the power-on of the panel: 115 ms, and only the video needs
 * it (S_VID_SETUP waits for the gap to end). The start has shown that the panel's clock can be set.
 */
static bool group_clock(void)
{
	if (pnl.gone == 0u)
		return false;
	svc_stream.gap = true;
	svc_stream.beside = true;
	k_post(SVC_DISP, EV_DISP_BOOT_CLOCK);
	return true;
}
#else
#define GROUP_GONE      false
#define group_back()    false
#define group_settles() false
#define group_clock()   false
#endif

/*
 * GDI clock back to the crystal (seq/display_power.tsv steps 29-30) after the final result
 * of the group A power-up (passed, failed twice, or skipped by E_GA_STALE), right before M0 phase
 * 08; never in safe mode (no phase 08 there). Page 80 lies outside group A, so this runs whatever
 * the power-up found.
 */
static void ga_up_final(void)
{
	/* P80_06 bit 4 = 0 (a no-op unless a warm restart kept it) */
	uint8_t gdiclk = edp_gdiclk_xtal();

	if (edp_gdiclk_kept(gdiclk))
		pnl.gdi_kept = 1u; /* status PL_FLAGS2 bit 6 (open fact OF-GDIKEEP) */
	pnl_st_flags();
	k_post(SVC_CLK, EV_GA_DONE); /* M0 phase 08 next */
}

/* display group A power-up failed: retry once after GA_RETRY_MS, then GA_DOWN */
static void ga_up_fail(uint8_t err)
{
	pnl_error(err);
	pnl_gate_ga(0u);
	pnl_set_state(PS_GA_DOWN);
	if (pnl.ga_try == 0u) {
		pnl.ga_try = 1u;
		/* once more after 1 s, still before phase 08 */
		pnl_wait_ms(S_GA_UP_RETRY, GA_RETRY_MS);
		return;
	}
	pnl_rest();
	if (pnl.safe_run == 0u && !GROUP_GONE)
		ga_up_final(); /* final: GA_DOWN for the boot */
}

/* write the group-A breadcrumb (seq/display_power.tsv steps 3, 20) with INT1 masked */
static void breadcrumb_write(uint8_t n)
{
	k_int1_off();
	ga_bc[0] = GA_BC_MAGIC;
	ga_bc[1] = n;
	ga_bc[2] = (uint8_t)(GA_BC_KEY ^ GA_BC_MAGIC ^ n);
	k_int1_on();
}

/*
 * open count of the breadcrumb: honoured only on a warm boot of this build (boot record valid,
 * cause 1-4)
 */
static uint8_t breadcrumb_count(void)
{
	uint8_t magic;
	uint8_t boots;
	uint8_t check;
	uint8_t cause = bootrec_cause();

	if (cause == CAUSE_COLD || cause > CAUSE_WDT_HALT)
		return 0u;
	k_int1_off();
	magic = ga_bc[0];
	boots = ga_bc[1];
	check = ga_bc[2];
	k_int1_on();
	if (magic != GA_BC_MAGIC || check != (uint8_t)(GA_BC_KEY ^ GA_BC_MAGIC ^ boots))
		return 0u;
	return boots;
}

/*
 * display group A power-up start (seq/display_power.tsv steps 2-14): gate closed,
 * breadcrumb, power on
 */
static void ga_up_begin(void)
{
	uint8_t err;

	pnl_gate_ga(0u); /* close the GA gate */
	pnl_set_state(PS_GA_DOWN);
	pnl.bc_n = breadcrumb_count(); /* stale bring-up of earlier boots */
	st_m1a[PL_BC_FOUND] = pnl.bc_n;
	if (pnl.bc_n != 0u)
		st_m1a[PL_FLAGS2] |= PLF2_BC_OPEN;
	if (pnl.bc_n >= BC_HUNG_N) { /* two boots in a row hung in the ready check */
		pnl_error(E_GA_STALE);
		/*
		 * Breadcrumb (spec/edp/power_domain.md, seq/display_power.tsv step 3): the
		 * skip holds for this boot only, so the breadcrumb is closed here. Left open, it
		 * survived every later warm start, also a re-flash of the same build after another
		 * firmware ran (the boot record then stays valid: same build id, cause 3), and the
		 * panel stayed dark until a power cycle. A stalling board still cannot loop: this
		 * boot touches no group-A register and never resets itself. j3r3 2026-12-11,
		 * runs 07:35 and 07:48 of one release build, open count 2 found on the first boot
		 * after the second flash.
		 */
		breadcrumb_write(0x00u);
		k_int1_off();
		k_pnl_stale = 1;
		k_int1_on();
		pnl_rest();
		if (pnl.safe_run == 0u)
			ga_up_final();
		return;
	}
	st_m1a[PL_GA_POWER_ENTRY] = pwr_group_power_snapshot(); /* record P0_09 at entry */
	st_m1a[PL_GA_ISO_ENTRY] = pwr_group_iso_snapshot();     /* record P0_F0 at entry */
	err = pwr_group_up(); /* power switches, regulator, isolation off */
	if (err != 0u) {
		ga_up_fail(err);
		return;
	}
	/* open the breadcrumb before the first group-A access */
	breadcrumb_write((pnl.bc_n == U8_MAX) ? U8_MAX : (uint8_t)(pnl.bc_n + 1u));
	pnl.ga_writes = 0u;
	pnl.ga_ok = 0u;
	pnl_go(S_GA_UP_READY);
}

/*
 * display group A ready check (seq/display_power.tsv steps 15-19): probe until ready or
 * GA_READY_WRITES
 */
static void ga_up_ready(void)
{
	pnl.ga_writes++;
	if (pwr_group_ready_probe())
		pnl.ga_ok = 1u;
	if (pnl.ga_ok != 0u || pnl.ga_writes >= GA_READY_WRITES) {
		st_m1a[PL_READY_WRITES] = pnl.ga_ok ? pnl.ga_writes : 0u;
		pnl_wait_ms(S_GA_UP_SETTLE, GA_SETTLE_MS); /* settle after the ready check */
	} else {
		pnl_wait_ms(S_GA_UP_READY, 1u); /* retry spacing */
	}
}

/*
 * Safe mode (seq/fault_paths.tsv), after a passed group A power-up. The eDP
 * transmitter off whatever an earlier boot left: the safe-off steps of the clock and eDP pin
 * sequence without TX_UP (seq/sysclk_txoff.tsv steps 3-10), then the transmitter off
 * steps of the panel off sequence (seq/panel_off.tsv steps 7-12: port A off with its
 * pull-down, CMU off, eDP clock off); no clock select, no pin functions, no FE21/FE23 write.
 * GA_UP, TX_UP, DCLK_UP and PS_A0 stay 0; the panel state stays GA_DOWN.
 */
static void safe_txoff(void)
{
	/* record the clock gate before the write */
	st_m1a[PL_TX_CLK_GATE_ENTRY] = edptx_clk_gate_snapshot();
	edptx_clk_on(); /* no TX_UP in safe mode */
	edptx_safe_off();
	edptx_port_off();
	edptx_clk_off();
	pnl.cmu_prog = 0u;
	pnl.cmu_locked = 0u;
	breadcrumb_write(0x00u); /* the group-A accesses of this boot are over */
	st_m1a[PL_FLAGS2] |= (uint8_t)(PLF2_SAFEOFF | PLF2_SAFEMODE);
	pnl_st_flags();
	pnl_rest();
}

/*
 * display group A after the settle time (seq/display_power.tsv steps 20-28): pass, fail or
 * safe mode
 */
static void ga_up_settle(void)
{
	if (pnl.ga_ok == 0u) {
		breadcrumb_write(0x00u); /* close the breadcrumb after a failed check */
		ga_up_fail(E_VCCK);
		return;
	}
	/*
	 * after a passed check: the breadcrumb stays open until the group-A bring-up has ended
	 * (tx_power_up_end(): OFF; clock set-up: FAULT with E_CLK; safe_txoff), so a stall in the
	 * clock, pin and AUX set-up counts like one in the ready check
	 */
	pwr_group_release(); /* soft reset released, pad pull-downs off, pads on */
	/* record P0_09 after the power-up */
	st_m1a[PL_GA_POWER_AFTER] = pwr_group_power_snapshot();
	if (pnl.safe_run != 0u) {
		safe_txoff(); /* the GA gate stays closed, GA_UP stays 0 */
		return;
	}
	pnl_gate_ga(1u); /* open the GA gate */
	pnl_st_flags();
	pnl.step = S_NONE;
	if (group_back())
		return;
	ga_up_final(); /* GDI clock to the crystal, then M0 phase 08, then EV_RUNCLK */
}

/*
 * hand a display part of the boot to svc_disp (L3: it alone calls the display verbs); its EV_STEP
 * runs step @next. Writes stay in the M1a order (one main pass between the parts).
 */
static void disp_ask(uint8_t next, uint8_t ev)
{
	pnl.step = next;
	pnl.main_due = 0u;
	k_timer_stop(TMR_PNL);
	k_post(SVC_DISP, ev);
}

/*
 * CMU start (seq/dptx_cmu.tsv steps 1-18): program the CMU from off and power it on;
 * the advisory lock poll follows (S_CMU_SETTLE)
 */
static void cmu_start(uint8_t boot)
{
	pnl.cmu_boot = boot;
	pnl.cmu_prog = 0u;
	pnl.cmu_locked = 0u;
	pnl.idle = 0u;
	edptx_cmu_start();                        /* program the CMU and power it on */
	pnl_wait_ms(S_CMU_SETTLE, CMU_SETTLE_MS); /* CMU settle */
}

/* transmitter AUX, HPD and efuse init (seq/dptx_init.tsv steps 2-35) */
static void tx_aux_init(void)
{
	uint8_t efuse;
	uint8_t efuse_state;
	uint16_t scaled;

	edptx_aux_hpd_init();
	efuse_state = edptx_efuse_read();
	efuse = edptx_efuse_byte();
	pnl.drive = panel.drive; /* the table drive value, scaled by the efuse byte below */
	if (efuse_state == 0u) {
		st_m1a[PL_EFUSE] = efuse;
		if (efuse == 0u) {
			efuse_state = EFUSE_ST_EMPTY;
		} else if (efuse >= EFUSE_LO && efuse <= EFUSE_HI) {
			scaled = (uint16_t)((uint16_t)panel.drive * efuse) / EFUSE_REF;
			pnl.drive = (scaled > U8_MAX) ? U8_MAX : (uint8_t)scaled;
		} else {
			efuse_state = EFUSE_ST_RANGE;
		}
	}
	st_m1a[PL_EFUSE_ST] = efuse_state;
	st_m1a[PL_DRIVE] = pnl.drive;
	if (efuse_state >= EFUSE_ST_RANGE)
		pnl_error(E_EFUSE); /* information only: table drive */
	edptx_aux_opts();           /* AUX FIFO options, AUX interrupts off */
}

/*
 * after phase 08 (EV_RUNCLK): clock and eDP pins (seq/sysclk_txoff.tsv), then (round
 * 3, R3.ORDER) the AUX and HPD set-up (seq/dptx_init.tsv), then the display free run
 * (seq/display_freerun.tsv) with the CMU start inside
 */
void pnl_tx_power_up(void)
{
	uint8_t run;

	if (!k_ga_up) /* GA_DOWN: no group-A access at all */
		return;
	pnl.idle = 0u;
	/* record the clock gate before the write */
	st_m1a[PL_TX_CLK_GATE_ENTRY] = edptx_clk_gate_snapshot();
	edptx_clk_on();
	pnl_gate_tx(1u);
	edptx_safe_off(); /* the bias generator off clears CMU programmed and CMU locked */
	pnl.cmu_prog = 0u;
	pnl.cmu_locked = 0u;
	st_m1a[PL_FLAGS2] |= PLF2_SAFEOFF;
	st_m1a[PL_SYSCLK_ENTRY] = edp_sysclk_snapshot();    /* record P0_22 before the write */
	run = (k_get_clock() == CLK_PROFILE_RUN) ? 1u : 0u; /* the RUN clock is present */
	/* LAB: the options record, before any option step (rule M1A.LABOPT) */
	pnl_lab_opts_take(run);
	if (run) {
		edp_sysclk_select(); /* internal clock = M2PLL / 13 */
		st_m1a[PL_SYSCLK_AFTER] = edp_sysclk_snapshot();
		st_m1a[PL_FLAGS2] |= PLF2_RUNCLK;
		if (!pnl_lab_opt(LABO_SKIP_GDICLK)) {
			/* GDI clock = M2PLL / 13 (the DP Tx AUX clock, rule M1A.GDICLK) */
			edp_gdiclk_select();
		}
	}
	/* record the pin functions before the write */
	st_m1a[PL_PIN_LANE_ENTRY] = edptx_pin_lane_snapshot();
	st_m1a[PL_PIN_AUX_ENTRY] = edptx_pin_aux_snapshot();
	edptx_pins_init(); /* eDP lanes, AUX and HPD pin functions */
	/* ADC bandgap and SOG bias, also with E_CLK: the pin and bias steps still run */
	if (!pnl_lab_opt(LABO_SKIP_ADCBG))
		edp_adc_bandgap();
	/* LAB: option bits 2-4, after the SOG bias step, only with the RUN clock */
	pnl_lab_run_opt_steps(run);
	pnl_st_flags();
	/* before the first of them reaches a register, and the supply is still off */
	pnl.err_clk = run ? pnl_data_check() : 1u;
	if (pnl.err_clk != 0u) {
		/* M1a stops here: FAULT, no service for the debug AUX request */
		k_int1_off();
		k_pnl_eclk = 1;
		k_int1_on();
		pnl_error(run ? E_PANEL_DATA : E_CLK);
		k_post(SVC_LED, EV_SAFE); /* the fault look: no input lights this panel */
		pnl_set_state(PS_FAULT);
		/* the group-A bring-up of this boot has ended */
		breadcrumb_write(0x00u);
		pnl_rest();
		return;
	}
	/* the AUX and HPD set-up before the display free run (R3.ORDER, spec/edp/aux.md) */
	tx_aux_init();
	/* display timing (svc_disp), then the CMU start */
	disp_ask(S_DISP_TIMING, EV_DISP_BOOT_TIMING);
}

/*
 * after the DPLL and background set-up (svc_disp, after the CMU start whatever its advisory poll
 * showed): OFF
 */
static void tx_power_up_end(void)
{
	pnl.crc_armed = 1u;
	/* the group-A bring-up of this boot has ended (OFF) */
	breadcrumb_write(0x00u);
	pnl_set_state(PS_OFF);
	pnl_gate_ps(1u);
	k_timer_start(TMR_PNL_PER, PERIOD_MS);
	pnl_go(S_OFF);
}

/*
 * CMU watchdog on (seq/dptx_cmu.tsv step 19; not with LAB option bit 5), then the poll
 */
static void cmu_poll_begin(void)
{
	pnl.cmu_wd = pnl_lab_opt(LABO_CMU_NOWD) ? 0u : 1u;
	/* cppcheck-suppress knownConditionTrueFalse ; pnl_lab_opt() is 0 without LAB: cmu_wd = 1 */
	if (pnl.cmu_wd)
		edp_cmu_wdt(1u);
	pnl.cmu_t = k_now16();
	pnl.cmu_first = CMU_FIRST_NONE;
}

/*
 * CMU advisory poll (seq/dptx_cmu.tsv steps 20-22; round 3, R3.CMU). One pass: busy
 * reads every 10 us for at most 1 ms; the next pass follows until bit 7 = 1 or the 3rd tick edge
 * after the watchdog on (2-3 ms, R3.CMU of spec/edp/edp_phy.md). The result is a record
 * only (status 0x0A, 0x0B): the CMU stays powered, CMU programmed = 1, no error code. The ready
 * bit reads 0 whenever the watchdog is on (every status record of the
 * bench runs up to 2026-12-13 shows 0x0A = 11, 0x0B = FF), so a miss here is the expected result.
 * The lock check that can fail is the read with the watchdog off at panel-on
 * (seq/panel_on.tsv step 23b, E_CMU there; 0x5D = 91 in all those records).
 * The first pass (first = 1, right after cmu_poll_begin()) counts the read time from 0: a 1 ms
 * tick edge between the two tick reads would add a whole ms to a read made microseconds after
 * the start. Later passes add the whole ms since the start.
 */
static void cmu_poll(uint8_t first)
{
	uint8_t reads;
	uint8_t base = 0u;
	uint16_t elapsed = pnl_since(pnl.cmu_t);

	if (!first)
		base = (elapsed >= CMU_FIRST_CAP_MS) ? CMU_FIRST_CAP :
						       (uint8_t)(elapsed * CMU_UNITS_PER_MS);
	for (reads = 0u; reads < CMU_POLL_10US; reads++) {
		pnl.cmu_wdog = edptx_cmu_status();
		if (edptx_cmu_ready(pnl.cmu_wdog)) {
			pnl.cmu_first = (uint8_t)(base + (uint8_t)(reads / CMU_READS_PER_UNIT));
			break;
		}
		hal_delay_us(CMU_READ_US);
	}
	if (pnl.cmu_first == CMU_FIRST_NONE && pnl_since(pnl.cmu_t) < CMU_POLL_MS) {
		pnl_go(S_CMU_POLL); /* the next pass (< 1 ms apart) */
		return;
	}
	if (pnl.cmu_wd)
		edp_cmu_wdt(0u); /* CMU watchdog off, always right after the poll */
	st_m1a[PL_CMU_D4] = pnl.cmu_wdog;
	st_m1a[PL_CMU_TIME] = pnl.cmu_first;
	pnl.cmu_locked = edptx_cmu_ready(pnl.cmu_wdog) ? 1u : 0u;
	pnl.cmu_prog = 1u; /* after the poll: the VCC_ON precondition (rule M1A.VCC.ON) */
	pnl_st_flags();
	if (pnl.cmu_boot != 0u && group_clock())
		tx_power_up_end();
	else if (pnl.cmu_boot != 0u)
		disp_ask(S_DISP_CLOCK, EV_DISP_BOOT_CLOCK); /* DPLL and background set-up */
	else
		pnl_go(S_OFF);
}

/*
 * panel VCC on (seq/panel_on.tsv steps 2c-4; state OFF, all preconditions met, the
 * transmitter clock on for >= 60 ms after any restart)
 */
static void vcc_on(void)
{
	st_m1a[PL_HPD_PRE] = edptx_hpd_ctrl(); /* the HPD state with VCC still off */
	edptx_hpd_record_clear();              /* clear the HPD event flags and the AUX PHY flags */
	pnl.retraining = 0u;
	pnl.attempts = 0u;
	pnl.rt_n = 0u;
	pnl.rt_i = 0u;
	pnl.lc_rec = 1u;
	pnl.auxwin = 1u;
	pnl.rep_open = 1u;
	st_m1a[PL_REPLY_MS] = REC_NONE;
	st_m1a[PL_REPLY_MS + 1u] = REC_NONE;
	pnl_vcc_on();
	pnl.auxwin_t0 = pnl.t_vcc_on;
	pnl_set_state(PS_VCC_ON);
	pnl_wait_ms(S_PHY, panel.t_vcc_settle); /* VCC settle */
}

static void off_decide(void)
{
	uint16_t elapsed_since_t6;

	pnl.idle = 0u;
	if (pnl_divert())
		return;
	if (pnl.cmu_prog == 0u) {
		/* CMU start in state OFF: every power-on after a CMU off reprograms it */
		cmu_start(0u);
		return;
	}
	/* wait T6 (seq/panel_on.tsv step 2; wraps only towards a longer wait) */
	elapsed_since_t6 = pnl_since(pnl.t6_ref);
	if (elapsed_since_t6 < panel.t_vcc_off_min) {
		pnl_wait_idle(S_OFF, (uint16_t)(panel.t_vcc_off_min - elapsed_since_t6));
		return;
	}
	if (!k_tx_up) { /* after a panel off or a fault off the transmitter clock is gated */
		edptx_clk_on();
		pnl_gate_tx(1u);
		pnl_st_flags();
		/*
		 * wait >= 60 ms for the HPD detector before the HPD record (then this check again)
		 */
		pnl_wait_idle(S_OFF, HPD_SETTLE_MS);
		return;
	}
	if (group_settles())
		return;
	/*
	 * preconditions (seq/panel_on.tsv step 1): OFF, GA_UP, RUN clock, CMU
	 * programmed, not held, back-off over (OFF_WAIT), T6 over
	 */
	vcc_on();
}

static void offwait_decide(void)
{
	uint16_t elapsed_since_t6 = pnl_since(pnl.t6_ref);
	uint16_t need = panel.t_vcc_off_min;

	if (pnl.backoff > need)
		need = pnl.backoff;
	if (elapsed_since_t6 < need) {
		pnl_wait_idle(S_OFFWAIT, (uint16_t)(need - elapsed_since_t6));
		return;
	}
	pnl.backoff = 0u;
	pnl_set_state(PS_OFF);
	pnl_go(S_OFF);
}

/**
 * pnl_ga_up_step() - display group A power-up and the boot link clock
 * (seq/display_power.tsv, seq/dptx_cmu.tsv)
 *
 * Context: main loop, step machine (main_step()); runs the current state once.
 */
void pnl_ga_up_step(void)
{
	switch (pnl.step) {
	case S_GA_UP:
	case S_GA_UP_RETRY:
		ga_up_begin();
		break;
	case S_GA_UP_READY:
		ga_up_ready();
		break;
	case S_GA_UP_SETTLE:
		ga_up_settle();
		break;
	/* ---- CMU start and advisory poll */
	case S_CMU_SETTLE:
		cmu_poll_begin();
		cmu_poll(1u);
		break;
	case S_CMU_POLL:
		cmu_poll(0u);
		break;
	case S_DISP_TIMING:
		cmu_start(1u); /* link clock (CMU) before the DPLL */
		break;
	case S_DISP_CLOCK:
		if (svc_disp_error() != E_OK) {
			pnl_fault_off(svc_disp_error()); /* DPLL without a code: DCLK gate down */
			break;
		}
		tx_power_up_end();
		break;
	default:
		break;
	}
}

/**
 * pnl_off_state_step() - state OFF: the power-on decision and the back-off wait
 * (seq/panel_on.tsv step 1)
 *
 * Context: main loop, step machine (main_step()); runs the current state once.
 */
void pnl_off_state_step(void)
{
	switch (pnl.step) {
	case S_OFF:
		off_decide();
		break;
	case S_OFFWAIT:
		pnl.idle = 0u;
		if (!pnl_divert())
			offwait_decide();
		break;
	default:
		break;
	}
}

/**
 * pnl_power_on_step() - panel power-on: PHY on, link clock check, HPD poll
 * (seq/panel_on.tsv steps 5-25)
 *
 * Context: main loop, step machine (main_step()); runs the current state once.
 */
void pnl_power_on_step(void)
{
	uint8_t val;

	switch (pnl.step) {
	case S_PHY:
		if (pnl_divert())
			break;
		edptx_phy_on(); /* output type, transmitter, PHY and lanes on */
		pnl_gate_tx(1u);
		pnl_st_flags();
		pnl_wait_ms(S_PHY_CHECK, PHY_SETTLE_MS); /* PHY settle */
		break;
	case S_PHY_CHECK:
		/* the link clock at panel-on (watchdog off): information only */
		val = edptx_cmu_status();
		st_m1a[PL_CMU_PHY] = val;
		pnl.cmu_locked = edptx_cmu_ready(val) ? 1u : 0u;
		/* a dead link clock fails clock recovery (E_LT_CR) instead */
		if (pnl.cmu_locked == 0u)
			pnl_error(E_CMU);
		pnl_st_flags();
		val = edptx_phy_check(); /* PHY bytes read back */
		st_m1a[PL_PHY_RB] = val;
		if (val != 0u) {
			pnl_fault_off(E_PHY_RB);
			break;
		}
		pnl.t_wait = k_now16();
		pnl.need_t3 = 1u;
		pnl_go(S_HPD);
		break;
	case S_HPD: /* HPD poll, up to T2 */
		if (pnl_divert())
			break;
		val = edptx_hpd();
		pnl_st_hpd(val);
		if (val != 0u) {
			pnl.t_hpd = k_now16();
			if (!pnl.retraining) {
				st_m1a[PL_HPD_MS] = HI8(pnl_since(pnl.t_vcc_on));
				st_m1a[PL_HPD_MS + 1u] = LO8(pnl_since(pnl.t_vcc_on));
			}
			pnl_go(S_LC);
		} else if (pnl_since(pnl.t_wait) >= panel.t_hpd_timeout) {
			pnl_error(E_HPD); /* information only: the bring-up goes on */
			pnl.t_hpd = k_now16();
			if (!pnl.retraining) {
				st_m1a[PL_HPD_MS] = REC_NONE;
				st_m1a[PL_HPD_MS + 1u] = REC_NONE;
			}
			pnl_go(S_LC);
		} else {
			pnl_wait_ms(S_HPD, 1u);
		}
		break;
	default:
		break;
	}
}

/**
 * pnl_power_off_step() - normal and fault power-off: idle pattern, transmitter off, VCC off
 * (seq/panel_off.tsv)
 *
 * Context: main loop, step machine (main_step()); runs the current state once.
 */
void pnl_power_off_step(void)
{
	switch (pnl.step) {
	case S_OFF1:
		pnl.idle = 0u;
		if (k_tx_up) /* an off before the PHY on (VCC_ON) has the eDP clock still gated */
			edptx_send_idle();
		pnl_wait_idle(S_OFF2, panel.t_vcc_after_idle); /* wait idle to transmitter off */
		break;
	case S_OFF2:
		pnl.off_aux_ms = 0u;
		/* fall through */
	case S_OFF3:
		pnl.idle = 0u;
		if (dp_aux_busy()) { /* no AUX access may run with the eDP clock gated */
			/*
			 * a transaction still running (none can today: the step machine and the
			 * jobs end theirs first) is driven to its end, at most OFF_AUX_MAX_MS, then
			 * cancelled (aux.md, cancel)
			 */
			if (dp_aux_poll() == AUX_BUSY) {
				if (pnl.off_aux_ms < OFF_AUX_MAX_MS) {
					pnl.off_aux_ms++;
					pnl_wait_ms(S_OFF3, 1u);
					break;
				}
				dp_aux_cancel();
			}
		}
		edptx_port_off(); /* transmitter and CMU off (this clears CMU programmed) */
		pnl.cmu_prog = 0u;
		pnl.cmu_locked = 0u;
		pnl_gate_tx(0u);
		edptx_clk_off();
		edptx_lanes_off(); /* lanes off, digital PHY reset */
		pnl_vcc_off();
		pnl_st_flags();
		pnl_off_end();
		break;
	default:
		break;
	}
}
