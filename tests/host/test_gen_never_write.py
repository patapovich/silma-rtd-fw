#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: tools/gen_never_write.py covers every row of the never-write tables (spec/chip/<chip>, spec/board) and
produces the expected rules of the static never-write gate (the debug slave's tables:
tests/host/test_gen_debug_tables.py)."""
import concurrent.futures, csv, json, os, re, shutil, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CHIP, BOARD = os.path.join('chip', 'rl6492', 'never_write.tsv'), os.path.join('board', 'pcb800869_never_write.tsv')
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


with tempfile.TemporaryDirectory() as d:
    r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_never_write.py'), os.path.join(ROOT, 'spec'), d],
                       capture_output=True, text=True)
    check(r.returncode == 0, 'generator failed: ' + r.stderr)
    nw = json.load(open(os.path.join(d, 'nw_rules.json')))
    rules = {x['key']: x for x in nw['rules']}
    rules_hold = nw.get('hold', {})

# an image with the analog input (VGA=1, spec/vga/README.md): the row M1A.ADCBG of its own table, every other rule the same
with tempfile.TemporaryDirectory() as d:
    r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_never_write.py'), os.path.join(ROOT, 'spec'), d, '--with', 'vga'],
                       capture_output=True, text=True)
    check(r.returncode == 0, 'generator failed with the analog input: ' + r.stderr)
    vga = json.load(open(os.path.join(d, 'nw_rules.json')))['rules']
    r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_never_write.py'), os.path.join(ROOT, 'spec'), d, '--with', 'x'],
                       capture_output=True, text=True)
    check(r.returncode != 0 and 'usage' in r.stderr, 'an unknown choice is refused')
check([x for x in vga if x['key'] != 'M1A.ADCBG'] == [x for x in nw['rules'] if x['key'] != 'M1A.ADCBG'],
      'the analog input changes its own row only')
adc, adc_vga = ({x['first']: x['only_in'] for x in t if x['key'] == 'M1A.ADCBG'} for t in (nw['rules'], vga))
check(list(adc[0xC6]) == ['_edp_adc_bandgap'], 'without the input only the panel start writes P00.C6')
check(adc_vga[0xD4] == adc[0xD4] and adc_vga[0xC6].pop('_edp_adc_bandgap', None) == adc[0xC6]['_edp_adc_bandgap'],
      'the panel start keeps its values, P00.D4 its row')
check(sorted(adc_vga[0xC6]) == ['_vga_adc_off', '_vga_adc_on'] and
      all(m & 0x18 == 0 for v in adc_vga[0xC6].values() for m, _v in v), 'two functions of the driver, never the bandgap bits')

# an image with the frame memory (spec/board/rtd2556t_97.md): its rows open the memory for its driver alone, the switch of the supply
# for one value of one function; every other rule the same, and without the switch both registers of the pin stay refused
with tempfile.TemporaryDirectory() as d:
    sets = []
    for more in ([], ['--with', 'mem']):
        r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_never_write.py'), os.path.join(ROOT, 'spec'), d] + more,
                           capture_output=True, text=True, env=dict(os.environ, SILMA_BOARD='rtd2556t_97'))
        check(r.returncode == 0, 'generator failed for the frame memory: ' + r.stderr)
        sets.append(json.load(open(os.path.join(d, 'nw_rules.json')))['rules'])
MEM_KEYS = {'M1B.SCDC.PORT3', 'M1B.HDCP.FLAGS3', 'MEM.SUPPLY', 'MEM.SUPPLY.PIN', 'MEM.PLL', 'MEM.CTRL', 'MEM.STORE', 'M1A.SYSCLK'}
check([x for x in sets[1] if x['key'] not in MEM_KEYS] == [x for x in sets[0] if x['key'] not in MEM_KEYS], 'the frame memory changes its own rows only')
# the receiver of a second HDMI connector is in these images only: one function sets it up, with the values of the first receiver
PORT3 = [{x['key']: x for x in t if x['key'] in ('M1B.SCDC.PORT3', 'M1B.HDCP.FLAGS3', 'M1B.HDCP.PORT3')} for t in sets]
check(sorted(PORT3[0]) == ['M1B.HDCP.PORT3'] and PORT3[0]['M1B.HDCP.PORT3'] == PORT3[1]['M1B.HDCP.PORT3'],
      'the HDCP key port of the second receiver stays refused in every image')
check(all('_hdmirx3_mac_init' in json.dumps(PORT3[1][k]) and '_hdmirx_mac_init' not in json.dumps(PORT3[1][k])
          for k in ('M1B.SCDC.PORT3', 'M1B.HDCP.FLAGS3')), 'the set-up of the second receiver alone')
for a in (0xFE1F, 0x102F):
    check(any(x['first'] <= a <= x['last'] and x['kind'] == 'refuse' for x in sets[0]) and not any(x['first'] == a == x['last'] for x in sets[0]),
          '%04X is refused without the frame memory' % a)
    one = [x for x in sets[1] if x['first'] == a == x['last']]
    check(len(one) == 1 and one[0]['values'] == [] and one[0]['only_in'] == {'0x01': ['_frame_mem_supply']}, '%04X takes a 1 from one function, never a 0' % a)

keys = []
for table in (CHIP, BOARD):
    with open(os.path.join(ROOT, 'spec', table)) as f:
        keys += [row['key'] for row in csv.DictReader(f, delimiter='\t')]
for k in (k for k in keys if not k.startswith(('M1A.', 'M1B.', 'BLD.')) and k not in ('BL.PWM.PIN', 'M1B.HPD.SHOWN')):     # (the rule of the first is in M1A.PWM)
    check(k in rules, 'spec key %s has no static rule' % k)
check(rules['R1.ISP.ADDR']['values'] == [0x94], 'ISP address only 0x94')
check(rules['R1.ISP.DDC1']['only_in'].get('0x19') == ['_isr_exint1'], 'SCL hold only in the INT1 handler')
check(set(rules['R1.RESET']['only_in'].get('0x46', [])) == {'_int2_crash', '_k_reset_deliberate'},
      'soft reset only in the reset paths')
check(rules['R1.PIN.DDC1_SCL']['kind'] == 'refuse', 'DDC pin function never written')
check(rules['BANK']['values'] == [0x00] and rules['BANK']['only_in'] == {'*': ['sdcc_banked_call', 'sdcc_banked_ret']},
      'code bank only 0, any bank only in the trampoline')
check(rules['WDT.CTRL']['values'] == [0xC7] and rules['WDT.CTRL']['only_in'].get('0x47') == ['__crt0'], 'watchdog values')


def rule_at(addr):
    """the gate's choice: the narrowest rule that covers addr"""
    best = None
    for r in nw['rules']:
        if r['kind'] != 'sfrbit' and r['first'] <= addr <= r['last']:
            if best is None or r['last'] - r['first'] < best['last'] - best['first']:
                best = r
    return best


# the review 2026-12-06: the second IIC slave, the flash port, the MCU-to-scaler interface, the external MCU clock,
# DDC RAM control, ISP channel select, the cache
# M3 (spec/flash/README.md, spec/ddcci/README.md): the flash engine owns its port; slave 1 stays as phase 05 parks it
# (m3-3i 2026-12-16: slave 1 on DDC1 silenced 0x35), DDC/CI shares slave 0 by its address
r = rule_at(0xFE86)
check(r and r['key'] == 'R1.IIC1.CH' and r['values'] == [0x07] and r['only_in'] == {},
      'FE86 only 0x07 (no channel), never 0x02 (DDC1)')
r = rule_at(0xFE87)
check(r and r['key'] == 'R1.IIC1.ADDR' and r['values'] == [0x3D] and r['only_in'] == {},
      'FE87 only 0x3D (parked)')
