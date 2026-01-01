# Debug slave 0x35: M1a additions

Protocol v1 (`spec/debug_slave.md`) stays. M1a adds one read command for every build, three DEBUG commands, a
status block and allowlist rows that are valid only while display group A is up (and, for some pages, while their
clock runs).

## The gates `GA`, `TX` and `DCLK`

| rule |
|---|
| A bit `GA_UP` in bit-addressable RAM is 1 only between a passed display_power (ready check passed, group soft reset released, its last step) and the first step of anything that isolates, resets or switches off group A (M1a never does; M2 power saving will). crt0 clears it, and display_power clears it again at its entry (also on its retry), before its group soft reset. In safe mode it stays 0 for the whole boot, also after a passed display_power (`seq/fault_paths.tsv` F) |
| A bit `TX_UP` is 1 only while GA_UP = 1 and the eDP transmitter clock (P01_C8 bit 1) is on as the firmware last wrote it: set with sysclk_txoff step 4 and panel_on step 2a (round 3; step 14 repeats it), cleared before panel_off step 12 and before the fault off (seq fault_paths A). crt0 clears it |
| A bit `DCLK_UP` is 1 only while GA_UP = 1 and the DPLL runs: set after display_freerun step 46, cleared before display_freerun step 35 and before any later DPLL power-down. crt0 clears it |
| An allowlist row marked `GA`, `TX` or `DCLK` is in force only while its bit is 1. A peek or burst that needs such a row while the bit is 0 is refused like any address outside the list (peek: 0xFF; burst: `BB E3`; refused counter + 1), before the SCL hold |
| The handler tests the bits once, before the range check. Every write of these bits happens with INT1 masked |
| DEBUG DP builds have a fourth bit, `TC` (0x08): the USB-C / DP receiver pages, set by the DP service (`dp/README.md`, "Debug peek") |

## Deferred AUX read `A0` (release and DEBUG)

design:interrupts: commands that need the main loop are posted and answered later with a busy/done status byte.

| item | definition |
|---|---|
| command | `A0 ah am al n sum`: native AUX read of n bytes (1-16) at DPCD address (ah << 16 \| am << 8 \| al), ah <= 0x0F; sum = (ah + am + al + n) & 0xFF |
| handler (INT1) | checks: 5 argument bytes, sum, ah <= 0x0F, 1 <= n <= 16. Bad: request block state = 6 (bad arguments), refused counter + 1. A request already pending or running (state 1 or 2): refused counter + 1, block unchanged. Otherwise: block address/n set, data cleared, seq + 1, state = 1 (pending). No reply is loaded (the reply buffer keeps its old content) and no SCL hold is taken |
| execution | the panel service, in the main loop, when its state is VCC_ON after the HPD wait, LINK_CONFIG before or after a step, VIDEO, LIT or RETRAIN between steps, LAB_PARK (LAB builds), never inside a training attempt or a backlight check window. State 2 while it runs, then 3 (done) or 4 (AUX failed). Any other panel state (OFF, GA_DOWN, OFF_WAIT, POWERING_OFF, FAULT, HELD_OFF): state 5 (not available, nothing sent) |
| no panel service | a bit `PS_A0` is 1 while the panel service runs and can still take a request (it is 0 in safe mode, before M1a starts, in GA_DOWN and after E_CLK). With `PS_A0` = 0 the INT1 handler itself writes state 5 into the block (seq + 1, address and n recorded, data cleared) instead of state 1, so no request waits for a service that never comes |
| result | the request block (below), read with `BB` bursts (13 bytes per burst) |
| reads only | the command can issue native reads only, never a write and never I2C-over-AUX |
| hold | DEBUG builds (release builds refuse `80`, so they have no hold): during `80 01` the main loop is held; an `A0` accepted before or during the hold stays pending (state 1, readable in the request block) until `80 00`. This differs from `C5`, which the handler refuses during a hold (QUESTIONS Q26): the `A0` state is visible, so no request waits unseen |
| validation | the service checks the block again before it uses it (state 1, ah <= 0x0F, 1 <= n <= 16): the block lies in the DEBUG poke range and must not become a way to send other AUX requests |

