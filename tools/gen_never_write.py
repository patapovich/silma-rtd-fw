#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_never_write.py SPEC_DIR OUT_DIR [--with vga|mem]

Turns the never-write tables of the board SILMA_BOARD into the rules below: spec/chip/<chip>/never_write.tsv (keys R1.* = the
recovery rule, M1A.* = panel and eDP, M1B.* = receiver) and spec/board/<board>_never_write.tsv (the pins). The rows of another
chip and another board than the first stand over those of the first (CHIPS). What may be written to a pin is made from the file of the
board, hw/boards/<board>.conf (pin_rules), and has to say the same as the board's table, which is written by hand (compare).
  OUT_DIR/nw_rules.json  rules of the static never-write gate (tools/gates/gate_neverwrite.py), with the SCL-hold
                         path rules ('hold'), the write-order rules ('order') and the handler rules ('isr'); gate
                         dbgallow also reads it (no never-write target may be a poke target)

The spec's 'allowed' and 'rule' columns are prose, so the interpretation of every row is written down here (RULES)
and cross-checked against the spec: every spec key must have a rule, every rule key must be in the spec, the target
addresses must match, and every value a ONE_OF rule allows must appear in the spec's 'allowed' column.
Rule kinds: one_of (value in values; values allowed only in named functions; '*' = any value, only there), refuse
(no write), sfrbit (bits of the ports of the SFR space, first and last are bit addresses; values and functions as one_of, neither =
no write; and SPC_FNC, one byte that is never written), xram_window (no
constant-address write outside the named functions), funcs (writes of any value, only in the named functions: the
M1a read-modify-writes whose value the gate cannot follow), rmw (only in the named functions, and only as a
read-modify-write of the same register with one of the function's (mask, value) pairs: the gate proves the pair
from the generated code), and six that are not address
rules: see (the key is checked by the rule it names), emulator (checked in the emulator only), order, isr, rstvcc
and crt0 (path, handler, reset-path and crt0 rules, below), edges (BLD.PIN, a part of BL and isr), shown (M1B.HPD.SHOWN, a fact of the board that no
write is held against) and labtable (M1A.LAB / M1B.LAB.CDR / M1B.LAB.HDCP: the LAB write tables, checked by
gate dbgallow from the 'lab' section of the output).
The debug slave's peek and poke tables come from tools/gen_debug_tables.py (allowlists)."""
import collections, csv, json, os, re, sys

sys.path[:0] = [os.path.dirname(os.path.abspath(__file__))]
import gen_board  # noqa: E402
import target  # noqa: E402

# key: (first, last, static kind, values, values allowed only in the named functions)
#   kinds: one_of (value in values; '*' in the last field = any value, only in the named functions), refuse (no
#          write at all), sfrbit (port bits of the SFR space), xram_window (no constant-address write outside the
#          named functions). Inside a range rule a single-register rule of its own wins (more specific).
# M1a function names (svc/svc_panel*.c, ip/pwr/pwr_group.c, ip/edp/edp_*.c, ip/edp/aux.c, svc/svc_clk.c,
# chip/rl6492/gpio.c)
F_VCC_ON = ['_pnl_vcc_on']                  # FE21 = 1 (M1A.VCC.ON: only from state OFF with all conditions)
F_BL_ON = ['_pnl_bl_on']                    # FE23 = 0 (M1A.BL.ON: only at the end of the backlight check window)
F_BL_PWM = ['_bl_edge_at', '_bl_edge_now']  # FE23 = 0 (BLD.PIN: the edges of the DEBUG backlight PWM)
F_BANKCALL = ['sdcc_banked_call', 'sdcc_banked_ret']   # the code bank trampoline (kernel/bankcall.s)
F_HDCP_FLASH = ['_hdcp_flash_at', '_hdcp_flash_end']   # M5a: the HDCP key loader's read port (ip/hdcp/hdcp_rx.c)
F_GA_ON = ['_pwr_group_up', '_pwr_group_supply']     # the supply pin of group A on (RL6432)
F_GA = ['_pwr_group_up', '_pwr_group_release']      # P0_09 read-modify-writes without bit 3 (M1A.XTALSEL, M1A.GAOFF)
F_M2PLL = ['_clk_pll_on', '_clk_pll_wd_pulse', '_clk_pll_run',  # M0 phase 08, hal/clk_pll.c (M1a never writes P01_E0..E5)
           '_clk_pll_stop']                                  # power saving (spec/power/power.md P10)
