# M2 power: no signal -> NOSIGNAL -> POWER_SAVING, wake on the TMDS clock

DESIGN section 5, M2 (status block 2026-12-10, "M2 still holds"); exit B2.2: no-signal -> NOSIGNAL <= 2.5 s ->
POWER_SAVING (FE21 = 0, red LED); back to ACTIVE <= 3 s; x20 cycles, 0 stuck. Timing row: `pwr_timing.tsv`; debug
export: `hr_pwr.tsv`. No new register write: the panel-off path is panel_off (`seq/panel_off.tsv`), the power-on
path is panel_on onwards, both as in M1a; the LED bytes are the factory state table of `board/pcb800869.md`.

## Facts that shape it

| key | fact |
|---|---|
| PWR.5V | FE05 (5 V detect) reads 0 although the Pi supplies +5 V: the cable cannot be detected |
| PWR.CLK | a source whose display is switched off can leave its last clock count in the detector and send no video (no clock runs: the clock lane counter reads 0): the Pi's display_power 0 kept the detector count (3654, in band) while the lane check failed (E_CDR) and the picture went to a glitch, then a re-measure. A stable clock is therefore no signal: "signal" = a published timing (RXS_LOCKED), and the wake is the first published timing after the clock came back |
| PWR.HPD | HPD stays on in power saving: a source only sends a clock to a sink whose HPD is high. The terminations belong to the receiver groups: with P9 they are on in every look (a source that waits for them sees them every 500 ms), as in reference build |
| PWR.OFF | power saving is the panel_off normal off (FE23 = 1 first, T9 >= 200 ms, idle 40 ms, transmitter off, FE21 = 0 last; rules M1A.BL.FIRST, M1A.VCC.ON of `edp/safety.md`) with the panel then held off; then the display clock stops (P7) |
| PWR.ON | a wake releases the hold through OFF_WAIT -> OFF: T6 (>= 600 ms after FE21 = 0) and every other M1A.VCC.ON condition are kept by the existing off_decide() |
| PWR.BL | after a wake the backlight waits for the picture again (boot hold of design:boot-hold: EV_DISP_SHOW or `bl_boot_hold`) |
| PWR.LED | LED bytes (FE0F, FE0E): picture active 0, 1; power saving 1, 0 (red); searching 1, 0 (= M0 RUN) |

## Sequence

