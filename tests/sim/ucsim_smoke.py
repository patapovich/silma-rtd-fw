#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""ucsim_smoke.py UCSIM IHX SPEC_DIR --noi NOI [--debug] [--lab] [--xtal]

Functional smoke test of a linked image in ucsim (the 8051 simulator shipped with SDCC, CPU type DS320). ucsim
models the core, Timer2 and plain memory, not the RL6492 peripherals: register reads return the last value
written (or ucsim's random start value), and its Timer2 runs at another rate than the board's. So this test
checks what the firmware writes and how far it gets, never timing. No snapshot is taken at a fixed time: every boot
runs until the image shows the state the checks are about, at a main-loop call (until()), and a boot that does not
get there within its bound in firmware ticks (boot_verdict()) fails by itself:
  * crt0 and the init phases end in the kernel loop (status block magic, mode RUN, in DEBUG builds after the whole
    cold-boot hold-off, main loop passes counting, check-in age small, no kick withheld)
  * the boot record is valid (magic, version, check byte) with boot_count 0 and cause 0 on this first boot
  * the safe pin values (VBUS P3.7 = 0, panel VCC off, BL_EN released, amplifier muted, /WP low, HPD low)
  * the EDID in DDC RAM 1 equals spec/edid_m0.hex and is served (FF2C = 0x03, FFE5 = 0x00)
  * the ISP and debug slave set-up values (FFEC, FF1D/FF20/FF2E/FE66 = 0x18, FF23 = 0x6A, FF22 = 0x02, FF28 = 0x12),
    or, while the DDC/CI share holds a CI window (svc_ddcci mode CI at X_DDCCI_SVC, spec/ddcci/README.md "Silma's
    share rule"), the same slave at 0x37 polled (FF23 = 0x6E, FF22 = 0x02, FF28 = 0): the slave state must match
    the share's mode byte
  * the order of phase 05 (write breakpoints on FF22 and FF23): the park order of every path, FF28 = 0, FF23 =
    0xFE, then FF22 = 0; 0x35 last (FF23 = 0x6A once FF28 = 0x12, IE = 0xA4 and FF22 = 0x02 are set: rule R4,
    OF-PARK)
  * the stack high-water mark stays inside the budget
Then the reset paths, by jumping to the INT2 vector with EA off (ucsim has no RL6492 watchdog; EA = 0 keeps ucsim's
Timer2 out, the other IE bits are what the crash path finds at its entry):
  * a crash in the middle of a debug-slave reply (FF2E = 0x19 when INT2 comes) releases SCL (FF2E = 0x18), parks
    the slave (FF28 = 0, FF23 = 0xFE, FF22 = 0), writes a valid crash record and the soft reset FFEE = 0x46; with a
    lit panel (FE21 = 1, FE23 = 0) it switches the backlight off and leaves FE21 alone (rule M1A.RST.VCC)
  * with the check-in age small and Timer2 enabled (the kicks were still written: an MCU halt) the next boot is
    cause 4 and does not count; crt0 finds FF2E = 0x19 left over the reset, records it (boot record 0x1B) and
    releases it
  * with the check-in age at 1000 ms (--noi gives the address of k_age) the next boot is cause 1, boot_count 1
  * with the check-in age 0 but Timer2 masked (ET2 = 0: a hang inside a Timer2-masked section, where the age froze
    with the tick; only the INT1 burst reply has one) the next boot is cause 1 too, boot_count 2 (verification
    2026-12-06, round 2, finding 1)
  * crt0 after a reset that left the panel pins as a chip reset does (FE21 = 1, page 10 = 00): stopped at its call of
    phase 01, the snapshot D76A-D76C holds the found values and FE23 = 1, FE21 = 0, P10_33 = 0x02, P10_31 = 0x01 are
    written (seq crt0 steps 10a-10e, rule M1A.CRT0.PINS)
  * two more counted crashes (boot_count 4): safe mode, with group A present and a transmitter left running by
    an earlier boot (sentinels): display_power passes, the transmitter is switched off (idle pattern, SSC, LDO, bias, port A,
    CMU, lanes, PHY reset, eDP clock off, port A pull-down on), the breadcrumb is closed, GA_UP and TX_UP stay 0,
    P0_22 and the eDP pin functions are not written, panel VCC off and the backlight released (seq fault_paths F)
M1a (spec/edp), with ucsim's plain memory standing in for the scaler registers (a register reads back what was last
written; the test presets the ones whose start value decides a path):
  * display group A absent (P0_09 power flags never set): display_power fails twice with E_GA_FLAG, GA_DOWN, no group-A access
    at all (P39_00 keeps a sentinel), the display_power breadcrumb is never opened, the M1a status block has its magic and the
    panel pins stay off
  * group A present, CMU ready, panel HPD low, an AUX engine that never ends a transaction: write breakpoints on FE21
    and FE23 follow two bring-ups: FE23 is never written 0, panel VCC comes on only from state OFF with group A up,
    the RUN clock (P0_22 = 0x6F) and the CMU locked, at least 600 ms after the last FE21 = 0 (M0 phase 02 included);
    the power-off writes FE23 = 1 before FE21 = 0 with the lanes off and the eDP clock gated, counts a failed
    bring-up, and the next power-on waits the 1 s back-off; the eDP pin functions are written (04, 03)
  * SILMA_CLK_RUN=0: no RUN clock, so M1a stops after sysclk_txoff with E_CLK (state FAULT), panel VCC never on
  * round 3 (spec/edp/aux_cmu_findings.md): status layout 0x03; the display_power end step clears P80_06 bit 4 that a warm restart
    left (preset 0x9D: 0x8D, status 0x4D bit 6), sysclk_txoff step 14a sets the GDI clock (0x9D, bits 7:5 kept; not without
    the RUN clock), steps 20a-20b the ADC bandgap with their masks; VCC on with CMU programmed (flag bit 7), the HPD
    record cleared before FE21 = 1 (P9C_71 FE, P9D_F5 40, P9D_F7 0F, P9C_70 in 0x58) and read after the first
    transaction (0x59, 0x5C); the advisory poll (0x0A, 0x0B) and the panel-on read 0x5D; the transmitter clock on
    again (P01_C8 bit 1) before a later VCC on
  * LAB builds (--lab, spec/edp/lab.md): build flags bit 2, the LAB block magic; a valid options record at a boot
    that is not a C5 03 boot is ignored and invalidated (D753 = 0, LAB block 0x09 = 2, 0x03 = 0)
Then the debug-slave handler in a second run, entered like an interrupt at the start of gpio_pin_levels (a main-loop
call; a first run finds SP there): ucsim has no IIC slave, so the registers hold what the test writes. Each read
command gets a reply, also a malformed one, so the host never reads an older reply (round 2, finding 4):
  * a peek command byte with no argument bytes (FF29 empty): reply 0xFF, refused counter + 1, FF2E not written
  * a burst whose argument bytes never end (FF29 never empty): 16 read, the buffer reset, `BB E1`, FF2E not written
  * a STOP without a command byte (the end of a reply read): no reply written
Commands with argument bytes (an event breakpoint on each read of the receive port FF25 puts the next byte there):
  * peek D800 (allowlist): the status block magic 0x53, SCL held and released (FF2E written 0x18)
  * peek and burst of page 39 (outside the peek allowlist): 0xFF / `BB E3`, FF2E never written (no hold)
  * burst D800 n = 3: checksum of 53 54 01
  * pokes (`3B`) of the review list (FE87 = 0x94, FE86 = 0x02, FFF3, FF7C, FFEF, FFD0-FFD4, FFE0, FDA2): refused,
    the target keeps its value; DCF8 = 0x5A (free RAM DB40-DFFF) accepted in DEBUG builds, D8F8 = 0x5A too except in
    LAB builds (the LAB block, row PO.NO.LABBLK) (both refused in release builds); DAF8 = 0x5A refused in every build
    (the HR block DA00-DAFF, row PO.NO.HR); FE0E = 0x02 refused (outside the LED value mask)
  * LAB commands with the panel state forced to HELD_OFF and GA_UP to 1 (TX_UP 0): `C5 23` of the P38_D4 row is
    accepted in LAB builds only (k_pnl_req 0x23, arguments as sent); `C5 23` of a TX row (gate closed), of P9D_A3
    (no row), of P55_00 bit 3 (outside the row mask), of FFEC (a never-write register), `C5 22 05` and `C5 21 00`
    (not in LAB_PARK) are refused in every build
  * `C5` while `80 01` holds the main loop, or while an earlier `C5` has not run yet: refused and counted, the
    pending one kept (QUESTIONS Q26); release builds refuse every `C5` and `80`
  * M1a `A0` (group A down, so no panel service takes requests): a bad checksum gives state 6 and is refused; a good
    request is answered "not available" (state 5) by the handler itself with seq + 1 and the address recorded; a
    peek of page 39 is refused while the GA gate is closed
  * DEBUG: `C5 05 01` parks the slave from the main loop (FF28 = 0, FF23 = 0xFE, then FF22 = 0) and connects it
    at the end of the pause (flags and buffer cleared, FF28 = 0x12, FF22 = 0x02, FF23 = 0x6A last)
"""
import os, re, sys

import ucsim_bank

fails = 0
HERE = os.path.dirname(os.path.abspath(__file__))


def kshared_addr(name):
    """a fixed XDATA address of kernel/kshared.h (#define NAME 0x....u)"""
    with open(os.path.join(HERE, '..', '..', 'kernel', 'kshared.h')) as f:
        m = re.search(r'#define\s+%s\s+0x([0-9A-Fa-f]+)u' % name, f.read())
    if not m:
        sys.exit('ucsim_smoke: %s not in kernel/kshared.h' % name)
    return int(m.group(1), 16)


X_DDCCI_SVC = kshared_addr('X_DDCCI_SVC')   # svc_ddcci state, byte 0 = mode (SHARE_DBG 0, SHARE_CI 1)


def ms_const(path, name):
    """a number of ms in the source: #define NAME 500u in path"""
    with open(os.path.join(HERE, '..', '..', path)) as f:
        m = re.search(r'#define\s+%s\s+(\d+)u' % name, f.read())
    if not m:
        sys.exit('ucsim_smoke: %s not in %s' % (name, path))
    return int(m.group(1))


HOLDOFF_MS = ms_const('svc/svc_clk.c', 'HOLDOFF_MS')        # the DEBUG cold-boot hold-off (recovery rule R5)
CHECKIN_MAX_MS = ms_const('kernel/wdt.h', 'WDT_CHECKIN_MAX_MS')    # an older check-in withholds the kick (spec/watchdog.md)


# The states a run waits for: name -> (ucsim condition, the same on the bytes of WATCH). WATCH = the status bytes both
# read: mode, LED state, passes (low 16 bits), panel state, panel flags 2 (kernel/kshared.h, spec/edp status layout)
WATCH = {'w_mode': 0xD803, 'w_led': 0xD815, 'w_ps1': 0xD80A, 'w_ps0': 0xD80B, 'w_pnl': 0xD843, 'w_fl2': 0xD88D}
STATES = {
    # RUN, the LED service told, and a loop that runs (50 passes: a floor, not a rate)
    'RUN': ('w_mode==1&&w_led==2&&(w_ps1>0||w_ps0>50)',
            lambda w: w['w_mode'] == 1 and w['w_led'] == 2 and (w['w_ps1'] > 0 or w['w_ps0'] > 50)),
    # safe mode with the transmitter switched off (flags 2 bits 1 and 4)
    'SAFE': ('w_mode==2&&(w_fl2&0x12)==0x12', lambda w: w['w_mode'] == 2 and (w['w_fl2'] & 0x12) == 0x12),
    # the panel service gave up
    'FAULT': ('w_pnl==10', lambda w: w['w_pnl'] == 10)}
# ticks a boot may take beyond the hold-off. ucsim's Timer2 ticks 6 to 9 times faster than the chip's, so the
# boot's CPU work alone costs ~1600 ticks there (crystal builds up to 3500 until pass 51): a bound against a boot that
# hangs or loops, no statement on timing
BOOT_TICKS_MAX = 6000
GUARD_MS = 1500         # simulated ms after which a run whose state never comes ends (the boots here take < 750)
LOOK0 = 0xA0            # markers of the until() looks (0xA0, 0xA1, ... in the order of one ucsim run)


class Until:
    """the boots of one ucsim run that go on until a state (STATES), not for a fixed time"""

    def __init__(self, noi, guard_ms=GUARD_MS):
        self.at, self.tick = noi_addr(noi, '_gpio_pin_levels'), noi_addr(noi, '_k_tick')
        if self.at is None or self.tick is None:
            sys.exit('ucsim_smoke: no address of gpio_pin_levels or k_tick (--noi)')
        self.guard_ms = guard_ms
        self.boots = []         # (state, name of the boot, cold boot of a DEBUG image)

    def cmds(self, state, what, held=False, back=0):
        """go on until the state holds at the main-loop call of gpio_pin_levels; back = the marker that follows"""
        n = LOOK0 + len(self.boots)
        self.boots.append((state, what, held))
        # the names of the condition go before the dumps: a dump prints a named byte in another form
        return (''.join('var %s xram 0x%04x\n' % x for x in WATCH.items()) +
                'break 0x%04x 1 if %s\nstep %d ms\ndelete\n' % (self.at, STATES[state][0], self.guard_ms) +
                ''.join('rmvar %s\n' % x for x in WATCH) + mark(n) +
                'dump xram 0xd800 0xd81f 16\ndump xram 0xd840 0xd89f 16\n' +
                'dump iram 0x%02x 0x%02x\n' % (self.tick, self.tick + 3) + mark(back))

    def verdicts(self, ph):
        """(ok, text) of every boot"""
        res = []
        for k, (state, what, held) in enumerate(self.boots):
            t = ph.get(LOOK0 + k, '')
            w = {n: dump(t, a, a)[0] for n, a in WATCH.items()}
            tk = dump(t, self.tick, self.tick + 3)
            tick = None if None in tk else int.from_bytes(bytes(tk), 'big')
            res.append(boot_verdict(state, what, w, tick, HOLDOFF_MS if held else 0))
        return res

    def check(self, ph):
        for ok, text in self.verdicts(ph):
            check(ok, text)


def boot_verdict(state, what, w, tick, held):
    """(ok, text): the watched bytes w show the state, at a firmware tick after the hold-off and inside the bound"""
    if tick is None or None in w.values():
        return False, '%s: no look at the end of the run' % what
    lim = held + BOOT_TICKS_MAX
    ok = STATES[state][1](w) and held <= tick <= lim
    return ok, '%s: %s at tick %d (%d..%d; mode %d, LED state %d, passes %d, panel state %d)' % (
        what, state if STATES[state][1](w) else '%s not reached' % state, tick, held, lim, w['w_mode'], w['w_led'],
        w['w_ps1'] << 8 | w['w_ps0'], w['w_pnl'])


def check(c, msg):
    global fails
    if not c:
        fails += 1
        print('FAIL ' + msg)
    else:
        print('ok   ' + msg)


def dump(out, start, end):
    mem = {}
    for ln in out.split('\n'):
        # no anchor at the line start: ucsim's echo of later commands can land in front of a dump line; but never
        # a register line of a stop ("ACC= 0x11  17 .", "@DPTR0= 0x11  17 ."): that is a value, not an address
        m = re.search(r'(?<!= )(0x[0-9a-f]{2,4})\s{2,}((?:[0-9a-f]{2} ){1,16})', ln)
        if m:
            a = int(m.group(1), 16)
            for k, b in enumerate(m.group(2).split()):
                mem[a + k] = int(b, 16)
    return [mem.get(a) for a in range(start, end + 1)]


MARK = 0xDFF0       # unused XDATA byte (DA00-DFFF holds nothing in any build): phase marker between the dumps


def mark(n):
    return 'set memory xram 0x%04x 0x%02x\n' % (MARK, n)


def phases(out):
    """split the ucsim output at the marker dumps: phase number -> text"""
    res, cur = {}, 0
    for ln in out.split('\n'):
        m = re.search(r'0xdff0\s{2,}([0-9a-f]{2}) ', ln)
        if m:
            cur = int(m.group(1), 16)
            continue
        res.setdefault(cur, []).append(ln)
    return {k: '\n'.join(v) for k, v in res.items()}


def noi_addr(path, sym):
    if path:
        for ln in open(path, errors='replace'):
            m = re.match(r'^DEF\s+%s\s+0x([0-9A-Fa-f]+)' % re.escape(sym), ln)
            if m:
                return int(m.group(1), 16)
    return None


def rst_addr(rst_dir, module, sym):
    """address of a label in a relocated listing (bit variables are not in the .noi)"""
    try:
        for ln in open(os.path.join(rst_dir, module + '.rst'), errors='replace'):
            m = re.match(r'^\s+([0-9A-F]{6})\s+\d+\s+%s::' % re.escape(sym), ln)
            if m:
                return int(m.group(1), 16)
    except OSError:
        pass
    return None


def rec_ok(r, magic):
    if None in r:
        return False
    c = 0xA5
    for b in r[:31]:
        c ^= b
    return r[0:3] == [magic[0], magic[1], 0x01] and r[31] == c


def ucsim_run(ucsim, ihx, cmds):
    return ucsim_bank.run(ucsim, ihx, cmds)


SENTINEL_FF2E = 0x10    # FF2E preset by the test: still 0x10 after a command = the handler never wrote it (no hold)

# M1a presets (ucsim's start values are random): group A without its power flags, P39_00 and the display_power breadcrumb as
# sentinels
GA_ABSENT = ('set memory xram 0x0009 0x00\nset memory xram 0x3900 0x5a\n'
             'set memory xram 0xd750 0x00 0x00 0x00\n')
# group A with its flags, the CMU ready, P0_22 at its reset value, the efuse idle, HPD low, an idle AUX engine whose
# start bit then stays 1 (plain memory): every AUX transaction ends AUX_STUCK, two in a row end the bring-up
GA_PRESENT = ('set memory xram 0x0009 0xc0\nset memory xram 0x00f0 0x00\nset memory xram 0x3900 0x00\n'
              'set memory xram 0x38d4 0x80\nset memory xram 0x0022 0x6b\nset memory xram 0x24a3 0x00\n'
              'set memory xram 0x9c70 0x00\nset memory xram 0x9da3 0x00\nset memory xram 0x9da9 0x00\n'
              'set memory xram 0xd750 0x00 0x00 0x00\n'
              # round 3: the GDI clock as a warm restart of a round-3 boot leaves it (bit 4 = 1, reserved bit 7 set),
              # the ADC bandgap bytes with every other bit set (the masks must keep them)
              'set memory xram 0x8006 0x9d\nset memory xram 0x00c6 0xf7\nset memory xram 0x00d4 0x42\n')
# LAB builds: a valid options record (option bit 1); this boot is not a C5 03 boot, so it must be invalidated
LAB_REC = 'set memory xram 0xd753 0x4c 0x02 0xeb\n'


# a transmitter as a running link leaves it (seq sysclk_txoff, panel_off): eDP clock on, lanes on, PHY out of reset, bias,
# ports and CMU on, pull-downs off, LDO and SSC on, video pattern; P0_22 at its cold value and sentinels in the eDP pin
# functions, which safe mode must not write
TX_RUNNING = ('set memory xram 0x01c8 0x02\nset memory xram 0x388e 0x0f\nset memory xram 0x3891 0x01\n'
              'set memory xram 0x5500 0xe8\nset memory xram 0x5526 0x00\nset memory xram 0x5573 0x41\n'
              'set memory xram 0x38d5 0x20\nset memory xram 0x9c01 0x42\nset memory xram 0x0022 0x6b\n'
              'set memory xram 0x1020 0x5a\nset memory xram 0x1036 0x5a\n')
SAFE_LOOK = ('dump xram 0xd700 0xd71f 16\ndump xram 0xd800 0xd83f 16\ndump xram 0xd840 0xd89f 16\n'
             'dump xram 0xd750 0xd752\ndump xram 0xfe20 0xfe23\ndump xram 0x0009 0x0009\ndump xram 0x0022 0x0022\n'
             'dump xram 0x01c8 0x01c8\ndump xram 0x388e 0x388e\ndump xram 0x3891 0x3891\ndump xram 0x38d5 0x38d5\n'
             'dump xram 0x3900 0x3900\ndump xram 0x5500 0x5500\ndump xram 0x5526 0x5526\ndump xram 0x5573 0x5573\n'
             'dump xram 0x9c01 0x9c01\ndump xram 0x1020 0x1020\ndump xram 0x1036 0x1036\n')


def safe_checks(t):
    """safe mode after four counted crashes, group A present, a transmitter left running (seq fault_paths F)"""
    one = lambda a: dump(t, a, a)[0]
    rb, st, pl, bc, fe = dump(t, 0xD700, 0xD71F), dump(t, 0xD800, 0xD83F), dump(t, 0xD840, 0xD89F), \
        dump(t, 0xD750, 0xD752), dump(t, 0xFE20, 0xFE23)
    if None in rb or None in st or None in pl or None in bc or None in fe:
        check(False, 'safe mode: no dump')
        return
    h = lambda v: '%02X' % v if v is not None else '??'
    check(rec_ok(rb, (0x53, 0x42)) and rb[3] == 4 and (rb[5] & 0x02) == 0x02 and st[3] == 2,
          'safe mode after four counted crashes (boot_count %d, flags 0x%02X, mode %d)' % (rb[3], rb[5], st[3]))
    check(pl[0x03] == 1 and (pl[0x3F] & 0x21) == 0 and (pl[0x4D] & 0x12) == 0x12 and pl[0x04] == 0x00,
          'safe mode: state GA_DOWN (%d), GA_UP and TX_UP 0 (flags 0x%02X), transmitter off ran (flags 2 0x%02X), '
          'no error (0x%02X)' % (pl[0x03], pl[0x3F], pl[0x4D], pl[0x04]))
    check(one(0x3900) == 0x01 and pl[0x08] >= 1 and pl[0x09] == 0xF0 and bc == [0x47, 0x00, 0xE2],
          'safe mode: display_power passed (P39_00 0x%s, ready writes %d, P0_09 after 0x%02X), breadcrumb closed (%s)' % (
              h(one(0x3900)), pl[0x08], pl[0x09], ' '.join(h(x) for x in bc)))
    c8, ml = one(0x01C8), one(0x9C01)
    check(c8 is not None and (c8 & 0x02) == 0 and pl[0x56] == 0x02 and ml == 0x02 and one(0x388E) == 0x00 and
          (one(0x3891) & 0x01) == 0 and (one(0x38D5) & 0x20) == 0 and (one(0x5573) & 0x40) == 0,
          'safe mode: eDP clock off (P01_C8 0x%s, 0x%02X at entry), idle pattern (P9C_01 0x%s), lanes off '
          '(P38_8E 0x%s), PHY reset, SSC and LDO off' % (h(c8), pl[0x56], h(ml), h(one(0x388E))))
    check(one(0x5500) == 0x20 and (one(0x5526) & 0x80) == 0x80,
          'safe mode: bias, port A and CMU off, port B pad kept (P55_00 0x%s), port A pull-down on (P55_26 0x%s)' % (
              h(one(0x5500)), h(one(0x5526))))
    check(one(0x0022) == 0x6B and one(0x1020) == 0x5A and one(0x1036) == 0x5A and fe[1] == 0x00 and fe[3] == 0x01,
          'safe mode: P0_22 not written (0x%s), eDP pin functions not written (0x%s 0x%s), FE21 0x%s, FE23 0x%s' % (
              h(one(0x0022)), h(one(0x1020)), h(one(0x1036)), h(fe[1]), h(fe[3])))


def round3_boot_checks(t, pl, run, lab, what):
    """display_power steps 29-30, sysclk_txoff steps 14a and 20a-20b, the LAB options record (status after sysclk_txoff)"""
    one = lambda a: dump(t, a, a)[0]
    h = lambda v: '%02X' % v if v is not None else '??'
    gdi, c6, d4 = one(0x8006), one(0x00C6), one(0x00D4)
    check(gdi == (0x9D if run else 0x8D) and (pl[0x4D] & 0x40) == 0x40,
          '%s: P80_06 0x%s (preset 9D: bit 4 cleared before phase 08, then %s), GDI-kept flag (flags 2 0x%02X)' % (
              what, h(gdi), '14a sets 1D, bits 7:5 kept' if run else 'no 14a without the RUN clock', pl[0x4D]))
    if lab:
        rec, lb = dump(t, 0xD753, 0xD755), dump(t, 0xD8C0, 0xD8FF)
        check(None not in rec and None not in lb and rec[0] == 0x00 and lb[0:3] == [0x4C, 0x42, 0x01] and
              lb[0x09] == 2 and lb[0x03] == 0x00,
              '%s: LAB options record at a boot that is not a C5 03 boot: invalidated (D753 0x%s), LAB block %s v%s, '
              'outcome %s (2), options in effect 0x%s' % (what, h(rec[0]), bytes(x or 0 for x in lb[0:2]), h(lb[2]),
                                                           h(lb[0x09]), h(lb[0x03])))
    # LAB builds with the record ignored run the release steps too
    check(c6 == 0xEF and d4 == 0x48,
          '%s: ADC bandgap P0_C6 0x%s (F7 -> EF: bit 3 on, bit 4 off, the rest kept), P0_D4 0x%s (42 -> 48)' % (
              what, h(c6), h(d4)))


def panel_test(ucsim, ihx, noi, debug, xtal, lab):
    """M1a bring-up with group A present (module docstring)"""
    kt = noi_addr(noi, '_k_tick')
    if kt is None:
        check(False, 'panel test: no address of k_tick in the .noi')
        return
    look = ('dump xram 0xfe20 0xfe23\ndump xram 0xd840 0xd89f 16\ndump iram 0x%02x 0x%02x\n' % (kt, kt + 3) +
            'dump xram 0x388e 0x388e\ndump xram 0x01c8 0x01c8\ndump xram 0x0022 0x0022\n'
            'dump xram 0x1020 0x1029\ndump xram 0x1036 0x1038\n'
            'dump xram 0x8006 0x8006\ndump xram 0x00c6 0x00c6\ndump xram 0x00d4 0x00d4\n'
            'dump xram 0x9c71 0x9c71\ndump xram 0x9df5 0x9df5\ndump xram 0x9df7 0x9df7\n'
            'dump xram 0xd753 0xd755\ndump xram 0xd8c0 0xd8ff 16\n')
    pre = GA_PRESENT + (LAB_REC if lab else '')
    if xtal:
        u = Until(noi)
        ph = phases(ucsim_run(ucsim, ihx, pre + u.cmds('FAULT', 'M1a without the RUN clock', debug, 60) +
                              look + 'quit\n'))
        u.check(ph)
        t = ph.get(60, '')
        pl, fe, p22 = dump(t, 0xD840, 0xD89F), dump(t, 0xFE20, 0xFE23), dump(t, 0x0022, 0x0022)[0]
        check(pl[0x03] == 10 and pl[0x04] == 0x0C and (pl[0x4D] & 0x01) == 0 and fe[1] == 0x00 and p22 == 0x6B,
              'M1a without the RUN clock: FAULT (%s) with E_CLK (0x%02X), P0_22 kept 0x%02X, panel VCC off' % (
                  pl[0x03], pl[0x04] or 0, p22 or 0))
        check(dump(t, 0x1020, 0x1029) == [0x04] * 10 and dump(t, 0x1036, 0x1038) == [0x03] * 3,
              'M1a without the RUN clock: eDP pin functions written all the same (sysclk_txoff steps 15-22)')
        round3_boot_checks(t, pl, False, lab, 'M1a without the RUN clock')
        return
    stops = 12      # crt0 (2 writes), phase 02 (2), then 4 per bring-up: VCC on, the fault off's FE23 twice, FE21
    cmds = pre + 'set memory xram 0xfe21 0x00\n' + 'break xram w 0xfe21\nbreak xram w 0xfe23\n'
    for n in range(stops):
        cmds += 'run\n' + mark(70 + n) + look
    ph = phases(ucsim_run(ucsim, ihx, cmds + 'delete\nquit\n'))
    seq = []
    for n in range(stops):
        t = ph.get(70 + n, '')
        fe, pl, tk = dump(t, 0xFE20, 0xFE23), dump(t, 0xD840, 0xD89F), dump(t, kt, kt + 3)
        if None in fe or None in pl or None in tk:
            check(False, 'panel test: no dump at stop %d' % n)
            return
        seq.append({'fe21': fe[1], 'fe23': fe[3], 'pl': pl, 'tick': tk[0] << 24 | tk[1] << 16 | tk[2] << 8 | tk[3],
                    'lanes': dump(t, 0x388E, 0x388E)[0], 'c8': dump(t, 0x01C8, 0x01C8)[0],
                    'p22': dump(t, 0x0022, 0x0022)[0], 'pins': dump(t, 0x1020, 0x1029) + dump(t, 0x1036, 0x1038),
                    'rec': [dump(t, a, a)[0] for a in (0x9C71, 0x9DF5, 0x9DF7)], 't': t})
    check(all(x['fe23'] == 0x01 for x in seq), 'M1a: FE23 never written 0 (backlight never on) in %d stops' % stops)
    vcc, t_off, ons, offs = 0, 0, [], []
    for k, x in enumerate(seq):
        if x['fe21'] == 0x01 and vcc == 0:
            ons.append((k, x['tick'] - t_off))
            pl = x['pl']
            check(pl[0x03] == 0 and (pl[0x3F] & 0x81) == 0x81 and (pl[0x4D] & 0x01) == 0x01 and x['p22'] == 0x6F,
                  'M1a: VCC on (stop %d) from OFF (%d) with GA_UP and CMU programmed (flags 0x%02X), RUN clock, P0_22 '
                  '0x%02X' % (k, pl[0x03], pl[0x3F], x['p22'] or 0))
            check(x['rec'] == [0xFE, 0x40, 0x0F] and pl[0x58] == 0xA8 and x['c8'] is not None and
                  (x['c8'] & 0x02) == 0x02,
                  'M1a: before FE21 = 1 (stop %d) the HPD record is cleared (P9C_71 %s, P9D_F5 %s, P9D_F7 %s: FE 40 0F), '
                  'P9C_70 recorded (0x58 = 0x%02X), the transmitter clock on (P01_C8 0x%02X)' % (
                      k, *('%02X' % v if v is not None else '??' for v in x['rec']), pl[0x58], x['c8'] or 0))
            if len(ons) == 1:
                check(pl[0x0A] == 0x80 and pl[0x0B] == 0x00 and pl[0x3F] & 0x02,
                      'M1a: advisory CMU poll saw ready at its first read (0x0A 0x%02X, 0x0B 0x%02X), CMU locked' % (
                          pl[0x0A], pl[0x0B]))
                round3_boot_checks(x['t'], pl, True, lab, 'M1a')
            vcc = 1
        elif x['fe21'] == 0x00 and vcc == 1:
            offs.append(k)
            pl = x['pl']
            check(x['fe23'] == 0x01 and x['lanes'] == 0x00 and x['c8'] is not None and (x['c8'] & 0x02) == 0 and
                  pl[0x03] == 9,
                  'M1a: VCC off (stop %d) after FE23 = 1, lanes off (P38_8E %02X), eDP clock gated (P01_C8 %02X), '
                  'POWERING_OFF (%d)' % (k, x['lanes'] or 0, x['c8'] or 0, pl[0x03]))
            vcc = 0
            t_off = x['tick']
        elif x['fe21'] == 0x00:
            t_off = x['tick']
    check(len(ons) >= 2 and len(offs) >= 1, 'M1a: two bring-ups and a power-off seen (on at stops %s, off at %s)' % (
        [k for k, _ in ons], offs))
    if ons:
        check(ons[0][1] >= 600, 'M1a: first VCC on %d ms after M0 phase 02 (T6 floor 600 ms)' % ons[0][1])
    if len(ons) >= 2:
        check(ons[1][1] >= 1000, 'M1a: second VCC on %d ms after the fault off (back-off 1 s >= T6)' % ons[1][1])
    if offs:
        pl = seq[offs[0]]['pl']
        check(pl[0x40] == 1 and pl[0x04] == 0x12,
              'M1a: the fault off counts a failed bring-up (%d), E_AUX_STUCK (0x%02X): two stuck AUX results' % (
                  pl[0x40], pl[0x04]))
        check(pl[0x0C] == 0xFF and pl[0x0D] == 0xFF and pl[0x46] == 0x00 and pl[0x45] == 3 and pl[0x38] == 0xC0,
              'M1a: HPD timeout recorded (%02X%02X), PHY read-back equal (%02X), efuse read not done (%d): drive '
              '0x%02X' % (pl[0x0C], pl[0x0D], pl[0x46], pl[0x45], pl[0x38]))
        check(pl[0x5D] == 0x80 and pl[0x59] == 0xFE and pl[0x5C] == 0x40 and pl[0x5E:0x60] != [0xFF, 0xFF],
              'M1a: P38_D4 after the PHY settle 0x%02X (0x5D), HPD record after the first transaction 0x59 0x%02X, '
              '0x5C 0x%02X, first reply %d ms after FE21 = 1 (the simulator\'s flags read as a NACK)' % (
                  pl[0x5D], pl[0x59], pl[0x5C], pl[0x5E] << 8 | pl[0x5F]))
    check(seq[-1]['pins'] == [0x04] * 10 + [0x03] * 3, 'M1a: eDP pin functions 04 x 10, 03 x 3')


def early_look_test(ucsim, ihx, noi):
    """negative control of the boot verdicts: this image, looked at after 5 ms, has reached no state"""
    for state, pre in (('RUN', GA_ABSENT), ('SAFE', GA_ABSENT), ('FAULT', GA_PRESENT)):
        u = Until(noi, guard_ms=5)
        ok, text = u.verdicts(phases(ucsim_run(ucsim, ihx, pre + u.cmds(state, 'look after 5 ms', False) + 'quit\n')))[0]
        check(not ok and 'not reached' in text, 'control, must not pass: ' + text)


def int1_test(ucsim, ihx, noi, debug, lab):
    """the INT1 handler entered at a main-loop call, with the IIC registers set by the test"""
    at = noi_addr(noi, '_gpio_pin_levels')
    if at is None:
        check(False, 'INT1 test: no address of gpio_pin_levels in the .noi')
        return
    u = Until(noi)
    stop = GA_ABSENT + u.cmds('RUN', 'INT1 test', debug) + 'break 0x%04x\nrun\ndelete\n' % at
    out = ucsim_run(ucsim, ihx, stop + 'quit\n')
    u.check(phases(out))
    # the stop at the breakpoint itself (a time step can also end with a stop named 'Breakpoint')
    m = re.search(r'Stop at 0x00%04x: \(\d+\) Breakpoint[^\n]*\n(?:.*\n){0,6}?SP 0x([0-9a-f]{2})' % at, out)
    if not m:
        check(False, 'INT1 test: breakpoint at gpio_pin_levels not reached')
        return
    sp = int(m.group(1), 16)

    def frame():
        return ('set memory iram 0x%02x 0x%02x 0x%02x\n' % (sp + 1, at & 0xFF, at >> 8) +
                'set memory sfr 0x81 0x%02x\npc 0x0013\n' % (sp + 2))

    def enter(regs):
        """IIC register values, then an interrupt frame returning to gpio_pin_levels, then the handler"""
        c = ''.join('set memory xram 0x%04x 0x%02x\n' % (a, v) for a, v in regs)
        return c + frame() + 'step 1 ms\n'

    def command(cmd, args, pre=()):
        """a write of cmd and its argument bytes, served at STOP: ucsim has no IIC slave, so an event breakpoint
        on each read of FF25 (the receive port) puts the next argument byte there, and FF29 'empty' after the
        last; the handler returns to gpio_pin_levels (fetch breakpoint)"""
        c = ''.join('set memory xram 0x%04x 0x%02x\n' % (a, v) for a, v in pre)
        c += ('set memory xram 0xff2e 0x%02x\n' % SENTINEL_FF2E +
              'set memory xram 0xff24 0x%02x\nset memory xram 0xff25 0x%02x\n' % (cmd, args[0]) +
              'set memory xram 0xff29 0x00\nset memory xram 0xff26 0x5a\nset memory xram 0xff2a 0x80\n'
              'set memory xram 0xff27 0x12\n' + frame() +
              'break xram r 0xff25\nbreak 0x%04x\nrun\n' % at)
        for k in range(1, len(args)):
            c += 'set memory xram 0xff25 0x%02x\nrun\n' % args[k]
        return c + 'set memory xram 0xff29 0x02\nrun\ndelete\n'

    dumps = 'dump xram 0xd820 0xd82f 16\ndump xram 0xff20 0xff2f 16\n'
    # every case starts from the same main-loop point: run to the breakpoint again
    again = 'break 0x%04x\nrun\ndelete\n' % at
    S = SENTINEL_FF2E
    cmds = (stop + mark(10) + enter([(0xFF24, 0x3A), (0xFF29, 0x02), (0xFF26, 0x5A), (0xFF2E, S),
                                     (0xFF2A, 0x80), (0xFF27, 0x12)]) + dumps +
            again + mark(11) + enter([(0xFF24, 0xBB), (0xFF25, 0x11), (0xFF29, 0x00), (0xFF26, 0x5A), (0xFF2E, S),
                                      (0xFF2A, 0x80), (0xFF27, 0x12)]) + dumps +
            again + mark(12) + enter([(0xFF29, 0x02), (0xFF26, 0x5A), (0xFF27, 0x10)]) + dumps)
    # read commands with their arguments: an allowed peek (status block magic), a peek of page 39 (refused before
    # the hold), a refused and an allowed burst
    reads = [(13, 0x3A, [0x00, 0xD8]), (14, 0x3A, [0x00, 0x39]),
             (15, 0xBB, [0x39, 0x00, 0x04, 0x01, 0x3E]), (16, 0xBB, [0xD8, 0x00, 0x03, 0x01, 0xDC])]
    for n, cmd, args in reads:
        cmds += again + mark(n) + command(cmd, args) + dumps
    # M1a A0 (group A down: no panel service takes requests): a bad checksum, then a good request (DPCD 0x200, 8)
    a0 = [(17, [0x00, 0x02, 0x00, 0x08, 0x0B]), (18, [0x00, 0x02, 0x00, 0x08, 0x0A])]
    for n, args in a0:
        cmds += again + mark(n) + command(0xA0, args) + dumps + 'dump xram 0xd8a0 0xd8bf 16\n'
    # pokes (3B lo hi v): the review list (2026-12-06), then RAM scratch and an LED value outside its mask. Targets
    # preset to a known value; a refused poke leaves it.
    pokes = [(0xFE87, 0x94), (0xFE86, 0x02), (0xFFF3, 0x01), (0xFF7C, 0x01), (0xFFEF, 0x80), (0xFFD0, 0x01),
             (0xFFD1, 0x01), (0xFFD2, 0x01), (0xFFD3, 0x01), (0xFFD4, 0x01), (0xFFE0, 0x01), (0xFDA2, 0x01),
             (0xD8F8, 0x5A), (0xDCF8, 0x5A), (0xDAF8, 0x5A), (0xFE0E, 0x02)]
    pre = {0xFE87: 0x3D, 0xFE86: 0x07, 0xD8F8: 0x00, 0xDCF8: 0x00, 0xDAF8: 0x00, 0xFE0E: 0x01}
    # accepted: RAM scratch in DEBUG builds, DCF8 in the free RAM DB40-DFFF (spec/chip/rl6492/debug/debug_poke_allow.tsv PO.RAM.FIXED);
    # D8C0-D8FF is the LAB block in LAB builds (row PO.NO.LABBLK). DAF8 lies in the HR block DA00-DAFF, live since
    # beta-2 (kernel/kshared.h X_HDMI_HR): refused in every build (row PO.NO.HR), so the old scratch address is a
    # refusal case now
    poke_ok = lambda a, v: debug and ((a, v) == (0xDCF8, 0x5A) or ((a, v) == (0xD8F8, 0x5A) and not lab))
    n_ok = sum(1 for a, v in pokes if poke_ok(a, v))
    for k, (a, v) in enumerate(pokes):
        cmds += (again + mark(20 + k) + command(0x3B, [a & 0xFF, a >> 8, v], [(a, pre.get(a, 0x00))]) + dumps +
                 'dump xram 0x%04x 0x%04x\n' % (a, a))
    # Q26: a C5 while 80 01 holds the main loop (commands chained at the same main-loop point, so the hold is set but
    # the loop has not reached it), and a C5 while an earlier one waits for the main loop
    kreq = noi_addr(noi, '_k_dbg_req')
    q26 = [(40, [(0x80, [0x01]), (0xC5, [0x07]), (0x80, [0x00])]), (41, [(0xC5, [0x07]), (0xC5, [0x06])])]
    for n, cl in q26:
        cmds += again + mark(n) + ''.join(command(c, a_) for c, a_ in cl) + dumps
        if kreq is not None:
            cmds += 'dump iram 0x%02x 0x%02x\n' % (kreq, kreq)
    # LAB commands (spec/edp/lab.md) with the panel state forced to HELD_OFF (11) and GA_UP to 1, TX_UP 0: the INT1
    # first check. Only the P38_D4 row is accepted, and only in LAB builds; the main loop's second check then refuses it
    # (the panel service itself is in GA_DOWN). The state and GA_UP are restored afterwards.
    pst = noi_addr(noi, '_k_pnl_state')
    rst_dir = os.path.join(os.path.dirname(os.path.dirname(ihx)), 'obj')
    ga_bit = rst_addr(rst_dir, 'kernel_xram_abs', '_k_ga_up')
    tx_bit = rst_addr(rst_dir, 'kernel_xram_abs', '_k_tx_up')
    labc = [(45, [0x23, 0xD4, 0x38, 0x11], True), (46, [0x23, 0xF4, 0x9D, 0x0E], False),
            (47, [0x23, 0xA3, 0x9D, 0x01], False), (48, [0x23, 0x00, 0x55, 0x08], False),
            (49, [0x23, 0xEC, 0xFF, 0x94], False), (50, [0x22, 0x05], False), (51, [0x21, 0x00], False)]
    preq = [noi_addr(noi, x) for x in ('_k_pnl_req', '_k_pnl_arg1', '_k_pnl_arg2', '_k_pnl_arg3')]
    lab_ok = pst is not None and ga_bit is not None and tx_bit is not None and None not in preq
    if lab_ok:
        force = 'set memory iram 0x%02x 0x0b\nset bit 0x%02x 1\nset bit 0x%02x 0\n' % (pst, ga_bit, tx_bit)
        for n, args, _ in labc:
            cmds += (again + mark(n) + force + command(0xC5, args) + dumps +
                     ''.join('dump iram 0x%02x 0x%02x\n' % (x, x) for x in preq))
        cmds += 'set memory iram 0x%02x 0x01\nset bit 0x%02x 0\n' % (pst, ga_bit)
    else:
        check(False, 'INT1 LAB cases: no address of k_pnl_state, k_pnl_req, k_ga_up or k_tx_up')
    if debug:
        # C5 05 01: the park from the main loop and the connect 100 ms later (write breakpoints on FF23)
        cmds += (again + mark(42) + command(0xC5, [0x05, 0x01]) + 'break xram w 0xff23\nrun\n' + mark(43) + dumps +
                 'run\n' + mark(44) + dumps + 'delete\n')
    ph = phases(ucsim_run(ucsim, ihx, cmds + 'quit\n'))
    res = {}
    for n in [10, 11, 12] + [r[0] for r in reads] + [17, 18] + [20 + k for k in range(len(pokes))] + [40, 41] + \
            ([c[0] for c in labc] if lab_ok else []) + ([43, 44] if debug else []):
        st, ff = dump(ph.get(n, ''), 0xD820, 0xD82F), dump(ph.get(n, ''), 0xFF20, 0xFF2F)
        if None in st or None in ff:
            check(False, 'INT1 test case %d: no dump' % n)
            return
        res[n] = (st, ff)
    served = lambda st: st[0x00] << 8 | st[0x01]
    refused = lambda st: st[0x02] << 8 | st[0x03]
    st, ff = res[10]
    check(ff[0x06] == 0xFF and ff[0x0E] == S and st[0x04] == 0x3A and st[0x05] == 1 and refused(st) == 1 and
          served(st) == 0,
          'INT1: peek without arguments: reply 0x%02X (0xFF), FF2E 0x%02X (not written: no hold), last command %02X '
          'length %d, refused %d, served %d' % (ff[0x06], ff[0x0E], st[0x04], st[0x05], refused(st), served(st)))
    st, ff = res[11]
    check(ff[0x06] == 0xE1 and ff[0x0E] == S and (ff[0x0A] & 0x40) != 0 and st[0x04] == 0xBB and
          st[0x05] == 18 and refused(st) == 2,
          'INT1: burst with endless arguments: last reply byte 0x%02X (BB E1), FF2E 0x%02X (no hold), buffer reset '
          '(FF2A 0x%02X), length %d (more than 16), refused %d' % (ff[0x06], ff[0x0E], ff[0x0A], st[0x05], refused(st)))
    st, ff = res[12]
    check(ff[0x06] == 0x5A and refused(st) == 2 and (st[0x06] << 8 | st[0x07]) == 3,
          'INT1: STOP without a command: no reply written (FF26 0x%02X), counters unchanged, INT1 entries %d' % (
              ff[0x06], st[0x06] << 8 | st[0x07]))
    st, ff = res[13]
    check(ff[0x06] == 0x53 and ff[0x0E] == 0x18 and served(st) == 1 and st[0x05] == 3,
          'INT1: peek D800: reply 0x%02X (0x53), SCL held and released (FF2E 0x%02X), served %d' % (
              ff[0x06], ff[0x0E], served(st)))
    st, ff = res[14]
    check(ff[0x06] == 0xFF and ff[0x0E] == S and refused(st) == 3,
          'INT1: peek of page 39 (outside the allowlist): reply 0x%02X (0xFF), FF2E 0x%02X (not written: no hold), '
          'refused %d' % (ff[0x06], ff[0x0E], refused(st)))
    st, ff = res[15]
    check(ff[0x06] == 0xE3 and ff[0x0E] == S and refused(st) == 4,
          'INT1: burst of page 39: last reply byte 0x%02X (BB E3), FF2E 0x%02X (no hold), refused %d' % (
              ff[0x06], ff[0x0E], refused(st)))
    st, ff = res[16]
    check(ff[0x06] == 0xA8 and ff[0x0E] == 0x18 and served(st) == 2 and st[0x05] == 6,
          'INT1: burst D800 n = 3: last reply byte 0x%02X (checksum 0xA8 of 53 54 01), FF2E 0x%02X, served %d' % (
              ff[0x06], ff[0x0E], served(st)))
    ar17, ar18 = dump(ph.get(17, ''), 0xD8A0, 0xD8BF), dump(ph.get(18, ''), 0xD8A0, 0xD8BF)
    st = res[17][0]
    check(None not in ar17 and ar17[0x01] == 6 and refused(st) == 5 and st[0x04] == 0xA0,
          'INT1: A0 with a bad checksum: request state %s (6), refused %d' % (ar17[0x01], refused(st)))
    st = res[18][0]
    check(None not in ar18 and ar18[0x01] == 5 and ar18[0x00] == 1 and ar18[0x02:0x06] == [0x00, 0x02, 0x00, 0x08]
          and refused(st) == 5 and served(st) == 3,
          'INT1: A0 without a panel service answered "not available" (state %s, seq %s, address/n %s), served %d' % (
              ar18[0x01], ar18[0x00], ' '.join('%02X' % x for x in ar18[0x02:0x06] if x is not None), served(st)))
    ref0 = refused(res[18][0])
    for k, (a, v) in enumerate(pokes):
        st, ff = res[20 + k]
        got = dump(ph.get(20 + k, ''), a, a)[0]
        want_ok = poke_ok(a, v)
        before = pre.get(a, 0x00)
        n_ref = refused(st) - ref0
        ok_cnt = served(st) - served(res[20 + k - 1][0] if k else res[18][0])
        if want_ok:
            check(got == v and ok_cnt == 1, 'INT1: poke 0x%04X = 0x%02X accepted (memory 0x%s, served +%d)' % (
                a, v, '%02X' % got if got is not None else '??', ok_cnt))
        else:
            check(got == before and st[0x04] == 0x3B,
                  'INT1: poke 0x%04X = 0x%02X refused%s (memory 0x%s, kept 0x%02X; refused so far +%d)' % (
                      a, v, '' if debug else ' (release: no poke)', '%02X' % got if got is not None else '??', before,
                      n_ref))
    st = res[20 + len(pokes) - 1][0]
    want = len(pokes) - n_ok
    check(refused(st) - ref0 == want and served(st) - 3 == n_ok,
          'INT1: pokes refused %d of %d, accepted %d' % (refused(st) - ref0, len(pokes), served(st) - 3))
    # Q26
    req = lambda n: dump(ph.get(n, ''), kreq, kreq)[0] if kreq is not None else None
    s0, st = st, res[40][0]
    dsv, dref = served(st) - served(s0), refused(st) - refused(s0)
    if debug:
        check(dsv == 2 and dref == 1 and st[0x04] == 0x80 and req(40) == 0x00,
              'INT1: C5 07 during an 80 01 hold refused (80 01/80 00 served +%d, refused +%d, pending C5 0x%s)' % (
                  dsv, dref, '%02X' % req(40) if req(40) is not None else '??'))
    else:
        check(dsv == 0 and dref == 3, 'INT1: release build refuses 80 01, C5 07, 80 00 (served +%d, refused +%d)' % (
            dsv, dref))
    s0, st = st, res[41][0]
    dsv, dref = served(st) - served(s0), refused(st) - refused(s0)
    if debug:
        check(dsv == 1 and dref == 1 and req(41) == 0x07,
              'INT1: C5 06 while C5 07 waits refused, C5 07 kept (served +%d, refused +%d, pending C5 0x%s)' % (
                  dsv, dref, '%02X' % req(41) if req(41) is not None else '??'))
    else:
        check(dsv == 0 and dref == 2 and req(41) == 0x00, 'INT1: release build refuses C5 (served +%d, refused +%d)' % (
            dsv, dref))
    if lab_ok:
        prev = res[41][0]
        for n, args, acc in labc:
            st = res[n][0]
            rq = [dump(ph.get(n, ''), x, x)[0] for x in preq]
            dsv, dref = served(st) - served(prev), refused(st) - refused(prev)
            want = acc and lab
            if want:
                check(dsv == 1 and dref == 0 and rq == [0x23, args[1], args[2], args[3]],
                      'INT1 LAB: C5 %s accepted in HELD_OFF with GA_UP (served +%d, k_pnl_req/a1-a3 %s)' % (
                          ' '.join('%02X' % x for x in args), dsv, ' '.join('%02X' % x if x is not None else '??'
                                                                             for x in rq)))
            else:
                check(dsv == 0 and dref == 1 and rq[0] == 0x00,
                      'INT1 LAB: C5 %s refused%s (refused +%d, k_pnl_req 0x%s)' % (
                          ' '.join('%02X' % x for x in args), '' if lab else ' (no LAB in this build)', dref,
                          '%02X' % rq[0] if rq[0] is not None else '??'))
            prev = st
    if debug:
        f43, f44 = res[43][1], res[44][1]
        check(f43[0x03] == 0xFE and f43[0x08] == 0x00 and f43[0x02] == 0x02,
              'C5 05: park writes FF28 = 0 before FF23 = 0xFE, FF22 after (FF23 %02X FF28 %02X FF22 %02X)' % (
                  f43[0x03], f43[0x08], f43[0x02]))
        check(f44[0x03] == 0x6A and f44[0x02] == 0x02 and f44[0x08] == 0x12 and f44[0x07] == 0x00 and
              (f44[0x0A] & 0xC0) == 0xC0,
              'C5 05: connect with FF27 = 0, FF2A = 0xC0, FF28 = 0x12, FF22 = 0x02 before FF23 = 0x6A '
              '(FF23 %02X FF22 %02X FF28 %02X FF27 %02X FF2A %02X)' % (f44[0x03], f44[0x02], f44[0x08], f44[0x07],
                                                                     f44[0x0A]))


def connect_order_test(ucsim, ihx):
    """phase 05 on the first boot: write breakpoints on FF22 and FF23 stop at each write. FF22, FF23 and FF28 are
    preset to values no step writes (ucsim's start values are random), so the first stop shows which of the two was
    written first: the park order of every path is FF28 = 0, FF23 = 0xFE, then FF22 = 0 (spec/debug_slave_park.md;
    verification 2026-12-06, M0 close); the connect writes FF22 = 0x02, then FF23 = 0x6A last (rule R4)"""
    pre = 'set memory xram 0xff22 0x05\nset memory xram 0xff23 0x6e\nset memory xram 0xff28 0x16\n'
    look = 'dump xram 0xff20 0xff2f 16\ndump sfr 0xa8 0xa8\n'
    cmds = pre + 'break xram w 0xff22\nbreak xram w 0xff23\n'
    for n in range(50, 54):
        cmds += 'run\n' + mark(n) + look
    ph = phases(ucsim_run(ucsim, ihx, cmds + 'delete\nquit\n'))
    f = [dump(ph.get(n, ''), 0xFF20, 0xFF2F) for n in range(50, 54)]
    ie = []
    for n in range(50, 54):
        m = re.search(r'0xa8 IE\s*:?\s*0b[01]{8} 0x([0-9a-f]{2})', ph.get(n, ''))
        ie.append(int(m.group(1), 16) if m else None)
    if any(None in x for x in f):
        check(False, 'phase 05 order: no stop at the four FF22/FF23 writes')
        return
    h = lambda v: '%02X' % v if v is not None else '??'
    check(f[0][0x03] == 0xFE and f[0][0x02] == 0x05 and f[0][0x08] == 0x00,
          'phase 05: first write parks the address (FF23 %s) with FF28 %s, FF22 not yet written (%s, preset 05)' % (
              h(f[0][0x03]), h(f[0][0x08]), h(f[0][0x02])))
    check(f[1][0x02] == 0x00 and f[1][0x03] == 0xFE and f[1][0x08] == 0x00,
          'phase 05: then FF22 = 0x00 with the address parked (FF22 %s FF23 %s FF28 %s)' % (
              h(f[1][0x02]), h(f[1][0x03]), h(f[1][0x08])))
    check(f[2][0x02] == 0x02 and f[2][0x03] == 0xFE and f[2][0x08] == 0x12 and ie[2] == 0xA4,
          'phase 05: FF22 = 0x02 with the address still parked (FF22 %s FF23 %s FF28 %s IE %s)' % (
              h(f[2][0x02]), h(f[2][0x03]), h(f[2][0x08]), h(ie[2])))
    check(f[3][0x03] == 0x6A and f[3][0x08] == 0x12 and f[3][0x02] == 0x02 and ie[3] == 0xA4,
          'phase 05: 0x35 written last (FF23 %s) after FF28 %s, FF22 %s, IE %s (rule R4)' % (
              h(f[3][0x03]), h(f[3][0x08]), h(f[3][0x02]), h(ie[3])))


def main():
    a = [x for i, x in enumerate(sys.argv[1:]) if not x.startswith('--') and sys.argv[i] != '--noi']
    ucsim, ihx, spec = a[0], a[1], a[2]
    debug = '--debug' in sys.argv
    noi = sys.argv[sys.argv.index('--noi') + 1] if '--noi' in sys.argv else None
    ucsim_bank.use_noi(noi)  # the pdata page through P2 (ucsim_bank)
    k_age = noi_addr(noi, '_k_age')
    xinit = noi_addr(noi, '_clk_xtal_init')
    pbank = noi_addr(noi, '_k_pbank')
    lab = '--lab' in sys.argv
    xtal = '--xtal' in sys.argv
    want = []
    for ln in open(os.path.join(spec, 'edid_m0.hex')):
        if ln.startswith('#') or ':' not in ln:
            continue
        want += [int(x, 16) for x in ln.split(':', 1)[1].split()]
    # each phase starts with its marker (a 'set' prints the written bytes like a dump, so markers come first)
    # INT2 entry with EA off; ie = the IE bits the crash path finds (0x24: Timer2 and INT1 enabled, 0x04: Timer2
    # masked)
    crash = lambda ie: 'set memory sfr 0xa8 0x%02x\npc 0x0043\nstep 30 ms\n' % ie
    u = Until(noi)
    cmds = (GA_ABSENT + u.cmds('RUN', 'cold boot', debug) + 'dump xram 0xd700 0xd71f 16\n' + 'dump xram 0xd800 0xd83f 16\n' +
            'dump xram 0xd840 0xd8bf 16\n' + 'dump xram 0xd750 0xd752\n' + 'dump xram 0x3900 0x3900\n' +
            'dump xram 0xe180 0xe27f 16\n' + 'dump xram 0xfe00 0xfe2f 16\n' + 'dump xram 0xff10 0xff2f 16\n' +
            'dump xram 0xfe60 0xfe6f 16\n' + 'dump xram 0xffe0 0xffff 16\n' + 'dump iram 0x80 0xff 16\n' +
            'dump sfr 0xb0 0xb0\n' + 'dump xram 0x%04x 0x%04x\n' % (X_DDCCI_SVC, X_DDCCI_SVC) +
            ('dump xram 0x%04x 0x%04x\n' % (pbank, pbank) if pbank is not None else '') +
            # phase 1: INT2 while a reply holds SCL, kicks still flowing (check-in age small)
            mark(1) + 'set memory xram 0xff2e 0x19\nset memory xram 0xfe21 0x01\nset memory xram 0xfe23 0x00\n' +
            crash(0x24) + 'dump xram 0xd700 0xd73f 16\n' + 'dump xram 0xff20 0xff2f 16\n' +
            'dump xram 0xffe0 0xffff 16\n' + 'dump xram 0xfe20 0xfe23\n' +
            # phase 2: the hold survives the reset (worst case of OF-SOFRST); next boot
            mark(2) + 'set memory xram 0xff2e 0x19\nreset\n' + u.cmds('RUN', 'boot after an MCU halt', back=2) +
            'dump xram 0xd700 0xd73f 16\n' + 'dump xram 0xff20 0xff2f 16\n')
    if k_age is not None:
        # phase 3: INT2 with the check-in 1000 ms old (main loop stuck): a counted crash
        cmds += (mark(3) + 'set memory iram 0x%02x 0xe8 0x03\n' % k_age + crash(0x24) + 'reset\n' +
                 u.cmds('RUN', 'boot after a main-loop crash', back=3) +
                 'dump xram 0xd700 0xd73f 16\n' + 'dump xram 0xff20 0xff2f 16\n')
        # phase 4: INT2 with the check-in age 0 but Timer2 masked: a counted crash, not an MCU halt
        cmds += (mark(4) + 'set memory iram 0x%02x 0x00 0x00\n' % k_age + crash(0x04) +
                 'dump xram 0xd700 0xd73f 16\n' + 'reset\n' +
                 u.cmds('RUN', 'boot after a crash with Timer2 masked', back=5) +
                 'dump xram 0xd700 0xd73f 16\n')
    if k_age is not None and xinit is not None:
        # phase 6: crt0 after a reset with the pins as a chip reset leaves them (not counted: no crash flag)
        cmds += (mark(6) + 'set memory xram 0xfe21 0x01\nset memory xram 0xfe23 0x01\n'
                 'set memory xram 0x1031 0x00\nset memory xram 0x1033 0x00\nset memory xram 0x100f 0x00\n' +
                 'reset\nbreak 0x%04x\nrun\ndelete\n' % xinit + mark(7) +
                 'dump xram 0xfe20 0xfe23\ndump xram 0x1030 0x1033\ndump xram 0xd760 0xd76f 16\n' +
                 'dump xram 0x1000 0x100f 16\ndump sfr 0xb0 0xb0\n' +
                 u.cmds('RUN', 'boot after a reset with the panel pins on', back=7))
        # phases 8-9: two more counted crashes; the boot after the second is safe mode (boot_count 4), with group A
        # present and the transmitter as a running link would leave it
        cmds += (mark(8) + 'set memory iram 0x%02x 0x00 0x00\n' % k_age + crash(0x04) + 'reset\n' +
                 u.cmds('RUN', 'boot after the third counted crash', back=8) + 'set memory iram 0x%02x 0x00 0x00\n' % k_age + crash(0x04) + GA_PRESENT + TX_RUNNING +
                 'reset\n' + u.cmds('SAFE', 'boot after the fourth counted crash', back=9) + SAFE_LOOK)
    cmds += 'quit\n'
    ph = phases(ucsim_run(ucsim, ihx, cmds))
    u.check(ph)
    out = ph.get(0, '')
    br = dump(out, 0xD700, 0xD71F)
    st = dump(out, 0xD800, 0xD83F)
    edid = dump(out, 0xE180, 0xE27F)
    fe = dump(out, 0xFE00, 0xFE2F)
    ff = dump(out, 0xFF10, 0xFF2F)
    ffe = dump(out, 0xFFE0, 0xFFFF)
    fe6 = dump(out, 0xFE60, 0xFE6F)
    iram = [None] * 128
    for ln in out.split('\n'):
        m = re.search(r'(0x[0-9a-f]{2})\s{2,}((?:[0-9a-f]{2} ){16})', ln)
        if m and 0x80 <= int(m.group(1), 16) <= 0xF0:
            for k, b in enumerate(m.group(2).split()):
                iram[int(m.group(1), 16) - 0x80 + k] = int(b, 16)
    m = re.search(r'0xb0 P3:\s+0b[01]{8} 0x([0-9a-f]{2})', out)
    p3 = int(m.group(1), 16) if m else None
    if None in st or None in br:
        print(out[-2000:])
        sys.exit('ucsim_smoke: no memory dump (ucsim failed?)')
    check(st[0:3] == [0x53, 0x54, 0x01], 'status block magic ST, version 1')
    age = (st[0x1C] << 8) | st[0x1D]
    # the look is at the end of a pass, just before its check-in: the age is the length of that pass in the
    # simulator's fast ticks (crystal builds ~60), so the limit is the one that withholds a kick
    check(age < CHECKIN_MAX_MS and st[0x1E] == 0 and st[0x1F] == 0, 'main loop checks in (age %d, withheld %d)' % (
        age, (st[0x1E] << 8) | st[0x1F]))
    check(st[0x10] == (0x01 if debug else 0x00) | (0x00 if xtal else 0x02) | (0x04 if lab else 0x00),
          'build flags 0x%02X' % st[0x10])
    chk = 0xA5
    for b in br[:31]:
        chk ^= b
    check(br[0:3] == [0x53, 0x42, 0x01] and br[31] == chk, 'boot record valid')
    check(br[3] == 0 and br[4] == 0, 'first boot: boot_count %d, cause %d' % (br[3], br[4]))
    check(br[6:10] == st[0x0C:0x10], 'build id in the boot record and the status block')
    check(edid == want, 'EDID in DDC RAM 1 equals spec/edid_m0.hex')
    check(ff[0x2C - 0x10] == 0x03 and ffe[0x05] == 0x00, 'EDID served on DDC1 (FF2C 03, FFE5 00)')
    check(ffe[0x0C] == 0x94, 'ISP slave address FFEC = 0x94')
    check(ff[0x1D - 0x10] == 0x18 and ff[0x20 - 0x10] == 0x18 and ff[0x2E - 0x10] == 0x18 and fe6[0x06] == 0x18,
          'ISP enabled on every DDC channel (FF1D FF20 FF2E FE66 = 0x18)')
    share = dump(out, X_DDCCI_SVC, X_DDCCI_SVC)[0]
    if share == 1:
        check(ff[0x23 - 0x10] == 0x6E and ff[0x22 - 0x10] == 0x02 and ff[0x28 - 0x10] == 0x00,
              'slave 0 in a DDC/CI share window: 0x37 on DDC1, polled (FF23 0x6E, FF28 0x00: FF23 %02X FF28 %02X)' % (
                  ff[0x23 - 0x10], ff[0x28 - 0x10]))
    else:
        check(share == 0 and ff[0x23 - 0x10] == 0x6A and ff[0x22 - 0x10] == 0x02 and ff[0x28 - 0x10] == 0x12,
              'debug slave 0x35 on DDC1 with STOP/SUB interrupts (FF28 = 0x12; share mode %s)' % share)
    check(p3 is not None and (p3 & 0x80) == 0, 'P3.7 (VBUS source switch) = 0')
    check(fe[0x21] == 0x00 and fe[0x23] == 0x01 and fe[0x24] == 0x01, 'panel VCC off, BL_EN released, amplifier muted')
    check(fe[0x02] == 0x00 and fe[0x04] == 0x01, 'flash /WP low, HPD deasserted')
    # the bank register at the snapshot: the snapshot may stop inside banked code (any build change moves it), so
    # FFFF must equal the bank trampoline's shadow k_pbank (kernel/bankcall.s), not 0
    kp = dump(out, pbank, pbank)[0] if pbank is not None else 0x00
    check(kp is not None and ffe[0x1F] == kp,
          'code bank FFFF = 0x%02X = the trampoline shadow k_pbank (0x%s)' % (ffe[0x1F], '%02X' % kp if kp is not None else '?'))
    # the stack area 0x80 .. s_ISEG - 1 (the IDATA area above it, budget.toml [idata], is not stack)
    iseg = noi_addr(noi, 's_ISEG') or 0xE8
    hw = 0x7F
    for k in range(iseg - 0x81, -1, -1):
        if iram[k] != 0xA5:
            hw = 0x80 + k
            break
    check(hw <= 0xE7, 'stack high-water 0x%02X (budget 104 bytes: <= 0xE7)' % hw)
    # ---- M1a, group A absent
    pl, bc, p39 = dump(out, 0xD840, 0xD8BF), dump(out, 0xD750, 0xD752), dump(out, 0x3900, 0x3900)[0]
    check(pl[0:3] == [0x50, 0x4C, 0x03], 'M1a status block magic PL, layout version 3')
    check(pl[0x03] == 1 and (pl[0x3F] & 0x01) == 0, 'M1a: state GA_DOWN (%s), GA_UP flag 0' % pl[0x03])
    check(p39 == 0x5A and bc == [0x00, 0x00, 0x00],
          'M1a: no group-A access without the power flags (P39_00 0x%02X, sentinel 5A) and no breadcrumb (%s)' % (
              p39 if p39 is not None else 0, ' '.join('%02X' % x for x in bc if x is not None)))
    check(pl[0x04] == 0x01 and pl[0x05] >= 1 and (pl[0x06] & 0xC0) == 0x00,
          'M1a: E_GA_FLAG (error 0x%02X, count %d, P0_09 at the last display_power entry 0x%02X: no power flag)' % (
              pl[0x04], pl[0x05], pl[0x06]))
    # ---- reset paths
    p1 = ph.get(1, '')
    rb, rc, f2, fe = dump(p1, 0xD700, 0xD71F), dump(p1, 0xD720, 0xD73F), dump(p1, 0xFF20, 0xFF2F), dump(p1, 0xFFE0, 0xFFFF)
    check(f2[0x0E] == 0x18, 'crash during a reply: SCL released (FF2E = 0x%s)' % ('%02X' % f2[0x0E] if f2[0x0E] is not None else '??'))
    check(f2[0x08] == 0x00 and f2[0x03] == 0xFE and f2[0x02] == 0x00,
          'crash path parks the debug slave (FF28 = 0, FF23 = 0xFE, FF22 = 0)')
    check(fe[0x0E] == 0x46, 'crash path ends with the soft reset FFEE = 0x46')
    pp = dump(p1, 0xFE20, 0xFE23)
    check(pp[3] == 0x01 and pp[1] == 0x01,
          'crash path with a lit panel: backlight off (FE23 = 0x%s), panel VCC not written (FE21 = 0x%s, was 01: '
          'rule M1A.RST.VCC)' % ('%02X' % pp[3] if pp[3] is not None else '??', '%02X' % pp[1] if pp[1] is not None
                                 else '??'))
    check(rec_ok(rc, (0x43, 0x52)) and rc[0x1E] == 0x01, 'crash record valid')
    check(rb[5] is not None and (rb[5] & 0x18) == 0x18, 'boot record flags: crash path ran, kicks were flowing (0x%02X)' % (rb[5] or 0))
    p2 = ph.get(2, '')
    rb, f2 = dump(p2, 0xD700, 0xD71F), dump(p2, 0xFF20, 0xFF2F)
    check(rec_ok(rb, (0x53, 0x42)) and rb[4] == 4 and rb[3] == 0,
          'boot after a crash with kicks flowing: cause 4, not counted (cause %s, count %s)' % (rb[4], rb[3]))
    check(rb[0x1B] == 0x19 and f2[0x0E] == 0x18, 'crt0 found FF2E = 0x%s and released it (FF2E = 0x%s)' % (
        '%02X' % rb[0x1B] if rb[0x1B] is not None else '??', '%02X' % f2[0x0E] if f2[0x0E] is not None else '??'))
    if k_age is not None:
        p3 = ph.get(3, '')
        rb, f2 = dump(p3, 0xD700, 0xD71F), dump(p3, 0xFF20, 0xFF2F)
        check(rec_ok(rb, (0x53, 0x42)) and rb[4] == 1 and rb[3] == 1,
              'boot after a main-loop crash: cause 1, boot_count 1 (cause %s, count %s)' % (rb[4], rb[3]))
        check(f2[0x0E] == 0x18, 'FF2E = 0x18 after the reboot')
        p4, p5 = ph.get(4, ''), ph.get(5, '')
        rb4, rc4, rb5 = dump(p4, 0xD700, 0xD71F), dump(p4, 0xD720, 0xD73F), dump(p5, 0xD700, 0xD71F)
        check(rc4[0x11] == 0x04 and rb4[5] is not None and (rb4[5] & 0x18) == 0x08,
              'crash with Timer2 masked: crash record IE 0x%s, boot record flags 0x%s (crash, no halt flag)' % (
                  '%02X' % rc4[0x11] if rc4[0x11] is not None else '??',
                  '%02X' % rb4[5] if rb4[5] is not None else '??'))
        check(rec_ok(rb5, (0x53, 0x42)) and rb5[4] == 1 and rb5[3] == 2,
              'boot after a crash with Timer2 masked and age 0: cause 1, boot_count 2 (cause %s, count %s)' % (
                  rb5[4], rb5[3]))
    else:
        check(False, 'no --noi: the counted-crash case needs the address of k_age')
    if k_age is not None and xinit is not None:
        p7 = ph.get(7, '')
        fe7, p10, snap = dump(p7, 0xFE20, 0xFE23), dump(p7, 0x1030, 0x1033), dump(p7, 0xD760, 0xD76F)
        check(snap[0x0A:0x0D] == [0x01, 0x00, 0x00],
              'crt0 snapshot of the panel pins before its writes: D76A-D76C %s (01 00 00 as preset)' % (
                  ' '.join('%02X' % x if x is not None else '??' for x in snap[0x0A:0x0D])))
        check(fe7[3] == 0x01 and fe7[1] == 0x00 and p10[3] == 0x02 and p10[1] == 0x01,
              'crt0 before phase 01: FE23 0x%s, FE21 0x%s, P10_33 0x%s, P10_31 0x%s (01 00 02 01: steps 10b-10e)' %
              tuple('%02X' % x if x is not None else '??' for x in (fe7[3], fe7[1], p10[3], p10[1])))
        fn23 = dump(p7, 0x1000, 0x100F)[0x0F]
        m = re.search(r'0xb0 P3:\s+0b[01]{8} 0x([0-9a-f]{2})', p7)
        check(fn23 == 0x01 and m is not None and (int(m.group(1), 16) & 0x80) == 0,
              'crt0 before phase 01: pin 23 (VBUS source switch) driven 0: P10_0F 0x%s, P3 0x%s (steps 0, 4a)' % (
                  '%02X' % fn23 if fn23 is not None else '??', m.group(1) if m else '??'))
        safe_checks(ph.get(9, ''))
    else:
        check(False, 'no --noi: the crt0 and safe-mode cases need k_age and clk_xtal_init')
    early_look_test(ucsim, ihx, noi)
    connect_order_test(ucsim, ihx)
    panel_test(ucsim, ihx, noi, debug, xtal, lab)
    int1_test(ucsim, ihx, noi, debug, lab)
    print('%s: ucsim_smoke (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