F_EFUSE = ['_edptx_efuse_read']
F_EFUSE_DUMP = ['_edptx_efuse_dump']        # DEBUG builds only (ip/edp/edp_efuse_dbg.c, C5 4C, BL-159b)
# DP builds only (ip/typec/typec_trim.c, spec/chip/rl6492/seq/typec_trim.tsv): the read of the USB-C port's trims, its
# clock / type / address writes and its read start
F_EFUSE_TYPEC = ['_typec_trim', '_trim_start']
F_AUXPULL = ['_trim_bmc']                   # DP builds only: the AUX pull resistor trim out of that read's window
F_AUXCTL = ['_aux_issue', '_edptx_aux_hpd_init']
F_CHIP_PWR = ['_rx_switches_on', '_rx_release', '_chip_pwr_down']   # M1b receiver power groups (chip/rl6492/chip.c)
F_U3_OFF = ['_u3_group_off']              # the USB3 retimer group off (chip.c, amendment MG.U3OFF)
F_HDCP22_OFF = ['_hdcp22_group_off']      # the HDCP 2.2 group off (chip.c, amendment MG.HDCP22OFF)
F_RX_MAC = ['_hdmirx_mac_init']           # M1b receiver MAC init (ip/hdmi_rx/mac.c)
# M4, DP build only (make DP=1): the USB-C group power of seq dprx_power (ip/dp_rx/dp_pwr_rl6492.c, amendment
# M4.DPGRP) and the AUX power-saving clock of seq dprx_aux_init (ip/dp_rx/dp_rx.c, amendment M4.AUXPS)
F_DP_PWR = ['_chip_dp_pwr_up']
F_DP_AUX = ['_dprx_aux_init']
# LAB builds only (ip/lab/lab_hw.c, called by the option steps of svc/svc_lab.c), rule M1A.LABOPT: clock restore
# (option bit 2), AUX power-saving clock (bit 3), SBU pins input (bit 4)
F_LABOPT = ['_lab_hw_clk_restore', '_lab_hw_auxps_iosc', '_lab_hw_sbu_input']
# the functions that park the debug slave by its address (spec/debug_slave_park.md): phase 05 before its connect,
# the deliberate reset, the crash path, C5 05
PARK_FUNCS = ['_dbgslave_init', '_k_reset_deliberate', '_int2_crash', '_dbgslave_park']
# M3 (spec/flash/README.md): the flash engine
F_FLASH = ['_flash_cmd', '_flash_addr_set', '_flash_wrsr', '_flash_port_at', '_flash_port_end', '_flash_program']
# the share of slave 0 (spec/ddcci/README.md "Which slave"): FF23 = 0x6E (0x37) only in the switch to CI; slave 1 is
# never written after phase 05's park (m3-3i 2026-12-16)
F_CI = ['_dbgslave_to_ci']
# BL-155 (spec/led.md): the red LED's PWM0 duty, written only by the start of the LED PWM (hal/led_pwm.c)
F_LED_PWM = ['_led_pwm_on']
PINS = ('pins', None)      # what the file of the board decides: pin_rules()
# the key and cipher registers of an HDCP transmitter, at both places the family has them (M1A.HDCPTX, every chip)
HDCPTX = [(0x9C30, 0x9C6F, 'refuse', [], {}), (0x9C80, 0x9C92, 'refuse', [], {}), (0xBB30, 0xBB92, 'refuse', [], {})]
RULES = {
    'R1.ISP.DDC1':       (0xFF2E, 0xFF2E, 'one_of', [0x18], {0x19: ['_isr_exint1']}),
    'R1.ISP.VGA':        (0xFF1D, 0xFF1D, 'one_of', [0x18], {}),
    'R1.ISP.DDC0':       (0xFF20, 0xFF20, 'one_of', [0x18], {}),
    'R1.ISP.DDC2':       (0xFE66, 0xFE66, 'one_of', [0x18], {}),
    'R1.ISP.ADDR':       (0xFFEC, 0xFFEC, 'one_of', [0x94], {}),
    'R1.PIN.DDC1_SCL':   PINS,
    'R1.PIN.DDC1_SDA':   PINS,
    'R1.DDC1.CTRL1':     (0xFF2D, 0xFF2D, 'one_of', [0x74], {}),
    'R1.DDC1.EN':        (0xFF2C, 0xFF2C, 'one_of', [0x02, 0x03], {}),
    'R1.DDCRAM':         (0xFFE9, 0xFFE9, 'one_of', [0x81, 0x82], {}),
    'R1.IIC.ADDR':       (0xFF23, 0xFF23, 'one_of', [0x6A], {0xFE: PARK_FUNCS, 0x6E: F_CI}),   # 0xFE: park address (OF-PARK)
    'R1.IIC1.CH':        (0xFE86, 0xFE86, 'one_of', [0x07], {}),
    'R1.IIC1.ADDR':      (0xFE87, 0xFE87, 'one_of', [0x3D], {}),
    'R1.IIC1':           (0xFE88, 0xFE93, 'refuse', [], {}),   # FE8C: own rule below
    'R1.IIC1.IRQ':       (0xFE8C, 0xFE8C, 'one_of', [0x00], {}),
    'R1.RESET':          (0xFFEE, 0xFFEE, 'one_of', [0x44], {0x46: ['_int2_crash', '_k_reset_deliberate']}),
    'R1.ISPMODE':        (0xFF6F, 0xFF6F, 'refuse', [], {}),   # FL.PORT: never written (was flash_program's bit 5)
    'R1.FLASH':          [(0xFF60, 0xFF77, 'funcs', [], {'*': F_FLASH}),   # FF6C, FF6F: own rules
                          (0xFF78, 0xFF7A, 'funcs', [], {'*': F_FLASH + F_HDCP_FLASH}),  # M5a: read port address
                          (0xFF7B, 0xFF7B, 'funcs', [], {'*': F_FLASH}),   # port data: M3 program only
                          (0xFF7C, 0xFF7C, 'funcs', [], {'*': F_FLASH + F_HDCP_FLASH}),  # M5a: read port enable
                          (0xFF7D, 0xFF82, 'funcs', [], {'*': F_FLASH})],
    'R1.FLASH.READMODE': (0xFF6C, 0xFF6C, 'one_of', [0x40, 0x60], {}),
    'R1.WP':             PINS,
    'R1.WP.PIN':         PINS,
    'R1.XTAL.GATE':      (0x0001, 0x0001, 'refuse', [], {}),
    'R1.XTAL.EN':        (0x800E, 0x800E, 'refuse', [], {}),
    'R1.CLKSTOP':        (0xFFF2, 0xFFF2, 'refuse', [], {}),
    'R1.T2STOP':         (0xFFF0, 0xFFF0, 'refuse', [], {}),
    'BANK':              (0xFFFF, 0xFFFF, 'one_of', [0x00], {'*': F_BANKCALL}),
    'EDID.NACK':         (0xFFE5, 0xFFE5, 'one_of', [0x20, 0x00], {0x01: ['_dbgslave_edid_read'], 0x04: ['_dbgslave_bus_seen']}),
    'EDID.RAM':          (0xE000, 0xE7FF, 'xram_window', [], {'*': ['_edid_copy_and_check', '_ddc_edid_features', '_ddc_second_edid', '_ddc_dp_edid', '_ddc_vga_edid']}),
    'VBUS':              PINS,
    'CORE.WRS':          (0x8F, 0x8F, 'sfrbit', [], {}),    # SPC_FNC: no value allowed (gate NW-SFR)
    'PANEL':             PINS,
    'BL':                PINS,
    'BL.PIN':            PINS,
    # the pin function page (design:pin-park, spec/board/pcb800869_pins.tsv): no write to a register without a rule of
    # its own, here or among the M1A rules below
    'PIN.UNUSED':        (0x1000, 0x105D, 'refuse', [], {}),
    'PORT.UNUSED':       PINS,
    'PORT.BITS':         [(0x90, 0x97, 'sfrbit', [], {}), (0xB0, 0xB7, 'sfrbit', [], {})],      # P1 and P3; a pin's own rule wins
    'PIN.AUDIO':         PINS,
    'PIN.IR':            PINS,
    'VBUS.PIN':          PINS,
    'HPD.PIN':           PINS,
    'M1B.HPD.SHOWN':         PINS,
    '5V.PIN':            PINS,
    'PIN38':             PINS,
    'HOLD1':             PINS,
    'LED1.PIN':          PINS,
    'LED2.PIN':          PINS,
    'KEY.PIN':           PINS,
    'HPDSENSE':          (0x1045, 0x1045, 'rmw', [], {F_RX_MAC[0]: [(0x01, 0x00)]}),   # a row of table rx_hdmi14
    'AUXPULL':           (0x1046, 0x1046, 'funcs', [], {'*': F_AUXPULL}),
    'R1.SCAIF':          (0xFFF3,0xFFFB, 'refuse', [], {}),            # FFF4: own rule below
    'R1.SCAIF.ADDR':     (0xFFF4, 0xFFF4, 'one_of', [], {'*': ['_isr_exint0', '_isr_exint1', '_isr_timer1', '_isr_timer2',
                                                                       '_isr_ct_timer0', '_isr_ct_int3']}),
    'R1.MCUCLK.EXT':     (0xFFEF, 0xFFEF, 'refuse', [], {}),
    'R1.DDCRAMCTL':      (0xFFD0, 0xFFD4, 'refuse', [], {}),
    'R1.ISP.CHSEL':      (0xFFE0, 0xFFE0, 'refuse', [], {}),
    'R1.CACHE':          [(0xFDA2, 0xFDB2, 'refuse', [], {}),            # FDB3: the cache meter, LAB poke only
                          (0xFDB4, 0xFDCC, 'refuse', [], {})],
    # ---- M1a (panel and eDP); PANEL and BL above are the M1a rules M1A.VCC.ON and M1A.BL.ON
    'M1A.BL.ON':         PINS,
    'M1A.BL.FIRST':      PINS,
    'M1A.VCC.ON':        PINS,
    'M1A.RST.VCC':       PINS,
    'BL.PWM.PIN':       PINS,
    'M1A.CRT0.FIRST':   PINS,
    'M1A.CRT0.PINS':     PINS,
    'M1A.PIN78':         PINS,
    'M1A.PIN79':         PINS,
    'M1A.EDPPINS':       PINS,
    'M1A.AMP':           PINS,
    'M1A.XTALSEL':       (0x0009, 0x0009, 'funcs', [], {'*': F_GA}),
    'M1A.GAOFF':         [(0x0009, 0x0009, 'funcs', [], {'*': F_GA}),
                          (0x00F0, 0x00F0, 'funcs', [], {'*': ['_pwr_group_up'] + F_CHIP_PWR + F_DP_PWR})],  # M4.DPGRP: bits 2:1 only, bits 5:4 kept
    'M1A.OTHERGROUPS':   [(0x00F0, 0x00F0, 'funcs', [], {'*': ['_pwr_group_up'] + F_CHIP_PWR + F_DP_PWR}),  # ga: bits 5:4 (display_power #13); M4.DPGRP bit 2
                          (0x00F1, 0x00F1, 'funcs', [], {'*': F_CHIP_PWR}),     # M1b: receiver group isolation
                          (0x6F26, 0x6F26, 'funcs', [], {'*': F_CHIP_PWR}),     # M1b: receiver group
                          (0x6F27, 0x6F27, 'funcs', [], {'*': F_DP_PWR}),       # M4.DPGRP: USB-C group (DP build only)
                          (0x6F28, 0x6F28, 'funcs', [], {'*': F_U3_OFF}),       # MG.U3OFF: USB3 retimer group off
                          (0x6F29, 0x6F29, 'funcs', [], {'*': F_CHIP_PWR}),     # M1b: PHY group
                          (0x800B, 0x800B, 'funcs', [], {'*': F_HDCP22_OFF})],  # MG.HDCP22OFF: HDCP 2.2 group off
    'M1A.DISPTYPE':      (0x3900, 0x3900, 'one_of', [], {0x01: ['_pwr_group_ready_probe'], '*': ['_edptx_phy_on']}),
    # M1b: scaler_scaling (1:1 and scaled) writes only the FIFO clock field (bits 1:0, field write keeps bit 2), disp_bypass #52
    'M1A.SYSCLK':        (0x0022, 0x0022, 'funcs', [], {'*': ['_edp_sysclk_select', '_edp_sysclk_xtal', '_scaler_scaling']}),
    'M1A.M2PLL':         (0x01E0, 0x01E5, 'funcs', [], {'*': F_M2PLL}),
    'M1A.EFUSE.LOCK':    (0x24A0, 0x24A0, 'refuse', [], {}),
    # BL-159: proven by value, not only by the function: clock on, read (bits 7:5 = 010, program enable 0), clock off
    # BL-159b: the DEBUG eFuse dump (C5 4C, DEBUG builds) runs the same read with the same pairs; only its start
    # address is any value
    'M1A.EFUSE.PROG':    (0x24A3, 0x24A3, 'rmw', [], {f: [(0x01, 0x00), (0xE0, 0x40), (0x01, 0x01)]
                                                      for f in F_EFUSE + F_EFUSE_DUMP + F_EFUSE_TYPEC}),
    'M1A.EFUSE.ADDR':    [(0x24A1, 0x24A1, 'one_of', [], {0x1A: F_EFUSE, 0x00: F_EFUSE_TYPEC, 0x10: F_EFUSE_TYPEC,
                                                          '*': F_EFUSE_DUMP}),
                          (0x24A2, 0x24A2, 'rmw', [], {f: [(0x80, 0x80), (0x80, 0x00)]
                                                      for f in F_EFUSE + F_EFUSE_DUMP + F_EFUSE_TYPEC}),  # bit 7 only
                          (0x24A4, 0x24B5, 'refuse', [], {})],
    'M1A.AUXCTL':        (0x9DA3, 0x9DA3, 'funcs', [], {'*': F_AUXCTL}),
    'M1A.HDCPTX':        HDCPTX,
    'M1A.DPCDW':         ('emulator', None),
    # one driver of PWM0 in an image: the red LED's (BL-155, spec/led.md, hal/led_pwm.c) or, with BACKLIGHT=hw-pwm, the
    # backlight's (BL-170, spec/backlight.md, hal/bl_hw.c), which also has pin 80, open drain only
    'M1A.PWM':           PINS,
    'M1A.ISR':           PINS,
    # the backlight PWM of DEBUG images (spec/backlight.md)
    'BLD.PIN':           PINS,
    'BLD.ORDER':         PINS,
    # round 3 (spec/edp/aux_cmu_findings.md); rmw: {function: [(mask, value), ...]}
    'M1A.GDICLK':        (0x8006, 0x8006, 'rmw', [], {'_edp_gdiclk_select': [(0x1F, 0x1D)],     # sysclk_txoff step 14a
                                                      '_edp_gdiclk_xtal': [(0x10, 0x00)]}),     # display_power step 30, clock_save step 3
    'M1A.ADCBG':         [(0x00C6, 0x00C6, 'rmw', [], {'_edp_adc_bandgap': [(0x18, 0x08)]}),  # sysclk_txoff step 20a
                          (0x00D4, 0x00D4, 'rmw', [], {'_edp_adc_bandgap': [(0x0A, 0x08)]})], # sysclk_txoff step 20b
    'M1A.LABOPT':        [(0x4006, 0x4006, 'rmw', [], {F_LABOPT[0]: [(0x1F, 0x1D)],           # option bit 2
                                                      '_rx_release': [(0x1F, 0x1D)],           # M1b rx_power #23
                                                      '_chip_pwr_down': [(0x1F, 0x0D)]}),      # rx_power #44
                          (0x4007, 0x4007, 'rmw', [], {F_LABOPT[0]: [(0x1F, 0x14)],
                                                      '_rx_release': [(0x1F, 0x14)],           # M1b rx_power #24
                                                      '_chip_pwr_down': [(0x1F, 0x04)]}),      # rx_power #45
                          (0x000B, 0x000B, 'rmw', [], {F_LABOPT[1]: [(0x30, 0x00)],           # option bit 3
                                                      F_DP_AUX[0]: [(0x30, 0x00)]}),           # M4.AUXPS (DP build)
                          (0x1000, 0x1001, 'one_of', [], {0x00: [F_LABOPT[2]]})],                   # option bit 4
    'M1A.LAB':           ('labtable', None),
    # ---- M1b receiver (alpha: design:rx-rules HDCP closed / DDC slaves / HPD pin); P0_09 / P0_F0 stay M1A.GAOFF (F_GA)
    # M5a (design:hdcp): the key loader of ip/hdcp/hdcp_rx.c is the only writer of the download port and the HDCP port
    'M1B.HDCP.KEY':      (0x02C1, 0x02C1, 'funcs', [], {'*': ['_hdcp_stream_block']}),
    'M1B.HDCP.PORT':     (0x02C3, 0x02C4, 'funcs', [], {'*': ['_hdcp_stream_block', '_hdcp_rx_load', '_hdcp_rx_poll']}),
    'M1B.SCDC.ADDR':     (0x0219, 0x0219, 'rmw', [], {F_RX_MAC[0]: [(0x80, 0x00)]}),
    'M1B.HDCP.FLAGS':    (0x02A9, 0x02A9, 'one_of', [], {0xE4: F_RX_MAC, 0x00: ['_hdcp_rx_load'], 0x90: ['_hdcp_rx_load', '_hdcp_aksv_late', '_isr_exint0']}),
    'M1B.HPD':           PINS,
    # M1b beta-1 display watchdog (P0_0C): off / flag clear / armed, whole bytes (seq disp_fsync)
    'M1B.WDOG':          (0x000C, 0x000C, 'one_of', [0x00, 0x01, 0xAE], {}),
    # M1b gamma LAB CDR sweep table (spec/chip/rl6492/debug/video/lab_write_cdr.tsv): checked by gate dbgallow (LAB_CDR below)
    'M1B.LAB.CDR':       ('labtable', None),
    # the key form test (spec/hdcp/README.md): LAB poke rows on two never-write registers (LAB_HDCP below)
    'M1B.LAB.HDCP':      ('labtable', None),
}
# M1A.LAB (spec/edp/lab.md "LAB write table", row M1A.LAB): what gate dbgallow requires of every row of
# spec/chip/rl6492/debug/edp/debug_lab_write_allow.tsv, on top of "no never-write target": the pages, the gate per page, the registers
# a row may name on pages 9C, 38 and 55, the registers it never names, and the bits no mask may hold (the CMU power,
# the watchdog enable, the AUX swing, the two interrupt-enable / receive-mode bits of P9D_F5 and P9D_F7)
LAB = {'key': 'M1A.LAB',
       'pages': {'9C': 'TX', '9D': 'TX', '38': 'GA', '55': 'GA'},
       'only': {'9C': [[0x9C70, 0x9C7F]], '38': [[0x38D4, 0x38D4]], '55': [[0x5500, 0x5500], [0x5573, 0x5573]]},
       'never': [[0x9DA3, 0x9DAB], [0x9DB0, 0x9DB2], [0x9C72, 0x9C72], [0x38D5, 0x38D5]],
       'bits': [[0x9D61, 0xF0], [0x9DF5, 0x80], [0x9DF7, 0x80], [0x38D4, 0x80], [0x5500, 0x7F], [0x5573, 0xBF]],
       'source': 'spec/chip/rl6492/never_write.tsv M1A.LAB; spec/edp/lab.md'}
