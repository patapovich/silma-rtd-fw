# Display power group A and the VCCK_OFF ready check

The scaler core that M1a needs (display timing, DPLL control, eDP transmitter pages 38/39/55/9C/9D, frame CRC
page 36) sits in a switchable power group, "group A" (the factory firmware's "top" group, supplied by VCCK_OFF). The
always-on part of the chip (MCU, MCU registers FD00-FFFF, DDC and ISP slaves, the pin functions on page 10 except
P10_20..P10_29, the power-group controls on page 00) keeps running when group A is off: that is how the board serves
DDC and ISP in power saving. P10_20..P10_29 (pins 58-67, the eDP main-link lanes) are in the power-cut off region:
the factory firmware and the factory firmware write them again after every group-A power-up (`seq/sysclk_txoff.tsv`).

## Facts

| fact |
|---|
| P0_09 (PWR_GA_CTRL), group A control: bit 0 group soft reset (1 = held in reset), bit 1 digital isolation (1 = isolated), bit 3 crystal clock select (0 = external crystal, 1 = internal oscillator), bit 4 weak power switch on, bit 5 strong power switch on, bit 6 weak power-on flag (read only), bit 7 strong power-on flag (read only) |
| P0_F0 (PWR_ISO_CTRL0): bits 5:4 analog isolation of group A, written 1 for normal operation on RL6492; bit 2 Type-C (TPCUFP) group, bit 1 USB3 retimer group, bit 0 DP PHY group, each 1 = normal |
| gives the opposite polarity for P0_F0 bit 4 (1 = isolation) and calls bit 5 reserved. RL6492 follows the factory firmware: the factory firmware writes bits 5:4 = 1 when it leaves power saving and 0 when it enters it, and the running reference build reads 0x77 |
| P0_F1 bit 6: analog isolation of the ADI group (HDMI input side), 1 = normal |
| Pin 38 (FE07, open drain) is the VCCK_OFF regulator enable on this board: the factory firmware releases it (1) right before it checks the group-A supply, at AC-on and again when it leaves power saving. Released = regulator on |
| The ready check: write 0x01 to P39_00 (EDPTX_OUT_TYPE, a group-A register whose reset value is 0x01), read it back; while it does not read 0x01, write it again and wait 1 ms; at most 20 retries; then wait 10 ms whatever the result |
| The factory firmware's way from power-off (or AC-on) to a running group A: group soft reset on (P0_09 bit 0 = 1, also the other groups' resets); weak switch on (bit 4) and wait for flag bit 6 (at most 50 x 5 us); strong switch on (bit 5) and wait for flag bit 7 (at most 50 x 5 us); pin 38 released; digital isolation off (P0_09 bit 1 = 0); analog isolation off (P0_F0 bits 5:4 = 1); the ready check; the other groups; group soft resets released (P0_09 bit 0 = 0); then the eDP pads powered (P55_26/P55_36 pull-downs off, P55_00 bits 6:5 = 1) |
| The factory firmware does this at 571-597 ms, before it powers the M2PLL (603 ms) and moves the MCU clock to it (605 ms). Going into power saving it moves the MCU back to the crystal first (10458 ms) and then isolates and cuts group A |
| P39_00 values: 0x01 LVDS (reset), 0x02 Hi-Z, 0x04 eDP (DPTX); the factory firmware writes 0x04 in the PHY init at panel-on and 0x01 again only in the ready check |
| The reference build reads P0_09 = F0, P0_F0 = 77, P0_F1 = 40 while it runs: both power flags set, all switches on, no isolation, no group reset |
| P0_09, P0_F0 and P0_F1 switch and isolate the groups, so they cannot sit inside group A: a read of them is safe whatever the group state. Whether the rest of page 00 (display timing P0_28-P0_2F, background P0_6C/6D, dither P0_69-6B) is inside group A is not known; M1a treats it as group A |
| Page 00 answers through the ISP indirect port while the MCU is halted (chip identity P0_00 = D0, P0_0F = 04, 2026-12-03, with group A up under the factory firmware) |
| P10_20..P10_29 are power-cut off-region registers: the factory firmware's register names mark them so, its group-A recovery writes them again, and the factory firmware writes them at 10 ms and again after each group-A power-up (605 ms, 10503 ms). The rest of page 10 is on-region |

## OF-VCCKOFF: what the desk facts settle

Question (M0 open fact): is page 39 reachable without the factory firmware's ready check, and what makes it live?

- **What makes group A live** (fact): power switches on (P0_09 bits 5:4) with their flags set (bits
  7:6), the VCCK_OFF regulator enabled (pin 38 released), digital isolation off (P0_09 bit 1 = 0), analog isolation
  off (P0_F0 bits 5:4 = 1), group soft reset released (P0_09 bit 0 = 0). The ready check (P39_00 reads back 0x01)
  is the factory firmware's only proof that the supply is up.
- **Is it live at reset without these writes?** Not known (belief: yes, once pin 38 is released, because the
  factory runs its first ready check at 0 ms before any P0_09 write; but that check has a timeout and the factory firmware goes
  on either way, so this proves nothing). M0 releases pin 38 in phase 02 and never touches P0_09/P0_F0.
- **Silma does not depend on the answer**: display_power always runs the full power-up of group A before the first
  access to a group-A page, and the INT1 handler refuses peeks of group-A pages until display_power has passed (the `GA`
  gate, `debug_panel.md`). The only group-A access before the proof is the ready check itself, as the factory firmware does.
- **Missing power flags:** when a power-on flag (P0_09 bit 6 or 7) does not come within 250 us, display_power does not run
  the ready check: no group-A access at all, E_GA_FLAG, GA_DOWN (the flags are the always-on view of the
  supply; the factory firmware goes on to its ready check, but with a flag missing that check would access a group that may
  have no power).