| step | owner | when | action |
|---|---|---|---|
| P1 | svc_hdmi | HPD on (boot), or the published timing goes (every EV_IN_LOST path: loss, re-measure, out of range) | t_nosig = now, or the glitch entry when the loss ends a glitch (the picture is black since then; a glitch that comes back before the picture was shown again keeps the first entry); LED searching (EV_RUN to SVC_LED) |
| P2a | svc_hdmi | as P2, `nosignal_card` after t_nosig, once per loss | EV_OSD_NOSIG to SVC_OSD: the "No signal" card (`../osd/STYLE.md` "Info values"; with the cable out the panel went dark with no word), which stays until P2 or a picture. The panel and the LED stay as they are; the time of P2 does not move |
| P2 | svc_hdmi | any receiver state that looks for a timing (RXS_WAIT_CLK .. RXS_MEASURE, RXS_LOST), no published timing `nosignal` after t_nosig | HR flag NOSIGNAL, HR power state SAVING, t_save; EV_PNL_SAVE to SVC_PANEL, EV_LED_SAVE to SVC_LED. The receiver keeps looking (its detector restarts and lock tries are unchanged). RXS_OOR (an input outside the mode list) keeps the panel on for as long as its clock runs (P4b) |
| P2b | svc_hdmi | as P2, with the setting Power saving Off (menu Settings, store `power_saving`; default On) | no saving: the panel stays on with the black free-run picture, HR power state AWAKE, flag NOSIGNAL and the LED unchanged. The receiver goes on as after a key wake (KW5, KW6) whose time starts again whenever it is over: the setting back On saves `keywake` after the last key, not in the user's hand, and no count overflows. A panel still dark then (a start without a source) gets the "No signal" card once it is lit (KW4) |
| P3 | svc_panel | EV_PNL_SAVE | not in GA_DOWN, HELD_OFF or a clock fault: the off request of panel_off (pnl.off_req, as `C5 11 00`); the panel ends in HELD_OFF. Marks its hold as a power-saving hold |
| P4a | svc_hdmi | the measure starts while SAVING (rx_st_measure: the data lanes passed the lock and the R G B H V check, so the source sends video, not the clock alone) | t_nosig = now and the card may come again (P2a), then P4's wake at once: the panel power-on runs beside the measure instead of after it (emu2, DEBUG, source back after saving: lit +755 ms with the wake at the publish, of it ~400 ms panel on + T8 after the published timing). A measure that ends without a timing keeps the panel on for the full card and no-signal times from here, then saves again (no quick power cycle) |
| P4b | svc_hdmi | an input outside the mode list (RXS_OOR: pixel format, colour depth, a TMDS rate without a band row), which never comes to a measure | t_nosig = now, then P4's wake while SAVING, or the end of a key wake (KW7): a signal that cannot be shown gets the panel and the refused card (`design:refusal-card`) once the backlight is on, not a dark display. RXS_OOR looks every 100 ms: t_nosig = now while the clock is there. A clock lane counter that reads 0 twice in one look is a loss, because the detector can keep the count of a clock that is gone without an interrupt: then P2a and P2 follow with their full times. After a refused pixel format or colour depth the same look reads the AVI and the colour depth again: once the verify would take them, or with the HDMI flag gone (DVI), the format is verified again on the locked link, because a source can change its format without a clock change. On the board, with the refusal poked: the wake, the card, the loss at the source's display off and the saving after it; the format read again is proven on the emulator only |
| P4 | svc_hdmi | a published timing while SAVING (rx_publish; only when P4a has not woken it already) | HR power state AWAKE, flag NOSIGNAL cleared, t_wake; EV_PNL_WAKE to SVC_PANEL; LED searching (EV_RUN to SVC_LED) until P6: an input the display refuses never gets there, and its card must not stand beside the no-signal look; svc_disp gets EV_IN_TIMING as after any loss, its plan waits for the panel's video (EV_PNL_VIDEO) |
| P5 | svc_panel | EV_PNL_WAKE, own power-saving hold only | HELD_OFF: hold released (fails, back-off 0) -> OFF_WAIT -> OFF -> panel_on... ; panel_off still running: the off request and the hold are dropped, panel_off ends in OFF_WAIT and the power-on follows; off request not yet taken: dropped. The boot backlight hold is set again (PWR.BL) |
| P7 | svc_hdmi | a receiver look while SAVING (one every 2.5 s before P9; the No signal card closes first, so the stop comes about 6 s after the loss), the panel in HELD_OFF by the power saving and the OSD at rest (nothing shown, wanted, fading or building) | the display clock stops: the DPLL's LDO and the DPLL off (`../chip/rl6492/seq/dpll_plan.tsv` steps 20-22), DCLK_UP gate down. An open menu closes by its idle time first, so no OSD write meets a stopped clock |
| P8 | svc_hdmi | every end of SAVING (P4, P4a, KW2, D1), before the panel is asked for its power-on | the DPLL on with the kept setting (`dpll_plan.tsv` steps 23-27, about 0.2 ms), gate up. A published timing is planned after it |
| P9 | svc_hdmi | the clock wait begins while the display clock is stopped (P7); in a DP build only while no source is attached to the USB-C port (P9a) | the receiver sleeps (RXS_SLEEP): its power groups off (`../chip/rl6492/seq/rx_power.tsv` steps 33-43, the end state of reference build in saving). The clock detector reported no returning source without them, so nothing but a look sees a source: every 500 ms, or at once at a key wake (KW2), the groups come up (10 ms) with the whole receiver init, a stable clock is waited for (60 ms at most; without one a count is a clock only when the clock lane's own counter is not 0 too, because a count outlives the power-off), then the PHY lock and the lane check. No video: asleep again; video: P4a. A returning source is so seen up to 500 ms later than by an awake receiver. HPD, the EDID and the debug slave do not need the groups |
| P9a | svc_dp, svc_hdmi | a source comes to the USB-C port, DP builds | the DP input shares the PHY group (P6F_29 / P6F_2A), so its lanes need it. The attach ends P9: the receiver looks at once (EV_IN_PWR to SVC_HDMI) and stays awake while the source is attached, whether it sends or not: a sleeping source trains its link with no warning but the AUX write itself, and that training cannot wait for the 10 ms of a power-up. The HDMI receiver's group (P6F_26) cannot go off alone meanwhile either: pages 0B, B5 and B6 of the DP path lose their set-up with it, and no training succeeds. The groups are up about 15 ms after the attach; the source is told HPD high only after its power contract and its DP Configure (`../dp/README.md`). The USB-C block with its AUX channel is another group (P6F_27) and stays on. The attach alone wakes no panel. A power-up that fails is tried again every 500 ms. Proven on the board |
| P9b | svc_vga, svc_hdmi | images with the analog input (emulator only so far) | P9 only while no source sends syncs on that input: its blocks lie in the receiver's group and go off before it, and each look starts its search too (`../vga/README.md` "Power saving"). Edges of H sync found in a look end P9 without waking the panel; H sync alone is no source once it has been tried |
| P10 | svc_hdmi | with P9, right after the groups are off; in a DP build so only while no source is attached to the USB-C port (P9a) | the block clocks and the MCU go to the crystal and the M2PLL off (`../chip/rl6492/seq/clock_save.tsv`), the order of reference build. The MCU then runs at 14.3 MHz instead of 87.7; the 1 ms tick and the key poll go on, and slaves 0x50, 0x37 and 0x35 still answer. The PLL starts before each look and, at a key wake, before P8 (1.3 ms). A PLL that does not start: no look, error bit M2PLL, again after 500 ms. The crystal stays on. In a DP build the USB-C port goes on without the PLL: its CC and PD block has its own clock choice (P66.00, P65.0B sys_clk_sel 2, neither the crystal nor the M2PLL, and 28 counts to 1 us: by that the internal oscillator, a belief), so an attach is seen while asleep, as fast as with the PLL on, and it starts the PLL at once (P9a). While the display listens to HDMI CEC (`../cec/README.md`, DEBUG images) nothing changes clock, and while an update session is open the MCU stays at 87.7 MHz from the next look on (`../update/protocol.md` UP.T.SLOW). Proven on the board |
| P11 | svc_hdmi, svc_disp, svc_mem, svc_panel | with P10, a chip with `CHIP_SLEEP_DISPLAY` (RL6432) | the display goes without supply. Before P7 stops the display clock the frame memory goes off by its own table, and not out of a start or a search: P7 waits for that. Then P9 (groups B, ADI, D0 to D3), P10, and last display group A, whose gates close first (`pnl_group_gone`). Every look brings all of them up (`../chip/rl6432/power.md` "Order") and begins 12 ms earlier, so a source is seen as soon as before. At a wake the panel service makes the bring-up of a start again, without the boot phases: the display PLL (115 ms) runs beside the panel's power-on with the clock and the fine tune of before, and only the video waits for it. The memory starts with the delays of before, and all 256 blocks are proven before a picture goes through it; a wrong block starts a whole search. A picture that is turned or has a rate of its own waits for that proof before it is set up; if the search begins, it is planned again as at a start without the memory, and once more when the memory is ready. The line buffer runs empty once in its first frames: that fault costs a second tune or nothing, not the hold of 500 ms. A save asked while the group comes up is taken as soon as it is up; a group that does not come up is tried again at the next wake. A restart of the MCU while asleep finds the switches off and closes them (`chip_pwr_up_step`) |
| P6 | svc_hdmi | EV_DISP_ARMED (picture on) | LED picture active (EV_LED_ACTIVE) |

A start without a source is dark by these times: HPD on +0.28 s, the card's step +1.28 s, saving asked +2.58 s, panel
off +2.83 s (emu2, release), all before the boot backlight hold would end (~3.8 s, design:boot-hold). The backlight
never comes on, so no card is drawn (`../osd/STYLE.md` "Info values"); the red LED and a key wake (KW2) answer. A
receiver whose power groups fail keeps P2a and P2 too: after its three tries it looks every 500 ms, and only the next
power try waits 10 s.

A debug hold (`C5 11 00`) is never released by a wake; a wake without a power-saving hold does nothing.

## Two inputs (DP and VGA builds, `svc/svc_input.c`; an image with both has three)

The no-signal time counts for the shown input, and only the selected input may be shown (`spec/dp/README.md`
"Input select"). svc_hdmi keeps P1-P6; the input service tells it what its own receiver state does not:

| step | when | action |
|---|---|---|
| D1 | an input is shown (DP or analog, or HDMI shown again by the input service) | no saving; a saving panel wakes at once (EV_IN_PWR to SVC_HDMI asks for the look, P4) |
| D2 | the shown input goes without another one to show (a DP loss, or a select that takes the shown HDMI input away) | t_nosig = the tick it went; LED searching (P1) |
| D3 | the HDMI input may not be shown (another input selected, or its picture shown) | its published timing and RXS_OOR do not keep the panel on (P2 runs whatever the HDMI receiver locked), its timing wakes nothing (P4), its loss neither moves t_nosig nor sets the LED (P1) |
| D4 | nothing is shown, the select is not auto, `nosignal` is over or the panel saves, and the input the select bars holds a published timing, or (select `DP`) the HDMI receiver works on a source it cannot measure, because the DP input holds the receive path with a trained link that has brought no stream for 5 s; with the analog input in the image (VGA=1) also: a source of the analog input is locked (select HDMI or `DP`), or the HDMI receiver works on a source (select analog) | the select goes back to auto (asked as C5 40 00), so that input is shown (a waiting HDMI source once it is measured) and the panel stays on or wakes (D1). With select `DP` and a DP partner attached over USB-C this waits 10 s from the select or the DP loss, up to 3 s more while its source trains |

So with select `DP` and a locked HDMI source but no DP picture the HDMI picture comes back `nosignal` after the select
(or after the DP loss); with no picture on either input the panel saves, and the first input that gets one wakes it.
Two HDMI connectors (`lib/hdmi2_image.h`) have one receiver and one no-signal time, and the rule of D4: a select without a picture
goes back to auto when the other connector has one, after 1.5 s and so before the panel goes dark (spec/board/rtd2556t_97.md "Which connector is shown").
D4 replaces the earlier (the panel saved until another select): the select can only be changed in a menu that a
dark panel does not show, so the display looked dead with its source on until a power cut (USER
2026-12-20).

## Keys on a dark display

While the backlight is off a key changes nothing, whatever made the display dark (DEC-064; before it
only power saving counted): nobody could see what the key does (the second row of the menu is the
input select). The question is asked of the panel service (`svc_panel_bl_lit()`: true from the backlight on to the
backlight off), not of the power state, so it holds in every state but LIT:

| dark time | panel state |
|---|---|
| start-up, from RUN to the first lit picture | GA_DOWN .. VIDEO |
| power saving, and the panel off before it | POWERING_OFF, HELD_OFF |
| wake: the saving is over, the panel powers up, trains and waits for the picture | OFF_WAIT .. VIDEO |
| link retrain | RETRAIN |
| panel fault and its back-off | FAULT, OFF_WAIT |

| key | rule |
|---|---|
| pressed in the dark | no event, also no repeat, long press or release event later |
| pressed in the dark and held until the display is lit (debounced or not at that moment) | no event: it acts after a release and a new press. The release counts when the lit display has seen the key line idle for the release debounce (`../keys/timing.tsv`), so a bounce at that moment is none |
| held when the display goes dark | its press ends there: no more repeats, no long press, nothing at the release |

A black picture with the backlight on (a mode change, the "No signal" card) is not dark: the OSD can be seen. So
keys also act while power saving is asked but the panel is still lit (P3 not taken yet, or refused). An open menu
closes by its idle time, dark or not. In power saving a press does one thing more: it wakes the panel (key wake below),
and it still gives no event (DEC-064: the wake press only wakes).

## Key wake (BL-164)

A key press in power saving wakes the panel without a source, so the menu can be used (DP builds: the input select)
and the display says why it is black. reference build does not wake on a key; this is Silma's own. The key
service keeps reading the key line in power saving (its 10 ms poll runs in every state); the SAR ADC threshold
interrupt of `irq.tsv` (design:events E2) is needed only once the main loop sleeps in power saving (BL-180).
The svc_hdmi steps of P2-P4 and KW2-KW7 are the receiver service's power part, svc/svc_hdmi_pwr.c (release images:
code bank 5).