# M1B.LAB.CDR (design:lab-sweep, design:cdr-learning): what gate dbgallow requires of every row of
# spec/chip/rl6492/debug/video/lab_write_cdr.tsv, on top of "no never-write target" and "a register row of regs.tsv": pages 1D and 02,
# on page 02 only the decoder error-correction level (P02.B7 bits 7:5, never its debug output select 4:0), of 1D14
# only the spare bits 1:0 (never the bandgap, bias and input-pair bits) and of 1D17 only the level 7:4 (never the
# lane termination enables)
LAB_CDR = {'key': 'M1B.LAB.CDR', 'pages': ['1D', '02'], 'only': {'02': [[0x02B7, 0x02B7]]}, 'never': [],
           'bits': [[0x1D14, 0xFC], [0x1D17, 0x0F], [0x02B7, 0x1F]],
           'source': 'spec/chip/rl6492/never_write.tsv M1B.LAB.CDR; spec/chip/rl6492/debug/video/lab_write_cdr.tsv'}
# M1B.LAB.HDCP: the only never-write registers a poke row may name, in LAB builds
# only: [address, value mask, the never-write rule it opens], each behind the gate
LAB_HDCP = {'key': 'M1B.LAB.HDCP', 'gate': 'GA',
            'pokes': [[0x02C1, 0xFF, 'M1B.HDCP.KEY'], [0x02A9, 0x90, 'M1B.HDCP.FLAGS']],
            'source': 'spec/chip/rl6492/never_write.tsv M1B.LAB.HDCP; spec/chip/rl6492/debug/edp/debug_poke_allow_lab.tsv'}
# The path rules. {vcc} and {bl} are the level registers of the panel supply and of the backlight enable of the board, which path_rules()
# puts in from its file.
# M1A.BL.FIRST: in every function, the panel supply goes off only after the backlight went off on every path from the function's
# entry, with no other write of the backlight's level in between (spec/edp/safety.md: crt0, M0 phase 02, normal off and fault
# off each write both in one function)
ORDER_KEY = 'M1A.BL.FIRST'
# M1A.ISR: no interrupt handler writes the panel pins, a page of M1a or the eDP pin functions, except the crash path's
# backlight off (the panel supply never: M1A.RST.VCC) and the two levels of the backlight PWM (BLD.PIN; the INT1 poke of P36_2C goes through the generated poke table: gate dbgallow)
ISR = {'key': 'M1A.ISR', 'funcs': ['_isr_exint0', '_isr_exint1', '_isr_timer2', '_isr_timer1',
                                    '_bl_pwm_run', '_bl_edge_at', '_bl_edge_now', '_bl_pulse_short',
                                    '_bl_wake_set', '_steady', '_pulse_start', '_pulse_end', '_pulse_short',
                                    '_pulse_count', '_duty_take',
                                    '_isr_int2_wdt',
                                    '_int2_crash', '_isr_ct_timer0', '_isr_ct_int3'],
       'source': '{table} M1A.ISR'}
ISR_PAGES = [[0x0000, 0x01FF], [0x2400, 0x24FF], [0x3600, 0x36FF], [0x3800, 0x39FF], [0x5500, 0x55FF], [0x9C00, 0x9DFF]]
ISR_EDP_FNS = [0x1020, 0x1038]              # of the first board; on every other one a handler writes no pin function at all
# BLD.ORDER: in an image that holds the handler, a function that writes the backlight off has called the stop on every
# path before it. Exempt: no interrupt runs yet (crt0, the safe pin set-up) or any more (crash path, deliberate reset)
BLPWM = {'key': 'BLD.ORDER', 'handler': '_isr_timer1', 'stop': '_bl_pwm_stop',
         'starts': ['_bl_pwm_start', '_bl_pwm_set', '_bl_pwm_level', '_bl_pwm_tune'],
         'exempt': ['__crt0', '_gpio_safe_init', '_int2_crash', '_k_reset_deliberate', '_bl_edge_at', '_bl_edge_now'],
         'source': '{table} BLD.ORDER; spec/chip/rl6492/seq/bl_pwm.tsv'}
# M1A.RST.VCC (OF-VCCGLITCH, hardware review 2026-12-06): a function that writes the soft reset (FFEE with bit 1) does not write
# the panel supply at all: the chip reset itself and the next crt0 switch it off, once
RSTVCC = {'key': 'M1A.RST.VCC', 'reset': [0xFFEE, 0x02], 'source': '{table} M1A.RST.VCC; spec/chip/rl6492/seq/reset_paths.tsv steps 1b, 10b'}
# M1A.CRT0.PINS: crt0 writes the pins with a load behind them in this order (tools/gen_board.py early()), after its snapshot and before
# its first call (spec/chip/rl6492/seq/crt0.tsv steps 10b-10e)
CRT0 = {'key': 'M1A.CRT0.PINS', 'func': '__crt0', 'source': '{table} M1A.CRT0.PINS; spec/chip/rl6492/seq/crt0.tsv'}
# targets as the spec writes them (checked against the 'target' column)
SPEC_TARGET = re.compile(r'(MCU|P[0-9A-F]{2}|XDATA):0x([0-9A-F]{4})')

# Silma rules that are in no never-write table (spec/watchdog.md, "other FFEA writes: none in M0")
EXTRA_STATIC = {
    'WDT.CTRL':  (0xFFEA, 0xFFEA, 'one_of', [0xC7], {0x47: ['__crt0']}, 'spec/watchdog.md'),
    'WDT.TEST':  (0xFFEB, 0xFFEB, 'one_of', [0x18, 0x98, 0x1C, 0x90], {}, 'spec/chip/rl6492/seq/watchdog.tsv'),
}
# SCL-hold path rules (spec/chip/rl6492/never_write.tsv R1.ISP.DDC1, spec/chip/rl6492/seq/reset_paths.tsv): FF2E bit 0 holds SCL
# of the HDMI DDC; the reset paths release it (FF2E = 0x18) before they park the debug slave (FF28 = 0, FF23 = 0xFE,
# FF22 = 0: spec/debug_slave_park.md) or reset (FFEE bit 1); the crash path releases it with its first XDATA write.
HOLD = {'key': 'R1.ISP.DDC1', 'reg': 0xFF2E, 'mask': 0x01, 'release': 0x18,
        'park': [[0xFF28, 0x00], [0xFF23, 0xFE], [0xFF22, 0x00]],
        'reset': [0xFFEE, 0x02], 'release_first_in': ['_int2_crash'],
        'source': 'spec/chip/rl6492/never_write.tsv R1.ISP.DDC1, R1.RESET; spec/chip/rl6492/seq/reset_paths.tsv'}


