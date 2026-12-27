#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_never_write.py SPEC_DIR OUT_DIR [--with vga]

Turns spec/never_write.tsv (recovery rule R1 and the M0 safe state) and spec/edp/never_write_panel.tsv (the panel and
eDP rules of M1a) and spec/video/never_write_video.tsv (receiver rules of M1b) into
  OUT_DIR/nw_rules.json  rules of the static never-write gate (tools/gates/gate_neverwrite.py), with the SCL-hold
                         path rules ('hold'), the write-order rules ('order') and the handler rules ('isr'); gate
                         dbgallow also reads it (no never-write target may be a poke target)

The spec's 'allowed' and 'rule' columns are prose, so the interpretation of every row is written down here (RULES)
and cross-checked against the spec: every spec key must have a rule, every rule key must be in the spec, the target
addresses must match, and every value a ONE_OF rule allows must appear in the spec's 'allowed' column.
Rule kinds: one_of (value in values; values allowed only in named functions; '*' = any value, only there), refuse
(no write), sfrbit (SFR bit, only cleared; no values = the SFR is never written), xram_window (no
constant-address write outside the named functions), funcs (writes of any value, only in the named functions: the
M1a read-modify-writes whose value the gate cannot follow), rmw (only in the named functions, and only as a
read-modify-write of the same register with one of the function's (mask, value) pairs: the gate proves the pair
from the generated code), and six that are not address
rules: see (the key is checked by the rule it names), emulator (checked in the emulator only), order, isr, rstvcc
and crt0 (path, handler, reset-path and crt0 rules, below), and labtable (M1A.LAB / M1B.LAB.CDR / M1B.LAB.HDCP: the LAB write tables, checked by
gate dbgallow from the 'lab' section of the output).
The rules of pins are facts of the first board. Another board (SILMA_BOARD) has a table of its own over them:
spec/board/<board>_never_write.tsv, its interpretation in BOARDS.
The debug slave's peek and poke tables come from tools/gen_debug_tables.py (allowlists)."""
import csv, json, os, re, sys

sys.path[:0] = [os.path.dirname(os.path.abspath(__file__))]
import target  # noqa: E402

# key: (first, last, static kind, values, values allowed only in the named functions)
#   kinds: one_of (value in values; '*' in the last field = any value, only in the named functions), refuse (no
#          write at all), sfrbit (SFR bit, only cleared), xram_window (no constant-address write outside the
#          named functions). Inside a range rule a single-register rule of its own wins (more specific).
# M1a function names (svc/svc_panel*.c, ip/pwr/pwr_group.c, ip/edp/edp_*.c, ip/edp/aux.c, svc/svc_clk.c,
# board/pcb800869/gpio.c)
F_VCC_ON = ['_pnl_vcc_on']                  # FE21 = 1 (M1A.VCC.ON: only from state OFF with all conditions)
F_BL_ON = ['_pnl_bl_on']                    # FE23 = 0 (M1A.BL.ON: only at the end of the backlight check window)
F_BL_PWM = ['_bl_edge_at', '_bl_edge_now']  # FE23 = 0 (BLD.PIN: the edges of the DEBUG backlight PWM)
F_BANKCALL = ['sdcc_banked_call', 'sdcc_banked_ret']   # the code bank trampoline (kernel/bankcall.s)
F_HDCP_FLASH = ['_hdcp_flash_at', '_hdcp_flash_end']   # M5a: the HDCP key loader's read port (ip/hdcp/hdcp_rx.c)
F_GA = ['_pwr_group_up', '_pwr_group_release']      # P0_09 read-modify-writes without bit 3 (M1A.XTALSEL, M1A.GAOFF)
F_M2PLL = ['_clk_pll_on', '_clk_pll_wd_pulse', '_clk_pll_run',  # M0 phase 08, hal/clk_pll.c (M1a never writes P01_E0..E5)
           '_clk_pll_stop']                                  # power saving (spec/power/power.md P10)