r = rule_at(0xFE8C)
check(r and r['key'] == 'R1.IIC1.IRQ' and r['values'] == [0x00], 'FE8C only 0x00')
for a in (0xFE88, 0xFE8B, 0xFE8D, 0xFE93):
    r = rule_at(a)
    check(r and r['key'] == 'R1.IIC1' and r['kind'] == 'refuse', '0x%04X never written (second IIC slave)' % a)
F_FLASH_FUNCS = ['_flash_cmd', '_flash_addr_set', '_flash_wrsr', '_flash_port_at', '_flash_port_end', '_flash_program']
for a in (0xFF60, 0xFF75, 0xFF76, 0xFF7B, 0xFF81, 0xFF82):
    r = rule_at(a)
    check(r and r['key'] == 'R1.FLASH' and r['kind'] == 'funcs' and
          sorted(r['only_in'].get('*', [])) == sorted(F_FLASH_FUNCS),
          '0x%04X written only by the flash engine' % a)
# M5a (design:hdcp): the read port's address and enable also in the HDCP key loader
for a in (0xFF78, 0xFF79, 0xFF7A, 0xFF7C):
    r = rule_at(a)
    check(r and r['key'] == 'R1.FLASH' and r['kind'] == 'funcs' and
          sorted(r['only_in'].get('*', [])) == sorted(F_FLASH_FUNCS + ['_hdcp_flash_at', '_hdcp_flash_end']),
          '0x%04X written only by the flash engine and the HDCP key loader' % a)
r = rule_at(0xFF6F)
check(r and r['kind'] == 'refuse', 'FF6F never written (FL.PORT: the flash engine programs through the port)')
r = rule_at(0xFE02)
check(r and r['values'] == [0x00] and r['only_in'] == {'0x01': ['_flash_open']}, 'FE02 /WP 1 only in flash_open')
r = rule_at(0x02C1)
check(r and r['key'] == 'M1B.HDCP.KEY' and r['kind'] == 'funcs' and r['only_in'].get('*') == ['_hdcp_stream_block'],
      'download port written only by the key stream')
check(rule_at(0xFF6C)['key'] == 'R1.FLASH.READMODE' and rule_at(0xFF6F)['key'] == 'R1.ISPMODE', 'FF6C/FF6F own rules')
for a in (0xFFF3, 0xFFF5, 0xFFF8, 0xFFFB):
    r = rule_at(a)
    check(r and r['key'] == 'R1.SCAIF' and r['kind'] == 'refuse', '0x%04X never written (MCU-to-scaler interface)' % a)
r = rule_at(0xFFF4)
check(r and r['key'] == 'R1.SCAIF.ADDR' and r['values'] == [] and
      set(r['only_in'].get('*', [])) == {'_isr_exint0', '_isr_exint1', '_isr_timer1', '_isr_timer2',
                                         '_isr_ct_timer0', '_isr_ct_int3'},
      'FFF4 only the handlers\' save and restore (INT0 = M1b receiver clock detector; Timer0 / INT3 = core test 7)')
for a, k in ((0xFFEF, 'R1.MCUCLK.EXT'), (0xFFD0, 'R1.DDCRAMCTL'), (0xFFD4, 'R1.DDCRAMCTL'), (0xFFE0, 'R1.ISP.CHSEL'),
             (0xFDA2, 'R1.CACHE'), (0xFDB2, 'R1.CACHE'), (0xFDB4, 'R1.CACHE'), (0xFDCC, 'R1.CACHE')):
    r = rule_at(a)
    check(r and r['key'] == k and r['kind'] == 'refuse', '0x%04X never written (%s)' % (a, k))
check(rule_at(0xFDA1) is None and rule_at(0xFDCD) is None, 'FDA1 and FDCD outside R1.CACHE')
check(rule_at(0xFDB3) is None, 'FDB3 (cache meter control) outside R1.CACHE (LAB poke row PO.CACHEMETER)')
check(rules['R1.T2STOP']['kind'] == 'refuse', 'FFF0 never written')
with open(os.path.join(ROOT, 'spec', CHIP)) as f:
    t2 = [x for x in csv.DictReader(f, delimiter='\t') if x['key'] == 'R1.T2STOP']
check(t2 and t2[0]['mask'] == '0x08', 'R1.T2STOP mask 0x08 (bit 3, as its rule)')
# OF-BLEN (board/pcb800869.md, backlight enable): BL_EN released (FE23 = 1) and pin 79 only open drain
check(rules['BL']['values'] == [0x01] and rule_at(0x1033)['key'] == 'BL.PIN' and rule_at(0x1033)['values'] == [0x02]
      and rule_at(0x1033)['only_in'] == {}, 'FE23 only 0x01, pin 79 function only 0x02 (open drain)')
# OF-PARK (spec/debug_slave_park.md): the debug slave address 0x6A anywhere, the park address 0xFE only in the park
# paths, never the ISP or EDID address
r = rules['R1.IIC.ADDR']
check(r['values'] == [0x6A] and set(r['only_in'].get('0xFE', [])) ==
      {'_dbgslave_init', '_k_reset_deliberate', '_int2_crash', '_dbgslave_park'} and
      r['only_in'].get('0x6E') == ['_dbgslave_to_ci'] and set(r['only_in']) == {'0xFE', '0x6E'} and
      not any(k in r['only_in'] for k in ('0x94', '0xA0')),
      'FF23: 0x6A, 0xFE only in the park paths, 0x6E only in the switch to CI, never 0x94/0xA0')
check(rules_hold.get('park') == [[0xFF28, 0x00], [0xFF23, 0xFE], [0xFF22, 0x00]],
      'the park the SCL-hold rules order after the release: FF28 = 0, FF23 = 0xFE, FF22 = 0')
# hold path rules for the never-write gate
check(rules_hold.get('reg') == 0xFF2E and rules_hold.get('release') == 0x18 and rules_hold.get('mask') == 0x01,
      'SCL-hold rule on FF2E, release 0x18')
check('_int2_crash' in rules_hold.get('release_first_in', []), 'crash path releases the hold first')
# ---- M1a, panel and eDP: every key is an address rule, a rule it names ('see'), the write-order
# rule, the handler rule or an emulator check
m1a = [k for k in keys if k.startswith(('M1A.', 'BLD.'))]
other = {o['key'] for o in nw.get('order', [])} | {nw.get('isr', {}).get('key')} | \
    {nw.get('rstvcc', {}).get('key'), nw.get('crt0', {}).get('key'), nw.get('lab', {}).get('key')} | \
    {nw.get('blpwm', {}).get('key')} | {'M1A.CRT0.FIRST', 'M1A.BL.ON', 'M1A.VCC.ON', 'M1A.PIN79', 'M1A.DPCDW', 'BLD.PIN'}
for k in m1a:
    check(k in rules or k in other, 'M1a key %s has no rule' % k)
check(rules['PANEL']['values'] == [0x00] and rules['PANEL']['only_in'] == {'0x01': ['_pnl_vcc_on']},
      'FE21 = 1 only in pnl_vcc_on (M1A.VCC.ON)')
check(rules['BL']['only_in'] == {'0x00': ['_pnl_bl_on', '_bl_edge_at', '_bl_edge_now']},
      'FE23 = 0 only in pnl_bl_on (M1A.BL.ON) and the backlight PWM handler (BLD.PIN)')
check(rule_at(0x1031)['key'] == 'M1A.PIN78' and rule_at(0x1031)['values'] == [0x01], 'pin 78 function only 0x01')
for a in (0x1020, 0x1029):
    r = rule_at(a)
    check(r['key'] == 'M1A.EDPPINS' and r['values'] == [] and r['only_in'] == {'0x04': ['_edptx_pins_init']},
          'P10_%02X only 0x04, only in edptx_pins_init' % (a & 0xFF))
for a in (0x1036, 0x1038):
    r = rule_at(a)
    check(r['key'] == 'M1A.EDPPINS' and r['only_in'] == {'0x03': ['_edptx_pins_init']}, 'P10_%02X only 0x03' % (a & 0xFF))