# ---- another chip (CHIPS): the rows of its table stand in place of those with the same key and its rules here in place of RULES;
# ABSENT = the first one's rule says nothing about it (spec column allowed = 'not on this board' or 'chip').
ABSENT = ('absent', None)
# Every rule on a pin register is a fact of one board, so tables that leave out one of the first board's are refused (PIN.UNUSED, the refusal
# of them all, is any board's)
PIN_REGS = ((0xFE00, 0xFE48), (0x1000, 0x105D), (0x90, 0x97), (0xB0, 0xB7))
ANY_BOARD = ('PIN.UNUSED', 'PORT.BITS')


# P0_09 of the RL6432: isolation and reset of group A, towards 0 = connected and running; isolated only on the way off (power.md P11)
GA_BITS = {'_pwr_group_up': [(0x02, 0x00)], '_pwr_group_release': [(0x01, 0x00)], '_pwr_group_down': [(0x02, 0x02)]}
# P0_F0 of the RL6432: analog isolation, bit 4 group A, bit 3 group B
GA_ISO = {'_pwr_group_up': [(0x10, 0x00)], '_pwr_group_down': [(0x10, 0x10)], '_chip_pwr_up_step': [(0x08, 0x00)], '_chip_pwr_down': [(0x08, 0x08)]}
# the control byte of a power group with switches of its own: reset, isolation, weak and strong switch, one a write
G_SWITCH = {'_chip_pwr_up_step': [(0x01, 0x01), (0x10, 0x10), (0x20, 0x20), (0x02, 0x00), (0x01, 0x00)],
            '_chip_pwr_down': [(0x02, 0x02), (0x20, 0x00), (0x10, 0x00)]}
# P0_F1: their analog isolation, all five in one write
G_ISO = {'_chip_pwr_up_step': [(0x4F, 0x00)], '_chip_pwr_down': [(0x4F, 0x4F)]}
CHIPS = {
    'rl6432': dict({k: ABSENT for k in ('HPDSENSE', 'AUXPULL')}, **{
        'R1.ISP.DDC3':     (0xFE6F, 0xFE6F, 'one_of', [0x18], {}),
        'R1.IIC1.ADDR':    (0xFE87, 0xFE87, 'one_of', [0x3C], {}),
        'M1A.DISPTYPE':    (0x3900, 0x3900, 'one_of', [],
                            {0x01: ['_pwr_group_ready_probe'], '*': ['_edptx_phy_on', '_edptx_aux_hpd_init']}),
        'M1A.XTALSEL':     (0x0009, 0x0009, 'funcs', [], {'*': F_GA + ['_pwr_group_down']}),
        'M1A.GAOFF':       [(0x0009, 0x0009, 'rmw', [], GA_BITS), (0x00F0, 0x00F0, 'rmw', [], GA_ISO)],
        'M1A.OTHERGROUPS': [(0x00F1, 0x00F1, 'rmw', [], G_ISO), (0x6F24, 0x6F25, 'refuse', [], {}),
                            # one row a register: a step table may hold its writes then (tools/gen_seq.py SEQ-NW)
                            *((r, r, 'rmw', [], G_SWITCH) for r in range(0x6F20, 0x6F24)),
                            (0x6F26, 0x6F26, 'rmw', [], G_SWITCH), (0x6F27, 0x6F2F, 'refuse', [], {}), (0xC00A, 0xC00A, 'rmw', [], G_SWITCH)],
        'M1A.EFUSE.PROG':  (0x24A3, 0x24A3, 'refuse', [], {}),
        'M1A.EFUSE.ADDR':  [(0x24A1, 0x24A2, 'refuse', [], {}), (0x24A4, 0x24B5, 'refuse', [], {})],
        'M1A.LABOPT':      [(0x4006, 0x4006, 'rmw', [], {'_chip_pwr_up_step': [(0x1F, 0x1D)], '_chip_pwr_down': [(0x1F, 0x0D)]}),
                            (0x4007, 0x4007, 'rmw', [], {'_chip_pwr_up_step': [(0x1F, 0x14)], '_chip_pwr_down': [(0x1F, 0x0D)]}),
                            (0x000B, 0x000B, 'refuse', [], {})],
        # no image starts or assumes the frame memory (spec/board/rtd2556t_97.md "Frame memory"): line buffer clock = M2PLL
        'M1A.SYSCLK':      (0x0022, 0x0022, 'rmw', [], {'_scaler_scaling': [(0x83, 0x03)]}),
        'M1B.HDCP.KEY':    (0x71C1, 0x71C1, 'refuse', [], {}),
        'M1B.HDCP.PORT':   (0x71C3, 0x71C4, 'refuse', [], {}),
        'M1B.HDCP.PORT3':  (0x72C0, 0x72C4, 'refuse', [], {}),
        'M1B.SCDC.ADDR':   (0x7119, 0x7119, 'rmw', [], {F_RX_MAC[0]: [(0x80, 0x00)]}),
        'M1A.HDCPTX':      HDCPTX,
        'MEM.PLL':         (0x00F5, 0x00FE, 'refuse', [], {}),
        'MEM.CTRL':        (0x0400, 0x04FF, 'refuse', [], {}),
        # the gaps are the line buffer's own registers (ip/scaler/scaler.c)
        'MEM.STORE':       [(0x0500, 0x05B6, 'refuse', [], {}), (0x05BA, 0x05BB, 'refuse', [], {}), (0x05C0, 0x05CC, 'refuse', [], {}),
                            (0x05D1, 0x05E3, 'refuse', [], {}), (0x05E4, 0x05E4, 'one_of', [0x00], {}),   # no single or held frame
                            (0x05E5, 0x05F1, 'refuse', [], {}), (0x05F3, 0x05FF, 'refuse', [], {})],
        'M1B.HDCP.FLAGS':  (0x71A9, 0x71A9, 'one_of', [], {0xE4: F_RX_MAC, 0x90: ['_isr_exint0']}),
    }),
}


# ---- the pins of a board (hw/boards/<board>.conf) -------------------------------------------------------------------
# The writers of each use of a pin are facts of the firmware and stand here; which register, which function and which level come from
# the file of the board. The board's table spec/board/<board>_never_write.tsv is written by hand and says the same a second time:
# compare() holds every rule made here against it, so a wrong line of the file stops the build and does not become a rule.

# the registers of the pins: functions and levels of the ports, and the two port registers of the SFR space that hold one
PORT_REGS = (0xFE00, 0xFE48)
# the writers of the LED pins with a level the gate cannot follow: hal/led_soft.h and gpio.c
F_LEDS = ['_gpio_leds', '_isr_timer2', '_led_soft_set']
F_PWM_ON, F_PWM_OFF, F_PWM_DUTY = '_bl_pwm_ready', '_bl_pwm_end', '_bl_hw_duty'
# the dimming outputs that a driver knows: the block FF3A to FF54 by the channel of the backlight (spec/backlight.md, hal/bl_hw.c).
# PWM0 may be the red LED's as well (BL-155, spec/led.md, hal/led_pwm.c); one of the two is in an image
PWM_BLOCK = {
    0: [(0xFF3A, 0xFF3A, 'refuse', [], {}),
        (0xFF3B, 0xFF3B, 'rmw', [], {F_PWM_ON: [(0x03, 0x00)]}),                    # no first divider
        (0xFF3C, 0xFF3C, 'refuse', [], {}),
        (0xFF3D, 0xFF3D, 'rmw', [], {'_led_pwm_on': [(0x0F, 0x00)], F_PWM_ON: [(0x0F, 0x00)]}),     # divider bits 11:8
        (0xFF3E, 0xFF3E, 'one_of', [], {0x02: ['_led_pwm_on'], 0x0A: [F_PWM_ON]}),  # divider bits 7:0
        (0xFF3F, 0xFF45, 'refuse', [], {}),
        (0xFF46, 0xFF46, 'rmw', [], {'_led_pwm_on': [(0x01, 0x01)], F_PWM_ON: [(0x01, 0x01)]}),     # level LOW
        (0xFF47, 0xFF47, 'rmw', [], {F_PWM_ON: [(0x01, 0x00)]}),                    # no frame restart
        (0xFF48, 0xFF48, 'rmw', [], {'_led_pwm_on': [(0x01, 0x01)], '_led_pwm_off': [(0x01, 0x00)],         # enable
                                     F_PWM_ON: [(0xC0, 0x00), (0x01, 0x01)], F_PWM_OFF: [(0x01, 0x00)]}),   # and duty load
        (0xFF49, 0xFF49, 'rmw', [], {'_led_pwm_on': [(0x01, 0x01)], F_PWM_ON: [(0x01, 0x01)]}),     # both dividers
        (0xFF4A, 0xFF4A, 'funcs', [], {'*': F_LED_PWM + [F_PWM_DUTY]}),             # duty bits 11:4
        (0xFF4B, 0xFF4B, 'refuse', [], {}),
        (0xFF4C, 0xFF4C, 'funcs', [], {'*': F_LED_PWM + [F_PWM_DUTY]}),             # duty bits 3:0 (rmw)
        (0xFF4D, 0xFF52, 'refuse', [], {}),
        (0xFF53, 0xFF53, 'rmw', [], {F_PWM_ON: [(0x01, 0x00)]})],                   # 12 bits
    # PWM5 alone (hal/pwm.h); FF3A holds a watchdog enable as well
    5: [(0xFF3A, 0xFF3B, 'refuse', [], {}),
        (0xFF3C, 0xFF3C, 'rmw', [], {F_PWM_ON: [(0x0C, 0x00)]}),                    # first divider
        (0xFF3D, 0xFF42, 'refuse', [], {}),
        (0xFF43, 0xFF43, 'rmw', [], {F_PWM_ON: [(0x0F, 0x00)]}),                    # second divider 11:8
        (0xFF44, 0xFF44, 'refuse', [], {}),
        (0xFF45, 0xFF45, 'one_of', [], {0x00: [F_PWM_ON]}),                         # second divider 7:0
        (0xFF46, 0xFF46, 'rmw', [], {F_PWM_ON: [(0x20, 0x00)]}),                    # level HIGH
        (0xFF47, 0xFF47, 'rmw', [], {F_PWM_ON: [(0x20, 0x00)]}),                    # no frame restart
        (0xFF48, 0xFF48, 'rmw', [], {F_PWM_ON: [(0xC0, 0x00), (0x20, 0x20)], F_PWM_OFF: [(0x20, 0x00)]}),   # duty load, enable
        (0xFF49, 0xFF49, 'rmw', [], {F_PWM_ON: [(0x80, 0x00), (0x20, 0x20)]}),      # no gate, both dividers
        (0xFF4A, 0xFF50, 'refuse', [], {}),
        (0xFF51, 0xFF52, 'funcs', [], {'*': [F_PWM_DUTY]}),                         # duty 11:4, 3:0 (rmw)
        (0xFF53, 0xFF54, 'rmw', [], {F_PWM_ON: [(0x20, 0x00)]})]}                   # 12 bits, duty mode