| step | owner | when | action |
|---|---|---|---|
| KW1 | svc_keys | a debounced press while the backlight is off (the press of "Keys on a dark display", so no event follows it; once per press, again only after a release), and every key event it gives while lit | EV_KEY to SVC_HDMI (the receiver owns the power state and ignores it when nothing needs it) |
| KW2 | svc_hdmi | EV_KEY while SAVING | key wake: t_nosig = now, the card may come again; HR power state KEYWAKE, key wakes + 1, then P4's wake with EV_PNL_KEYWAKE in place of EV_PNL_WAKE |
| KW3 | svc_panel | EV_PNL_KEYWAKE, own power-saving hold only | P5's release (T6 and every M1A.VCC.ON condition kept by the off state), but the boot backlight hold is NOT set: no source picture is coming, so the backlight comes on after the free-run black picture runs (video on, then the backlight check of `S_BLCHK`), not `bl_boot_hold` later |
| KW4 | svc_hdmi | key wake and the backlight on (`svc_panel_bl_lit()`), seen at the receiver's next look (every 20 ms in the clock wait, else its state's own period, at most the 500 ms off-state poll), once per key wake | EV_OSD_KEYWAKE: the "No signal" card (`HDMI`, `No signal`) whatever the "Notifications" setting (it answers the press, like the settings reset form). emu2 (source gone): KEYWAKE +85 ms after the press (centre debounce), lit +525 ms, card +530 ms (DEBUG; DEBUG DP: lit +490 ms, card +825 ms) |
| KW5 | svc_hdmi | EV_KEY while awake by a key | t_nosig = now: every key event keeps the panel on |
| KW6 | svc_hdmi | key wake, no published timing `keywake` after t_nosig | key wake ends; P2 saves again at once (`keywake` > `nosignal`). An open menu closes with it: on a dark display its idle time is `spec/keys/timing.tsv` idle_close = `keywake` at most, whatever the row Close after says (`spec/keys/README.md` "Idle close") |
| KW7 | svc_hdmi | a published timing, or (DP builds) a shown input, during a key wake | key wake ends: HR power state AWAKE, LED searching as in P4 (also at an input outside the mode list, RXS_OOR), then the normal picture path (P4 has nothing left to wake); a later loss counts `nosignal` again (P1) |