for a, k in ((0x24A0, 'M1A.EFUSE.LOCK'), (0x24A4, 'M1A.EFUSE.ADDR'), (0x24B5, 'M1A.EFUSE.ADDR'),
             (0xFF3A, 'M1A.PWM'), (0xFF3C, 'M1A.PWM'), (0xFF52, 'M1A.PWM')):
    r = rule_at(a)
    check(r and r['key'] == k and r['kind'] == 'refuse', '0x%04X never written (%s)' % (a, k))
# the boot read, the DEBUG dump C5 4C (BL-159b) and the USB-C port's trims (spec/chip/rl6492/seq/typec_trim.tsv)
EFUSE_FUNCS = ('_edptx_efuse_read', '_edptx_efuse_dump', '_typec_trim', '_trim_start')
check(rule_at(0x24A3)['kind'] == 'rmw' and
      rule_at(0x24A3)['only_in'] == {f: [[0x01, 0x00], [0xE0, 0x40], [0x01, 0x01]] for f in EFUSE_FUNCS},
      'P24_A3 only in the efuse reads and the dump, program enable never 1 (BL-159)')
check(rule_at(0x24A2)['kind'] == 'rmw' and
      rule_at(0x24A2)['only_in'] == {f: [[0x80, 0x80], [0x80, 0x00]] for f in EFUSE_FUNCS},
      'P24_A2 bit 7 only, in the efuse reads and the dump (BL-159)')
check(rule_at(0x24A1)['kind'] == 'one_of' and rule_at(0x24A1)['values'] == [] and
      rule_at(0x24A1)['only_in'] == {'0x1A': ['_edptx_efuse_read'], '0x00': ['_typec_trim', '_trim_start'],
                                       '0x10': ['_typec_trim', '_trim_start'], '*': ['_edptx_efuse_dump']},
      'P24_A1: 0x1A only in the boot read, 0x00 / 0x10 only for the USB-C trims, any address only in the DEBUG dump')
check(set(rule_at(0x0022)['only_in']['*']) == {'_edp_sysclk_select', '_edp_sysclk_xtal', '_scaler_scaling'},
      'M1A.SYSCLK: P0_22 only in sysclk_txoff, the power saving (P10) and the scaler fifo clock field write (1:1 and scaled)')
check(set(rule_at(0x0009)['only_in']['*']) == {'_pwr_group_up', '_pwr_group_release'}, 'P0_09 only in the group-A power-up')
check(rule_at(0x3900)['only_in'] == {'0x01': ['_pwr_group_ready_probe'], '*': ['_edptx_phy_on']}, 'P39_00 writers')
check(set(rule_at(0x9DA3)['only_in']['*']) == {'_aux_issue', '_edptx_aux_hpd_init'}, 'P9D_A3 writers')
check(set(rule_at(0x01E0)['only_in']['*']) == {'_clk_pll_on', '_clk_pll_wd_pulse', '_clk_pll_run', '_clk_pll_stop'},
      'M2PLL only in phase 08 and the power saving')
o = nw.get('order', [])
check(len(o) == 1 and o[0]['key'] == 'M1A.BL.FIRST' and (o[0]['reg'], o[0]['value'], o[0]['after_reg'],
      o[0]['after_value']) == (0xFE21, 0x00, 0xFE23, 0x01), 'order rule: FE21 = 0 after FE23 = 1')
i = nw.get('isr', {})
check(i.get('key') == 'M1A.ISR' and sorted(map(tuple, i.get('except', []))) ==
      [(f, 0xFE23, v) for f in ('_bl_edge_at', '_bl_edge_now') for v in (0, 1)] + [('_int2_crash', 0xFE23, 0x01)] and
      {'_isr_timer1', '_bl_pwm_run', '_bl_edge_at', '_bl_edge_now', '_pulse_count', '_duty_take'} <= set(i['funcs']) and
      [0xFE21, 0xFE21] in i.get('ranges', []) and [0x9C00, 0x9DFF] in i.get('ranges', []),
      'handler rule: only the crash path (FE23 = 1, OF-VCCGLITCH) and the backlight PWM (FE23) write a panel pin')
b = nw.get('blpwm', {})
check(b.get('stop') == '_bl_pwm_stop' and '_pnl_bl_off' not in b['exempt'] and '_pnl_vcc_off' not in b['exempt'],
      'backlight PWM rule: the stop before every backlight-off write of the panel service (BLD.ORDER)')
# OF-VCCGLITCH (hardware review 2026-12-06): no FE21 write where the chip is reset; crt0 writes the panel pins in order
r = nw.get('rstvcc', {})
check(r.get('key') == 'M1A.RST.VCC' and r.get('reg') == 0xFE21 and r.get('reset') == [0xFFEE, 0x02],
      'reset-path rule: no FE21 write in a function that writes FFEE bit 1')
c = nw.get('crt0', {})
check(c.get('key') == 'M1A.CRT0.PINS' and c.get('func') == '__crt0' and
      c.get('seq') == [[0xFE23, 0x01], [0xFE21, 0x00], [0x1033, 0x02], [0x1031, 0x01]] and
      c.get('after_read') == [0x1033],
      'crt0 rule: FE23 = 1, FE21 = 0, P10_33 = 2, P10_31 = 1 after the snapshot')
# ---- round 3 (spec/edp/aux_cmu_findings.md): read-modify-write rules with their writer functions, masks and values
r = rule_at(0x8006)
check(r and r['key'] == 'M1A.GDICLK' and r['kind'] == 'rmw' and
      r['only_in'] == {'_edp_gdiclk_select': [[0x1F, 0x1D]], '_edp_gdiclk_xtal': [[0x10, 0x00]]},
      'P80_06: two writers, sysclk_txoff step 14a (mask 1F value 1D) and the display_power end step 30 (mask 10 value 00)')
check(rule_at(0x00C6)['kind'] == 'rmw' and rule_at(0x00C6)['only_in'] == {'_edp_adc_bandgap': [[0x18, 0x08]]} and
      rule_at(0x00D4)['only_in'] == {'_edp_adc_bandgap': [[0x0A, 0x08]]}, 'P0_C6 / P0_D4 only the bandgap bits in sysclk_txoff')
PWR = {'_rx_switches_on', '_rx_release', '_chip_pwr_down'}   # M1b receiver power groups (chip/rl6492/chip.c)
for a in (0x00F1, 0x6F26, 0x6F29):
    r = rule_at(a)
    check(r and r['key'] == 'M1A.OTHERGROUPS' and r['kind'] == 'funcs' and set(r['only_in'].get('*', [])) == PWR,
          '0x%04X only the receiver power groups' % a)
# MG.U3OFF: the USB3 retimer group P6F_28 only in its switch-off
r = rule_at(0x6F28)
check(r and r['key'] == 'M1A.OTHERGROUPS' and r['kind'] == 'funcs' and r['only_in'] == {'*': ['_u3_group_off']},
      '0x6F28 only the switch-off of the USB3 retimer group (MG.U3OFF)')
# MG.HDCP22OFF: the HDCP 2.2 group P80_0B only in its switch-off
r = rule_at(0x800B)
check(r and r['key'] == 'M1A.OTHERGROUPS' and r['kind'] == 'funcs' and r['only_in'] == {'*': ['_hdcp22_group_off']},
      '0x800B only the switch-off of the HDCP 2.2 group (MG.HDCP22OFF)')
# M4.DPGRP (DP build only): the USB-C group P6F_27 only in the DP power function; P0_F0 also there
r = rule_at(0x6F27)
check(r and r['key'] == 'M1A.OTHERGROUPS' and r['kind'] == 'funcs' and r['only_in'] == {'*': ['_chip_dp_pwr_up']},
      '0x6F27 only the USB-C group power of the DP build (M4.DPGRP)')