Bench use (B1a.1): `A0 00 02 00 08 0A`, wait >= 5 ms, read the block until state is 3, 4 or 5, compare data 0..7 with
`01 00 77 77 01 01 00 00`.

## DEBUG commands

`C5` commands run in the main loop. The handler refuses a `C5` while `80 01` holds the main loop or while an earlier
`C5` has not been taken by the main loop yet (refused counter + 1; nothing is queued or replaced, QUESTIONS Q26).

| command | meaning | refused when |
|---|---|---|
| `C5 10 r g b` | background colour = (r, g, b), low bits 0; P0_28 bit 5 stays 1 | DCLK_UP = 0 (this includes GA not up), safe mode |
| `C5 11 00` | panel power-off and hold: see the state table below; the panel stays off (HELD_OFF) until `C5 11 01` | GA_DOWN, safe mode |
| `C5 11 01` | release the hold, clear FAULT and the failed-bring-up counter: see the state table below. Never repeats display_power (display_power runs only before M0 phase 08, `power_domain.md`) | safe mode; GA_DOWN (except that it closes an open breadcrumb, below); FAULT with E_CLK; POWERING_OFF |
| `C5 12` | retrain now (as a link loss: backlight off, idle, training, video, backlight after 200 ms and the checks); counts toward the retrain limit | state not LIT or VIDEO, safe mode |
| `C5 13 d` | backlight duty d per cent (`../backlight.md`); 100 = steady on; kept over panel off and on, 100 after a boot | d = 0 or above 100, safe mode, LAB and crystal-clock images |
| `C5 14 hi lo` | backlight PWM frequency in Hz, 1000-2400; kept as the duty | out of range, safe mode, LAB and crystal-clock images, a board dimmed by a PWM of the chip. ON + OFF limit longer than the new period: taken by the handler, then ignored by the panel service (status unchanged) |
| `C5 4D m` | backlight PWM against the display frames: 0 free, 1 free and logged, 2 locked and logged (`../backlight.md` "Frame lock") | m above 2, safe mode, LAB, DP and crystal-clock images |
| `C5 15 on off` | shortest backlight ON and OFF time in us, each at least 20; kept as the duty | a time below 20, safe mode, LAB and crystal-clock images, a board dimmed by a PWM of the chip. Both together longer than the period: as `C5 14` |

`C5 11` by panel state (refused = refused counter + 1, nothing changes; ignored = nothing changes, not counted):

| state | `C5 11 00` | `C5 11 01` |
|---|---|---|
| GA_DOWN | refused (no group-A access) | refused; with E_GA_STALE it first closes the breadcrumb (D751 = 0, check byte), so the next boot runs display_power again (send `C5 03` or power-cycle) |
| OFF, OFF_WAIT | HELD_OFF at once (outputs are already off; no register write) | clears the failed-bring-up counter and the back-off; T6 still applies |
| FAULT | HELD_OFF at once (with E_CLK: refused, nothing can bring the panel up in that boot) | not E_CLK: clears FAULT, the error and the counter; state OFF_WAIT (T6 floor); then OFF runs dptx_cmu (CMU programmed is 0 after every power-off and after every LAB CMU restart `C5 22`, `lab.md`) and panel_on. E_CLK: refused |
| VCC_ON, LINK_CONFIG, TRAINING, VIDEO, LIT, RETRAIN | the running AUX transaction ends (done, failed or aborted), then the normal off (seq panel_off, with its waits), then HELD_OFF | ignored (already on or coming on) |
| POWERING_OFF | the running off ends, then HELD_OFF | refused (repeat it after the off) |
| HELD_OFF | ignored | state OFF_WAIT (T6 floor), then OFF, dptx_cmu, panel_on |

These commands change outputs, so release builds refuse them (decision 2026-12-05, release is read-only).