DIM_PIN = 'BL.PWM.PIN'
HOT_PLUGS = (('HPD', 'hdmi_hpd'), ('HPD2', 'hdmi_hpd2'))      # the lines of the first and of the second HDMI connector
SEQUENCES = {'M1A.CRT0.FIRST': 0, 'M1A.CRT0.PINS': 1}     # rows about the order of the reset entry: which part of gen_board.early()


def dim_pin(b):
    p = b.by['bl_pwm']
    return (p.fn_reg, p.fn_reg, 'one_of', [], {p.fn: [F_PWM_ON], b.code(p, 'INPUT'): [F_PWM_OFF]})


def spans(found):
    """[(first, last, ...)] of [(register, what)] with neighbours that have the same `what` as one range"""
    out = []
    for a, what in sorted(found, key=lambda x: x[0]):
        if out and out[-1][1] == a - 1 and out[-1][2] == what:
            out[-1][1] = a
        else:
            out.append([a, a, what])
    return [tuple(x) for x in out]


def one(tl):
    """a rule with one tuple is the tuple"""
    return tl[0] if len(tl) == 1 else tl


class Board:
    """the pins of a board as the rules need them"""

    def __init__(self, root, name, first):
        self.name, self.first = name, first
        chip = target.chip_of(root, name)
        self.pins, self.setup = gen_board.load(root, name), gen_board.setup_of(root, chip)
        self.codes = gen_board.chip_values(root, chip)[0]
        self.by = {p.role: p for p in self.pins if p.role}
        conf_ = gen_board.conf.read(os.path.join(root, 'hw', 'boards', name + '.conf'), 'board')
        self.sound, self.infrared = conf_.get('board', 'audio'), conf_.get('board', 'infrared')

    def code(self, p, name):
        """the code of a function of the pin by its name in the register table, None without it"""
        return next((c for c, n in self.codes.get(p.fn_reg, {}).items() if n == name), None)

    def need(self, role):
        """the pin of a use or a job that every board has"""
        if role not in self.by:
            sys.exit('gen_never_write: hw/boards/%s.conf: the rules need the pin of "%s"' % (
                self.name, next((u for u, r in gen_board.USES.items() if r == role), role)))
        return self.by[role]

    def level(self, role):
        """the level register of a use that has to have one"""
        p = self.by.get(role)
        if p is None or p.level is None or p.level[0] != 'reg':
            sys.exit('gen_never_write: hw/boards/%s.conf: the rules need the pin "%s", on a pin with a level register' % (
                self.name, next(u for u, r in gen_board.USES.items() if r == role)))
        return p.level[1]

    def levels(self, roles):
        """the same for the uses of a list that the board has, as pins"""
        return [self.by[r] for r in roles if r in self.by and self.level(r) is not None]


def pin_rules(b):
    """{key: rule} of every row that the file of the board decides; ABSENT for a use that the board does not have. The level
    registers of the ports that are no pin's of the file are refused, but for the LEDs of the first board"""
    out = {}

    def fn(key, role, more=None):
        p = b.by.get(role)
        out[key] = ABSENT if p is None else (p.fn_reg, p.fn_reg, 'one_of', [p.fn], more or {})

    def level(key, role, free, only):
        """free: the values any function may write; only: {value: functions}"""
        p = b.by.get(role)
        if p is None:
            out[key] = ABSENT
        elif p.level[0] == 'sfr':
            a = p.level[1] + p.level[2]
            out[key] = (a, a, 'sfrbit', free, only)
        else:
            out[key] = (p.level[1], p.level[1], 'one_of', free, only)

    # the pairs of the lists of timings: never written
    for key, role in (('R1.PIN.DDC1_SCL', 'hdmi_ddc_scl'), ('R1.PIN.DDC1_SDA', 'hdmi_ddc_sda')):
        out[key] = (b.need(role).fn_reg, b.need(role).fn_reg, 'refuse', [], {})
    # the write protect of the flash. On a chip that sets every pin up at the start it is on from there; else the pin is an output in
    # the write window only
    wp = b.by.get('flash_protect')
    if wp is None:
        out['R1.WP'] = out['R1.WP.PIN'] = ABSENT
    elif wp.fn_step is not None:
        level('R1.WP', 'flash_protect', [wp.safe], {1 - wp.safe: ['_flash_open']})
        fn('R1.WP.PIN', 'flash_protect')
    else:
        level('R1.WP', 'flash_protect', [], {1 - wp.safe: ['_flash_open'], wp.safe: ['_flash_close']})
        out['R1.WP.PIN'] = (wp.fn_reg, wp.fn_reg, 'one_of', [], {wp.fn: ['_flash_open'], b.code(wp, 'INPUT'): ['_flash_close']})
    # the 5 V of the USB-C port: off, and no function switches it on
    level('VBUS', 'vbus_sw', [b.by['vbus_sw'].safe] if 'vbus_sw' in b.by else [], {})
    fn('VBUS.PIN', 'vbus_sw')
    # panel supply and backlight: one function each switches it on; the edges of the software PWM where the board can dim that way
    vcc, light = b.need('panel_vcc'), b.need('bl_en')
    dim = b.by.get('bl_pwm')
    soft = soft_dimming(b)
    level('PANEL', 'panel_vcc', [vcc.safe], {vcc.active: F_VCC_ON})
    fn('M1A.PIN78', 'panel_vcc')
    level('BL', 'bl_en', [light.safe], {light.active: F_BL_ON + (F_BL_PWM if soft else [])})
    fn('BL.PIN', 'bl_en')
    # the rows with a condition or a path in them. The first three say once more what the rule they name says, with the condition for a person;
    # path_rules() makes the others, and compare_paths() holds the words of the table against those
    out.update({'M1A.VCC.ON': ('see', 'PANEL'), 'M1A.BL.ON': ('see', 'BL'), 'M1A.PIN79': ('see', 'BL.PIN'), 'M1A.BL.FIRST': ('order', None),
                'M1A.RST.VCC': ('rstvcc', None), 'M1A.ISR': ('isr', None), 'BLD.ORDER': ('blpwm', None), 'BLD.PIN': ('edges', None) if soft else ABSENT})
    # the hot plug: which level shows the source a display is a fact of the board, both levels come from the one function
    for key, role in HOT_PLUGS:
        hpd = b.by.get(role)
        if hpd is None and role != 'hdmi_hpd':          # a board with one connector has no rows of a second one
            continue
        fn(key + '.PIN', role)
        out['M1B.%s.SHOWN' % key] = ABSENT if hpd is None else ('shown', None)
        if hpd is None:
            out['M1B.' + key] = ABSENT
        else:
            level('M1B.' + key, role, [], {hpd.active: ['_board_hdmi_hpd'],
                                           hpd.safe: (['_gpio_safe_init'] if hpd.level_step is not None else []) + ['_board_hdmi_hpd']})
    fn('5V.PIN', 'hdmi_5v')
    # the held pins: the function of the first one has the key of the first board's pin
    holds = sorted((p for p in b.pins if p.use and p.use.startswith('hold ')), key=lambda p: int(p.use.split()[1]))
    out['PIN38'] = out['HOLD1'] = ABSENT
    for n, p in enumerate(holds):
        fn('PIN38' if n == 0 else 'HOLD%d.PIN' % (n + 1), p.role)
        level('HOLD%d' % (n + 1), p.role, [p.safe], {})
    # the LEDs: PWM0 for the red one where its pin has it (hal/led_pwm.c)
    leds = b.levels(('led1', 'led2'))
    pwm0 = b.code(b.by['led1'], 'PWM0') if 'led1' in b.by else None
    fn('LED1.PIN', 'led1', None if pwm0 is None else {pwm0: F_LED_PWM})
    fn('LED2.PIN', 'led2')
    # on the first board both levels of an LED are free: its DEBUG images let a host poke them (PO.LED1, PO.LED2 of its debug tables), and
    # no poke may name the target of a rule
    if leds and not b.first:
        out['LED.LEVEL'] = one([(f, last, 'one_of', [], {on: F_LEDS, 1 - on: F_LEDS + ['_led_soft_erase_begin', '_gpio_safe_init'], '*': F_LEDS})
                                for f, last, on in spans([(p.level[1], p.active) for p in leds])])
    # the converter's lines of the buttons, the supply of the chip's group A, the amplifier
    keys = [(b.by[r].fn_reg, b.by[r].fn) for r in ('keys', 'keys2') if r in b.by]
    out['KEY.PIN'] = one([(f, last, 'one_of', [v], {}) for f, last, v in spans(keys)]) if keys else ABSENT
    if 'ga_supply' in b.by:
        p = b.by['ga_supply']
        level('GA.SUPPLY', 'ga_supply', [], {p.active: F_GA_ON, 1 - p.active: ['_pwr_group_down']})
        out['GA.SUPPLY.PIN'] = (p.fn_reg, p.fn_reg, 'one_of', [], {p.fn: F_GA_ON})
    amp = next(iter(b.levels(('amp_mute',))), None)
    out['M1A.AMP'] = ABSENT if amp is None else [(amp.level[1], amp.level[1], 'one_of', [], {amp.safe: ['_gpio_safe_init', '_audio_amp_mute']}),
                                                 (amp.fn_reg, amp.fn_reg, 'one_of', [], {amp.fn: ['_gpio_safe_init']})]
    # the pins with a fixed job in the chip that only one driver takes from their reset function
    for key, jobs, there, writer in (('PIN.AUDIO', 'audio_', b.sound == 'dac', '_audio_pins'),
                                     ('PIN.IR', 'ir', b.infrared in ('fitted', 'not fitted'), '_ir_pin'),
                                     ('M1A.EDPPINS', 'edp_', True, '_edptx_pins_init')):
        found = [(p.fn_reg, p.fn) for p in b.pins if p.use is None and p.kind == 'alt' and p.role.startswith(jobs)]
        out[key] = one([(f, last, 'one_of', [], {v: [writer]}) for f, last, v in spans(found)]) if there and found else ABSENT
    for k, part in SEQUENCES.items():
        out[k] = ('crt0', None) if gen_board.early(b.pins, b.setup)[part] else ABSENT
    # the dimming output of the chip, and its pin
    channel = int(re.match(r'PWM(\d)', b.codes[dim.fn_reg][dim.fn]).group(1)) if dim else 0
    if channel not in PWM_BLOCK or (pwm0 is not None and channel != 0):
        sys.exit('gen_never_write: hw/boards/%s.conf: no rules yet for pwm %d%s (PWM_BLOCK)' % (b.name, channel, ' beside a red LED on pwm 0' if pwm0 is not None else ''))
    gone = {f for f in ('_led_pwm_on', '_led_pwm_off') if pwm0 is None} | (set() if dim else {F_PWM_ON, F_PWM_OFF, F_PWM_DUTY})
    block = [without(t, gone) for t in PWM_BLOCK[channel]]
    pin = [dim_pin(b)] if dim else []
    out['M1A.PWM'] = block + (pin if b.first else [])
    out[DIM_PIN] = ABSENT if not pin else ('see', 'M1A.PWM') if b.first else pin[0]
    open_ = {p.level[1] for p in leds} if b.first else set()
    out['PORT.UNUSED'] = one([(f, last, 'refuse', [], {}) for f, last, _ in spans([(a, 0) for a in range(PORT_REGS[0], PORT_REGS[1] + 1) if a not in open_])])
    return out