check('_chip_dp_pwr_up' in rule_at(0x00F0)['only_in']['*'], 'P0_F0: the DP build writes the Type-C isolation bit')
for a, m, v, save, fn in ((0x4006, 0x1F, 0x1D, 0x0D, '_lab_hw_clk_restore'),
                          (0x4007, 0x1F, 0x14, 0x04, '_lab_hw_clk_restore'),
                          (0x000B, 0x30, 0x00, None, '_lab_hw_auxps_iosc')):
    r = rule_at(a)
    want = {fn: [[m, v]]}
    if save is not None:
        want['_rx_release'] = [[m, v]]   # M1b rx_power receiver release, same mask and value
        want['_chip_pwr_down'] = [[m, save]]   # power saving P10: the crystal
    else:
        want['_dprx_aux_init'] = [[m, v]]   # M4.AUXPS: the DP build's AUX set-up, same mask and value
    check(r and r['key'] == 'M1A.LABOPT' and r['kind'] == 'rmw' and r['only_in'] == want,
          '0x%04X only the LAB option step, mask 0x%02X value 0x%02X' % (a, m, v))
for a in (0x1000, 0x1001):
    r = rule_at(a)
    check(r and r['key'] == 'M1A.LABOPT' and r['values'] == [] and r['only_in'] == {'0x00': ['_lab_hw_sbu_input']},
          'P10_%02X only 0x00 and only in the LAB option step' % (a & 0xFF))
# the pin function page (design:pin-park): every register has a rule, the one its row of the board's pin table names,
# and every value Silma writes by that table is one the rule allows; a register Silma never writes is refused
with open(os.path.join(ROOT, 'spec', 'board', 'pcb800869_pins.tsv')) as fh:
    pins = list(csv.DictReader((ln for ln in fh if not ln.startswith('#')), delimiter='\t'))
check([int(p['fn_reg'], 16) for p in pins] == list(range(0x1000, 0x105E)), 'the pin table has all 94 registers in order')
for p in pins:
    a = int(p['fn_reg'], 16)
    r = rule_at(a)
    check(r and r['key'] in re.split(r'[ ;:]+', p['never_write']), '0x%04X: rule %s, the pin table names %r' % (
        a, r and r['key'], p['never_write']))
    if p['silma'] == '-':
        # the two SBU pins: written by the LAB option step only; the audio pins: by the output of a DEBUG image only
        if r and r['key'] == 'PIN.AUDIO':
            check(r['values'] == [] and r['only_in'] == {'0x03': ['_audio_pins']},
                  '0x%04X only 0x03 and only by audio_pins' % a)
            continue
        # pin 22: the infrared decoder of a DEBUG image only
        if r and r['key'] == 'PIN.IR':
            check(r['values'] == [] and r['only_in'] == {'0x05': ['_ir_pin']},
                  '0x%04X only 0x05 and only by ir_pin' % a)
            continue
        check(r and (r['kind'] == 'refuse' or r['key'] == 'M1A.LABOPT'), '0x%04X: no writer, but not refused' % a)
    elif r and r['kind'] == 'one_of':
        v = {int(x, 16) for x in re.findall(r'0x[0-9A-F]{2}\b', p['silma'])}
        check(v == set(r['values']) | {int(x, 16) for x in r['only_in']}, '0x%04X: the rule allows other values than '
              'the pin table names (%s)' % (a, p['silma']))
# the level registers: of a pin with a job its own rule, every other one refused, but for the LEDs (a DEBUG image lets a host poke them)
for a in range(0xFE00, 0xFE49):
    r = rule_at(a)
    want = {0xFE02: 'R1.WP', 0xFE04: 'M1B.HPD', 0xFE07: 'HOLD1', 0xFE21: 'PANEL', 0xFE23: 'BL', 0xFE24: 'M1A.AMP'}.get(a, 'PORT.UNUSED')
    check(r is None if a in (0xFE0E, 0xFE0F) else r and r['key'] == want and (want != 'PORT.UNUSED' or r['kind'] == 'refuse'), '0x%04X: rule %s, not %r' % (a, want, r))
check((rule_at(0xFE07)['kind'], rule_at(0xFE07)['values'], rule_at(0xFE07)['only_in']) == ('one_of', [0x01], {}), 'pin 38 is only released')
check(rule_at(0xFE04)['only_in'] == {'0x00': ['_board_hdmi_hpd'], '0x01': ['_gpio_safe_init', '_board_hdmi_hpd']} and not rule_at(0xFE04)['values'],
      'the start-up leaves the hot plug hidden')
check(rule_at(0x1034)['only_in'] == {'0x02': ['_gpio_safe_init']} and rule_at(0x1034)['kind'] == 'one_of', 'the amplifier pin is open drain')
check(sorted((r['key'], r['first'], r['last'], tuple(r['values'])) for r in nw['rules'] if r['kind'] == 'sfrbit') ==
      [('CORE.WRS', 0x8F, 0x8F, ()), ('PORT.BITS', 0x90, 0x97, ()), ('PORT.BITS', 0xB0, 0xB7, ()), ('VBUS', 0xB7, 0xB7, (0,))], 'the port pins of the SFR space')
check(rule_at(0x0FFF) is None and rule_at(0x105E) is None, 'PIN.UNUSED ends with the pin function registers')
check(rule_at(0x101E)['only_in'] == {'0x05': ['_led_pwm_on']}, 'pin 45: PWM0 only in the LED PWM start')
r = rule_at(0x1032)
check(r['key'] == 'M1A.PWM' and r['kind'] == 'one_of' and r['values'] == [] and
      r['only_in'] == {'0x04': ['_bl_pwm_ready'], '0x00': ['_bl_pwm_end']},
      'pin 80: PWM0 open drain and input only, by the backlight driver only, never push-pull (BL-170)')
check(rule_at(0x1045)['kind'] == 'rmw' and rule_at(0x1045)['only_in'] == {'_hdmirx_mac_init': [[0x01, 0x00]]},
      'P10_45: bit 0 = 0 only, in the receiver MAC init')
check(rule_at(0x1046)['kind'] == 'funcs' and rule_at(0x1046)['only_in'] == {'*': ['_trim_bmc']},
      'P10_46 only in the trim load of the DP build')
check(rule_at(0x800E)['key'] == 'R1.XTAL.EN' and rule_at(0x800E)['kind'] == 'refuse', 'P80_0E never written')
lab = nw.get('lab', {})
check(lab.get('key') == 'M1A.LAB' and lab.get('pages') == {'9C': 'TX', '9D': 'TX', '38': 'GA', '55': 'GA'},
      'LAB table: pages 9C/9D (TX) and 38/55 (GA) only')
check([0x38D5, 0x38D5] in lab.get('never', []) and [0x9DA3, 0x9DAB] in lab.get('never', []) and
      [0x5500, 0x7F] in lab.get('bits', []) and [0x5573, 0xBF] in lab.get('bits', []) and
      [0x9D61, 0xF0] in lab.get('bits', []),
      'LAB table: never the watchdog enable register or the AUX ports; no CMU power, pad power or AUX swing bit')
# a row with a lost tab (every later column shifted) is refused, not read with a missing check column
with tempfile.TemporaryDirectory() as d:
    for rel in (CHIP, BOARD):
        os.makedirs(os.path.dirname(os.path.join(d, 'spec', rel)))
        with open(os.path.join(ROOT, 'spec', rel)) as f:
            text = f.read()
        if '\nM1A.LABOPT\t' in text:
            head, rest = text.split('\nM1A.LABOPT\t', 1)
            row, tail = rest.split('\n', 1)
            text = head + '\nM1A.LABOPT\t' + row.replace('\t', ' ', 1) + '\n' + tail
        with open(os.path.join(d, 'spec', rel), 'w') as f:
            f.write(text)
    r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_never_write.py'), os.path.join(d, 'spec'),
                        os.path.join(d, 'out')], capture_output=True, text=True)
    check(r.returncode != 0 and 'M1A.LABOPT: the row has fewer columns' in r.stderr,
          'a spec row with a lost tab is refused: ' + r.stderr[-200:])
