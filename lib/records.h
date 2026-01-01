/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Layouts of the boot record, crash record, breadcrumbs and status block (spec/debug_slave.md).
 * All multi-byte fields are big-endian (most significant byte at the lowest address).
 */
#ifndef SILMA_LIB_RECORDS_H
#define SILMA_LIB_RECORDS_H

/* bool, true, false: verbs return bool or an E_* code (below) */
#include <stdbool.h>

/*
 * bytes of the boot and crash record, the last one is the XOR of the others and this seed
 */
#define REC_SIZE       32u
#define REC_CHECK_SEED 0xA5u
/*
 * a time or an id in a record has four bytes, most significant first; places of the lower
 * two
 */
#define BE32_LEN  4u
#define BE32_15_8 2u
#define BE32_7_0  3u

/* ---- boot record (spec/debug_slave.md; XDATA D700-D71F, no-init) */
#define BR_MAGIC0   0x00u /* 'S' */
#define BR_MAGIC1   0x01u /* 'B' */
#define BR_VERSION  0x02u
#define BR_COUNT    0x03u /* crash and deliberate resets in a row (rule 3) */
#define BR_CAUSE    0x04u
#define BR_FLAGS    0x05u
#define BR_BUILD_ID 0x06u /* 4 bytes */
/* 4 bytes: uptime of the previous boot at its last record update, ms */
#define BR_PREV_UPTIME 0x0Au
#define BR_SNAPSHOT    0x0Eu /* 9 bytes: FFEA FFEB FFAA FFAB FFAC FFAD FFE9 FFED FFEE */
#define BR_UPTIME_NOW  0x17u /* 4 bytes: uptime of this boot at its last record update */
/* FF2E as crt0 found it, before its release (SCL hold kept over the reset?) */
#define BR_DDC1_AT_RESET 0x1Bu
#define BR_CHECK         0x1Fu
#define BR_MAGIC0_V      0x53u
#define BR_MAGIC1_V      0x42u
#define BR_VERSION_V     0x01u
#define BR_SNAPSHOT_LEN  9u
#define CRT0_SNAP_LEN    10u /* crt0 scratch: the 9 snapshot bytes, then FF2E */

#define BRF_NEXT_SAFE  0x01u
#define BRF_SAFE_NOW   0x02u
#define BRF_DELIBERATE 0x04u
#define BRF_CRASHED    0x08u /* set by the watchdog crash path */
/* crash path ran while the kicks were not withheld: the MCU stood still */
#define BRF_CRASH_HALT 0x10u

#define CAUSE_COLD       0u
#define CAUSE_WDT_CRASH  1u /* counted */
#define CAUSE_DELIBERATE 2u /* counted */
/* not counted: ISP restart, FFEE = 02 from the ISP host, hardware watchdog, dip */
#define CAUSE_WARM     3u
#define CAUSE_WDT_HALT 4u /* not counted: watchdog interrupt after an MCU halt (ISP) */

#define BOOT_SAFE_COUNT 4u     /* boot_count >= 4: safe mode */
#define BOOT_STABLE_MS  30000u /* boot_count = 0 after this long in RUN */

/* ---- crash record (spec/debug_slave.md; XDATA D720-D73F, no-init) */
#define CR_MAGIC0    0x00u /* 'C' */
#define CR_MAGIC1    0x01u /* 'R' */
#define CR_VERSION   0x02u
#define CR_COUNT     0x03u
#define CR_PC        0x04u /* 2 bytes */
#define CR_SP        0x06u
#define CR_PSW       0x07u
#define CR_BANK      0x08u
#define CR_SVC       0x09u
#define CR_EVENT     0x0Au
#define CR_TICK      0x0Bu /* 4 bytes */
#define CR_AGE       0x0Fu /* 2 bytes */
#define CR_IE        0x11u
#define CR_IRAM      0x12u /* 12 bytes: IRAM[SP-2], IRAM[SP-3], ... (below the interrupt frame) */
#define CR_IRAM_LEN  12u
#define CR_VALID     0x1Eu
#define CR_CHECK     0x1Fu
#define CR_MAGIC0_V  0x43u
#define CR_MAGIC1_V  0x52u
#define CR_VERSION_V 0x01u

/* ---- breadcrumbs: D740 index of the next entry (0-31), ring D780-D7FF */
#define BC_ENTRIES   32u
#define BC_ENTRY_LEN 4u /* the time (2), service, event */
#define BC_SVC       2u
#define BC_EVENT     3u