F_EFUSE = ['_edptx_efuse_read']
F_EFUSE_DUMP = ['_edptx_efuse_dump']        # DEBUG builds only (ip/edp/edp_efuse_dbg.c, C5 4C, BL-159b)
# DP builds only (ip/typec/typec_trim.c, spec/seq/typec_trim.tsv): the read of the USB-C port's trims, its
# clock / type / address writes and its read start
F_EFUSE_TYPEC = ['_typec_trim', '_trim_start']
F_AUXPULL = ['_trim_bmc']                   # DP builds only: the AUX pull resistor trim out of that read's window
F_AUXCTL = ['_aux_issue', '_edptx_aux_hpd_init']
F_CHIP_PWR = ['_rx_switches_on', '_rx_release', '_chip_pwr_down']   # M1b receiver power groups (chip/rl6492/chip.c)
F_U3_OFF = ['_u3_group_off']              # the USB3 retimer group off (chip.c, amendment MG.U3OFF)
F_HDCP22_OFF = ['_hdcp22_group_off']      # the HDCP 2.2 group off (chip.c, amendment MG.HDCP22OFF)
F_RX_MAC = ['_hdmirx_mac_init']           # M1b receiver MAC init (ip/hdmi_rx/mac.c)
# M4, DP build only (make DP=1): the USB-C group power of seq dprx_power (chip/rl6492/chip_dp.c, amendment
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
RULES = {
    'R1.ISP.DDC1':       (0xFF2E, 0xFF2E, 'one_of', [0x18], {0x19: ['_isr_exint1']}),
    'R1.ISP.VGA':        (0xFF1D, 0xFF1D, 'one_of', [0x18], {}),
    'R1.ISP.DDC0':       (0xFF20, 0xFF20, 'one_of', [0x18], {}),
    'R1.ISP.DDC2':       (0xFE66, 0xFE66, 'one_of', [0x18], {}),
    'R1.ISP.ADDR':       (0xFFEC, 0xFFEC, 'one_of', [0x94], {}),
    'R1.PIN.DDC1_SCL':   (0x1040, 0x1040, 'refuse', [], {}),
    'R1.PIN.DDC1_SDA':   (0x1041, 0x1041, 'refuse', [], {}),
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
    'R1.WP':             (0xFE02, 0xFE02, 'one_of', [0x00], {0x01: ['_flash_open']}),
    'R1.WP.PIN':         (0x1012, 0x1012, 'one_of', [0x01], {}),
    'R1.XTAL.GATE':      (0x0001, 0x0001, 'refuse', [], {}),
    'R1.XTAL.EN':        (0x800E, 0x800E, 'refuse', [], {}),
    'R1.CLKSTOP':        (0xFFF2, 0xFFF2, 'refuse', [], {}),
    'R1.T2STOP':         (0xFFF0, 0xFFF0, 'refuse', [], {}),
    'BANK':              (0xFFFF, 0xFFFF, 'one_of', [0x00], {'*': F_BANKCALL}),
    'EDID.NACK':         (0xFFE5, 0xFFE5, 'one_of', [0x20, 0x00], {0x01: ['_dbgslave_edid_read'], 0x04: ['_dbgslave_bus_seen']}),
    'EDID.RAM':          (0xE000, 0xE7FF, 'xram_window', [], {'*': ['_edid_copy_and_check', '_ddc_edid_features', '_ddc_dp_edid']}),
    'VBUS':              (0xB7, 0xB7, 'sfrbit', [0], {}),
    'CORE.WRS':          (0x8F, 0x8F, 'sfrbit', [], {}),    # SPC_FNC: no value allowed (gate NW-SFR)
    'PANEL':             (0xFE21, 0xFE21, 'one_of', [0x00], {0x01: F_VCC_ON}),     # M1A.VCC.ON
    'BL':                (0xFE23, 0xFE23, 'one_of', [0x01], {0x00: F_BL_ON + F_BL_PWM}),   # M1A.BL.ON, BLD.PIN
    'BL.PIN':            (0x1033, 0x1033, 'one_of', [0x02], {}),        # pin 79 only open drain (OF-BLEN)
    # the pin function page (design:pin-park, spec/board/pcb800869_pins.tsv): no write to a register without a rule of
    # its own, here or among the M1A rules below
    'PIN.UNUSED':        (0x1000, 0x105D, 'refuse', [], {}),
    'PIN.AUDIO':         (0x102C, 0x1030, 'one_of', [], {0x03: ['_board_audio_pins']}),
    'PIN.IR':            (0x100E, 0x100E, 'one_of', [], {0x05: ['_board_ir_pin']}),
    'VBUS.PIN':          (0x100F, 0x100F, 'one_of', [0x01], {}),
    'HPD.PIN':           (0x1014, 0x1014, 'one_of', [0x01], {}),
    '5V.PIN':            (0x1015, 0x1015, 'one_of', [0x00], {}),
    'PIN38':             (0x1017, 0x1017, 'one_of', [0x02], {}),
    'LED1.PIN':          (0x101E, 0x101E, 'one_of', [0x01], {0x05: F_LED_PWM}),
    'LED2.PIN':          (0x101F, 0x101F, 'one_of', [0x01], {}),
    'KEY.PIN':           (0x103B, 0x103B, 'one_of', [0x03], {}),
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
    # ---- M1a (spec/edp/never_write_panel.tsv); PANEL and BL above are the M1a rules M1A.VCC.ON and M1A.BL.ON
    'M1A.BL.ON':         ('see', 'BL'),
    'M1A.BL.FIRST':      ('order', None),
    'M1A.VCC.ON':        ('see', 'PANEL'),
    'M1A.RST.VCC':       ('rstvcc', None),
    'M1A.CRT0.PINS':     ('crt0', None),
    'M1A.PIN78':         (0x1031, 0x1031, 'one_of', [0x01], {}),
    'M1A.PIN79':         ('see', 'BL.PIN'),
    'M1A.EDPPINS':       [(0x1020, 0x1029, 'one_of', [], {0x04: ['_edptx_pins_init']}),
                          (0x1036, 0x1038, 'one_of', [], {0x03: ['_edptx_pins_init']})],
    'M1A.AMP':           [(0xFE24, 0xFE24, 'one_of', [], {0x01: ['_gpio_safe_init', '_board_amp_mute']}),
                          (0x1034, 0x1034, 'funcs', [], {'*': ['_gpio_safe_init']})],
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
    'M1A.DPCDW':         ('emulator', None),
    # one driver of PWM0 in an image: the red LED's (BL-155, spec/led.md, hal/led_pwm.c) or, with BACKLIGHT=hw-pwm, the
    # backlight's (BL-170, spec/backlight.md, hal/bl_hw.c), which also has pin 80, open drain only
    'M1A.PWM':           [(0xFF3A, 0xFF3A, 'refuse', [], {}),
                          (0xFF3B, 0xFF3B, 'rmw', [], {'_bl_pwm_ready': [(0x03, 0x00)]}),  # no first divider
                          (0xFF3C, 0xFF3C, 'refuse', [], {}),
                          (0xFF3D, 0xFF3D, 'rmw', [], {'_led_pwm_on': [(0x0F, 0x00)],      # divider bits 11:8
                                                       '_bl_pwm_ready': [(0x0F, 0x00)]}),
                          (0xFF3E, 0xFF3E, 'one_of', [], {0x02: ['_led_pwm_on'],           # divider bits 7:0
                                                          0x0A: ['_bl_pwm_ready']}),
                          (0xFF3F, 0xFF45, 'refuse', [], {}),
                          (0xFF46, 0xFF46, 'rmw', [], {'_led_pwm_on': [(0x01, 0x01)],      # level LOW
                                                       '_bl_pwm_ready': [(0x01, 0x01)]}),
                          (0xFF47, 0xFF47, 'rmw', [], {'_bl_pwm_ready': [(0x01, 0x00)]}),  # no frame restart
                          (0xFF48, 0xFF48, 'rmw', [], {'_led_pwm_on': [(0x01, 0x01)],      # enable
                                                       '_led_pwm_off': [(0x01, 0x00)],
                                                       '_bl_pwm_ready': [(0xC0, 0x00), (0x01, 0x01)],  # and duty load
                                                       '_bl_pwm_end': [(0x01, 0x00)]}),
                          (0xFF49, 0xFF49, 'rmw', [], {'_led_pwm_on': [(0x01, 0x01)],      # both dividers
                                                       '_bl_pwm_ready': [(0x01, 0x01)]}),
                          (0xFF4A, 0xFF4A, 'funcs', [], {'*': F_LED_PWM + ['_bl_hw_duty']}),   # duty bits 11:4
                          (0xFF4B, 0xFF4B, 'refuse', [], {}),
                          (0xFF4C, 0xFF4C, 'funcs', [], {'*': F_LED_PWM + ['_bl_hw_duty']}),   # duty bits 3:0 (rmw)
                          (0xFF4D, 0xFF52, 'refuse', [], {}),
                          (0xFF53, 0xFF53, 'rmw', [], {'_bl_pwm_ready': [(0x01, 0x00)]}),  # 12 bits
                          (0x1032, 0x1032, 'one_of', [], {0x04: ['_bl_pwm_ready'],         # pin 80: PWM0 open drain
                                                          0x00: ['_bl_pwm_end']})],
    'M1A.ISR':           ('isr', None),
    # the backlight PWM of DEBUG images (spec/backlight.md)
    'BLD.PIN':           ('see', 'BL'),
    'BLD.ORDER':         ('blpwm', None),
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
    # ---- M1b receiver (spec/video/never_write_video.tsv; alpha: design:rx-rules HDCP closed / DDC slaves / HPD pin); P0_09 / P0_F0 stay M1A.GAOFF (F_GA)
    # M5a (design:hdcp): the key loader of ip/hdcp/hdcp_rx.c is the only writer of the download port and the HDCP port
    'M1B.HDCP.KEY':      (0x02C1, 0x02C1, 'funcs', [], {'*': ['_hdcp_stream_block']}),
    'M1B.HDCP.PORT':     (0x02C3, 0x02C4, 'funcs', [], {'*': ['_hdcp_stream_block', '_hdcp_rx_load', '_hdcp_rx_poll']}),
    'M1B.SCDC.ADDR':     (0x0219, 0x0219, 'rmw', [], {F_RX_MAC[0]: [(0x80, 0x00)]}),
    'M1B.HDCP.FLAGS':    (0x02A9, 0x02A9, 'one_of', [], {0xE4: F_RX_MAC, 0x00: ['_hdcp_rx_load'], 0x90: ['_hdcp_rx_load', '_hdcp_aksv_late', '_isr_exint0']}),
    'M1B.HPD':           (0xFE04, 0xFE04, 'funcs', [], {'*': ['_gpio_safe_init', '_board_hdmi_hpd']}),
    # M1b beta-1 display watchdog (P0_0C): off / flag clear / armed, whole bytes (seq disp_fsync)
    'M1B.WDOG':          (0x000C, 0x000C, 'one_of', [0x00, 0x01, 0xAE], {}),
    # M1b gamma LAB CDR sweep table (spec/video/lab_write_cdr.tsv): checked by gate dbgallow (LAB_CDR below)
    'M1B.LAB.CDR':       ('labtable', None),
    # the key form test (spec/hdcp/README.md): LAB poke rows on two never-write registers (LAB_HDCP below)
    'M1B.LAB.HDCP':      ('labtable', None),
}
# M1A.LAB (spec/edp/lab.md "LAB write table", never_write_panel.tsv M1A.LAB): what gate dbgallow requires of every row of
# spec/edp/debug_lab_write_allow.tsv, on top of "no never-write target": the pages, the gate per page, the registers
# a row may name on pages 9C, 38 and 55, the registers it never names, and the bits no mask may hold (the CMU power,
# the watchdog enable, the AUX swing, the two interrupt-enable / receive-mode bits of P9D_F5 and P9D_F7)
LAB = {'key': 'M1A.LAB',
       'pages': {'9C': 'TX', '9D': 'TX', '38': 'GA', '55': 'GA'},
       'only': {'9C': [[0x9C70, 0x9C7F]], '38': [[0x38D4, 0x38D4]], '55': [[0x5500, 0x5500], [0x5573, 0x5573]]},
       'never': [[0x9DA3, 0x9DAB], [0x9DB0, 0x9DB2], [0x9C72, 0x9C72], [0x38D5, 0x38D5]],
       'bits': [[0x9D61, 0xF0], [0x9DF5, 0x80], [0x9DF7, 0x80], [0x38D4, 0x80], [0x5500, 0x7F], [0x5573, 0xBF]],
       'source': 'spec/edp/never_write_panel.tsv M1A.LAB; spec/edp/lab.md'}