## M1a status block (XDATA D840-D89F, cleared at boot, export only)

The firmware writes it and never takes a decision from its content: every timer, counter and flag that a decision
needs (T6, back-off, CMU programmed, the failed-bring-up counter) is a variable of its own in the linker XRAM, which no
poke reaches; the block holds copies (the block lies in the DEBUG poke range). All multi-byte fields
big-endian.

| offset | size | field |
|---|---|---|
| 0x00 | 2 | magic 0x50 0x4C ('PL') |
| 0x02 | 1 | layout version 0x03 (round 3: fields 0x58-0x5F, flag bit 7, the meaning of 0x0A-0x0C, 0x4D bits 5-6) |
| 0x03 | 1 | panel state (README, panel states: 0 OFF .. 11 HELD_OFF; 12 LAB_PARK in LAB builds) |
| 0x04 | 1 | last error code (below) |
| 0x05 | 1 | error count (saturates at 0xFF) |
| 0x06 | 1 | P0_09 at display_power entry |
| 0x07 | 1 | P0_F0 at display_power entry |
| 0x08 | 1 | ready check: number of P39_00 writes until it read 0x01 (0 = it never did or did not run) |
| 0x09 | 1 | P0_09 after display_power |
| 0x0A | 1 | P38_D4 at the end of the last advisory CMU lock poll (dptx_cmu step 20) |
| 0x0B | 1 | time of the first read with P38_D4 bit 7 = 1 in that poll, units of 100 us (0xFF = not seen within 3 ms; information only) |
| 0x0C | 2 | first HPD poll that read 1, ms after FE21 = 1 (0xFFFF = T2 timeout). Round 3: not the panel's HPD time, since HPD reads high with VCC off on this board (OF-HPDLEVEL) |
| 0x0E | 1 | training attempts in the last bring-up |
| 0x0F | 1 | retrains since boot |
| 0x10 | 16 | DPCD 0x000-0x00F as read in the last link configuration |
| 0x20 | 8 | DPCD 0x200-0x207 as read last (training end, backlight check or monitor) |
| 0x28 | 1 | DPCD 0x100 written |
| 0x29 | 1 | DPCD 0x101 written |
| 0x2A | 1 | DPCD 0x10A written last |
| 0x2B | 1 | DPCD 0x107 written |
| 0x2C | 4 | tick of the last FE21 = 1 |
| 0x30 | 4 | tick of the last FE23 = 0 |
| 0x34 | 4 | tick of the last FE21 = 0 (M0 phase 02 included); copy of the T6 variable |
| 0x38 | 1 | P55_0C drive value used |
| 0x39 | 1 | efuse byte 0xC0 as read |
| 0x3A | 3 | background colour R, G, B |
| 0x3D | 1 | PL_AUX_EVENT: EDPTX_AUX_EVENT (P9D.B1) of the last failed AUX transaction |
| 0x3E | 1 | PL_AUX_REPLY: EDPTX_AUX_REPLY (P9D.A9) of the last failed AUX transaction |
| 0x3F | 1 | flags: bit 0 GA_UP, bit 1 CMU locked (bit 7 of the last P38_D4 read: information), bit 2 HPD high at the last read, bit 3 D CRC armed, bit 4 bring-up running, bit 5 TX_UP, bit 6 DCLK_UP, bit 7 CMU programmed (dptx_cmu ran since the last CMU off: the VCC_ON precondition) |
| 0x40 | 1 | failed bring-ups counted (cleared after 60 s in LIT and by `C5 11 01`) |
| 0x41 | 1 | P0_22 at sysclk_txoff entry (before the write) |
| 0x42 | 1 | P0_22 after sysclk_txoff (expected 0x6F) |
| 0x43 | 1 | P10_20 at sysclk_txoff entry (OF-EDPPINS) |
| 0x44 | 1 | P10_36 at sysclk_txoff entry (OF-EDPPINS) |
| 0x45 | 1 | efuse status: 0 in range, 1 byte 0 (table drive), 2 outside 78-118 (table drive), 3 read not done in 1 ms (table drive) |
| 0x46 | 1 | PHY read-back: mask of the registers that differed (bit numbers of seq panel_on step 24; 0 = all equal) |
| 0x47 | 1 | P9C_A4 at the last backlight check |
| 0x48 | 1 | D V sync wait at the last backlight check, ms (0xFF = none in 50 ms) |
| 0x49 | 1 | DEBUG: AUX done time of the 1-byte 0x600 read-back, units of 5 us (0xFF = over 1 ms; release builds 0xFF) |
| 0x4A | 1 | DEBUG: AUX done time of the 16-byte caps read, units of 5 us (as 0x49) |
| 0x4B | 1 | P9D_A3 after the last AUX abort (0x00 = no abort yet) |
| 0x4C | 1 | AUX aborts since boot (saturates) |
| 0x4D | 1 | flags 2: bit 0 RUN clock (P0_22 set), bit 1 transmitter safe-off done, bit 2 D CRC copy valid, bit 3 breadcrumb found open at display_power entry, bit 4 safe mode: the transmitter off of `seq/fault_paths.tsv` F ran, bit 5 LAB-dirty (LAB builds: an option in effect, a written `C5 23` row or a `C5 22` restart in this boot, `lab.md`; always 0 in other builds), bit 6 the display_power end step found P80_06 bit 4 = 1 (GDI clock on the M2PLL, kept over the restart) and cleared it before M0 phase 08 (`seq/display_power.tsv` steps 29-30, open fact OF-GDIKEEP), bit 7 reserved |
| 0x4E | 1 | breadcrumb open count found at display_power entry |
| 0x4F | 1 | D CRC copy sequence: odd while the copy is written |
| 0x50 | 6 | D CRC P36_2D..P36_32, copied 2 ms after a D V sync event (seq link_monitor steps 9-13) |
| 0x56 | 1 | P01_C8 at sysclk_txoff entry (OF-EDPCLK) |
| 0x57 | 1 | P9D_A2 after the last AUX abort |
| 0x58 | 1 | P9C_70 read right before the last FE21 = 1 (seq panel_on step 2c, >= 60 ms after any transmitter clock restart): bit 2 = HPD level with VCC off |
| 0x59 | 1 | P9C_71 after the first AUX transaction of the last bring-up (seq link_training step 2a; cleared before FE21 = 1) |
| 0x5A | 2 | P9C_7A, P9C_7B at the same time (low time of the last HPD pulse, HPD timer counts) |
| 0x5C | 1 | P9D_F5 at the same time (bit 6: the AUX PHY saw a toggle; cleared before FE21 = 1) |
| 0x5D | 1 | P38_D4 after the PHY settle of the last bring-up (seq panel_on step 23b, watchdog off) |
| 0x5E | 2 | ms from FE21 = 1 to the end of the first AUX transaction of the last bring-up that got a reply (ACK, NACK or DEFER); 0xFFFF = none |