def soft_dimming(b):
    """may the backlight's enable be switched fast to dim it: no dimming output of the chip, or one that not every copy of the board has"""
    dim = b.by.get('bl_pwm')
    return dim is None or any(w.startswith(gen_board.OPTION) for w in dim.words)


def without(rule, gone):
    """an address rule without the functions of a driver that the board has no use for; nobody left = refused"""
    first, last, kind, vals, only = rule
    left = {k: v for k, v in only.items() if k not in gone} if kind == 'rmw' else \
        {k: [f for f in v if f not in gone] for k, v in only.items() if set(v) - gone}
    return rule if left == only else (first, last, kind, vals, left) if left or vals else (first, last, 'refuse', [], {})


def path_rules(b, table):
    """the rules with a path in them for the pins of the board; table(key) = the table that has the row of the key"""
    vcc, light = b.level('panel_vcc'), b.level('bl_en')
    off, dark = b.by['panel_vcc'].safe, b.by['bl_en'].safe
    pins = [[vcc, vcc], [light, light]] if b.first else [list(PORT_REGS), [0x1000, 0x105D]]
    edges = [[f, light, v] for f in F_BL_PWM for v in (0, 1)] if soft_dimming(b) else []
    slots = [] if b.first else [['_isr_timer2', b.by[r].level[1], None] for r in ('led1', 'led2') if r in b.by]     # hal/led_soft.h; None = any value, the register has one bit
    late = gen_board.early(b.pins, b.setup)[1]

    def named(rule):
        return dict(rule, source=rule['source'].format(table=table(rule['key'])))

    return {'order': [{'key': ORDER_KEY, 'reg': vcc, 'value': off, 'after_reg': light, 'after_value': dark, 'source': '%s %s' % (table(ORDER_KEY), ORDER_KEY)}],
            'isr': dict(named(ISR), ranges=pins + ISR_PAGES + ([ISR_EDP_FNS] if b.first else []), **{'except': [['_int2_crash', light, dark]] + edges + slots}),
            'blpwm': dict(named(BLPWM), reg=light, value=dark), 'rstvcc': dict(named(RSTVCC), reg=vcc),
            'crt0': dict(named(CRT0), seq=[[p.level[1] if what == 'level' else p.fn_reg, p.safe if what == 'level' else p.fn] for what, p in late],
                         after_read=[b.by['bl_en'].fn_reg]) if late else None}


VALUE = r'(?:0x[0-9A-F]{2}|[01])'
PLACE = r'0x[0-9A-F]{4}(?:\.\.0x[0-9A-F]{4})?'
AFTER = re.compile(r'(?P<value>{0}) after (?:(?P<reg>0x[0-9A-F]{{4}}) = (?P<before>{0})|(?P<call>[a-z_]\w*)\(\))$'.format(VALUE))
IN_RESET = 'none in the reset paths'
NAME = r'[a-z_]\w*'
CLAUSE = re.compile(r'(?P<what>any value|{0}(?: and {0})*)(?: at (?P<at>{1}(?:(?:, | and ){1})*))?(?: by (?P<by>{2}(?:(?:, | and ){2})*))?$'.format(VALUE, PLACE, NAME))
TARGET = re.compile(r'SFR:P([0-3])\.([0-7])(?:\.\.P\1\.([0-7]))?$|(MCU|P[0-9A-F]{2}):(0x[0-9A-F]{4}(?:\.\.0x[0-9A-F]{4})?)$')


def places(text):
    """the addresses of 0x1020..0x1029 or 0x1020"""
    ends = [int(x, 16) for x in text.split('..')]
    if ends[-1] < ends[0]:
        sys.exit('gen_never_write: the range %s runs backwards' % text)
    return range(ends[0], ends[-1] + 1)


def addresses(row, errs):
    """the addresses of the column `target` of a pin in their order; a port bit P3.7 has the address of its bit, P1.0..P1.7 are eight"""
    out = []
    for part in row['target'].split(', '):
        m = TARGET.match(part)
        if not m:
            errs.append('%s: cannot read the target %r' % (row['key'], part))
        elif m.group(5):
            at = places(m.group(5))
            if m.group(4) != ('MCU' if at[0] >= 0xFD00 else 'P%02X' % (at[0] >> 8)):
                errs.append('%s: 0x%04X is not of %s' % (row['key'], at[0], m.group(4)))
            out += at
        else:
            bit = 0x80 + 0x10 * int(m.group(1))
            ends = int(m.group(2)), int(m.group(3) or m.group(2))
            if ends[1] < ends[0]:
                errs.append('%s: the range %s runs backwards' % (row['key'], part))
            out += range(bit + ends[0], bit + ends[1] + 1)
    return out


def words(row):
    """the column `allowed` without the notes in brackets, which stand at the end of a clause only"""
    return re.sub(r'\s*\([^()]*\)(?=\s*(?:;|$))', '', row['allowed']).strip()


def said(row, errs):
    """{address: {value: functions}} of a pin by its row of the table, functions None = every one, value '*' = any. The column `allowed`
    is 'none' or clauses divided by ;. A clause is VALUE [at ADDRESS] [by FUNCTION]: several values are joined by 'and', several addresses or
    functions by ', ' or 'and'; what stands in brackets at the end of a clause is a note for a person. Any other word is refused, so that no wording is taken
    for less than it says"""
    out = {a: {} for a in addresses(row, errs)}
    text = words(row)
    if text in ('none', 'none, except the registers with a row of their own'):
        return out
    for part in text.split(';'):
        m = CLAUSE.match(part.strip())
        if not m:
            errs.append('%s: cannot read %r of the column allowed (tools/gen_never_write.py said())' % (row['key'], part.strip()))
            continue
        vals = ['*'] if m.group('what') == 'any value' else [int(v, 0) for v in m.group('what').split(' and ')]
        funcs = frozenset(re.split(r', | and ', m.group('by'))) if m.group('by') else None
        at = [a for x in re.split(r', | and ', m.group('at')) for a in places(x)] if m.group('at') else list(out)
        for a in at:
            for v in vals:
                if a not in out:
                    errs.append('%s: 0x%04X is no target of the row' % (row['key'], a))
                elif v in out[a]:
                    errs.append('%s: the column allowed has %s twice for 0x%04X' % (row['key'], writers({v: None}), a))
                else:
                    out[a][v] = funcs
    return out


def made(rule):
    """the same of a rule"""
    out = {}
    for first, last, kind, vals, only in tuples(rule):
        for a in range(first, last + 1):
            out[a] = {} if kind == 'refuse' else {v: None for v in vals}
            out[a].update((v, frozenset(f.lstrip('_') for f in funcs)) for v, funcs in only.items())
    return out


def writers(x):
    return '; '.join('%s%s' % ('any value' if v == '*' else '0x%02X' % v, '' if f is None else ' by ' + ', '.join(sorted(f)))
                     for v, f in sorted(x.items(), key=str)) or 'nothing'


def compare(row, rule, errs):
    """a rule made from the file of the board against the row a person wrote: every address, value and function, in both directions"""
    differences(row, made(rule), errs)


def differences(row, a, errs):
    """what the file of the board makes, {address: {value: functions}}, against the row"""
    b = said(row, errs)
    if set(a) != set(b):
        errs.append('%s: by the file of the board and the pins of the chip it is about %s, by the table about %s' % (
            row['key'], *(', '.join('0x%04X' % x for x in sorted(set(p) - set(q))) or 'nothing more' for p, q in ((a, b), (b, a)))))
    for x in sorted(set(a) & set(b)):
        if a[x] != b[x]:
            errs.append('%s: 0x%04X: by the file of the board: %s; by the table: %s' % (row['key'], x, writers(a[x]), writers(b[x])))


def ruled(row, reg, value, errs):
    """a row 'VALUE after ...' about one register: its match, or None after a message"""
    m = AFTER.match(words(row))
    if addresses(row, errs) != [reg] or not m or int(m.group('value'), 0) != value:
        errs.append('%s: by the file of the board it is 0x%02X at 0x%04X after something, by the table %s: %s' % (row['key'], value, reg, row['target'], row['allowed']))
        return None
    return m