# M1B.LAB.CDR (never_write_video.tsv M1B.LAB.CDR, design:lab-sweep, design:cdr-learning): what gate dbgallow requires of every row of
# spec/video/lab_write_cdr.tsv, on top of "no never-write target" and "a register row of regs.tsv": pages 1D and 02,
# on page 02 only the decoder error-correction level (P02.B7 bits 7:5, never its debug output select 4:0), of 1D14
# only the spare bits 1:0 (never the bandgap, bias and input-pair bits) and of 1D17 only the level 7:4 (never the
# lane termination enables)
LAB_CDR = {'key': 'M1B.LAB.CDR', 'pages': ['1D', '02'], 'only': {'02': [[0x02B7, 0x02B7]]}, 'never': [],
           'bits': [[0x1D14, 0xFC], [0x1D17, 0x0F], [0x02B7, 0x1F]],
           'source': 'spec/video/never_write_video.tsv M1B.LAB.CDR; spec/video/lab_write_cdr.tsv'}
# M1B.LAB.HDCP (never_write_video.tsv M1B.LAB.HDCP): the only never-write registers a poke row may name, in LAB builds
# only: [address, value mask, the never-write rule it opens], each behind the gate
LAB_HDCP = {'key': 'M1B.LAB.HDCP', 'gate': 'GA',
            'pokes': [[0x02C1, 0xFF, 'M1B.HDCP.KEY'], [0x02A9, 0x90, 'M1B.HDCP.FLAGS']],
            'source': 'spec/video/never_write_video.tsv M1B.LAB.HDCP; spec/edp/debug_poke_allow_lab.tsv'}