Error codes: 0x00 none; 0x01 E_GA_FLAG (a power-on flag did not come; no ready check); 0x02 E_VCCK (ready check
failed); 0x03 E_CMU (no CMU lock seen at panel-on with the watchdog off, status 0x5D; not from the dptx_cmu poll, Q44; information only, not a failed bring-up, no FAULT); 0x04 E_HPD (T2 timeout, information only); 0x05 E_AUX_D0 (0x600 write/read failed
or not 01); 0x06 E_AUX_CAPS (caps read failed or fewer than 4 lanes); 0x07 E_LT_CR; 0x08 E_LT_EQ; 0x09 E_LINK_LOST
(monitor or backlight check); 0x0A E_RETRY_LIMIT (FAULT after the 4th failed bring-up); 0x0B E_GA_STALE (display_power
breadcrumb open from two earlier boots, display_power skipped); 0x0C E_CLK (no RUN clock: M1a stops after sysclk_txoff); 0x0D E_EFUSE
(efuse read not done or outside the window: table drive, information only); 0x0E E_PHY_RB (PHY read-back differs);
0x0F E_DVS (no D V sync, timing generator or DPLL not running at the backlight check); 0x10 E_FIFO (eDP FIFO error
flag at the backlight check); 0x11 E_AUX_LT (AUX failure inside training); 0x12 E_AUX_STUCK (AUX engine still busy
after an abort, twice in a row); 0x2D E_PANEL_ID (the panel says it is another one: FAULT without a second try, `panel_id.md`); 0x2E E_PANEL_DATA (the image's data of the panel are
bad: FAULT for the whole run, every command as with E_CLK, `panel_block.md`).