# another chip and board: their tables over the first one's, no pin of the first board left, nothing about a pin forgotten
OWN = (os.path.join('chip', 'rl6432', 'never_write.tsv'), os.path.join('board', 'rtd2556t_97_never_write.tsv'))


def own_board(d, change=lambda text: text):
    """gen_never_write.py for rtd2556t_97 on a copy of the tables, its own ones changed by change()"""
    spec = os.path.join(d, 'spec')
    for rel in (CHIP, BOARD) + OWN:
        os.makedirs(os.path.dirname(os.path.join(spec, rel)), exist_ok=True)
        with open(os.path.join(ROOT, 'spec', rel)) as f:
            text = f.read()
        with open(os.path.join(spec, rel), 'w') as f:
            f.write(change(text) if rel in OWN else text)
    p = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_never_write.py'), spec, os.path.join(d, 'out')],
                       capture_output=True, text=True, env=dict(os.environ, SILMA_BOARD='rtd2556t_97'))
    if p.returncode:
        return p.stderr, None
    with open(os.path.join(d, 'out', 'nw_rules.json')) as f:
        return p.stderr, json.load(f)


def without(key):
    return lambda text: ''.join(ln for ln in text.splitlines(True) if not ln.startswith(key + '\t'))


with tempfile.TemporaryDirectory() as d:
    err, nw = own_board(d)
check(nw is not None, 'the rules of rtd2556t_97: ' + err)
if nw:
    for a, key, kind, vals in ((0xFE12, 'PANEL', 'one_of', [0x01]), (0xFE14, 'BL', 'one_of', [0x01]),
                               (0x1024, 'BL.PIN', 'one_of', [0x02]), (0x1033, 'HPD.PIN', 'one_of', [0x02]),
                               (0x1034, 'LED1.PIN', 'one_of', [0x02]), (0x1035, 'LED2.PIN', 'one_of', [0x02]), (0xFE22, 'PORT.UNUSED', 'refuse', []),
                               (0xFE26, 'PORT.UNUSED', 'refuse', []), (0x1036, 'PIN.UNUSED', 'refuse', []),
                               (0xFE19, 'R1.WP', 'one_of', []), (0x1029, 'R1.WP.PIN', 'one_of', []), (0xFE20, 'GA.SUPPLY', 'one_of', []),
                               (0xFE21, 'PORT.UNUSED', 'refuse', []), (0x1031, 'PIN.UNUSED', 'refuse', []),
                               (0x100A, 'R1.PIN.DDC1_SCL', 'refuse', []), (0x100C, 'KEY.PIN', 'one_of', [0x03]),
                               (0x100D, 'KEY.PIN', 'one_of', [0x03]), (0x100E, 'PIN.UNUSED', 'refuse', []), (0xFE87, 'R1.IIC1.ADDR', 'one_of', [0x3C]),
                               (0x00F0, 'M1A.GAOFF', 'rmw', []), (0x00F1, 'M1A.OTHERGROUPS', 'rmw', []), (0x6F20, 'M1A.OTHERGROUPS', 'rmw', []), (0x6F26, 'M1A.OTHERGROUPS', 'rmw', []), (0x6F24, 'M1A.OTHERGROUPS', 'refuse', []), (0xC00A, 'M1A.OTHERGROUPS', 'rmw', []),
                               (0x1025, 'BL.PWM.PIN', 'one_of', []), (0xFF3A, 'M1A.PWM', 'refuse', []), (0xFF3B, 'M1A.PWM', 'refuse', []),
                               (0xFF3D, 'M1A.PWM', 'refuse', []), (0xFF44, 'M1A.PWM', 'refuse', []), (0xFF45, 'M1A.PWM', 'one_of', []),
                               (0xFF48, 'M1A.PWM', 'rmw', []), (0xFF50, 'M1A.PWM', 'refuse', []), (0xFF51, 'M1A.PWM', 'funcs', []),
                               (0xFF54, 'M1A.PWM', 'rmw', [])):
        r = rule_at(a)
        check(r and (r['key'], r['kind'], r['values']) == (key, kind, vals), 'rtd2556t_97 0x%04X: %s %s %s, not %r' % (
            a, key, kind, vals, r))
    for a in (0x9C30, 0x9C32, 0x9C33, 0x9C6F, 0x9C80, 0x9C8F, 0x9C92, 0xBB30, 0xBB33, 0xBB92):
        r = rule_at(a)
        check(r and (r['key'], r['kind']) == ('M1A.HDCPTX', 'refuse'), 'rtd2556t_97 0x%04X: key registers of an HDCP transmitter, never written, not %r' % (a, r))
    # no image starts or assumes the frame memory: its clock, its controller and the frames in it are refused, the line buffer's
    # registers on the same page are not
    for a, key in ((0x00F5, 'MEM.PLL'), (0x00FE, 'MEM.PLL'), (0x0400, 'MEM.CTRL'), (0x04B5, 'MEM.CTRL'), (0x04FF, 'MEM.CTRL'),
                   (0x05A8, 'MEM.STORE'), (0x05B6, 'MEM.STORE'), (0x05BA, 'MEM.STORE'), (0x05CC, 'MEM.STORE'), (0x05D1, 'MEM.STORE'),
                   (0x05F1, 'MEM.STORE'), (0x05F3, 'MEM.STORE')):
        r = rule_at(a)
        check(r and (r['key'], r['kind']) == (key, 'refuse'), 'rtd2556t_97 0x%04X: %s, never written, not %r' % (a, key, r))
    check((rule_at(0x05E4)['kind'], rule_at(0x05E4)['values'], rule_at(0x05E4)['only_in']) == ('one_of', [0x00], {}), 'no held frame on rtd2556t_97')
    for a in (0x05B7, 0x05B9, 0x05BC, 0x05BF, 0x05CD, 0x05D0, 0x05F2):
        check(rule_at(a) is None, 'rtd2556t_97 0x%04X is the line buffer\'s' % a)
    check((rule_at(0x0022)['kind'], rule_at(0x0022)['only_in']) == ('rmw', {'_scaler_scaling': [[0x83, 0x03]]}),
          'the line buffer clock of rtd2556t_97 is never the memory PLL')
    check(rule_at(0xFE23)['only_in'] == {'0x00': ['_board_hdmi_hpd'], '0x01': ['_board_hdmi_hpd']}, 'the hot plug of rtd2556t_97')
    # the second connector: a bit of the port space, its neighbours stay refused; the key port of its receiver
    port = [(r['key'], r['first'], r['last'], r['values'], r['only_in']) for r in nw['rules'] if r['kind'] == 'sfrbit' and r['first'] <= 0x97]
    check(sorted(port, key=lambda r: r[0]) == [('CORE.WRS', 0x8F, 0x8F, [], {}), ('M1B.HPD2', 0x91, 0x91, [], {'0x00': ['_board_hdmi_hpd'], '0x01': ['_board_hdmi_hpd']}),
                                               ('PORT.BITS', 0x90, 0x97, [], {})], 'the second hot plug of rtd2556t_97, no other bit of P1: %r' % port)
    check((rule_at(0x1001)['key'], rule_at(0x1001)['kind'], rule_at(0x1001)['values']) == ('HPD2.PIN', 'one_of', [0x02]), 'its pin is never push-pull')
    for a, key in ((0x1000, 'PIN.UNUSED'), (0x1002, 'PIN.UNUSED'), (0x72C0, 'M1B.HDCP.PORT3'), (0x72C4, 'M1B.HDCP.PORT3')):
        r = rule_at(a)
        check(r and r['key'] == key and not r['values'] and not r['only_in'], 'rtd2556t_97 0x%04X: %s, never written, not %r' % (a, key, r))
    check(rule_at(0xFE14)['only_in'] == {'0x00': ['_pnl_bl_on']}, 'one function of rtd2556t_97 switches the backlight on')
    check(rule_at(0x1025)['only_in'] == {'0x03': ['_bl_pwm_ready'], '0x00': ['_bl_pwm_end']}, 'the brightness pin of rtd2556t_97')
    check(rule_at(0xFE12)['only_in'] == {'0x00': ['_pnl_vcc_on']}, 'one function of rtd2556t_97 switches the panel on')
    check(rule_at(0xFE19)['only_in'] == rule_at(0x1029)['only_in'] == {'0x01': ['_flash_open'], '0x00': ['_flash_close']},
          'the write protect pin of rtd2556t_97 only in the write window')
    for a in (0x1019, 0x101A, 0x101B):
        check(rule_at(a)['key'] == 'M1A.EDPPINS' and not rule_at(a)['values'] and
              rule_at(a)['only_in'] == {'0x03' if a == 0x101B else '0x06': ['_edptx_pins_init']}, 'the panel pin 0x%04X of rtd2556t_97' % a)
    on = ['_pwr_group_up', '_pwr_group_supply']
    check(rule_at(0xFE20)['only_in'] == {'0x01': on, '0x00': ['_pwr_group_down']} and rule_at(0x1030)['only_in'] == {'0x01': on}, 'the group A supply of rtd2556t_97')
    check(not any(e[0].startswith('_bl_edge') for e in nw['isr']['except']), 'no edges of a software PWM on rtd2556t_97')
    check(all(nw[s]['source'].startswith('spec/board/rtd2556t_97_never_write.tsv') for s in ('isr', 'blpwm', 'rstvcc')) and
          nw['order'][0]['source'].startswith('spec/board/rtd2556t_97_never_write.tsv'), 'the path rules of rtd2556t_97 stand in its own table')
    check((nw['order'][0]['reg'], nw['order'][0]['value'], nw['order'][0]['after_reg']) == (0xFE12, 0x01, 0xFE14) and
          nw['blpwm']['reg'] == 0xFE14 and nw['rstvcc']['reg'] == 0xFE12 and nw['crt0'] is None,
          'the path rules of rtd2556t_97 name its own pins')
    check([0xFE00, 0xFE48] in nw['isr']['ranges'] and ['_int2_crash', 0xFE14, 0x01] in nw['isr']['except'] and
          not any(e[1] == 0xFE23 for e in nw['isr']['except']), 'the handler rule of rtd2556t_97')
    # the LEDs: two registers, the handler of the slots alone besides the drivers
    check([e for e in nw['isr']['except'] if e[0] == '_isr_timer2'] == [['_isr_timer2', a, None] for a in (0xFE24, 0xFE25)],
          'the Timer2 handler of rtd2556t_97 writes the LED pins only')
    led = {'_gpio_leds', '_isr_timer2', '_led_soft_set'}
    check(rule_at(0xFE24) == rule_at(0xFE25) and rule_at(0xFE24)['values'] == [] and set(rule_at(0xFE24)['only_in']['0x00']) == led and
          set(rule_at(0xFE24)['only_in']['0x01']) == led | {'_gpio_safe_init', '_led_soft_erase_begin'} and
          set(rule_at(0xFE24)['only_in']['*']) == led, 'the writers of the LED pins of rtd2556t_97')