# M1A.BL.FIRST: in every function, a write of FE21 = 0x00 comes after a write of FE23 = 0x01 on every path from the
# function's entry, with no other FE23 write in between (spec/edp/safety.md: crt0, M0 phase 02, normal off and fault
# off each write both in one function)
ORDER = [{'key': 'M1A.BL.FIRST', 'reg': 0xFE21, 'value': 0x00, 'after_reg': 0xFE23, 'after_value': 0x01,
          'source': 'spec/edp/never_write_panel.tsv M1A.BL.FIRST'}]
# M1A.ISR: no interrupt handler writes the panel pins, a page of M1a or the eDP pin functions, except the crash path's
# FE23 = 0x01 (FE21 never: M1A.RST.VCC) and the two FE23 values of the backlight PWM (BLD.PIN; the INT1 poke of P36_2C goes through the generated poke table: gate dbgallow)
ISR = {'key': 'M1A.ISR', 'funcs': ['_isr_exint0', '_isr_exint1', '_isr_timer2', '_isr_timer1',
                                    '_bl_pwm_run', '_bl_edge_at', '_bl_edge_now', '_bl_pulse_short',
                                    '_bl_wake_set', '_steady', '_pulse_start', '_pulse_end', '_pulse_short',
                                    '_pulse_count', '_duty_take',
                                    '_isr_int2_wdt',
                                    '_int2_crash', '_isr_ct_timer0', '_isr_ct_int3'],
       'ranges': [[0xFE21, 0xFE21], [0xFE23, 0xFE23], [0x0000, 0x01FF], [0x2400, 0x24FF], [0x3600, 0x36FF],
                  [0x3800, 0x39FF], [0x5500, 0x55FF], [0x9C00, 0x9DFF], [0x1020, 0x1038]],
       'except': [['_int2_crash', 0xFE23, 0x01], ['_bl_edge_at', 0xFE23, 0x00], ['_bl_edge_at', 0xFE23, 0x01],
                  ['_bl_edge_now', 0xFE23, 0x00], ['_bl_edge_now', 0xFE23, 0x01]],
       'source': 'spec/edp/never_write_panel.tsv M1A.ISR'}