def compare_paths(b, at, pins, paths, errs):
    """the rows with a condition or a path in them (at: {key: row}) against the rules that the gate follows for them"""
    for key in ('M1A.VCC.ON', 'M1A.BL.ON', 'M1A.PIN79'):
        if key in at:
            compare(at[key], pins[pins[key][1]], errs)
    order, isr, pwm, rst = paths['order'][0], paths['isr'], paths['blpwm'], paths['rstvcc']
    if 'M1A.BL.FIRST' in at:
        m = ruled(at['M1A.BL.FIRST'], order['reg'], order['value'], errs)
        if m and (m.group('call') or (int(m.group('reg'), 16), int(m.group('before'), 0)) != (order['after_reg'], order['after_value'])):
            errs.append('M1A.BL.FIRST: by the file of the board after 0x%04X = 0x%02X, by the table %s' % (order['after_reg'], order['after_value'], at['M1A.BL.FIRST']['allowed']))
    if 'BLD.ORDER' in at:
        m = ruled(at['BLD.ORDER'], pwm['reg'], pwm['value'], errs)
        if m and '_%s' % m.group('call') != pwm['stop']:
            errs.append('BLD.ORDER: after %s() by the rule, by the table %s' % (pwm['stop'].lstrip('_'), at['BLD.ORDER']['allowed']))
    if 'M1A.RST.VCC' in at and (addresses(at['M1A.RST.VCC'], errs) != [rst['reg']] or words(at['M1A.RST.VCC']) != IN_RESET):
        errs.append('M1A.RST.VCC: by the file of the board %r for 0x%04X, by the table %s: %s' % (IN_RESET, rst['reg'], at['M1A.RST.VCC']['target'], at['M1A.RST.VCC']['allowed']))
    # who of the interrupt handlers writes what, out of all the registers they have to leave alone
    let = {a: {} for lo, hi in isr['ranges'] for a in range(lo, hi + 1)}
    for f, a, v in isr['except']:
        let[a].setdefault('*' if v is None else v, set()).add(f.lstrip('_'))
    if 'M1A.ISR' in at:
        differences(at['M1A.ISR'], let, errs)
    if 'BLD.PIN' in at and pins['BLD.PIN'] != ABSENT:
        light = b.level('bl_en')
        mine = {f.lstrip('_') for f in F_BL_PWM}
        differences(at['BLD.PIN'], {light: {v: fs & mine for v, fs in let[light].items() if fs & mine}}, errs)
    for key, role in HOT_PLUGS:
        shown = 'M1B.%s.SHOWN' % key
        if shown in at and pins.get(shown, ABSENT) != ABSENT:
            hpd = b.by[role]
            differences(at[shown], {hpd.level[1] + (hpd.level[2] if hpd.level[0] == 'sfr' else 0): {hpd.active: None}}, errs)


def in_order(row, steps, errs):
    """the writes of the reset entry, which is generated from the same file as the rule, against the order a person wrote: the targets of
    the row and as many values"""
    vals = words(row)
    said_ = [int(v, 0) for v in vals.split(', ')] if re.fullmatch(r'{0}(?:, {0})*'.format(VALUE), vals) else None
    want = [(p.fn_reg, p.fn) if what == 'fn' else (p.level[1] + (p.level[2] if p.level[0] == 'sfr' else 0), p.safe) for what, p in steps]
    at = addresses(row, errs)
    if said_ is None or len(said_) != len(at) or list(zip(at, said_)) != want:
        errs.append('%s: by the file of the board the reset entry writes %s, by the table %s = %s' % (
            row['key'], ', '.join('0x%04X = 0x%02X' % x for x in want), row['target'], row['allowed']))


def tuples(rule):
    """the address rules of one key (a list), or [] for one that is not about addresses alone"""
    if isinstance(rule, list):
        return rule
    if rule[0] in ('see', 'emulator', 'order', 'isr', 'rstvcc', 'crt0', 'labtable', 'blpwm', 'edges', 'shown', 'absent', 'pins'):
        return []
    return [rule]


# an image with an analog input (VGA=1, spec/vga/README.md "Never-write rules"): the converter's power bits open for its driver
VGA_TABLE = 'chip/%s/never_write_vga.tsv' % target.first()[1]
VGA_RULES = {
    'M1A.ADCBG':         [(0x00C6, 0x00C6, 'rmw', [], {'_edp_adc_bandgap': [(0x18, 0x08)],    # sysclk_txoff step 20a
                                                      '_vga_adc_on': [(0xE7, 0xC7)],         # vga_adc step 6
                                                      '_vga_adc_off': [(0xE7, 0x00)]}),      # vga_adc step 30
                          (0x00D4, 0x00D4, 'rmw', [], {'_edp_adc_bandgap': [(0x0A, 0x08)]})]}


# an image with the frame memory (spec/board/rtd2556t_97.md "Frame memory"): the switch of its supply, its clock, its
# controller and the frame store of page 05 open for its driver, each address only for the functions that need it
MEM_TABLE = 'board/%s_mem_never_write.tsv' % target.board()
F_MEM_SEQ = ['_frame_mem_seq']      # plays seq/tables_mem.tsv (ip/mem/mem_seq.c)
F_MEM_PORT = ['_block_at', '_port_busy', '_frame_mem_put', '_frame_mem_get']     # the test port (ip/mem/frame_mem.c)
F_MEM_DELAY = ['_frame_mem_delay', '_frame_mem_load', '_frame_mem_hold', '_frame_mem_half', '_frame_mem_clock_end']        # its delay lines (the same file)
F_MEM_LINE = ['_store_geometry', '_lines_geometry']                       # one row of words, or a line of a field or of a turned picture (ip/scaler/scaler.c)
F_MEM_START = ['_store_geometry', '_turn_geometry']                        # where a picture starts: the first line, and the last one for a turned picture (the same file)
F_MEM_FIELD = ['_fields_geometry', '_fields_leave']                       # the second block, of the other field (the same file)
MEM_RULES = {
    # the receiver of a second HDMI connector (ip/hdmi_rx/mac_port3.c, only in images with the frame memory): as M1B.SCDC.ADDR and M1B.HDCP.FLAGS
    'M1B.SCDC.PORT3':  (0x7219, 0x7219, 'rmw', [], {'_hdmirx3_mac_init': [(0x80, 0x00)]}),
    'M1B.HDCP.FLAGS3': (0x72A9, 0x72A9, 'one_of', [], {0xE4: ['_hdmirx3_mac_init']}),
    'MEM.SUPPLY':      (0xFE1F, 0xFE1F, 'one_of', [], {0x01: ['_frame_mem_supply']}),
    'MEM.SUPPLY.PIN':  (0x102F, 0x102F, 'one_of', [], {0x01: ['_frame_mem_supply']}),
    'MEM.PLL':         (0x00F5, 0x00FF, 'funcs', [], {'*': F_MEM_SEQ}),
    'MEM.CTRL':        [(0x0400, 0x04A3, 'funcs', [], {'*': F_MEM_SEQ}), (0x04A4, 0x04A4, 'funcs', [], {'*': F_MEM_SEQ + ['_frame_mem_restart']}),
                        (0x04A5, 0x04A7, 'funcs', [], {'*': F_MEM_SEQ}), (0x04A8, 0x04A8, 'funcs', [], {'*': F_MEM_SEQ + ['_frame_mem_restart']}),
                        (0x04A9, 0x04B7, 'funcs', [], {'*': F_MEM_SEQ}), (0x04B8, 0x04BC, 'funcs', [], {'*': F_MEM_PORT}),
                        (0x04BD, 0x04FF, 'funcs', [], {'*': F_MEM_SEQ + F_MEM_DELAY})],
    'MEM.STORE':       [(0x0500, 0x05A0, 'refuse', [], {}), (0x05A1, 0x05A2, 'funcs', [], {'*': ['_scaler_store_flags_clear']}),
                        (0x05A3, 0x05A7, 'refuse', [], {}), (0x05A8, 0x05AB, 'funcs', [], {'*': ['_store_geometry']}), (0x05AC, 0x05AC, 'funcs', [], {'*': F_MEM_LINE}),
                        (0x05AD, 0x05AF, 'funcs', [], {'*': F_MEM_START}), (0x05B0, 0x05B1, 'funcs', [], {'*': F_MEM_LINE}),
                        (0x05B2, 0x05B6, 'funcs', [], {'*': F_MEM_FIELD}), (0x05BA, 0x05BA, 'funcs', [], {'*': F_MEM_START}),
                        (0x05BB, 0x05BB, 'refuse', [], {}), (0x05C0, 0x05C0, 'funcs', [], {'*': ['_store_geometry']}), (0x05C1, 0x05C1, 'funcs', [], {'*': F_MEM_START}),
                        (0x05C2, 0x05C5, 'funcs', [], {'*': ['_store_geometry']}), (0x05C6, 0x05C8, 'funcs', [], {'*': F_MEM_START}),
                        (0x05C9, 0x05CA, 'funcs', [], {'*': F_MEM_LINE}), (0x05CB, 0x05CC, 'funcs', [], {'*': F_MEM_FIELD}), (0x05D1, 0x05E3, 'refuse', [], {}), (0x05E4, 0x05E4, 'one_of', [0x00], {'*': ['_store_guard']}),
                        (0x05E5, 0x05EA, 'funcs', [], {'*': ['_store_guard']}), (0x05EB, 0x05F1, 'refuse', [], {}), (0x05F3, 0x05F3, 'funcs', [], {'*': ['_store_turn_on', '_turn_leave']}),
                        (0x05F4, 0x05FF, 'refuse', [], {})],
    'M1A.SYSCLK':      (0x0022, 0x0022, 'rmw', [], {'_scaler_scaling': [(0x83, 0x03)], '_scaler_store_in': [(0x83, 0x00)], '_scaler_store_own': [(0x83, 0x00)], '_scaler_store_out': [(0x83, 0x03)]}),
}

# build switch: (its table, its rules, may it have keys no other table has)
SWITCHES = {'vga': (VGA_TABLE, VGA_RULES, False), 'mem': (MEM_TABLE, MEM_RULES, True)}