for what, change, word in (('no row for a pin rule', without('LED1.PIN'), 'LED1.PIN'),
                           ('no row for the new port', without('R1.ISP.DDC3'), 'R1.ISP.DDC3'),
                           ('a value the rule does not take', lambda t: t.replace('0xFF\t0x02\tonly 0x02 (open drain)\tP6.4', '0xFF\t0x01\tonly 0x01\tP6.4'), 'BL.PIN'),
                           ('no row for a chip rule', without('MEM.PLL'), 'MEM.PLL'),
                           ('"not on this board" in the table only', lambda t: t.replace('0xFF\t0x01\tonly 0x01 (push-pull)', '0xFF\tnot on this board\t-'), 'M1A.PIN78')):
    with tempfile.TemporaryDirectory() as d:
        err, nw = own_board(d, change)
        check(nw is None and word in err, 'rtd2556t_97, %s: refused with %r: %s' % (what, word, err[-300:]))
# the rules of the pins come from the file of the board, and the table written by hand says the same a second time: a fault in either
# one, or in the tables of the chip, stops the generator, whichever board it is
A, B = 'pcb800869', 'rtd2556t_97'
CHIP_OF = {A: 'rl6492', B: 'rl6432'}


def planted(board, edits, before='', rules=None):
    """gen_never_write.py for the board on a copy of the tree's data with texts replaced, {file: (old, new)}; before = Python that runs on the
    module first: its messages, '' when it takes it; the rules it made then go to the list `rules`"""
    with tempfile.TemporaryDirectory() as d:
        shutil.copytree(os.path.join(ROOT, 'hw'), os.path.join(d, 'hw'))
        for rel in [CHIP, BOARD] + list(OWN) + ['chip/%s/%s.tsv' % (c, t) for c in CHIP_OF.values() for t in ('regs', 'pins', 'boot')]:
            os.makedirs(os.path.dirname(os.path.join(d, 'spec', rel)), exist_ok=True)
            shutil.copy(os.path.join(ROOT, 'spec', rel), os.path.join(d, 'spec', rel))
        for rel, (old, new) in edits.items():
            rel = {'conf': 'hw/boards/%s.conf' % board, 'table': 'spec/board/%s_never_write.tsv' % board}.get(
                rel, 'spec/chip/%s/%s.tsv' % (CHIP_OF[board], rel))
            with open(os.path.join(d, rel)) as f:
                text = f.read()
            if text.count(old) != 1:
                return 'NOT PLANTED: %s has %r %d times' % (rel, old, text.count(old))
            with open(os.path.join(d, rel), 'w') as f:
                f.write(text.replace(old, new))
        run = 'import sys; sys.path.insert(0, %r); import gen_never_write as G; %s; sys.argv[1:] = %r; G.main()' % (
            os.path.join(ROOT, 'tools'), before or 'pass', [os.path.join(d, 'spec'), os.path.join(d, 'out')])
        p = subprocess.run([sys.executable, '-c', run], capture_output=True, text=True, env=dict(os.environ, SILMA_BOARD=board))
        if p.returncode == 0 and rules is not None:
            with open(os.path.join(d, 'out', 'nw_rules.json')) as f:
                rules += json.load(f)['rules']
        return p.stderr if p.returncode else ''