# BLD.ORDER: in an image that holds the handler, a function that writes the backlight off has called the stop on every
# path before it. Exempt: no interrupt runs yet (crt0, the safe pin set-up) or any more (crash path, deliberate reset)
BLPWM = {'key': 'BLD.ORDER', 'handler': '_isr_timer1', 'reg': 0xFE23, 'value': 0x01, 'stop': '_bl_pwm_stop',
         'starts': ['_bl_pwm_start', '_bl_pwm_set', '_bl_pwm_level', '_bl_pwm_tune'],
         'exempt': ['__crt0', '_gpio_safe_init', '_int2_crash', '_k_reset_deliberate', '_bl_edge_at', '_bl_edge_now'],
         'source': 'spec/edp/never_write_panel.tsv BLD.ORDER; spec/seq/bl_pwm.tsv'}
# M1A.RST.VCC (OF-VCCGLITCH, hardware review 2026-12-06): a function that writes the soft reset (FFEE with bit 1) writes
# no FE21 at all: the chip reset itself and the next crt0 switch panel VCC off, once
RSTVCC = {'key': 'M1A.RST.VCC', 'reg': 0xFE21, 'reset': [0xFFEE, 0x02],
          'source': 'spec/edp/never_write_panel.tsv M1A.RST.VCC; spec/seq/reset_paths.tsv steps 1b, 10b'}
# M1A.CRT0.PINS: crt0 writes these (address, value) pairs in this order, after its snapshot and before its first call
# (spec/seq/crt0.tsv steps 10b-10e)
CRT0 = {'key': 'M1A.CRT0.PINS', 'func': '__crt0',
        'seq': [[0xFE23, 0x01], [0xFE21, 0x00], [0x1033, 0x02], [0x1031, 0x01]],
        'after_read': [0x1033], 'source': 'spec/edp/never_write_panel.tsv M1A.CRT0.PINS; spec/seq/crt0.tsv'}
# targets as the spec writes them (checked against the 'target' column)
SPEC_TARGET = re.compile(r'(MCU|P[0-9A-F]{2}|XDATA):0x([0-9A-F]{4})')

# Silma rules that are not in never_write.tsv (spec/watchdog.md, "other FFEA writes: none in M0")
EXTRA_STATIC = {
    'WDT.CTRL':  (0xFFEA, 0xFFEA, 'one_of', [0xC7], {0x47: ['__crt0']}, 'spec/watchdog.md'),
    'WDT.TEST':  (0xFFEB, 0xFFEB, 'one_of', [0x18, 0x98, 0x1C, 0x90], {}, 'spec/seq/watchdog.tsv'),
}
# SCL-hold path rules (spec/never_write.tsv R1.ISP.DDC1, spec/seq/reset_paths.tsv): FF2E bit 0 holds SCL
# of the HDMI DDC; the reset paths release it (FF2E = 0x18) before they park the debug slave (FF28 = 0, FF23 = 0xFE,
# FF22 = 0: spec/debug_slave_park.md) or reset (FFEE bit 1); the crash path releases it with its first XDATA write.
HOLD = {'key': 'R1.ISP.DDC1', 'reg': 0xFF2E, 'mask': 0x01, 'release': 0x18,
        'park': [[0xFF28, 0x00], [0xFF23, 0xFE], [0xFF22, 0x00]],
        'reset': [0xFFEE, 0x02], 'release_first_in': ['_int2_crash'],
        'source': 'spec/never_write.tsv R1.ISP.DDC1, R1.RESET; spec/seq/reset_paths.tsv'}


# ---- another board (spec/board/<board>_never_write.tsv, the columns of spec/never_write.tsv): its rows stand in place of
# those with the same key and its rules here in place of RULES; ABSENT = the first board's rule says nothing about it
# (spec column allowed = 'not on this board'). Every rule on a pin register is a fact of one board, so a table that
# leaves one of the first board's is refused (PIN_REGS; PIN.UNUSED, the refusal of them all, is any board's).
ABSENT = ('absent', None)
PIN_REGS = ((0xFE00, 0xFE48), (0x1000, 0x105D), (0xB7, 0xB7))
ANY_BOARD = ('PIN.UNUSED', 'PORT.UNUSED')