/* ---- status block v1 (spec/debug_slave.md; XDATA D800-D83F, cleared at boot) */
#define ST_MAGIC       0x00u /* 'S' 'T' */
#define ST_VERSION     0x02u
#define ST_MODE        0x03u
#define ST_TICK        0x04u /* 4 */
#define ST_PASSES      0x08u /* 4 */
#define ST_BUILD_ID    0x0Cu /* 4 */
#define ST_BUILD_FLAGS 0x10u
#define ST_CLOCK       0x11u
#define ST_ERRORS      0x12u
#define ST_BOOT_COUNT  0x13u
#define ST_RESET_CAUSE 0x14u
#define ST_LED         0x15u
#define ST_MAX_HANDLER 0x16u /* 2 */
#define ST_MAX_PASS    0x18u /* 2 */
#define ST_STACK_HW    0x1Au
#define ST_AGE         0x1Cu /* 2 */
#define ST_WITHHELD    0x1Eu /* 2 */
#define ST_CMDS        0x20u /* 2 */
#define ST_REFUSED     0x22u /* 2 */
#define ST_LAST_CMD    0x24u
#define ST_LAST_LEN    0x25u
#define ST_INT1        0x26u /* 2 */
#define ST_IOSC_COUNT  0x28u /* 2 */
#define ST_IOSC_CODE   0x2Au
#define ST_PINS        0x2Bu
#define ST_RELOAD      0x2Cu /* 2 */
#define ST_LOOPS5      0x2Eu /* 2 */
#define ST_RX_ERR      0x30u /* last E_* of the HDMI receiver (release state trail) */
#define ST_DISP_ERR    0x31u /* last E_* of the display service (release state trail) */
/* backlight PWM (spec/backlight.md BLD.OBS); images without it (LAB, crystal clock) keep these 0 */
#define ST_BL_STATE    0x32u /* BL_STATE_*, 0 = no PWM in this image or no backlight yet */
#define ST_BL_DUTY     0x33u /* per cent asked for */
#define ST_BL_FREQ     0x34u /* 2 */
#define ST_BL_ON       0x36u /* 2 */
#define ST_BL_LATE     0x38u /* 2 */
#define ST_BL_LATE_MAX 0x3Au /* 2 */
#define ST_BL_PERIODS  0x3Cu /* 2 */
#define ST_BL_ON_MIN   0x3Eu /* us */
#define ST_BL_OFF_MIN  0x3Fu /* us */
#define ST_SIZE        0x40u
#define ST_VERSION_V   0x01u
#define ST_MAGIC0_V    0x53u /* 'S' */
#define ST_MAGIC1_V    0x54u /* 'T' */
#define ST_STACK_NONE  0x7Fu /* ST_STACK_HW: the stack area is unused */
/* ST_BL_STATE values, (spec/debug_slave.md) */
#define BL_STATE_STEADY 1u /* on, no PWM (100 %) */
#define BL_STATE_PWM    2u
#define BL_STATE_OFF    3u

#define MODE_BOOT    0u
#define MODE_RUN     1u
#define MODE_SAFE    2u
#define MODE_HOLDOFF 3u
#define MODE_HELD    4u

#define STF_DEBUG   0x01u
#define STF_CLK_RUN 0x02u
/* LAB build (SILMA_LAB=1, spec/edp/lab.md); never set in a release image */
#define STF_LAB 0x04u

#define ERR_EDID  0x01u
#define ERR_IOSC  0x02u
#define ERR_M2PLL 0x04u
#define ERR_STACK 0x08u

/*
 * ---- M1a status block (spec/edp/debug_panel.md; XDATA D840-D89F, cleared by crt0). Export
 * only: the firmware never takes a decision from it (it lies in the DEBUG poke range).
 */