FAULTS = [
    ('the panel supply on low', A, 'PANEL: ', {'conf': ('pin 78, push-pull, on high', 'pin 78, push-pull, on low')}),
    ('the panel supply on high', B, 'PANEL: ', {'conf': ('P6.2, push-pull, on low', 'P6.2, push-pull, on high')}),
    ('the light on high', A, 'BL: ', {'conf': ('pin 79, open drain, on low', 'pin 79, open drain, on high')}),
    ('the light pin driven', B, 'BL.PIN: ', {'conf': ('P6.4, open drain', 'P6.4, push-pull')}),
    ('light and supply swapped', A, 'BL: ', {'conf': (
        'pin 79, open drain, on low          # through an inverting transistor\npanel supply        = pin 78,',
        'pin 78, open drain, on low\npanel supply        = pin 79,')}),
    ('the software PWM on a board without it', B, 'BL: ', {'conf': (
        'pwm 5, reversed\n', 'pwm 5, reversed, with option dimming-wire\n')}),
    ('no dimming output', B, 'BL: ', {'conf': ('backlight dimming   = P6.5, push-pull, pwm 5, reversed\n', '')}),
    ('the write protect on another pin', B, 'R1.WP: ', {'conf': ('P7.1, push-pull, protect low', 'P7.2, push-pull, protect low')}),
    ('the write protect the other way', A, 'R1.WP: ', {'conf': ('protect low', 'protect high')}),
    ('the USB-C power the other way', A, 'VBUS: ', {'conf': ('pin 23, push-pull, on high', 'pin 23, push-pull, on low')}),
    ('an LED the other way', B, 'LED.LEVEL: ', {'conf': ('P8.4, open drain, on low', 'P8.4, open drain, on high')}),
    ('the amplifier pin driven', A, 'M1A.AMP: ', {'conf': ('mute high', 'mute low')}),
    ('a pin the table does not know', B, 'HOLD', {'conf': (
        'led 1               = P8.4', 'hold 1              = P8.6, open drain, released\nled 1               = P8.4')}),
    ('a pin taken out of the file', A, 'LED2.PIN: ', {'conf': ('led 2               = pin 46, push-pull, on low, green\n', '')}),
    ('no panel supply', A, 'panel supply', {'conf': ('panel supply        = pin 78, push-pull, on high\n', '')}),
    ('a dimming output nobody wrote rules for', B, 'no rules yet for pwm', {'conf': (
        'P6.5, push-pull, pwm 5, reversed', 'P7.2, push-pull, pwm 2, reversed')}),
    ('the writers swapped in the table', B, 'R1.WP: ', {'table': (
        'R1.WP\tMCU:0xFE19\t0x01\t0x01 by flash_open; 0x00 by flash_close', 'R1.WP\tMCU:0xFE19\t0x01\t0x01 by flash_close; 0x00 by flash_open')}),
    ('two values swapped between the panel pins', B, 'M1A.EDPPINS: ', {'table': (
        '0x06 at 0x1019, 0x101A by edptx_pins_init; 0x03 at 0x101B', '0x03 at 0x1019, 0x101A by edptx_pins_init; 0x06 at 0x101B')}),
    ('a pin of the panel left out', A, 'M1A.EDPPINS: ', {'table': ('P10:0x1020..0x1029, P10:0x1036', 'P10:0x1020..0x1023, P10:0x1025..0x1029, P10:0x1036')}),
    ('another bit of the port in the table', A, 'VBUS: ', {'table': ('VBUS\tSFR:P3.7', 'VBUS\tSFR:P3.6')}),
    ('the brightness pin the other way', A, 'BL.PWM.PIN: ', {'table': ('0x04 by bl_pwm_ready; 0x00 by bl_pwm_end\t', '0x00 by bl_pwm_ready; 0x04 by bl_pwm_end\t')}),
    ('a row twice', B, 'more than one row for BL.PIN', {'table': ('\nBL.PIN\t', '\nBL.PIN\tP10:0x1024\t0xFF\t0x01\t-\t-\t-\t-\nBL.PIN\t')}),
    ('a value more for the reset entry', A, 'M1A.CRT0.PINS: ', {'table': ('0x01, 0x00, 0x02, 0x01 (', '0x01, 0x00, 0x02, 0x01, 0x00 (')}),
    ('the supply before the light in the reset entry', A, 'M1A.CRT0.PINS: ', {'boot': (
        'pins_restart\tbacklight enable;panel supply\t', 'pins_restart\tpanel supply;backlight enable\t')}),
    ('the USB-C power not first after a reset', A, 'M1A.CRT0.FIRST: ', {'boot': ('pins_first\tusb-c power out\t', 'pins_first\tnone\t')}),
    ('the light in the port space', B, 'on a pin with a level register', {'conf': ('P6.4, open drain, on low', 'P3.6, open drain, on low')}),
    ('the write protect in the port space', B, 'R1.WP: spec target MCU:0xFE19, rule starts at 0x0092', {'conf': ('P7.1, push-pull, protect low', 'P1.2, push-pull, protect low')}),
    ('a range that runs backwards', B, 'runs backwards', {'table': ('0x01; 0x00 by pnl_bl_on\t', '0x01; 0x07 at 0xFE14..0xFE13; 0x00 by pnl_bl_on\t')}),
    ('the hot plug the other way', A, 'M1B.HPD.SHOWN: ', {'conf': ('show low', 'show high')}),
    ('the hot plug the other way', B, 'M1B.HPD.SHOWN: ', {'conf': ('P8.3, open drain, show low', 'P8.3, open drain, show high')}),
    ('the second hot plug the other way', B, 'M1B.HPD2.SHOWN: ', {'conf': ('P1.1, open drain, show low', 'P1.1, open drain, show high')}),
    ('no second hot plug in the file', B, 'HPD2.PIN', {'conf': ('hdmi hot plug 2     = P1.1, open drain, show low', '# P1.1')}),
    ('the second hot plug driven', B, 'HPD2.PIN: ', {'conf': ('P1.1, open drain, show low', 'P1.1, push-pull, show low')}),
    ('the second hot plug on another pin', B, 'HPD2.PIN: ', {'conf': ('P1.1, open drain, show low', 'P1.2, open drain, show low')}),
    ('the held pin low', A, 'HOLD1: ', {'conf': ('pin 38, open drain, released', 'pin 38, open drain, low')}),
    ('the amplifier pin push-pull', A, 'M1A.AMP: 0x1034', {'conf': ('pin 81, open drain', 'pin 81, push-pull')}),
    ('a port register left out', A, 'PORT.UNUSED: ', {'table': ('MCU:0xFE10..0xFE48', 'MCU:0xFE11..0xFE48')}),
    ('a port bit left out', A, 'PORT.BITS: spec target', {'table': ('SFR:P1.0..P1.7', 'SFR:P1.0..P1.6')}),
    ('a port bit allowed', A, 'PORT.BITS: ', {'table': ('SFR:P3.0..P3.7\t0xFF\tnone, except the registers with a row of their own', 'SFR:P3.0..P3.7\t0xFF\t0x00 and 0x01')}),
    ('a port nobody can read', A, 'cannot read the target', {'table': ('SFR:P1.0..P1.7, SFR:P3.0..P3.7', 'SFR:nothing')}),
    ('a pin function without a row allowed', A, 'PIN.UNUSED: ', {'table': ('P10:0x1000..0x105D\t0xFF\tnone, except the registers with a row of their own', 'P10:0x1000..0x105D\t0xFF\tnone, but any value by everybody')}),
    ('an LED in the port space', B, 'on a pin with a level register', {'conf': ('led 2               = P8.5', 'led 2               = P1.2')}),
    ('a range of port bits that runs backwards', A, 'runs backwards', {'table': ('SFR:P1.0..P1.7', 'SFR:P1.7..P1.0')}),
    ('a register of another page', A, 'is not of P25', {'table': ('P24:0x2400', 'P25:0x2400')}),
    ('the hot plug in the safe set-up', B, 'M1B.HPD: ', {'boot': ('pins_start\tbacklight enable;', 'pins_start\thdmi hot plug;backlight enable;')})]
# words of the column allowed that say something else than the rule, or nothing a program can hold it against
FAULTS += [('the words %r' % words, B, 'BL: ', {'table': ('0x01; 0x00 by pnl_bl_on\t', words + '\t')}) for words in (
    '0x01; 0x00', '0x01; 0x00 by pnl_vcc_on', '0x01; 0x00 by pnl_bl_on and bl_edge_at', '0x01; 0x00 by pnl_bl_onn', '0x01; 0x00 by pnl_bl_on; 0x02',
    '0x01; 0x00 not only by pnl_bl_on', '0x01; 0x00 never by anyone', '0x01 never; 0x00 by pnl_bl_on', '0x01; anything but 0x00',
    '0x01; 0x00 by (nobody but) pnl_bl_on', '(not) 0x01; 0x00 by pnl_bl_on', 'not on this board; 0x07',
    '0x01; 0x00 by pnl_bl_on; 0x01', '0x01; 0x00 by pnl_bl_on; any value')]