def pins_of(vcc, vcc_off, bl, crt0, leds=()):
    """the rules with a path in them (ORDER, ISR, BLPWM, RSTVCC, CRT0) for a board whose panel supply is register vcc, off
    with the value vcc_off, and whose backlight enable is register bl, 1 = off as on the first board; leds = the level registers of LEDs that the
    slots of the Timer2 handler light (hal/led_soft.h; None = any value, the register has one bit)"""
    ranges = [r for r in ISR['ranges'] if not any(f <= r[0] <= last for f, last in PIN_REGS)]
    return {'order': [dict(ORDER[0], reg=vcc, value=vcc_off, after_reg=bl)],
            'isr': dict(ISR, ranges=[list(r) for r in PIN_REGS[:2]] + ranges, **{
                'except': [[fn, bl, v] for fn, _reg, v in ISR['except']] + [['_isr_timer2', a, None] for a in leds]}),
            'blpwm': dict(BLPWM, reg=bl), 'rstvcc': dict(RSTVCC, reg=vcc), 'crt0': crt0}


# the writers of the LED pins with a level the gate cannot follow: hal/led_soft.h and gpio.c
F_LEDS = ['_gpio_leds', '_isr_timer2', '_led_soft_set']
# P0_09 of the RL6432: isolation and reset of group A, only towards 0 = connected and running
GA_BITS = {'_pwr_group_up': [(0x02, 0x00)], '_pwr_group_release': [(0x01, 0x00)]}
BOARDS = {
    'rtd2556t_97': (dict({k: ABSENT for k in (
        'VBUS', 'PIN.AUDIO', 'PIN.IR', 'VBUS.PIN', '5V.PIN', 'PIN38', 'HPDSENSE', 'AUXPULL', 'M1A.CRT0.PINS', 'M1A.AMP')}, **{
        'PORT.UNUSED':     (0xFE00, 0xFE48, 'refuse', [], {}),
        'R1.ISP.DDC3':     (0xFE6F, 0xFE6F, 'one_of', [0x18], {}),
        'R1.PIN.DDC1_SCL': (0x100A, 0x100A, 'refuse', [], {}),
        'R1.PIN.DDC1_SDA': (0x100B, 0x100B, 'refuse', [], {}),
        'R1.IIC1.ADDR':    (0xFE87, 0xFE87, 'one_of', [0x3C], {}),
        'R1.WP':           (0xFE19, 0xFE19, 'one_of', [], {0x01: ['_flash_open'], 0x00: ['_flash_close']}),
        'R1.WP.PIN':       (0x1029, 0x1029, 'one_of', [], {0x01: ['_flash_open'], 0x00: ['_flash_close']}),
        'GA.SUPPLY':       (0xFE20, 0xFE20, 'one_of', [], {0x01: ['_pwr_group_up']}),
        'GA.SUPPLY.PIN':   (0x1030, 0x1030, 'one_of', [], {0x01: ['_pwr_group_up']}),
        'PANEL':           (0xFE12, 0xFE12, 'one_of', [0x01], {0x00: F_VCC_ON}),
        'M1A.EDPPINS':     [(0x1019, 0x101A, 'one_of', [], {0x06: ['_edptx_pins_init']}),
                            (0x101B, 0x101B, 'one_of', [], {0x03: ['_edptx_pins_init']})],
        'M1A.DISPTYPE':    (0x3900, 0x3900, 'one_of', [],
                            {0x01: ['_pwr_group_ready_probe'], '*': ['_edptx_phy_on', '_edptx_aux_hpd_init']}),
        'BL':              (0xFE14, 0xFE14, 'one_of', [0x01], {0x00: F_BL_ON}),
        'BL.PIN':          (0x1024, 0x1024, 'one_of', [0x02], {}),
        'BL.PWM.PIN':      (0x1025, 0x1025, 'one_of', [], {0x03: ['_bl_pwm_ready'], 0x00: ['_bl_pwm_end']}),
        'HPD.PIN':         (0x1033, 0x1033, 'one_of', [0x02], {}),
        'LED.LEVEL':       (0xFE24, 0xFE25, 'one_of', [], {0x00: F_LEDS, 0x01: F_LEDS + ['_led_soft_erase_begin', '_gpio_safe_init'], '*': F_LEDS}),
        'KEY.PIN':         (0x100C, 0x100D, 'one_of', [0x03], {}),
        'LED1.PIN':        (0x1034, 0x1034, 'one_of', [0x02], {}),
        'LED2.PIN':        (0x1035, 0x1035, 'one_of', [0x02], {}),
        'M1A.PIN78':       (0x1022, 0x1022, 'one_of', [0x01], {}),
        'M1A.XTALSEL':     (0x0009, 0x0009, 'funcs', [], {'*': F_GA}),
        'M1A.GAOFF':       [(0x0009, 0x0009, 'rmw', [], GA_BITS), (0x00F0, 0x00F0, 'rmw', [], {'_pwr_group_up': [(0x10, 0x00)]})],
        'M1A.OTHERGROUPS': [(0x00F1, 0x00F1, 'refuse', [], {}), (0x6F20, 0x6F2F, 'refuse', [], {})],
        'M1A.EFUSE.PROG':  (0x24A3, 0x24A3, 'refuse', [], {}),
        'M1A.EFUSE.ADDR':  [(0x24A1, 0x24A2, 'refuse', [], {}), (0x24A4, 0x24B5, 'refuse', [], {})],
        # hal/bl_hw.c: PWM5 alone (hal/pwm.h); FF3A holds a watchdog enable as well
        'M1A.PWM':         [(0xFF3A, 0xFF3B, 'refuse', [], {}),
                            (0xFF3C, 0xFF3C, 'rmw', [], {'_bl_pwm_ready': [(0x0C, 0x00)]}),   # first divider
                            (0xFF3D, 0xFF42, 'refuse', [], {}),
                            (0xFF43, 0xFF43, 'rmw', [], {'_bl_pwm_ready': [(0x0F, 0x00)]}),   # second divider 11:8
                            (0xFF44, 0xFF44, 'refuse', [], {}),
                            (0xFF45, 0xFF45, 'one_of', [], {0x00: ['_bl_pwm_ready']}),   # second divider 7:0
                            (0xFF46, 0xFF46, 'rmw', [], {'_bl_pwm_ready': [(0x20, 0x00)]}),   # level HIGH
                            (0xFF47, 0xFF47, 'rmw', [], {'_bl_pwm_ready': [(0x20, 0x00)]}),   # no frame restart
                            (0xFF48, 0xFF48, 'rmw', [], {'_bl_pwm_ready': [(0xC0, 0x00), (0x20, 0x20)],   # duty load, enable
                                                         '_bl_pwm_end': [(0x20, 0x00)]}),
                            (0xFF49, 0xFF49, 'rmw', [], {'_bl_pwm_ready': [(0x80, 0x00), (0x20, 0x20)]}),   # no gate, both dividers
                            (0xFF4A, 0xFF50, 'refuse', [], {}),
                            (0xFF51, 0xFF52, 'funcs', [], {'*': ['_bl_hw_duty']}),            # duty 11:4, 3:0 (rmw)
                            (0xFF53, 0xFF54, 'rmw', [], {'_bl_pwm_ready': [(0x20, 0x00)]})],  # 12 bits, duty mode
        'M1A.LABOPT':      [(0x4006, 0x4006, 'rmw', [], {'_chip_pwr_up_step': [(0x1F, 0x1D)], '_chip_pwr_down': [(0x1F, 0x0D)]}),
                            (0x4007, 0x4007, 'rmw', [], {'_chip_pwr_up_step': [(0x1F, 0x14)], '_chip_pwr_down': [(0x1F, 0x0D)]}),
                            (0x000B, 0x000B, 'refuse', [], {})],
        # no image starts or assumes the frame memory (spec/board/rtd2556t_97.md "Frame memory"): line buffer clock = M2PLL
        'M1A.SYSCLK':      (0x0022, 0x0022, 'rmw', [], {'_scaler_scaling': [(0x83, 0x03)]}),
        'MEM.PLL':         (0x00F5, 0x00FE, 'refuse', [], {}),
        'MEM.CTRL':        (0x0400, 0x04FF, 'refuse', [], {}),
        # the gaps are the line buffer's own registers (ip/scaler/scaler.c)
        'MEM.STORE':       [(0x0500, 0x05B6, 'refuse', [], {}), (0x05BA, 0x05BB, 'refuse', [], {}), (0x05C0, 0x05CC, 'refuse', [], {}),
                            (0x05D1, 0x05E3, 'refuse', [], {}), (0x05E4, 0x05E4, 'one_of', [0x00], {}),   # no single or held frame
                            (0x05E5, 0x05F1, 'refuse', [], {}), (0x05F3, 0x05FF, 'refuse', [], {})],
        'M1B.HDCP.KEY':    (0x71C1, 0x71C1, 'refuse', [], {}),
        'M1B.HDCP.PORT':   (0x71C3, 0x71C4, 'refuse', [], {}),
        'M1B.SCDC.ADDR':   (0x7119, 0x7119, 'rmw', [], {F_RX_MAC[0]: [(0x80, 0x00)]}),
        'M1B.HDCP.FLAGS':  (0x71A9, 0x71A9, 'one_of', [], {0xE4: F_RX_MAC, 0x90: ['_isr_exint0']}),
        'M1B.HPD':         (0xFE23, 0xFE23, 'one_of', [], {0x00: ['_board_hdmi_hpd'], 0x01: ['_board_hdmi_hpd']}),
    }), pins_of(vcc=0xFE12, vcc_off=0x01, bl=0xFE14, crt0=None, leds=(0xFE24, 0xFE25))),
}