#define PL_MAGIC    0x00u /* 'P' 'L' */
#define PL_VERSION  0x02u
#define PL_STATE    0x03u
#define PL_ERROR    0x04u
#define PL_ERRCOUNT 0x05u
/* group A power-up: seq/display_power.tsv */
#define PL_GA_POWER_ENTRY 0x06u /* pwr_group_power_snapshot() at the entry of the power-up */
#define PL_GA_ISO_ENTRY   0x07u /* pwr_group_iso_snapshot() at the entry of the power-up */
#define PL_READY_WRITES   0x08u
#define PL_GA_POWER_AFTER 0x09u /* pwr_group_power_snapshot() after the power-up (last step) */
/* P38_D4 at the end of the last advisory lock poll (seq/dptx_cmu.tsv step 20) */
#define PL_CMU_D4 0x0Au
/* first read with P38_D4 bit 7 = 1 in that poll, 100 us units, 0xFF = not seen */
#define PL_CMU_TIME 0x0Bu
/* 2: first HPD poll that read 1, ms after FE21 = 1, 0xFFFF = T2 timeout */
#define PL_HPD_MS         0x0Cu
#define PL_ATTEMPTS       0x0Eu
#define PL_RETRAINS       0x0Fu
#define PL_CAPS           0x10u /* 16: DPCD 0x000-0x00F */
#define PL_LINK           0x20u /* 8: DPCD 0x200-0x207, each byte at its own offset */
#define PL_LINK_BW_SET    0x28u
#define PL_LANE_COUNT_SET 0x29u
#define PL_EDP_CONFIG_SET 0x2Au
#define PL_DOWNSPREAD_SET 0x2Bu
#define PL_T_VCC_ON       0x2Cu /* 4 */
#define PL_T_BL_ON        0x30u /* 4 */
#define PL_T_VCC_OFF      0x34u /* 4 */
#define PL_DRIVE          0x38u
#define PL_EFUSE          0x39u
#define PL_BG             0x3Au /* 3: R G B */
#define PL_BG_G           (PL_BG + 1u)
#define PL_BG_B           (PL_BG + 2u)
#define PL_AUX_EVENT      0x3Du
#define PL_AUX_REPLY      0x3Eu
#define PL_FLAGS          0x3Fu
#define PL_FAILS          0x40u
/* transmitter clock and safe-off: seq/sysclk_txoff.tsv */
#define PL_SYSCLK_ENTRY      0x41u /* edp_sysclk_snapshot() at the entry of the safe-off */
#define PL_SYSCLK_AFTER      0x42u /* edp_sysclk_snapshot() after its write */
#define PL_PIN_LANE_ENTRY    0x43u /* edptx_pin_lane_snapshot() before the safe-off write */
#define PL_PIN_AUX_ENTRY     0x44u /* edptx_pin_aux_snapshot() before the safe-off write */
#define PL_EFUSE_ST          0x45u
#define PL_PHY_RB            0x46u
#define PL_FIFO              0x47u
#define PL_DVS_MS            0x48u
#define PL_AUXT_1            0x49u
#define PL_AUXT_16           0x4Au
#define PL_ABORT_TRAN        0x4Bu
#define PL_ABORTS            0x4Cu
#define PL_FLAGS2            0x4Du
#define PL_BC_FOUND          0x4Eu
#define PL_CRC_SEQ           0x4Fu
#define PL_CRC               0x50u /* 6: P36_2D..P36_32 */
#define PL_CRC_LEN           6u
#define PL_TX_CLK_GATE_ENTRY 0x56u /* edptx_clk_gate_snapshot() at the entry of the safe-off */
#define PL_ABORT_FSM         0x57u
/* P9C_70 right before the last panel VCC on (seq/panel_on.tsv step 2c) */
#define PL_HPD_PRE 0x58u
/*
 * P9C_71 after the first AUX transaction of the bring-up (seq/link_training.tsv step
 * 2a)
 */
#define PL_HPD_FLAGS  0x59u
#define PL_HPD_LOW    0x5Au /* 2: P9C_7A, P9C_7B at the same time */
#define PL_AUX_PHYINT 0x5Cu /* P9D_F5 at the same time */
/* P38_D4 after the PHY settle, watchdog off (seq/panel_on.tsv step 23b) */
#define PL_CMU_PHY 0x5Du
/* 2: ms from FE21 = 1 to the end of the first transaction with a reply, 0xFFFF none */
#define PL_REPLY_MS  0x5Eu
#define PL_SIZE      0x60u
#define PL_VERSION_V 0x03u
#define PL_MAGIC0_V  0x50u /* 'P' */
#define PL_MAGIC1_V  0x4Cu /* 'L' */
#define PL_AUXT_NONE 0xFFu /* PL_AUXT_*: not measured */