- **Risk that remains:** whether a read of a dead group-A register stalls the MCU bus or returns a value. If it
  stalls, the hardware watchdog resets the chip after 4.7 s (INT2 cannot preempt a stalled cycle); that reset is
  cause 3 and never counts toward safe mode, so a stalling board would loop. Mitigation, the breadcrumb:
  - Place: XDATA D750-D752 in the no-init area (D741-D75F is free; D760-D769 is the crt0 snapshot). D750 = 0x47,
    D751 = open count, D752 = 0xA5 XOR D750 XOR D751.
  - display_power writes open count n + 1 right before the ready check. It writes 0 right after a failed check returns; after a
    passed check the breadcrumb stays open until the group-A bring-up of the boot has ended (panel state OFF after
    dptx_init, FAULT with E_CLK after sysclk_txoff, or the end of the safe-mode transmitter off) and is closed then. So a stall in
    any group-A access of sysclk_txoff to display_freerun counts like a stall in the ready check (ISP review 2026-12-06: such a stall ends
    in a cause-3 reset, which never counts toward safe mode, so without this the board could loop).
  - The breadcrumb counts only on a warm boot whose boot record is valid and written by the same build id (cause
    1-4). On a cold boot or a new image, XRAM may hold random or foreign bytes: n = 0.
  - Open count >= 2 at display_power entry (two boots in a row never ended their group-A bring-up: a stall in the ready check or in sysclk_txoff to display_freerun): display_power is skipped for this
    boot (E_GA_STALE, GA_DOWN) and the breadcrumb is closed (open count 0): the skip holds for this boot only. So a
    board whose group A hangs the bus hangs twice (2 x 4.7 s) and then stays up without the panel, with ISP and 0x35
    working; the stale boot touches no group-A register and never resets itself, so it cannot loop. The next warm
    start (ISP restart, flash) runs display_power again. Left open (the rule up to 2026-12-11), the count outlived every warm
    start, also a re-flash of the same build after another firmware ran (the boot record stays valid: same build
    id, cause 3), and the panel stayed dark until a power cycle (j3r3 2026-12-11, two flashes of one release
    build, bench run DIAG3). One ISP halt that happens to land in
    the open window (the ready check to OFF, a few tens of ms per boot) costs one count, not the panel; the next boot
    that reaches OFF closes the breadcrumb again.
  - `C5 11 01` (DEBUG) also closes it; it is already closed after the stale boot's display_power #3.
- **GA gate at display_power entry:** display_power clears GA_UP (INT1 masked) before its first write, so no peek of group A runs during
  its group soft reset; it sets GA_UP only at its end.

Bench tests that settle the rest (`open_facts.md` OF-VCCKOFF-2). Before any M1a code: while the M0 DEBUG image runs
(it never writes P0_09, P0_F0, P0_F1 or P39_00), one ISP session reads P0_09, P0_F0, P0_F1 and, as the very last
read and only if P0_09 shows both power flags (bits 7:6 = 11) and no isolation (bit 1 = 0), P39_00; this gives the
reset state of group A with only pin 38 released without risking a read of an unpowered group (a stalled ISP read
would need the user's 5 V cycle). With the M1 DEBUG image: the status block records P0_09 and
P0_F0 at display_power entry and the number of ready-check writes. Read them after a cold boot (user 5 V cycle), after `C5 03`
and after an ISP halt restart. Expected: ready after the first write when group A was already up.

## What M1a does (summary of `seq/display_power.tsv`)

1. Close the GA gate (GA_UP = 0, INT1 masked). Breadcrumb check (skip on open count >= 2).
2. Read P0_09 and P0_F0 into the M1a status block (both are always-on registers).
3. Group A soft reset on; weak switch on, wait for its flag (250 us); strong switch on, wait for its flag (250 us).
   A flag that does not come: E_GA_FLAG, fail path (no ready check, no group-A access).
4. Pin 38 released again (FE07 = 1, already so since M0 phase 02).
5. Digital isolation off, analog isolation of group A off (P0_F0 bits 5:4 only; bits 2:0 and P0_F1 stay as they are:
   the Type-C, USB3, DP PHY and HDMI groups are not M1a's).
6. Breadcrumb open; ready check on P39_00: at most 21 writes, 1 ms apart; then 10 ms; breadcrumb closed on a failed
   check (after a passed one at the end of the bring-up: OFF, E_CLK FAULT or the safe-mode transmitter off).
7. Pass: group soft reset released, eDP pads powered, flag `GA_UP` set (gate for the peek allowlist and for every
   later M1a phase). Fail (E_GA_FLAG, E_VCCK): GA_DOWN, no other group-A access; one more try after 1 s, still
   before M0 phase 08 (phase 08 waits for display_power's final result); a second failure leaves GA_DOWN for the rest of the
   boot. display_power never runs after phase 08 (the factory firmware powers group A on the crystal clock; open fact OF-M2PLL-GA), so
   `C5 11 01` cannot repeat it within a boot (`debug_panel.md`).

Safe mode runs display_power as well, right after M0 phase 06, but never opens the GA gate: after a passed check it switches
the eDP transmitter off (`seq/fault_paths.tsv` F) and stops; a failed or skipped display_power leaves group A untouched.

After M0 phase 08, sysclk_txoff (`seq/sysclk_txoff.tsv`) switches the transmitter off, selects the internal clock
and writes the eDP pin functions; display_freerun follows.

P0_09 bit 3 (crystal clock select) is never changed by M1a: every P0_09 write is a read-modify-write whose mask
excludes bit 3, so it keeps the value the chip holds (`never_write_panel.tsv`, rule M1A.XTALSEL; status M1a 0x06
records it). Group A is never isolated or switched off in M1a; that is power saving (M2).