def tuples(rule):
    """the address rules of one key (a list), or [] for see / emulator / order / isr / rstvcc / crt0 / absent"""
    if isinstance(rule, list):
        return rule
    if rule[0] in ('see', 'emulator', 'order', 'isr', 'rstvcc', 'crt0', 'labtable', 'blpwm', 'absent'):
        return []
    return [rule]


# an image with an analog input (VGA=1, spec/vga/README.md "Never-write rules"): the converter's power bits open for its driver
VGA_TABLE = 'spec/vga/never_write_vga.tsv'
VGA_RULES = {
    'M1A.ADCBG':         [(0x00C6, 0x00C6, 'rmw', [], {'_edp_adc_bandgap': [(0x18, 0x08)],    # sysclk_txoff step 20a
                                                      '_vga_adc_on': [(0xE7, 0xC7)],         # vga_adc step 6
                                                      '_vga_adc_off': [(0xE7, 0x00)]}),      # vga_adc step 30
                          (0x00D4, 0x00D4, 'rmw', [], {'_edp_adc_bandgap': [(0x0A, 0x08)]})]}


def vga_rows(spec, rows, rules, errs):
    """-> (rows, rules) of an image with an analog input: its own row takes the place of the one with its key"""
    with open(os.path.join(spec, 'vga', 'never_write_vga.tsv'), encoding='utf-8') as fh:
        own = {r['key']: r for r in csv.DictReader(fh, delimiter='\t')}
    for k in sorted(set(own) ^ set(VGA_RULES)):
        errs.append('%s: in %s' % (k, 'VGA_RULES only' if k in VGA_RULES else VGA_TABLE + ' only'))
    for k in sorted(set(own) - {r['key'] for r in rows}):
        errs.append('%s: %s has a row no other table has' % (k, VGA_TABLE))
    return [own.get(r['key'], r) for r in rows], dict(rules, **VGA_RULES)