/* PL_FLAGS bits */
#define PLF_GA_UP      0x01u
#define PLF_CMU_LOCKED 0x02u
#define PLF_HPD        0x04u
#define PLF_DCRC_ARMED 0x08u
#define PLF_BRINGUP    0x10u
#define PLF_TX_UP      0x20u
#define PLF_DCLK_UP    0x40u
/*
 * the CMU bring-up (seq/dptx_cmu.tsv) ran since the last CMU off or LAB CMU restart
 * (the VCC_ON precondition)
 */
#define PLF_CMU_PROG 0x80u
/* PL_FLAGS2 bits */
#define PLF2_RUNCLK    0x01u
#define PLF2_SAFEOFF   0x02u
#define PLF2_CRC_VALID 0x04u
#define PLF2_BC_OPEN   0x08u
/* safe mode: the transmitter off of the safe-mode path ran (seq/fault_paths.tsv) */
#define PLF2_SAFEMODE 0x10u
/* LAB builds: an option in effect, a written C5 23 row or a C5 22 restart */
#define PLF2_LAB_DIRTY 0x20u
/* the end of the group A power-up found P80_06 bit 4 = 1 and cleared it before phase 08 */
#define PLF2_GDI_KEPT 0x40u

/* ---- panel states (spec/edp/README.md) */
#define PS_OFF          0u
#define PS_GA_DOWN      1u
#define PS_OFF_WAIT     2u
#define PS_VCC_ON       3u
#define PS_LINK_CONFIG  4u
#define PS_TRAINING     5u
#define PS_VIDEO        6u
#define PS_LIT          7u
#define PS_RETRAIN      8u
#define PS_POWERING_OFF 9u
#define PS_FAULT        10u
#define PS_HELD_OFF     11u
#define PS_LAB_PARK     12u /* LAB builds only (spec/edp/lab.md) */

/* ---- error codes: 0 = no error, new codes appended */
#define E_OK 0x00u

/* M1a error codes (spec/edp/debug_panel.md) */
#define E_GA_FLAG     0x01u
#define E_VCCK        0x02u
#define E_CMU         0x03u
#define E_HPD         0x04u
#define E_AUX_D0      0x05u
#define E_AUX_CAPS    0x06u
#define E_LT_CR       0x07u
#define E_LT_EQ       0x08u
#define E_LINK_LOST   0x09u
#define E_RETRY_LIMIT 0x0Au
#define E_GA_STALE    0x0Bu
#define E_CLK         0x0Cu
#define E_EFUSE       0x0Du
#define E_PHY_RB      0x0Eu
#define E_DVS         0x0Fu
#define E_FIFO        0x10u
#define E_AUX_LT      0x11u
#define E_AUX_STUCK   0x12u

/* M1b receiver error codes (HR block byte 05, svc_hdmi; the design's state table) */
#define E_PWR_FLAG 0x13u /* a receiver power group switch flag did not rise */
#define E_PWR      0x14u /* power group end check failed */
#define E_RX_INIT  0x15u /* receiver init step failed */
#define E_RX_STALE 0x16u /* receiver state seen stale (no progress in its window) */
#define E_RATE     0x17u /* TMDS clock below the lowest band */
#define E_PHY      0x18u /* PHY lock step failed */
#define E_PHY_ROW  0x19u /* PHY band row read-back differs after one retry */
#define E_CDR      0x1Au /* lane count outside the clock-lane window */
#define E_FMT      0x1Bu /* signal kind or sync not seen in time */
#define E_VIDEO    0x1Cu /* video data not seen in time */
#define E_PKT      0x1Du /* AVI or general control packet not received in time */
#define E_MEAS     0x1Eu /* timing measure error or no stable result */
#define E_ARG      0x1Fu /* a block verb got a value it does not support (CRC point, clock) */

/* M1b display plan error codes (lib/disp_plan) */
#define E_PLAN_SIZE 0x20u /* input active size is not the panel's: no 1:1 plan */
#define E_PLAN_DPLL 0x21u /* no DPLL post divider fits the display clock */
#define E_ORDER     0x22u /* a verb ran before the verb that sets its input (see the verb) */
#define E_STREAM    0x23u /* the panel did not take the stream of a plan (no video link, or late) */
#define E_POLICY \
	0x24u /* the mode policy has no line-buffer plan for the input (reason in the decision) */