def switched(spec, name, rows, rules, errs):
    """-> (rows, rules) of an image with a build switch on: its own row takes the place of the one with its key"""
    table, own_rules, more = SWITCHES[name]
    own = {r['key']: r for r in read(spec, table)}
    for k in sorted(set(own) ^ set(own_rules)):
        errs.append('%s: in %s' % (k, '%s_RULES only' % name.upper() if k in own_rules else 'spec/%s only' % table))
    extra = sorted(set(own) - {r['key'] for r in rows})
    if not more:
        errs += ['%s: spec/%s has a row no other table has' % (k, table) for k in extra]
    return [own.get(r['key'], r) for r in rows] + [own[k] for k in extra if more], dict(rules, **own_rules)


def read(spec, name):
    """the rows of a table, each with the table's name in 'table'"""
    with open(os.path.join(spec, name), encoding='utf-8') as fh:
        rows = [dict(r, table='spec/' + name) for r in csv.DictReader(fh, delimiter='\t')]
    twice = sorted({r['key'] for r in rows if [x['key'] for x in rows].count(r['key']) > 1})
    if twice:
        sys.exit('gen_never_write: spec/%s: more than one row for %s' % (name, ', '.join(twice)))
    return rows


def rows_of(spec, errs):
    """-> (rows, rules, path rules) of the board SILMA_BOARD: the tables of the first chip and the first board, and over them,
    row by row, those of another chip and another board"""
    own_tree = os.path.dirname(os.path.abspath(spec))
    root = own_tree if os.path.isdir(os.path.join(own_tree, 'hw', 'boards')) else target.ROOT
    board, first = target.board(), target.first(root)
    chip = target.chip_of(root, board)
    try:
        b = Board(root, board, board == first[0])
        pins = pin_rules(b)
    except gen_board.SpecError as e:
        sys.exit('gen_never_write: %s' % e)
    rows = read(spec, 'chip/%s/never_write.tsv' % first[1]) + read(spec, 'board/%s_never_write.tsv' % first[0])
    both = sorted(k for k, n in collections.Counter(r['key'] for r in rows).items() if n > 1)
    if both:
        errs.append('%s: in the table of the first chip and in that of the first board' % ', '.join(both))
    rules = dict(RULES)
    for name, whose, ours in (('chip/%s/never_write.tsv' % chip, chip, CHIPS.get(chip)), ('board/%s_never_write.tsv' % board, board, pins)):
        if whose in first:
            continue
        if ours is None or not os.path.exists(os.path.join(spec, name)):
            sys.exit('gen_never_write: %s: no table spec/%s%s' % (whose, name, ', or no rules in CHIPS for it' if ours is None else ''))
        own = {r['key']: r for r in read(spec, name)}
        for k in sorted(set(own) ^ set(ours)):
            errs.append('%s: in %s' % (k, 'the rules of %s only' % whose if k in ours else 'spec/%s only' % name))
        rows = [own.pop(r['key'], r) for r in rows] + list(own.values())
        rules.update(ours)
    rules.update(pins)
    if not b.first:
        for k, rule in RULES.items():
            if k not in pins and k not in (CHIPS.get(chip) or {}) and k not in ANY_BOARD:
                errs += ['%s: 0x%04X is a pin of the first board, no table of the board %s has a row for it' % (k, t[0], board)
                         for t in tuples(rule) if any(t[0] <= hi and lo <= t[1] for lo, hi in PIN_REGS)]
    left = sorted(k for k, r in rules.items() if r == PINS)
    if left:
        errs.append('no rule was made from the pins for %s' % ', '.join(left))
    at = {r['key']: r for r in rows}
    for k in set(at) & set(rules):
        if (rules[k] == ABSENT) != (at[k]['allowed'] in ('not on this board', 'not on this chip')):
            errs.append('%s: "not on this board" or "chip" stands in only one of the table and the rules' % k)
    for k, rule in pins.items():
        if k in at and rule != ABSENT:
            if k in SEQUENCES:
                in_order(at[k], gen_board.early(b.pins, b.setup)[SEQUENCES[k]], errs)
            elif k == DIM_PIN and b.first:
                compare(at[k], dim_pin(b), errs)
            elif k != 'M1A.PWM' and tuples(rule):    # the fields of the block are PWM_BLOCK, not a matter of the file; main() holds the masks
                compare(at[k], rule, errs)
    for k in ANY_BOARD:
        if k in at:
            compare(at[k], rules[k], errs)
    paths = path_rules(b, lambda k: at[k]['table'] if k in at else 'no table')
    compare_paths(b, at, pins, paths, errs)
    return rows, rules, paths


def main():
    more = sys.argv[4] if len(sys.argv) == 5 and sys.argv[3] == '--with' and sys.argv[4] in SWITCHES else None
    if len(sys.argv) != (5 if more else 3):
        sys.exit('usage: gen_never_write.py SPEC_DIR OUT_DIR [--with %s]' % '|'.join(SWITCHES))
    spec, out = sys.argv[1], sys.argv[2]
    errs = []
    rows, rules, paths = rows_of(spec, errs)
    if more:
        rows, rules = switched(spec, more, rows, rules, errs)
    keys = [r['key'] for r in rows]
    for k in keys:
        if k not in rules:
            errs.append('spec key %s has no rule in gen_never_write.py' % k)
    for k in rules:
        if k not in keys:
            errs.append('rule %s is in no never-write table' % k)
    for r in rows:
        k = r['key']
        if None in r or None in r.values():
            # a lost or extra tab shifts every later column (csv fills missing fields with None, extras under None)
            errs.append('%s: the row has %s columns than its table header' % (k, 'more' if None in r else 'fewer'))
        if k not in rules:
            continue
        rule = rules[k]
        if not isinstance(rule, list) and rule[0] == 'see':
            if rule[1] not in rules:
                errs.append('%s: checked by rule %s, which does not exist' % (k, rule[1]))
            continue
        tl = tuples(rule)
        if not tl:
            continue
        first = tl[0][0]                    # the rule's tuples follow the spec's target order
        last = tl[-1][1]
        m = SPEC_TARGET.search(r['target'])
        if m:
            if int(m.group(2), 16) != first:
                errs.append('%s: spec target %s, rule starts at 0x%04X' % (k, r['target'], first))
            spec_last = int(re.findall(r'0x([0-9A-F]{4})', r['target'])[-1], 16)
            if spec_last != last:
                errs.append('%s: spec target %s, rule ends at 0x%04X' % (k, r['target'], last))
        elif r['target'].startswith('SFR:P'):
            bits = addresses(r, errs)
            if bits != [a for f, last_, *_ in tl for a in range(f, last_ + 1)]:
                errs.append('%s: spec target %s is not what the rule is for' % (k, r['target']))
        elif not r['target'].startswith('SFR:'):
            errs.append('%s: cannot read the spec target %r' % (k, r['target']))
        allowed = {int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})\b', r['allowed'])}
        spec_masks = {int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})\b', r['mask'])}
        for _, _, kind, vals, only_in in tl:
            if kind == 'one_of':
                for v in list(vals) + [x for x in only_in if x != '*']:
                    if v not in allowed:
                        errs.append('%s: value 0x%02X is not in the spec allowed set %r' % (k, v, r['allowed']))
            elif kind == 'rmw':
                # the mask of each pair lies inside one of the spec's masks, the value inside its mask
                for fn, pairs in only_in.items():
                    for m_, v_ in pairs:
                        if not any(m_ & (0xFF ^ sm) == 0 for sm in spec_masks):
                            errs.append('%s: %s mask 0x%02X is outside the spec masks %r' % (k, fn, m_, r['mask']))
                        if v_ & (0xFF ^ m_):
                            errs.append('%s: %s value 0x%02X has bits outside its mask 0x%02X' % (k, fn, v_, m_))
        if all(t[2] == 'refuse' for t in tl) and not r['allowed'].startswith('none'):
            errs.append('%s: rule refuses all writes but the spec allows %r' % (k, r['allowed']))
        # and the other way: a plain spec 'none' allows no writer (R1.ISPMODE kept flash_program's read-modify-write
        # after the spec's FL.PORT 'never written' of 9b446ce2); 'none (... by M1a)' rows have later writers
        if r['allowed'].strip() in ('none', 'none (never written)') and \
                any(t[2] in ('rmw', 'one_of', 'funcs') for t in tl):
            errs.append('%s: the spec allows %r but the rule lets code write it' % (k, r['allowed']))
    if HOLD['key'] not in RULES or RULES[HOLD['key']][0] != HOLD['reg'] or HOLD['release'] not in RULES[HOLD['key']][3]:
        errs.append('hold rules: %s must be FF2E with the release value 0x%02X allowed' % (HOLD['key'], HOLD['release']))
    if errs:
        for e in errs:
            print('gen_never_write: ' + e, file=sys.stderr)
        sys.exit(1)

    static = []
    tables = {r['key']: r['table'] for r in rows}
    for k, rule in rules.items():
        src = tables[k]
        for first, last, kind, vals, only_in in tuples(rule):
            if kind == 'rmw':
                oi = {fn: [[m_, v_] for m_, v_ in pairs] for fn, pairs in only_in.items()}
            else:
                oi = {('*' if v == '*' else '0x%02X' % v): f for v, f in only_in.items()}
            static.append({'key': k, 'first': first, 'last': last, 'kind': kind, 'values': vals,
                           'only_in': oi, 'source': src})
    for k, (first, last, kind, vals, only_in, src) in EXTRA_STATIC.items():
        static.append({'key': k, 'first': first, 'last': last, 'kind': kind, 'values': vals,
                       'only_in': {'0x%02X' % v: f for v, f in only_in.items()}, 'source': src})
    # FF6C has its own rule inside the R1.FLASH range: the more specific rule wins in the gate
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'nw_rules.json'), 'w') as fh:
        json.dump({'rules': static, 'hold': HOLD, 'order': paths['order'], 'isr': paths['isr'], 'blpwm': paths['blpwm'],
                   'rstvcc': paths['rstvcc'], 'crt0': paths['crt0'], 'lab': LAB, 'lab_cdr': LAB_CDR, 'lab_hdcp': LAB_HDCP}, fh, indent=1)

    print('gen_never_write: %d static rules' % len(static))


if __name__ == '__main__':
    main()
