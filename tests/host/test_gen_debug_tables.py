#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: tools/gen_debug_tables.py turns spec/chip/rl6492/debug/debug_peek_allow.tsv and spec/chip/rl6492/debug/debug_poke_allow.tsv (with the M1a
rows of spec/edp/debug_*_allow_m1a.tsv) into the tables of the debug slave's INT1 handler, and the handler's checks
(modelled here as kernel/isr_exint1.c does them: a peek or burst range inside one peek entry whose gate bits are all
set; a poke address inside such a poke entry with no value bit outside its mask) refuse what the recovery rules need
refused: every never-write target, the review list of 2026-12-06, the linker XRAM, every scaler page but 01, 06 and
10 while the M1a gates (GA 0x01, TX 0x02, DCLK 0x04; spec/edp/debug_panel.md) are closed, and with them open still the
data ports, the AUX FIFO ports and the efuse page. With --dp (DEBUG DP builds) the USB-C / DP receiver pages 66, 7F,
B7, 1C join behind the gate TC 0x08 alone, their register rows only, never the AUX data ports or the PD block."""
import csv, json, os, re, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DBG = os.path.join(ROOT, 'spec', 'chip', 'rl6492', 'debug')
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


with tempfile.TemporaryDirectory() as d:
    for tool, spec in (('gen_debug_tables.py', DBG), ('gen_never_write.py', os.path.join(ROOT, 'spec'))):
        r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', tool), spec, d],
                           capture_output=True, text=True)
        check(r.returncode == 0, '%s failed: %s' % (tool, r.stderr))
    tabs = json.load(open(os.path.join(d, 'dbg_tables.json')))
    nwj = json.load(open(os.path.join(d, 'nw_rules.json')))
    nw = nwj['rules']
    hdr = open(os.path.join(d, 'dbg_tables.h')).read()
    os.makedirs(os.path.join(d, 'lab'))
    r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_debug_tables.py'), DBG,
                        os.path.join(d, 'lab'), '--lab'], capture_output=True, text=True)
    check(r.returncode == 0, 'gen_debug_tables.py --lab failed: ' + r.stderr)
    ltabs = json.load(open(os.path.join(d, 'lab', 'dbg_tables.json')))
    lhdr = open(os.path.join(d, 'lab', 'dbg_tables.h')).read()


def table(name, size):
    m = re.search(r'%s\[[^]]*\] = \{\n(.*?)\n\};' % name, hdr, re.S)
    rows = []
    for ln in (m.group(1).split('\n') if m else []):
        b = [int(x, 16) for x in re.findall(r'0x([0-9A-F]{2})u', ln)]
        check(len(b) == size, '%s row %r' % (name, ln))
        rows.append(b)
    return rows


GA, TX, DCLK = 0x01, 0x02, 0x04
ALL = GA | TX | DCLK
peek_tab = table('peek_tab', 5)
poke_tab = table('poke_tab', 6)
check(len(peek_tab) == int(re.search(r'#define PEEK_ENTRIES\s+(\d+)u', hdr).group(1)), 'PEEK_ENTRIES')
check(len(poke_tab) == int(re.search(r'#define POKE_ENTRIES\s+(\d+)u', hdr).group(1)), 'POKE_ENTRIES')
check(re.search(r'#if SILMA_DEBUG\n.*poke_tab', hdr, re.S) is not None, 'poke_tab only in DEBUG builds')
check([[r[0] << 8 | r[1], r[2] << 8 | r[3], r[4]] for r in peek_tab] == tabs['peek'], 'peek_tab equals the JSON sets')
check([[r[0] << 8 | r[1], r[2] << 8 | r[3], r[4], r[5]] for r in poke_tab] == tabs['poke'],
      'poke_tab equals the JSON sets')
check(tabs['gates'] == {'-': 0, 'GA': GA, 'TX': TX, 'DCLK': DCLK, 'TC': 0x08}, 'gate bits as kernel/isr_exint1.c')


def poke_ok(a, v, g=0):
    """kernel/isr_exint1.c, 3B: a inside an entry whose gate bits are all in g, and (v & (0xFF ^ mask)) == 0"""
    for r in poke_tab:
        if (r[0] << 8 | r[1]) <= a <= (r[2] << 8 | r[3]) and (v & (0xFF ^ r[4])) == 0 and (r[5] & (0xFF ^ g)) == 0:
            return True
    return False


def read_ok(a, n=1, inc=1, g=0):
    """kernel/isr_exint1.c, 3A / BB: e = a + n - 1 (inc) or a; e >= a; [a, e] inside one entry whose gate is open"""
    e = (a + n - 1) & 0xFFFF if inc else a
    if e < a:
        return False
    return any((r[0] << 8 | r[1]) <= a and e <= (r[2] << 8 | r[3]) and (r[4] & (0xFF ^ g)) == 0 for r in peek_tab)


# ---- poke: the review list (2026-12-06) and its exact values
for a, v in ((0xFE87, 0x94), (0xFE87, 0xA0), (0xFE86, 0x02), (0xFFF3, 0x01), (0xFF7C, 0x01), (0xFFEF, 0x80),
             (0xFFD0, 0x01), (0xFFD1, 0x01), (0xFFD2, 0x01), (0xFFD3, 0x01), (0xFFD4, 0x01), (0xFFE0, 0x01),
             (0xFDA2, 0x01)):
    check(not poke_ok(a, v), 'poke 0x%04X = 0x%02X refused' % (a, v))
    for w in (0x00, 0xFF):
        check(not poke_ok(a, w), 'poke 0x%04X = 0x%02X refused' % (a, w))
# every never-write target (any value; FE86/FE87/FE8C even with their allowed values)
for r in nw:
    if r['kind'] == 'sfrbit':
        continue
    for a in range(r['first'], r['last'] + 1):
        for v in sorted(set(r['values']) | {0x00, 0x01, 0x18, 0x94, 0xFF}):
            if poke_ok(a, v, ALL):
                check(False, 'poke 0x%04X = 0x%02X allowed, but %s covers it' % (a, v, r['key']))
                break
# the rest of the old refuse list: debug slave, bank control, clocks, cache, watchdog, interrupt routing, M2PLL,
# pages 00, 10, 80, and the review's FE86-FE93 / FF76-FF82 / FFF3-FFFB / FDA2-FDCC / FFC2-FFC3 ranges
for lo, hi in ((0xFF22, 0xFF2B), (0xFFFC, 0xFFFF), (0xFFED, 0xFFEE), (0xFDA0, 0xFDCC), (0xFFEA, 0xFFEB),
               (0xFFAE, 0xFFB0), (0xFFB8, 0xFFB9), (0xFFC2, 0xFFC4), (0x01E0, 0x01E5), (0x0000, 0x0068), (0x006C, 0x00F4),
               (0x00FD, 0x00FD), (0x00FF, 0x00FF),
               (0x1000, 0x10FF), (0x8000, 0x80FF), (0xFE86, 0xFE93), (0xFF60, 0xFF82), (0xFFF0, 0xFFFB)):
    bad = [a for a in range(lo, hi + 1) if poke_ok(a, 0x00, ALL) or poke_ok(a, 0x01, ALL)]
    check(not bad, 'pokes refused in 0x%04X-0x%04X (allowed: %s)' % (lo, hi, ' '.join('%04X' % a for a in bad[:8])))
# no register at all outside the LED pins and the D CRC control (behind DCLK); no DDC RAM; no linker XRAM
regs_allowed = sorted(a for a in list(range(0x0000, 0xD700)) + list(range(0xFD00, 0x10000)) if poke_ok(a, 0x00))
check(regs_allowed == [0xFE0E, 0xFE0F], 'gates closed: only FE0E/FE0F among the registers (%s)' % ' '.join(
    '%04X' % a for a in regs_allowed))
regs_allowed = sorted(a for a in list(range(0x0000, 0xD700)) + list(range(0xFD00, 0x10000)) if poke_ok(a, 0x00, ALL))
# P3A_08 / P3A_60 / P3A_64 / P3A_6C: the OSD pre-step pokes of B3.3 (PO.P3A.BLEND, PO.P3A.PROF; behind GA)
# P04_A9 / B2 / B3 / B6: the memory controller spare bytes of the controller write test (PO.P04.SPARE; behind GA)
# 0x00F5-0x00FC / 0x00FE, 0x04A4-0x04A8 / 0x04BD: the memory clock path test (PO.P00.MPLL, PO.P04.MEMCTL; behind GA)
MCLK = [0x00F5, 0x00F6, 0x00F7, 0x00F8, 0x00F9, 0x00FA, 0x00FB, 0x00FC, 0x00FE,
        0x04A4, 0x04A5, 0x04A6, 0x04A7, 0x04A8]
# 0x0400-0x040B, 0x04B8-0x04BC, 0x04C2 / C4 / C8: the memory read / write test (PO.P04.MEMPAD, MEMDRV, MEMMCU,
# MEMCMD, MEMPHASE; behind GA); 0x0400 and 0x04BB take only the value set of their mask
MEMRW = list(range(0x0400, 0x040C)) + list(range(0x04B8, 0x04BD)) + [0x04C2, 0x04C4, 0x04C8]
# 0x01CA-0x01CD (behind DCLK), 0x38D5 / 0x38E1-0x38E4 (behind GA): the spread spectrum test (PO.P01.SSC, PO.P38.SSC,
# PO.P38.SSCCTL); 0x38D5 takes only the value set of mask 0x78
SSC = [0x01CA, 0x01CB, 0x01CC, 0x01CD, 0x38D5, 0x38E1, 0x38E2, 0x38E3, 0x38E4]
# 0x0069-0x006B: the D-dither table reading test (PO.P00.DDITHER; behind GA)
DDITHER = [0x0069, 0x006A, 0x006B]
check(regs_allowed == sorted(MCLK + MEMRW + SSC + DDITHER + [0x04A9, 0x04B2, 0x04B3, 0x04B6, 0x04BD, 0x362C, 0x3A08, 0x3A60,
                                                   0x3A64, 0x3A6C, 0xFE0E, 0xFE0F]),
      'gates open: only the memory clock and memory read / write bytes, the spread spectrum bytes, the D-dither port, the spare bytes '
      'P04_A9/B2/B3/B6, P36_2C, the OSD pre-step bytes P3A_08/60/64/6C and FE0E/FE0F among the registers (%s)'
      % ' '.join('%04X' % a for a in regs_allowed))
check(all(poke_ok(0x38D5, v, GA) for v in (0x00, 0x20, 0x28, 0x60, 0x78)), '0x38D5 SSC values allowed with GA')
check(not any(poke_ok(0x38D5, v, ALL) for v in (0x80, 0xA0, 0x21, 0x04, 0xFF)),
      '0x38D5 never the CMU watchdog (bit 7) or bits 2:0')
check(not poke_ok(0x38E1, 0x01, TX | DCLK) and poke_ok(0x38E1, 0x01, GA), '0x38E1-E4 need GA')
check(all(poke_ok(a, 0x80, DCLK) for a in (0x01CA, 0x01CB, 0x01CC, 0x01CD)), '0x01CA-CD allowed with DCLK')
check(not any(poke_ok(a, 0x80, GA | TX) for a in (0x01CA, 0x01CD)), '0x01CA-CD refused without DCLK')
check(not any(poke_ok(a, 0x00, ALL) for a in (0x01C9, 0x01CE, 0x01CF, 0x01DB, 0x01DE, 0x38D6, 0x38DD, 0x38E0, 0x38E5)),
      'DPLL / CMU bytes next to the spread spectrum bytes never poked')
check(not any(poke_ok(a, 0x00, ALL) for a in (0x0022, 0x00FD, 0x00FF)), '0x0022, 0x00FD, 0x00FF never poked')
check(all(poke_ok(0x0400, v, GA) for v in (0x0E, 0x4E, 0x4C, 0x48, 0x40, 0x60, 0x62, 0x66, 0x6E)),
      '0x0400 pad steps allowed with GA')
check(not any(poke_ok(0x0400, v, ALL) for v in (0x0F, 0x1E, 0x5E, 0x61, 0x70, 0xFF)),
      '0x0400 never double data rate mode (bit 0) or the external reference (bit 4)')
check(not any(poke_ok(0x0400, v, TX | DCLK) for v in (0x0E, 0x60)), '0x0400 refused without GA')
check(not any(poke_ok(0x04BB, v, ALL) for v in (0x08, 0x40, 0x60, 0x48, 0xC7, 0xE0, 0x8F)),
      '0x04BB never refresh / mode register load, index only 0-7')
check(all(poke_ok(0x04BB, v, GA) for v in (0x00, 0x07, 0x87, 0xA7)), '0x04BB index, write, read with GA')
check(not any(poke_ok(a, 0x00, ALL) for a in range(0xE000, 0xFD00)), 'nothing in E000-FCFF (DDC RAM, linker XRAM)')
check(not poke_ok(0x3600, 0x01, ALL) and not poke_ok(0x3900, 0x01, ALL), 'pages 36 (but P36_2C) and 39 refused')
# M1a: P36_2C only 0x00, 0x08, 0x80, 0x88 and only with DCLK (spec/chip/rl6492/debug/edp/debug_poke_allow_panel.tsv PO.P36.DCRC)
check(all(poke_ok(0x362C, v, DCLK) for v in (0x00, 0x08, 0x80, 0x88)), 'P36_2C 00/08/80/88 with DCLK')
check(not any(poke_ok(0x362C, v, GA | TX) for v in (0x00, 0x08, 0x88)), 'P36_2C refused without DCLK')
check(not any(poke_ok(0x362C, v, ALL) for v in (0x01, 0x04, 0x09, 0xFF)), 'P36_2C other values refused')
for a in (0xFE21, 0xFE23, 0xFE24, 0x1020, 0x1029, 0x1031, 0x1033, 0x1034, 0x1036, 0x1038, 0x0009, 0x0022, 0x0028,
          0x01C8, 0x01E0, 0x24A0, 0x24A3, 0x3888, 0x3900, 0x5500, 0x9C01, 0x9DA3):
    check(not poke_ok(a, 0x00, ALL) and not poke_ok(a, 0x01, ALL), 'M1a register 0x%04X never poked' % a)
# what is allowed
check(all(poke_ok(a, v) for a in (0xD700, 0xD71F, 0xD800, 0xD8F8, 0xD8FF, 0xDB40, 0xDFFF) for v in (0x00, 0x5A, 0xFF)),
      'RAM D700-D8FF and DB40-DFFF, any value')
check(not any(poke_ok(a, 0x5A, ALL) for a in range(0xD900, 0xDA00)), 'M3 state block D900-D9FF refused (PO.NO.M3)')
check(not any(poke_ok(a, 0x5A, ALL) for a in range(0xDD81, 0xDE00)), 'cell search state refused (PO.NO.LEARN)')
check(all(poke_ok(a, 0x5A) for a in (0xDC90, 0xDD28, 0xDD80, 0xDE00, 0xDFFF)), 'the bytes around it stay poke scratch')
check(not any(poke_ok(a, 0x5A, ALL) for a in range(0xDA00, 0xDB40)), 'HR / HR2 blocks DA00-DB3F refused (PO.NO.HR)')
check(poke_ok(0xFE0E, 0x00) and poke_ok(0xFE0E, 0x01) and poke_ok(0xFE0F, 0x01), 'LED pins 0x00/0x01')
check(not poke_ok(0xFE0E, 0x02) and not poke_ok(0xFE0F, 0x80), 'LED pins: other values refused')
check(not poke_ok(0xD6FF, 0x00) and not poke_ok(0xE800, 0x00), 'edges of the RAM rows')

# ---- peek and burst
for a in (0x0100, 0x01E0, 0x01FF, 0x0600, 0x06A0, 0x1000, 0x1012, 0x10FF, 0xD700, 0xD800, 0xDFFF, 0xE800, 0xFCFF,
          0xFD00, 0xFE0E, 0xFF22, 0xFF27, 0xFF2E, 0xFFAA, 0xFFB8, 0xFFC2, 0xFFC3, 0xFFEC, 0xFFF4, 0xFFFF):
    check(read_ok(a), 'peek 0x%04X allowed' % a)
for a in (0x0000, 0x00FF, 0x0200, 0x05FF, 0x0700, 0x0FFF, 0x1100, 0x3600, 0x3900, 0x8000, 0xD6FF, 0xE000, 0xE180,
          0xE7FF, 0xFDC9, 0xFE68, 0xFF24, 0xFF25, 0xFF26, 0xFF30, 0xFF32, 0xFF34, 0xFF67, 0xFF68, 0xFF69, 0xFF70,
          0xFF7B, 0xFF81, 0xFF82, 0xFFF5, 0xFFF6, 0xFFFB, 0x3800, 0x5500, 0x9C01, 0x9D00, 0x2400):
    check(not read_ok(a), 'gates closed: peek 0x%04X refused' % a)
for lo, hi in ((0x9C30, 0x9C6F), (0x9C80, 0x9C92), (0xBB30, 0xBB92)):
    check(not any(read_ok(a, g=ALL) for a in range(lo, hi + 1)), 'keys of an HDCP transmitter 0x%04X-0x%04X are never read' % (lo, hi))
check(all(read_ok(a, g=ALL) for a in (0x9C2F, 0x9C70, 0x9C7F, 0x9C93)), 'their neighbours on page 9C are')
# M1a gates (spec/chip/rl6492/debug/edp/debug_peek_allow_panel.tsv)
for a in (0x0009, 0x00F0, 0x00F1):
    check(read_ok(a), 'power-group control 0x%04X readable without a gate' % a)
for a, g in ((0x0000, GA), (0x0003, GA), (0x0022, GA), (0x0028, GA), (0x002A, GA), (0x00FF, GA), (0x3800, GA),
             (0x38D4, GA), (0x3900, GA), (0x5500, GA), (0x55FF, GA), (0x9C01, TX), (0x9C70, TX), (0x9DA3, TX),
             (0x9DB1, TX), (0x9DFF, TX), (0x362D, DCLK), (0x3632, DCLK)):
    check(read_ok(a, g=g), 'peek 0x%04X allowed with its gate' % a)
    check(not read_ok(a, g=ALL ^ g), 'peek 0x%04X refused with its gate closed' % a)
for a in (0x002B, 0x0025, 0x006D, 0x0069, 0x0092, 0x9DA8, 0x9DA9, 0x9DAA, 0x2400, 0x24A6, 0x24FF):
    check(not read_ok(a, g=ALL), 'peek 0x%04X refused in every state (data port, AUX FIFO, efuse)' % a)
check(read_ok(0x362D, 6, g=DCLK), 'burst of the D CRC P36_2D..32 with DCLK')
check(read_ok(0x9DA0, 8, g=TX) and not read_ok(0x9DA0, 10, g=TX), 'AUX burst up to P9D_A7, not over the FIFO ports')
check(read_ok(0xD7F0, 13) and read_ok(0xD800, 13) and read_ok(0xFCF8, 13), 'bursts inside RAM and across E800-FD00')
check(read_ok(0xFFAA, 4) and read_ok(0x01E0, 6), 'bursts FFAA-FFAD and P1_E0-P1_E5')
check(not read_ok(0xFF20, 13), 'burst over FF24-FF26 refused')
check(not read_ok(0xD6F8, 13) and not read_ok(0xDFF8, 13), 'bursts that leave the RAM rows refused')
check(not read_ok(0xFFFE, 4), 'burst that wraps past FFFF refused')
check(read_ok(0xFF25, 13, inc=0) is False and read_ok(0xD800, 13, inc=0), 'inc = 0 bursts: the one address decides')
# ---- round 3: the clock and crystal controls of page 80 (row PK.P80.CLK) are readable in every state, the power
# groups (row PK.PWRGRP: P6F_26-P6F_2A, P80_0B) with GA, their neighbours never; no poke reaches page 80 or the groups
for a in (0x8006, 0x800E, 0x800F):
    check(read_ok(a), 'peek 0x%04X allowed without a gate (PK.P80.CLK)' % a)
for a in (0x6F26, 0x6F27, 0x6F28, 0x6F29, 0x6F2A, 0x800B):
    check(read_ok(a, g=GA) and not read_ok(a, g=TX | DCLK), 'peek 0x%04X needs GA (PK.PWRGRP)' % a)
    check(not any(poke_ok(a, v, ALL) for v in range(0x100)), 'no poke of 0x%04X' % a)
for a in (0x6F25, 0x6F2B):
    check(not read_ok(a, g=ALL), 'peek 0x%04X refused' % a)
for a in (0x8000, 0x8005, 0x8007, 0x800A, 0x800C, 0x800D, 0x8010, 0x80FF):
    check(not read_ok(a, g=ALL), 'peek 0x%04X refused' % a)
check(not any(poke_ok(a, v, ALL) for a in range(0x8000, 0x8100) for v in (0x00, 0x1D)), 'no poke on page 80')
check('lab_tab' not in hdr and not tabs.get('lab') and not tabs.get('lab_build'), 'no LAB table without --lab')

# ---- LAB builds (--lab, spec/edp/lab.md): the LAB block D8C0-D8FF and the TMDS CRC-48 export block DB40-DB4F
# (PO.NO.TCRC, spec/video/lab_tmds_crc.md) and the event ring DE00-DEFF (PO.NO.RING, spec/video/lab_ring.tsv) are no
# poke scratch, DB50-DD27 and DF00-DFFF still are; the peek table is the same; the
# LAB write table (C5 23) as the INT1 first check and the service's second check apply it
lpoke = [[f, l, m, g] for f, l, m, g in ltabs['poke']]
lpoke_ok = lambda a, v, g=ALL: any(f <= a <= l and (v & (0xFF ^ m)) == 0 and (gg & (0xFF ^ g)) == 0
                                   for f, l, m, gg in lpoke)
HDCP_LAB = {0x02C1: 0xFF, 0x02C0: 0x83, 0x02C2: 0xC8, 0x02A9: 0x90, 0x02AE: 0x03}
lab_only = lambda a: 0xD8C0 <= a <= 0xD8FF or 0xDB40 <= a <= 0xDB4F or 0xDE00 <= a <= 0xDEFF or a == 0xFDB3 or a in HDCP_LAB
check(ltabs['peek'] == tabs['peek'], 'LAB build: the peek table is unchanged')
check(not any(lpoke_ok(a, 0x5A) for a in range(0xD8C0, 0xD900)), 'LAB build: no poke in the LAB block D8C0-D8FF')
check(not any(lpoke_ok(a, 0x5A) for a in range(0xDB40, 0xDB50)), 'LAB build: no poke in the CRC block DB40-DB4F')
check(not any(lpoke_ok(a, 0x5A) for a in range(0xDE00, 0xDF00)), 'LAB build: no poke in the event ring DE00-DEFF')
check(all(lpoke_ok(a, 0x5A) for a in (0xD700, 0xD753, 0xD8BF, 0xDB50, 0xDBF8, 0xDD80, 0xDF00, 0xDFFF)),
      'LAB build: pokes D700-D8BF (the options record D753 included), DB50-DD27 and DF00-DFFF still allowed')
check(all(lpoke_ok(a, 0x5A) == poke_ok(a, 0x5A, ALL) for a in range(0x0000, 0x10000) if not lab_only(a)),
      'LAB build: the poke set differs only in the LAB block, the CRC block, the event ring, FDB3 and the key form test')
# the key form test (PO.HDCP.*, rule M1B.LAB.HDCP, spec/hdcp/README.md "Form test"): five bytes of the content protection
# block under their masks, behind GA, LAB builds only; never the KSV / slave address port; nothing of it can be read
for a, m in HDCP_LAB.items():
    check([v for v in range(0x100) if lpoke_ok(a, v, GA)] == [v for v in range(0x100) if v & ~m == 0],
          'LAB build: 0x%04X pokes exactly under mask 0x%02X with GA' % (a, m))
    check(not any(lpoke_ok(a, v, TX | DCLK) for v in range(0x100)), 'LAB build: 0x%04X needs GA' % a)
    check(not any(poke_ok(a, v, ALL) for v in range(0x100)), 'DEBUG build: 0x%04X never poked' % a)
check(not any(lpoke_ok(a, v) for a in range(0x0200, 0x0300) if a not in HDCP_LAB for v in (0x00, 0x01, 0x80, 0xFF)),
      'LAB build: no other register of page 02 is a poke target (02C3 / 02C4: KSV, slave address)')
check(not any(f <= a <= l for f, l, _ in ltabs['peek'] for a in range(0x02A9, 0x02C5)),
      'LAB build: no peek of the content protection block')
check({(a, m) for a, m, _ in nwj['lab_hdcp']['pokes']} == {(0x02C1, 0xFF), (0x02A9, 0x90)} and
      {k for _, _, k in nwj['lab_hdcp']['pokes']} == {'M1B.HDCP.KEY', 'M1B.HDCP.FLAGS'}, 'rule M1B.LAB.HDCP: two registers')
# the cache meter control FDB3 (PO.CACHEMETER, spec/edp/lab.md "Cache meter"): run and clear only, LAB builds only
check([v for v in range(0x100) if lpoke_ok(0xFDB3, v, 0)] == [0x00, 0x01, 0x02, 0x03] and
      not any(poke_ok(0xFDB3, v, ALL) for v in range(0x100)), 'FDB3 poke 00-03 in LAB builds, none in DEBUG builds')
check(not any(lpoke_ok(a, v) for a in range(0xFDA0, 0xFDCD) if a != 0xFDB3 for v in (0x00, 0x01, 0xFF)),
      'LAB build: no other cache register is a poke target')
check(read_ok(0xFDB9, 12), 'the 12 counter bytes FDB9-FDC4 peek as one burst')
# the last-line measure select P00_44 (PO.LASTLINE, spec/edp/lab.md "Last display line"): LAB builds only
check([v for v in range(0x100) if lpoke_ok(0x0044, v)] == [0x00, 0x80] and
      not any(poke_ok(0x0044, v, ALL) for v in range(0x100)), 'P00_44 poke 00 / 80 in LAB builds, none in DEBUG builds')
check(not any(lpoke_ok(a, v) for a in range(0x0000, 0x00F5) if a not in [0x0044] + DDITHER for v in (0x00, 0x80, 0xFF)),
      'LAB build: no other display timing register is a poke target')
lab_tab = [[int(x, 16) for x in re.findall(r'0x([0-9A-F]{2})u', ln)] for ln in
           (re.search(r'lab_tab\[[^]]*\] = \{\n(.*?)\n\};', lhdr, re.S).group(1).split('\n'))]
check(all(len(r) == 5 for r in lab_tab) and len(lab_tab) == int(re.search(r'#define LAB_ENTRIES\s+(\d+)u', lhdr).group(1)),
      'lab_tab rows of 5 bytes, LAB_ENTRIES')
check([[r[0] << 8 | r[1], r[2], r[3], r[4]] for r in lab_tab] == ltabs['lab'], 'lab_tab equals the JSON rows')
check(re.search(r'#if SILMA_LAB\n.*lab_tab', lhdr, re.S) is not None and
      re.search(r'#if !defined\(SILMA_LAB_TAB_HERE\) && !defined\(SILMA_LAB_CDR_TAB_HERE\) && '
                r'!defined\(SILMA_LAB_TAB_USER\)\n.*peek_tab', lhdr, re.S) is not None,
      'lab_tab only in LAB builds; the LAB modules and the bank-1 table readers skip peek_tab and poke_tab')
# LAB CDR sweep table (spec/chip/rl6492/debug/video/lab_write_cdr.tsv): rows of 5 bytes (page, lo, mask, rule, restore), pages 1D and 02,
# the JSON rows
cdr_tab = [[int(x, 16) for x in re.findall(r'0x([0-9A-F]{2})u', ln)] for ln in
           (re.search(r'lab_cdr_tab\[[^]]*\] = \{\n(.*?)\n\};', lhdr, re.S).group(1).split('\n'))]
check(all(len(r) == 5 for r in cdr_tab) and
      len(cdr_tab) == int(re.search(r'#define LAB_CDR_ENTRIES\s+(\d+)u', lhdr).group(1)) == len(ltabs['lab_cdr']),
      'lab_cdr_tab rows of 5 bytes, LAB_CDR_ENTRIES')
check([[r[0] << 8 | r[1], r[2], r[3], r[4]] for r in cdr_tab] == ltabs['lab_cdr'], 'lab_cdr_tab equals the JSON rows')
check({r[0] for r in cdr_tab} <= {0x1D, 0x02} and any(r[0] == 0x02 for r in cdr_tab) and
      len({(r[0], r[1]) for r in cdr_tab}) == len(cdr_tab), 'lab_cdr_tab: pages 1D and 02 only, one row per register')
check(all(r['restore'] == 0 if r['restore_set'] else True for r in ltabs['lab_cdr_rows']) and
      all(0 < r[2] <= 0xFF for r in cdr_tab), 'lab_cdr_tab: restore byte 0 on set rows, masks 01-FF')
check('lab_cdr_tab' not in hdr and not tabs.get('lab_cdr'), 'no LAB CDR table without --lab')


def lab_ok(a, v, g):
    """kernel/isr_exint1.c C5 23 and svc/svc_lab.c lab_write: a row with address a, v inside its mask, gate in g"""
    return any((r[0] << 8 | r[1]) == a and (v & (0xFF ^ r[2])) == 0 and (r[4] & (0xFF ^ g)) == 0 for r in lab_tab)


never = [(r['first'], r['last'], r['key']) for r in nw if r['kind'] != 'sfrbit']
allowed = set()
for a in range(0x10000):
    for v in (0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80):
        if lab_ok(a, v, ALL):
            allowed.add((a, v))
pages = {a >> 8 for a, _ in allowed}
check(pages <= {0x9C, 0x9D, 0x38, 0x55}, 'C5 23 reaches only pages 9C, 9D, 38, 55 (%s)' % sorted('%02X' % p for p in pages))
for a, v in sorted(allowed):
    for lo, hi, k in never:
        if lo <= a <= hi:
            check(False, 'C5 23 reaches 0x%04X, a never-write target (%s)' % (a, k))
check(not any(a == 0x38D5 for a, _ in allowed), 'C5 23 never reaches P38_D5 (CMU watchdog enable)')
check((0x5500, 0x80) in allowed and not any(a == 0x5500 and v != 0x80 for a, v in allowed),
      'C5 23 on P55_00 only bit 7 (no CMU power bit 3, no pad power bits 6:5)')
check(not any(a == 0x5573 and v != 0x40 for a, v in allowed), 'C5 23 on P55_73 only bit 6 (LDO)')
check(not any(a == 0x38D4 and v == 0x80 for a, v in allowed), 'C5 23 never writes the ready bit P38_D4 bit 7')
check(not any(0x9DA3 <= a <= 0x9DAB or 0x9DB0 <= a <= 0x9DB2 or a == 0x9C72 for a, _ in allowed),
      'C5 23 never reaches the AUX start, request and FIFO ports, the AUX flags and enables, the HPD interrupt enables')
check(not any(a == 0x9D61 and v >= 0x10 for a, v in allowed), 'C5 23 never changes the AUX swing (P9D_61 bits 7:4)')
check(not any(a in (0x9DF5, 0x9DF7) and v == 0x80 for a, v in allowed), 'P9D_F5/P9D_F7 bit 7 never written')
check(not any(a >> 8 == 0x9C and not 0x9C70 <= a <= 0x9C7F for a, _ in allowed), 'page 9C only the HPD block')
check(lab_ok(0x38D4, 0x11, GA) and not lab_ok(0x38D4, 0x11, TX | DCLK), 'P38_D4 row needs GA')
check(lab_ok(0x9DF4, 0x0E, TX) and not lab_ok(0x9DF4, 0x0E, GA | DCLK), 'P9D_F4 row needs TX (B-AUX-2 step 3)')
check(not lab_ok(0xFFEC, 0x94, ALL) and not lab_ok(0xFF2E, 0x19, ALL) and not lab_ok(0x8006, 0x0D, ALL),
      'C5 23 never reaches the ISP address, the DDC control or the GDI clock')

# ---- DEBUG DP builds (--dp): the USB-C / DP receiver pages 66, 7F, B7, 1C, 0B, B5 behind TC (spec/chip/rl6492/debug/dp/debug_peek_allow_dp.tsv)
TC = 0x08
TC_PAGES = (0x66, 0x7F, 0xB7, 0x1C, 0x0B, 0xB5)
check(not tabs.get('dp_build') and not any(g & TC for _, _, g in tabs['peek']), 'without --dp: no TC entry')
check(not any(a >> 8 in TC_PAGES for f, l, _ in tabs['peek'] for a in range(f, l + 1) if a < 0xD700),
      'without --dp: nothing on pages 66, 7F, B7, 1C, 0B, B5')
with tempfile.TemporaryDirectory() as d:
    r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_debug_tables.py'), DBG,
                        d, '--dp'], capture_output=True, text=True)
    check(r.returncode == 0, 'gen_debug_tables.py --dp failed: ' + r.stderr)
    dtabs = json.load(open(os.path.join(d, 'dbg_tables.json')))
    r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_debug_tables.py'), DBG,
                        d, '--dp', '--lab'], capture_output=True, text=True)
    check(r.returncode != 0, '--dp with --lab refused')
check(dtabs['dp_build'] is True, '--dp: dp_build in the JSON')
check([e for e in dtabs['peek'] if not e[2] & TC] == tabs['peek'], '--dp: every entry without TC as in the non-DP table')
check(dtabs['poke'] == tabs['poke'], '--dp: the poke table unchanged')

# ---- the images with the infrared decoder (--ir): its set-up and flags, never a code or sample port
IR_PAGE = 0x23
IR_PORTS = set(range(0x23B4, 0x23B8)) | {0x23C0} | set(range(0x23DC, 0x23E0))
check(not any(a >> 8 == IR_PAGE for f, l, _ in tabs['peek'] for a in (f, l)), 'without --ir: nothing on page 23')
with tempfile.TemporaryDirectory() as d:
    gen = [sys.executable, os.path.join(ROOT, 'tools', 'gen_debug_tables.py'), DBG, d, '--ir']
    r = subprocess.run(gen, capture_output=True, text=True)
    check(r.returncode == 0, 'gen_debug_tables.py --ir failed: ' + r.stderr)
    itabs = json.load(open(os.path.join(d, 'dbg_tables.json')))
    r = subprocess.run(gen + ['--lab'], capture_output=True, text=True)
    check(r.returncode != 0, '--ir with --lab refused')
    r = subprocess.run(gen + ['--dp'], capture_output=True, text=True)
    both = json.load(open(os.path.join(d, 'dbg_tables.json')))['peek'] if r.returncode == 0 else []
    check(sorted(both) == sorted(dtabs['peek'] + [e for e in itabs['peek'] if e not in tabs['peek']]), '--ir --dp: the rows of both: ' + r.stderr)
ir_new = [e for e in itabs['peek'] if e not in tabs['peek']]
check([e for e in itabs['peek'] if e in tabs['peek']] == tabs['peek'], '--ir: every other entry unchanged')
check(ir_new and all(f >> 8 == IR_PAGE and l >> 8 == IR_PAGE and g for f, l, g in ir_new), '--ir: page 23 only, gated')
check(not any(f <= p <= l for f, l, _ in ir_new for p in IR_PORTS), '--ir: no code or sample port')
check(itabs['poke'] == tabs['poke'], '--ir: the poke table unchanged')


# ---- the DEBUG images with the analog input (--vga): its registers and the levels a real cable has to be tried with
VGA_POKES = {0x0048, 0x005C, 0x005D, 0x00C0, 0x00C1, 0x00C2, 0x00C3, 0x00C4, 0x00C5, 0x00CF, 0x00D0, 0x00D1, 0x00F4, 0x30A2, 0x30AE}
with tempfile.TemporaryDirectory() as d:
    gen = [sys.executable, os.path.join(ROOT, 'tools', 'gen_debug_tables.py'), DBG, d, '--vga']
    r = subprocess.run(gen, capture_output=True, text=True)
    check(r.returncode == 0, 'gen_debug_tables.py --vga failed: ' + r.stderr)
    vtabs = json.load(open(os.path.join(d, 'dbg_tables.json')))
    for other in ('--dp', '--lab'):
        r = subprocess.run(gen + [other], capture_output=True, text=True)
        check(r.returncode != 0, '--vga with %s refused' % other)


def poke_set(t):
    return {(a, m, g) for f, l, m, g in t['poke'] for a in range(f, l + 1)}


more = poke_set(vtabs) - poke_set(tabs)
check(poke_set(tabs) <= poke_set(vtabs), '--vga: every other poke row unchanged')
check({a for a, _, _ in more} == VGA_POKES, '--vga: only the levels and edges of the input (%s)' % ' '.join('%04X' % a for a, _, _ in sorted(more)))
check(all(g & GA for _, _, g in more), '--vga: every new poke behind the gate GA')
check(not {a for a, _, _ in poke_set(tabs)} & VGA_POKES, 'without --vga: none of them')
check(not any(f <= a <= l for f, l, _, _ in vtabs['poke'] for a in (0x00C6, 0x00C7, 0x00D4)), '--vga: never the bandgap or the power of the converter')
seen, had = ({a for f, l, _ in t['peek'] for a in range(f, l + 1)} for t in (vtabs, tabs))
check(had <= seen and seen - had, '--vga: more to read, nothing less')


def dread_ok(a, n=1, g=0):
    e = a + n - 1
    return any(f <= a and e <= l and (gt & (0xFF ^ g)) == 0 for f, l, gt in dtabs['peek'])


regs_tsv = set()
for r in csv.DictReader(open(os.path.join(ROOT, 'spec', 'chip', 'rl6492', 'regs.tsv'), newline=''), delimiter='\t'):
    if r['page'] not in ('MCU', 'XDATA', 'SFR'):
        try:
            regs_tsv.add(int(r['addr'], 16))
        except (TypeError, ValueError):
            pass
tc_set = {a for f, l, g in dtabs['peek'] if g & TC for a in range(f, l + 1)}
check(tc_set and all(a >> 8 in TC_PAGES and a < 0xD700 for a in tc_set), 'TC entries only on pages 66, 7F, B7, 1C, 0B, B5')
check(all(a in regs_tsv for a in tc_set), 'TC entries hold register rows only (%s)' % ' '.join(
    '%04X' % a for a in sorted(tc_set - regs_tsv)[:8]))
check(all(g == TC for f, l, g in dtabs['peek'] if g & TC), 'TC entries carry TC alone')
check(not any(dread_ok(a, 1, GA | TX | DCLK) for a in tc_set), 'gate TC closed: every TC page register refused')
# the reads the cable sitting needs (stock-train item d: are the board's trims loaded)
for lo, hi in ((0x6610, 0x6623), (0x7F55, 0x7F56), (0x1C24, 0x1C24), (0x1C26, 0x1C26), (0xB760, 0xB767),
               (0xB772, 0xB77A), (0x6633, 0x6633), (0x7F10, 0x7F11),
               # aux-peek: AUX mode, the last decoded request, status and flags (does the source's AUX get an answer)
               (0x0B01, 0x0B07), (0x0B0E, 0x0B0E), (0x0B96, 0x0B96),  # lane-fix: do the lane map and the P / N swap stand
               (0xB7C6, 0xB7C7), (0xB7D0, 0xB7D5), (0xB7DA, 0xB7DE), (0xB7B2, 0xB7B3)):
    check(dread_ok(lo, hi - lo + 1, TC), 'TC open: burst 0x%04X-0x%04X allowed' % (lo, hi))
# never: the AUX data ports, the PD block (page 65, its receive FIFOs), addresses no register row names
for a in (0xB7C4, 0xB7D6, 0xB7D9, 0x6500, 0x6510, 0x65FF, 0x6609, 0x660E, 0x6626, 0x66FF, 0x7F04, 0x7FFF, 0xB700,
          0xB768, 0xB7A0, 0x1C00, 0x1C25, 0x1CFF, 0x1A00, 0x1700, 0x0B00, 0x0B08, 0x0B12):
    check(not dread_ok(a, 1, 0xFF), 'TC open: peek 0x%04X refused' % a)
print('%s: test_gen_debug_tables (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