/* LAB write path error codes (ip/hdmi_rx/phy_rl6492_lab.c; E_ARG = the register is not a row) */
#define E_ARG_MASK 0x25u /* the value has bits outside the mask of its write-table row */
#define E_ARG_RULE 0x26u /* the value breaks the value rule of its write-table row */

/* M1b-gamma receiver out-of-range classes (svc_hdmi; HR rx err) */
#define E_FMT_CS    0x27u /* AVI colour space is not RGB (YCbCr input) */
#define E_FMT_DEPTH 0x28u /* general control packet colour depth is not 8 bits per colour */
#define E_INTERLACE 0x29u /* the capture reports alternating fields (interlaced input) */

/* M3 settings and flash engine (spec/settings/README.md, spec/flash/README.md) */
#define E_FLASH 0x2Au /* a program or erase read back different (FL.VERIFY) */
/*
 * E_BUSY: a value set before the settings load ended, the flash stayed busy past its longest erase
 * (svc_set), or a save waits for a dark window (SL.SPARE: the host log model's answer; svc_set
 * counts that wait and tries again)
 */
#define E_BUSY   0x2Bu
#define E_OPCODE 0x2Cu /* a DDC/CI request with an opcode Silma does not serve (lib/mccs) */

/* the panel service again (spec/edp/panel_id.md); 0x2F stays free for the settings store */
#define E_PANEL_ID   0x2Du /* the panel's own data name another panel than the image's */
#define E_PANEL_DATA 0x2Eu /* the image's data of the panel are bad (panel_block.md) */

/* firmware update (lib/upd.h, spec/update/) */
#define E_UPD_PKG   0x30u /* package or image header broken: magic, format, length, CRC, records */
#define E_UPD_ID    0x31u /* board, chip, home bank, bank rows or loader version do not fit */
#define E_UPD_ALLOW 0x32u /* a write outside the writer's allow list (refused, nothing written) */
#define E_UPD_KEYS  0x33u /* the key guard: keys not at the layout L1b place (UP.L1B.GUARD) */

/*
 * ---- return values of a step function (INTERFACES L6): STEP_DONE =
 * finished; 1..STEP_WAIT_MAX = not done, call again after that many ms (1 = next tick); STEP_FAIL =
 * failed, the reason is the E_* code from the block's <block>_error().
 */
#define STEP_DONE      0x00u
#define STEP_WAIT_MAX  200u
#define STEP_NEXT_TICK 0x01u /* the smallest wait: call again in the next kernel tick */
#define STEP_FAIL      0xFFu

/*
 * ---- panel id record (spec/edp/panel_id.md; XDATA D8D0-D8DE, cleared by crt0): what the
 * panel says about itself; no magic = it was not asked since the start. LAB builds have their block
 * there
 */
#define PID_MAGIC    0x00u /* 'I' 'D' */
#define PID_RESULT   0x02u /* PID_* below */
#define PID_RAW      0x03u /* PID_RAW_LEN bytes of the panel's EDID, of its last read */
#define PID_ID_LEN   4u    /* first of them: EDID bytes 8-11, maker id and product code */
#define PID_RAW_LEN  12u   /* behind it: EDID bytes 54-61, the preferred timing up to its height */
#define PID_SIZE     (PID_RAW + PID_RAW_LEN)
#define PID_MATCH    1u    /* the panel the image was made for */
#define PID_OTHER    2u    /* another panel: its supply was switched off */
#define PID_NOT_READ 3u    /* asked, but no readable answer */
#define PID_NO_SIZE  4u    /* read, but it names no size, and the panel file has no id */
#define PID_BAD_DATA 0x10u /* not asked: the image's data of the panel are bad, + PANEL_BAD_* */

/* ---- AUX request block of the deferred read A0 (XDATA D8A0-D8BF, cleared by crt0) */
#define AR_SEQ      0x00u
#define AR_STATE    0x01u
#define AR_ADDR     0x02u /* 3: bits 19:16, 15:8, 7:0 */
#define AR_ADDR_MID (AR_ADDR + 1u)
#define AR_ADDR_LO  (AR_ADDR + 2u)
#define AR_N        0x05u
#define AR_EVENT    0x06u
#define AR_REPLY    0x07u
#define AR_DATA     0x08u /* AR_DATA_LEN bytes */
#define AR_ATTEMPTS 0x18u
#define AR_ERR      0x19u
#define AR_SIZE     0x20u
#define AR_DATA_LEN (AR_ATTEMPTS - AR_DATA) /* bytes of the AR_DATA field: 16 */
#define ARS_IDLE    0u
#define ARS_PENDING 1u
#define ARS_RUNNING 2u
#define ARS_DONE    3u
#define ARS_FAILED  4u
#define ARS_NA      5u
#define ARS_BAD     6u