# the rows with a condition or a path in them: each word a program can hold against a rule, on both boards
for b, vcc, light, off, wrong, pin in ((A, '0xFE21', '0xFE23', '0x00', '0xFE22', '0x1033'), (B, '0xFE12', '0xFE14', '0x01', '0xFE13', '0x1024')):
    on = '0x01' if off == '0x00' else '0x00'
    bl = '0x00 by pnl_bl_on' + (', bl_edge_at and bl_edge_now' if b == A else '')
    FAULTS += [('%s: %s for %s' % (key, new, old), b, key + ': ', {'table': ('\n%s\t%s' % (key, old), '\n%s\t%s' % (key, new))}) for key, old, new in (
        ('M1A.VCC.ON', 'MCU:%s\t0x01\t%s; %s by pnl_vcc_on' % (vcc, off, on), 'MCU:%s\t0x01\t%s; %s by pnl_bl_on' % (vcc, off, on)),
        ('M1A.VCC.ON', 'MCU:' + vcc, 'MCU:' + wrong),
        ('M1A.BL.ON', 'MCU:%s\t0x01\t0x01; %s' % (light, bl), 'MCU:%s\t0x01\t0x01; 0x00' % light),
        ('M1A.BL.ON', 'MCU:%s\t0x01\t0x01; %s' % (light, bl), 'MCU:%s\t0x01\t0x01; 0x00 only in the step VIDEO -> LIT' % light),
        ('M1A.PIN79', 'P10:%s\t0xFF\t0x02' % pin, 'P10:%s\t0xFF\t0x01' % pin),
        ('M1A.BL.FIRST', 'MCU:' + vcc, 'MCU:' + wrong),
        ('M1A.BL.FIRST', 'MCU:%s\t0x01\t%s after' % (vcc, off), 'MCU:%s\t0x01\t%s after' % (vcc, on)),
        ('M1A.BL.FIRST', 'MCU:%s\t0x01\t%s after %s = 0x01' % (vcc, off, light), 'MCU:%s\t0x01\t%s after %s = 0x00' % (vcc, off, light)),
        ('M1A.BL.FIRST', 'MCU:%s\t0x01\t%s after %s = 0x01' % (vcc, off, light), 'MCU:%s\t0x01\t%s after %s = 0x01' % (vcc, off, wrong)),
        ('M1A.BL.FIRST', 'MCU:%s\t0x01\t%s after %s = 0x01' % (vcc, off, light), 'MCU:%s\t0x01\t%s after bl_pwm_stop()' % (vcc, off)),
        ('M1A.BL.FIRST', 'MCU:%s\t0x01\t%s after' % (vcc, off), 'MCU:%s\t0x01\t%s before' % (vcc, off)),
        ('M1A.RST.VCC', 'MCU:' + vcc, 'MCU:' + wrong),
        ('M1A.RST.VCC', 'MCU:%s\t0x01\tnone in the reset paths' % vcc, 'MCU:%s\t0x01\t%s in the reset paths' % (vcc, off)),
        ('BLD.ORDER', 'MCU:' + light, 'MCU:' + wrong),
        ('BLD.ORDER', 'MCU:%s\t0x01\t0x01 after bl_pwm_stop()' % light, 'MCU:%s\t0x01\t0x01 after bl_pwm_start()' % light),
        ('BLD.ORDER', 'MCU:%s\t0x01\t0x01 after bl_pwm_stop()' % light, 'MCU:%s\t0x01\t0x01 after %s = 0x01' % (light, vcc)),
        ('BLD.ORDER', 'MCU:%s\t0x01\t0x01 after bl_pwm_stop()' % light, 'MCU:%s\t0x01\t0x00 after bl_pwm_stop()' % light),
        ('M1B.HPD.SHOWN', 'MCU:', 'MCU:0xFE05, MCU:'),
    )]
FAULTS += [('%s: %s' % (key, new), b, key + ': ', {'table': (old, new)}) for b, key, old, new in (
    (A, 'M1A.ISR', '0x01 at 0xFE23 by int2_crash, bl_edge_at and bl_edge_now', '0x01 at 0xFE23 by int2_crash'),
    (A, 'M1A.ISR', '\nM1A.ISR\tMCU:0xFE21, ', '\nM1A.ISR\t'),
    (A, 'M1A.ISR', 'P38:0x3800..0x39FF', 'P38:0x3800..0x38FF'),
    (A, 'BLD.PIN', '\nBLD.PIN\tMCU:0xFE23\t0x01\t0x00 and 0x01 by bl_edge_at and bl_edge_now', '\nBLD.PIN\tMCU:0xFE23\t0x01\t0x00 and 0x01 by bl_edge_at'),
    (A, 'BLD.PIN', '\nBLD.PIN\tMCU:0xFE23', '\nBLD.PIN\tMCU:0xFE21'),
    (B, 'M1A.ISR', '0x01 at 0xFE14 by int2_crash; any value at 0xFE24..0xFE25 by isr_timer2', '0x01 at 0xFE14 by int2_crash; any value at 0xFE24 by isr_timer2'),
    (B, 'M1A.ISR', '0x01 at 0xFE14 by int2_crash; any', '0x00 at 0xFE14 by int2_crash; any'),
    (B, 'BLD.PIN', '\nBLD.PIN\t-\t-\tnot on this board', '\nBLD.PIN\tMCU:0xFE14\t0x01\t0x00 and 0x01 by bl_edge_at and bl_edge_now'))]
FORGET = 'G.CHIPS["rl6432"].pop("AUXPULL")'     # a chip whose rules and tables both forget a pin register of the first board
with open(os.path.join(ROOT, 'spec', OWN[0])) as f:
    auxpull = next(ln for ln in f if ln.startswith('AUXPULL\t'))
FAULTS = [f + ('',) for f in FAULTS] + [('a row of the board in the table of the chip too', A, 'PANEL: in the table of the first chip', {'never_write': ('\nR1.T2STOP\t', '\nPANEL\tMCU:0xFE21\t0x01\t0x01\t-\t-\t-\t-\nR1.T2STOP\t')}, ''), ('a pin register forgotten by table and rules', B, 'AUXPULL: 0x1046 is a pin of the first board', {'never_write': (auxpull, '')}, FORGET)]
with concurrent.futures.ThreadPoolExecutor(4) as pool:
    for b, got in zip((A, B), pool.map(lambda b: planted(b, {}), (A, B))):
        check(got == '', '%s: the copy as it is: %s' % (b, got))
    for (what, b, word, _edits, _before), got in zip(FAULTS, pool.map(lambda f: planted(f[1], f[3], f[4]), FAULTS)):
        check(word in got, '%s, %s: refused with %r: %r' % (b, what, word, got[-300:]))
# a held pin in the port space of the SFR: a rule of its own beside the refusal of the others, for its level and its function
made = []
with open(os.path.join(ROOT, 'spec', OWN[1])) as f:
    lines = f.read().splitlines(True)
held = ''.join(ln for ln in lines if ln.startswith(('PIN38\t', 'HOLD1\t')))
rest = '\t-' * (lines[0].count('\t') - 3) + '\n'          # (the public tree has no source column)
got = planted(B, {'conf': ('led 1               = P8.4', 'hold 1              = P1.2, open drain, released\nled 1               = P8.4'),
                  'table': (held, 'PIN38\tP10:0x1002\t0xFF\t0x02' + rest + 'HOLD1\tSFR:P1.2\t0x04\t1' + rest)}, rules=made)
check(got == '' and [(x['first'], x['last'], x['kind'], x['values']) for x in made if x['key'] == 'HOLD1'] == [(0x92, 0x92, 'sfrbit', [1])],
      'a held pin in the port space: %s' % got[-300:])
print('%s: test_gen_never_write (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