def board_rows(spec, board, rows, errs):
    """-> (rows, rules, path rules, name of the table) of the board: the first board's, or those with the board's own
    table over them"""
    paths = {'order': ORDER, 'isr': ISR, 'blpwm': BLPWM, 'rstvcc': RSTVCC, 'crt0': CRT0}
    path = os.path.join(spec, 'board', board + '_never_write.tsv')
    if board == target.FIRST_BOARD:
        return rows, RULES, paths, None
    if board not in BOARDS or not os.path.exists(path):
        # a board whose files are those of the first one under another name (tests/host/test_target.py)
        if board not in BOARDS and not os.path.exists(path):
            return rows, RULES, paths, None
        sys.exit('gen_never_write: board %s: its table %s and its rules (BOARDS) go together' % (board, path))
    with open(path, encoding='utf-8') as fh:
        own = {r['key']: r for r in csv.DictReader(fh, delimiter='\t')}
    ours, paths = BOARDS[board]
    for k in sorted(set(own) ^ set(ours)):
        errs.append('%s: in %s' % (k, 'the rules of the board only' if k in ours else 'the table of the board only'))
    for k, r in own.items():
        if k in ours and (ours[k] == ABSENT) != (r['allowed'] == 'not on this board'):
            errs.append('%s: "not on this board" stands in only one of the table and the rules' % k)
    for k, rule in RULES.items():
        if k not in ours and k not in ANY_BOARD:
            for t in tuples(rule):
                if any(t[0] <= last and first <= t[1] for first, last in PIN_REGS):
                    errs.append('%s: 0x%04X is a pin of the first board, the table of board %s has no row for it' % (k, t[0], board))
    return ([own.get(r['key'], r) for r in rows] + [r for k, r in own.items() if k not in RULES], dict(RULES, **ours), paths,
            'spec/board/%s_never_write.tsv' % board)


def main():
    vga = sys.argv[3:] == ['--with', 'vga']
    if len(sys.argv) != (5 if vga else 3):
        sys.exit('usage: gen_never_write.py SPEC_DIR OUT_DIR [--with vga]')
    spec, out = sys.argv[1], sys.argv[2]
    rows = list(csv.DictReader(open(os.path.join(spec, 'never_write.tsv')), delimiter='\t'))
    for extra in (os.path.join(spec, 'edp', 'never_write_panel.tsv'), os.path.join(spec, 'video', 'never_write_video.tsv')):
        if os.path.exists(extra):
            rows += list(csv.DictReader(open(extra), delimiter='\t'))
    errs = []
    board = target.board()
    rows, rules, paths, own_table = board_rows(spec, board, rows, errs)
    if vga:
        rows, rules = vga_rows(spec, rows, rules, errs)
    keys = [r['key'] for r in rows]
    for k in keys:
        if k not in rules:
            errs.append('spec key %s has no rule in gen_never_write.py' % k)
    for k in rules:
        if k not in keys:
            errs.append('rule %s is not in spec/never_write.tsv' % k)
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
    for k, rule in rules.items():
        src = VGA_TABLE if vga and k in VGA_RULES else own_table if own_table and k in BOARDS[board][0] else \
            'spec/edp/never_write_panel.tsv' if k.startswith('M1A.') else 'spec/never_write.tsv'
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