The LED keeps the no-signal look during a key wake until KW7 (no EV_LED_* is posted; `spec/led_menu.md` "No signal"). A key
press while the panel is still lit with saving asked (P3 not taken) is a normal key and keeps nothing on; a press
while the panel is going dark after P3 wakes it like any press in saving (P5's "panel_off still running" case).

## Standby and wake over CEC

Images with HDMI CEC only (`../cec/README.md`; DEBUG images, off after every start). The CEC service posts EV_CEC to
SVC_HDMI; the newest wish counts. A Standby is an order of the user: the display goes dark although the source may send on,
and stays dark until somebody wants the picture again.

| step | owner | when | action |
|---|---|---|---|
| C1 | svc_hdmi | EV_CEC, Standby, not saving yet | P2 at once and without the card: HR power state SAVING, EV_PNL_SAVE, EV_LED_SAVE; a published timing goes as at a loss (EV_IN_LOST: the picture is black before the panel goes off). Marked as a CEC standby. The setting Power saving Off (P2b) does not count here: it is about a missing signal, not about an order. While saving already: nothing |
| C2 | svc_hdmi | during a CEC standby | a look every 500 ms (P9's once the display clock stopped). Video on the lanes wakes nothing (no P4a, no measure): it only says that the source still sends |
| C3 | svc_hdmi | a look without video, `nosignal` after the last one with video | the CEC standby is over, the power saving goes on: the source has gone, and its return wakes the display as always (P4a). So a source without CEC can still wake it, and a mode change or a short gap of the source that sent the Standby does not |
| C4 | svc_hdmi | EV_CEC, wake, while saving | t_nosig = now, P4's wake with EV_PNL_WAKE (the backlight waits for the picture, or the boot hold), a look at once. Without a timing the panel stays on for `keywake` and shows the "No signal" card once it is lit (KW4, KW6): a source may ask for its picture seconds before it sends one. Awake: t_nosig = now, no more |
| C5 | svc_hdmi | EV_KEY during a CEC standby | as C4, not KW2: a picture is probably there, so the light waits for it and no "No signal" card comes first |

## Off and on by the POWER key

A board with a POWER key only (its key set in `hw/boards/<board>.conf`; `svc/power_key.h`, images without the DP input). One press switches the
display off, the next one on, as under the factory firmware of that board. It is the Standby above with
another end: whoever pressed POWER wants it dark, so no source wakes it.

| step | owner | when | action |
|---|---|---|---|
| OF1 | svc_keys, svc_hdmi | POWER pressed while the backlight is on | an open menu closes (KEV_CLOSE), EV_POWER_KEY to SVC_HDMI in place of EV_KEY: C1, also with the setting Power saving Off, and marked as an off by the key. While saving already (asked, the panel still lit): the mark alone. The press itself is no press in the dark (KW1), however long it is held: only a new one after its release wakes |
| OF2 | svc_hdmi | off by the key | C2's look every 500 ms; C3 does not hold: a source that goes and comes back, or another one, wakes nothing |
| OF3 | svc_keys, svc_hdmi | a press of any key in the dark (KW1; all five, as in power saving) | C5: the picture comes back, without a source the "No signal" card, and saving again after `keywake`, then as an ordinary saving that a source ends |

The off is not stored: after a power cut the display starts on. POWER in an ordinary power saving is a key wake
(KW2), as every key. Over DDC/CI the power mode reads 04 (power saving) in all of these. Bench without a finger: `C5 1F 09`.

## Bench (B2.2)

Pi source off / on (the bench harness's pi.display_power, after which the detector holds its count: PWR.CLK), per cycle: POWERING_OFF (the
backlight off of NOSIGNAL) <= 2.5 s after the off command (host clock, m1a.wait timeline), then HELD_OFF; HR power state
SAVING and flag NOSIGNAL; FE21 = 0, FE23 = 1, FE0F/FE0E = 01/00; after the source is back: panel LIT within 3.5 s of the
on command (host bound incl. the Pi's own on latency), then rx LOCKED, display ACTIVE, LED active. 20 cycles, 0 stuck.
Emulator: both source models of that day (count gone, clock running), (private tool
pwrcheck.py); the bench source is neither: no clock, the count held.

## Bench (key wake)

(2026-12-21, DEBUG image of 6915fd1c, HDMI N30, Pi source off): the debug command C5 1F stands in for
the board key (spec/debug_cmds.tsv MENU_KEY: a dark press tells the receiver service, no menu event). In SAVING
(HELD_OFF, FE21 = 0, LED red) one dark press gave HR power state KEYWAKE (02) and key wakes 1, the panel LIT +425 ms
after the press by the board's own tick (KW3: no boot backlight hold; emulator +525 ms), the "No signal" card page,
no menu, LED still red (FE0F/FE0E = 01/00), a steady D CRC of the free-run picture with the card (8 equal reads). With
no further key the panel went POWERING_OFF +15.13 s after the press and HELD_OFF +15.2 s (KW6: `keywake` 15000 ms
plus the receiver's look), HR SAVING, key wakes still 1; source on -> LIT, rx LOCKED, display ACTIVE, AWAKE. The same
checks passed in the emulator first.