What the panel said about itself: the panel id record at XDATA D8D0 (`panel_id.md`).

## AUX request block (XDATA D8A0-D8BF)

| offset | size | field |
|---|---|---|
| 0x00 | 1 | seq: + 1 for every accepted `A0` |
| 0x01 | 1 | state: 0 idle, 1 pending, 2 running, 3 done, 4 AUX failed, 5 not available, 6 bad arguments |
| 0x02 | 3 | DPCD address (bits 19:16, 15:8, 7:0) |
| 0x05 | 1 | n |
| 0x06 | 1 | AR_EVENT: EDPTX_AUX_EVENT (P9D.B1) at the end of the transaction |
| 0x07 | 1 | AR_REPLY: EDPTX_AUX_REPLY (P9D.A9, reply command) |
| 0x08 | 16 | data (n bytes, rest 00) |
| 0x18 | 1 | attempts used |
| 0x19 | 1 | AUX error code (aux.md: 0 OK, 1 NACK, 2 DEFER, 3 TIMEOUT, 4 SHORT, 5 STUCK) |
| 0x1A | 6 | reserved, 0 |

D840-D8BF is taken from the free RAM that `debug_poke_allow.tsv` row PO.RAM.FIXED calls scratch (D840-D8FF);
the scratch for poke tests becomes D8C0-D8FF and DA00-DFFF. The breadcrumb of display_power lies at D750-D752 in the
no-init area (`power_domain.md`). The status block 0x2B (pins) keeps reporting FE21/FE23 levels; note that the FE23
level reads 0 whether the backlight is on or off: the M1a status field 0x30 and the panel state
tell the backlight state.

## Allowlist rows

`debug_peek_allow_panel.tsv` and `debug_poke_allow_panel.tsv` (same columns as the M0 files plus `gate`): page 00 power
controls always; the rest of page 00 and pages 38, 39, 55 behind `GA`; pages 9C and 9D behind `TX`; page 36 behind
`DCLK`. Refused in every state: the data ports of page 00 (a read may move a port index) and the AUX FIFO ports
P9D_A8-P9D_AA (a read of P9D_A9 or P9D_AA takes a byte of the firmware's own reply). P36_2C pokes (0x00, 0x08, 0x88)
for the scaler-reset test, behind `DCLK`. Row PK.P30.REGION (BL-131): the active-region count bytes P30_40-P30_49 of
the display clock fine tune, read only, behind `DCLK` (no other byte of page 30).

Round 3: row PK.P80.CLK makes P80_06 (GDI clock, written by sysclk_txoff step 14a), P80_0E and P80_0F (crystal control)
peekable in every build without a gate: page 80 holds the crystal and clock controls, which are not inside a power
group they switch (as the page 00 power controls). The poke lists are unchanged: no 3B poke reaches page 80.

## LAB builds

`SILMA_LAB=1` (DEBUG only, never a release image) adds the commands `C5 20`-`C5 23`, the panel state LAB_PARK (12),
the options record D753-D755, the LAB block D8C0-D8FF and the LAB-dirty flag (0x4D bit 5) (`lab.md`). In LAB builds
D8C0-D8FF is no longer poke scratch: row PO.NO.LABBLK of `debug_poke_allow_lab.tsv` (a file read only for LAB
builds) refuses `3B` there; DA00-DFFF stays scratch.