/*
 * ---- LAB builds (spec/edp/lab.md): options record D753-D755 (no-init) and LAB block
 * D8C0-D8FF (cleared at boot)
 */
#define LAB_REC_MAGIC      0x4Cu /* 'L' */
#define LAB_REC_KEY        0xA5u
#define LABO_SKIP_GDICLK   0x01u
#define LABO_SKIP_ADCBG    0x02u
#define LABO_ADD_CLKREST   0x04u
#define LABO_ADD_AUXPSCLK  0x08u
#define LABO_ADD_SBUIN     0x10u
#define LABO_CMU_NOWD      0x20u
#define LABO_PARK_ON_FAIL  0x40u
#define LABO_INVALID       0x80u /* a record with bit 7 set is not valid */
#define LAB_MAGIC          0x00u /* 'L' 'B' */
#define LAB_VERSION        0x02u
#define LAB_OPTS           0x03u
#define LAB_SEQ            0x04u
#define LAB_CMD            0x05u
#define LAB_STATE          0x06u
#define LAB_PARK_WHY       0x07u
#define LAB_PARK_LEFT      0x08u
#define LAB_REC_OUTCOME    0x09u
#define LAB_AUX_K          0x10u
#define LAB_AUX_PHYINT_PRE 0x11u
#define LAB_AUX_RXERR_PRE  0x12u
#define LAB_AUX_EVENT      0x13u
#define LAB_AUX_REPLY      0x14u
#define LAB_AUX_RX_COUNT   0x15u
#define LAB_AUX_RETRY_N    0x16u
#define LAB_AUX_FSM        0x17u
#define LAB_AUX_TIME       0x18u /* 2: 10 us units, 0xFFFF none in 30 ms */
#define LAB_AUX_END        0x1Au
#define LAB_AUX_PHYINT     0x1Bu
#define LAB_AUX_RXERR      0x1Cu
#define LAB_AUX_HPD_CTRL   0x1Du
#define LAB_AUX_HPD_EVENT  0x1Eu
#define LAB_AUX_ERR        0x1Fu
#define LAB_AUX_DATA       0x20u /* 8 */
#define LAB_CMU_V          0x28u
#define LAB_CMU_D4_PRE     0x29u
#define LAB_CMU_P00_PRE    0x2Au
#define LAB_CMU_P73_PRE    0x2Bu
#define LAB_CMU_FIRST      0x2Cu
#define LAB_CMU_D4_END     0x2Du
#define LAB_CMU_D4_10MS    0x2Eu
#define LAB_CMU_D4_100MS   0x2Fu
#define LAB_CMU_D4_1S      0x30u
#define LAB_CMU_READY_N    0x31u
#define LAB_CMU_READS      0x32u
#define LAB_CMU_D4_OFF     0x33u
#define LAB_CMU_D4_LATE    0x34u
#define LAB_W_ADDR         0x38u /* 2: high, low */
#define LAB_W_VALUE        0x3Au
#define LAB_W_BEFORE       0x3Bu
#define LAB_W_AFTER        0x3Cu
#define LAB_W_RESULT       0x3Du
#define LAB_SIZE           0x40u
#define LAB_VERSION_V      0x01u
#define LABS_IDLE          0u
#define LABS_RUNNING       2u
#define LABS_DONE          3u
#define LABS_FAILED        4u
#define LABS_NA            5u
#define LABS_REFUSED       6u

/* ---- group A power-up breadcrumb (spec/edp/power_domain.md; XDATA D750-D752, no-init) */
#define GA_BC_MAGIC 0x47u
#define GA_BC_KEY   0xA5u

/*
 * ---- crt0 snapshot of the panel pins (XDATA D76A-D76C, no-init scratch after the M0
 * snapshot): FE21, P10_31, P10_33 as the reset left them (open facts OF-VCCGLITCH, OF-SCALER-RESET)
 */
#define CRT0_PANEL_SNAP_LEN 3u

#endif /* SILMA_LIB_RECORDS_H */
