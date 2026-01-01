# M2 power: no signal -> NOSIGNAL -> POWER_SAVING, wake on the TMDS clock

DESIGN section 5, M2 (status block 2026-12-10, "M2 still holds"); exit B2.2: no-signal -> NOSIGNAL <= 2.5 s ->
POWER_SAVING (FE21 = 0, red LED); back to ACTIVE <= 3 s; x20 cycles, 0 stuck. Timing row: `pwr_timing.tsv`; debug
export: `hr_pwr.tsv`. No new register write: the panel-off path is panel_off (`seq/panel_off.tsv`), the power-on
path is panel_on onwards, both as in M1a; the LED bytes are the factory state table of `board/pcb800869.md`.

## Facts that shape it

| key | fact |
|---|---|
| PWR.5V | FE05 (5 V detect) reads 0 although the Pi supplies +5 V: the cable cannot be detected |
| PWR.CLK | a source whose display is switched off can keep the TMDS clock and send no video: the Pi's display_power 0 kept the detector count (3654, in band) while the lane check failed (E_CDR) and the picture went to a glitch, then a re-measure. A stable clock is therefore no signal: "signal" = a published timing (RXS_LOCKED), and the wake is the first published timing after the clock came back |
| PWR.HPD | HPD and the terminations stay on in power saving: a source only sends a clock to a sink whose HPD is high |
| PWR.OFF | power saving is the panel_off normal off (FE23 = 1 first, T9 >= 200 ms, idle 40 ms, transmitter off, FE21 = 0 last; rules M1A.BL.FIRST, M1A.VCC.ON of `edp/safety.md`) with the panel then held off; no other output changes |
| PWR.ON | a wake releases the hold through OFF_WAIT -> OFF: T6 (>= 600 ms after FE21 = 0) and every other M1A.VCC.ON condition are kept by the existing off_decide() |
| PWR.BL | after a wake the backlight waits for the picture again (boot hold of design:boot-hold: EV_DISP_SHOW or `bl_boot_hold`) |
| PWR.LED | LED bytes (FE0F, FE0E): picture active 0, 1; power saving 1, 0 (red); searching 1, 0 (= M0 RUN) |

## Sequence

| step | owner | when | action |
|---|---|---|---|
| P1 | svc_hdmi | HPD on (boot), or the published timing goes (every EV_IN_LOST path: loss, re-measure, out of range) | t_nosig = now, or the glitch entry when the loss ends a glitch (the picture is black since then; a glitch that comes back before the picture was shown again keeps the first entry); LED searching (EV_RUN to SVC_LED) |
| P2a | svc_hdmi | as P2, `nosignal_card` after t_nosig, once per loss | EV_OSD_NOSIG to SVC_OSD: the "No signal" card (`../osd/STYLE.md` "Info values"; with the cable out the panel went dark with no word). The panel and the LED stay as they are; the time of P2 does not move |
| P2 | svc_hdmi | any receiver state that looks for a timing (RXS_WAIT_CLK .. RXS_MEASURE, RXS_LOST), no published timing `nosignal` after t_nosig | HR flag NOSIGNAL, HR power state SAVING, t_save; EV_PNL_SAVE to SVC_PANEL, EV_LED_SAVE to SVC_LED. The receiver keeps looking (its detector restarts and lock tries are unchanged). RXS_OOR (an input outside the mode list) keeps the panel on |
| P3 | svc_panel | EV_PNL_SAVE | not in GA_DOWN, HELD_OFF or a clock fault: the off request of panel_off (pnl.off_req, as `C5 11 00`); the panel ends in HELD_OFF. Marks its hold as a power-saving hold |
| P4 | svc_hdmi | a published timing while SAVING (rx_publish) | HR power state AWAKE, flag NOSIGNAL cleared, t_wake; EV_PNL_WAKE to SVC_PANEL; svc_disp gets EV_IN_TIMING as after any loss, its plan waits for the panel's video (EV_PNL_VIDEO) |
| P5 | svc_panel | EV_PNL_WAKE, own power-saving hold only | HELD_OFF: hold released (fails, back-off 0) -> OFF_WAIT -> OFF -> panel_on... ; panel_off still running: the off request and the hold are dropped, panel_off ends in OFF_WAIT and the power-on follows; off request not yet taken: dropped. The boot backlight hold is set again (PWR.BL) |
| P6 | svc_hdmi | EV_DISP_ARMED (picture on) | LED picture active (EV_LED_ACTIVE) |

A debug hold (`C5 11 00`) is never released by a wake; a wake without a power-saving hold does nothing.

## Two inputs (DP builds, `svc/svc_input.c`)

The no-signal time counts for the shown input, and only the selected input may be shown (`spec/dp/README.md`
"Input select"). svc_hdmi keeps P1-P6; the input service tells it what its own receiver state does not:

| step | when | action |
|---|---|---|
| D1 | an input is shown (DP, or HDMI shown again by the input service) | no saving; a saving panel wakes at once (EV_IN_PWR to SVC_HDMI asks for the look, P4) |
| D2 | the shown input goes without another one to show (a DP loss, or a select that takes the shown HDMI input away) | t_nosig = the tick it went; LED searching (P1) |
| D3 | the HDMI input may not be shown (select `DP`, or the DP input shown) | its published timing and RXS_OOR do not keep the panel on (P2 runs whatever the HDMI receiver locked), its timing wakes nothing (P4), its loss neither moves t_nosig nor sets the LED (P1) |
| D4 | nothing is shown, the select is not auto, `nosignal` is over or the panel saves, and the input the select bars holds a published timing, or (select `DP`) the HDMI receiver works on a source it cannot measure, because the DP input holds the receive path with a trained link that has brought no stream for 5 s | the select goes back to auto (asked as C5 40 00), so that input is shown (a waiting HDMI source once it is measured) and the panel stays on or wakes (D1). With select `DP` and a DP partner attached over USB-C this waits 10 s from the select or the DP loss |

So with select `DP` and a locked HDMI source but no DP picture the HDMI picture comes back `nosignal` after the select
(or after the DP loss); with no picture on either input the panel saves, and the first input that gets one wakes it.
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
| pressed in the dark and held until the display is lit (debounced or not at that moment) | no event: it acts after a release and a new press. The release counts when the lit display has seen the key line idle for the release debounce (`adc_ladder.tsv`), so a bounce at that moment is none |
| held when the display goes dark | its press ends there: no more repeats, no long press, nothing at the release |

A black picture with the backlight on (a mode change, the "No signal" card) is not dark: the OSD can be seen. So
keys also act while power saving is asked but the panel is still lit (P3 not taken yet, or refused). An open menu
closes by its idle time, dark or not. Key wake (BL-164) is the planned step after this: its press only wakes.

## Bench (B2.2)

Pi source off / on (the bench harness's pi.display_power, which keeps the clock: PWR.CLK), per cycle: POWERING_OFF (the
backlight off of NOSIGNAL) <= 2.5 s after the off command (host clock, m1a.wait timeline), then HELD_OFF; HR power state
SAVING and flag NOSIGNAL; FE21 = 0, FE23 = 1, FE0F/FE0E = 01/00; after the source is back: panel LIT within 3.5 s of the
on command (host bound incl. the Pi's own on latency), then rx LOCKED, display ACTIVE, LED active. 20 cycles, 0 stuck.
Emulator: both source kinds (clock gone, clock kept).
