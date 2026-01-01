# Receiver states (svc/svc_hdmi.c, M1b alpha; glitch class beta-2; CDR learning gamma)

The HDMI receiver service runs one state machine. The state numbers are `RXS_*` in `svc/svc_hdmi_hr.h`; a DEBUG
build shows the state and the last error in the HR block of the debug view (offsets in the same header). Every
wait is the service's soft timer `TMR_HDMI`; the clock detector interrupt reaches the service as `EV_IRQ`.
`RXS_LOST` is passing: the service turns video out off, restarts the detector and waits for a clock again.

```mermaid
stateDiagram-v2
    [*] --> RXS_OFF: EV_START
    RXS_OFF --> RXS_PWR: board in RUN, display group up
    RXS_PWR --> RXS_INIT: power steps done
    RXS_PWR --> RXS_OFF: power step failed, retry (slow after three, power save)
    RXS_INIT --> RXS_HPD: PHY, MAC, detector, interrupt routing
    RXS_HPD --> RXS_WAIT_CLK: HPD low time over, terminations and HPD on
    RXS_WAIT_CLK --> RXS_PHY: stable clock (interrupt or poll)
    RXS_PHY --> RXS_VERIFY: band chosen, PHY lock steps done, learning done
    RXS_PHY --> RXS_OOR: rate outside every band
    RXS_PHY --> RXS_LOST: lock failed, no count or search past its bound
    RXS_VERIFY --> RXS_MEASURE: lanes, signal, syncs, packets, video out on
    RXS_VERIFY --> RXS_LOST: lane check, no video data, or no syncs at the first locks
    RXS_VERIFY --> RXS_OOR: colour format or depth not taken, no syncs at RX_SYNC_LOCKS locks in a row
    RXS_MEASURE --> RXS_LOCKED: three equal measures, window fits
    RXS_MEASURE --> RXS_LOST: measure failed
    RXS_LOCKED --> RXS_LOST: clock unstable or out of the window
    RXS_LOCKED --> RXS_GLITCH: bad or other-timing pop, fault flags (clock stable)
    RXS_LOCKED --> RXS_MEASURE: three agreeing pops on another timing
    RXS_LOCKED --> RXS_PHY: link-quality level 2 or a BAD first window (EV_IN_QUIET), or a new measure on a moved clock
    RXS_GLITCH --> RXS_LOCKED: N_ok pops on the held timing
    RXS_GLITCH --> RXS_MEASURE: no return within GLITCH_ESCALATE_MS, or a timing change
    RXS_GLITCH --> RXS_PHY: a new measure, the clock moved inside its window
    RXS_GLITCH --> RXS_LOST: clock out of the window
    RXS_LOCKED --> RXS_GLITCH: the receive path DP with the picture shown (DP builds)
    RXS_GLITCH --> RXS_LOCKED: the receive path HDMI again after DP, the feed moved (DP builds)
    RXS_OOR --> RXS_LOST: clock changed or gone
    RXS_OOR --> RXS_VERIFY: colour format or depth now taken, or DVI, on the same clock
    RXS_LOST --> RXS_WAIT_CLK: video off, detector restarted
    RXS_LOST --> RXS_SLEEP: the same in power saving with the display clock stopped
    RXS_WAIT_CLK --> RXS_SLEEP: no clock, power saving with the display clock stopped
    RXS_SLEEP --> RXS_PHY: a look every 500 ms or at a key wake: groups up, receiver init, a stable clock
    RXS_WAIT_CLK --> RXS_PWR: the other HDMI connector's turn (images with two)
```

An image with a second HDMI connector runs the same machine for the connector in use. The turn passes to the other one in `RXS_WAIT_CLK`, or in any
state after a select of the menu; the set-up then starts from `RXS_PWR`, without a new low time of the hot plug
(`rx_port_*` in `svc/svc_hdmi.c`, spec/board/rtd2556t_97.md "Which connector is shown"). A sleeping receiver changes the connector at each look.

The check `tests/host/test_state_docs.py` (make host-test) fails when a state of the header is missing here or a
state the code enters (`rx_go(RXS_...)`) has no arrow into it.

## Sub-steps

`RXS_PHY`, `RXS_VERIFY`, `RXS_MEASURE`, `RXS_SLEEP` and `RXS_OOR` run in sub-steps (`rx.step`, reset by every state change):

- `RXS_PHY`: `RXP_BEGIN` (count -> rate -> band, lock begin) -> `RXP_LOCK` (PHY lock steps until done or failed)
  -> `RXP_LEARN` (CDR / EQ learning, design:cdr-learning: the grid search under a level-2 park, the cached cell of this rate
  and row at a link-up; skipped at a link-up without a cached cell; past `LEARN_SEARCH_BOUND_MS` the input is lost).
- `RXS_VERIFY`: `RXV_LANES` -> `RXV_SIGNAL` (HDMI flag or DVI after `RX_HDMI_MS`) -> `RXV_SYNC` (data and both syncs)
  -> `RXV_PACKETS` (AVI and colour depth; DVI skips it)
  -> `RXV_DEEP` (10 or 12 bits per component, images with `HDMIRX_DEEP_IMAGE`: the pixel clock starts; in a DP build only on a
  receive path of the HDMI input's, else back to `RXV_PACKETS`; `design:hdmi-deep`). `RXS_MEASURE` and `RXS_LOCKED` go back to `RXV_PACKETS` when the depth code comes late, changes
  or, after deep colour, is gone for `RX_CODE_GONE_MS`.
- `RXS_MEASURE`: `RXM_START` -> `RXM_POLL` (until `RX_SAME_NEEDED` equal results) -> `RXM_WINDOW` (active window).
- `RXS_SLEEP` (`spec/power/power.md` P9): `RXZ_OFF` (groups off for 500 ms) -> `RXZ_UP` (groups coming up, receiver
  init) -> `RXZ_LOOK` (at most 60 ms for a stable clock, then `RXS_PHY`; none: `RXZ_OFF` again). A group that does not
  come up: asleep again until the next look. The M2PLL is off in `RXZ_OFF` (P10) and starts before `RXZ_UP`; a PLL that
  does not start: asleep again too.
- `RXS_OOR` (`spec/power/power.md` P4b), a look every 100 ms: `RXO_CARD` (the refused card is asked for once the
  backlight is on) -> `RXO_STAY` (it was; the clock is still watched). After a refused colour format or depth each look
  reads the AVI and the depth again; `RXS_VERIFY` follows when they are taken.

A steady clock without a picture never rests on one PHY lock: no video data, no syncs, and a measure that gives nothing all go
through `RXS_LOST` to a new lock. Without syncs the input counts as one Silma does not take after `RX_SYNC_LOCKS` locks in a
row; it is refused then, and a look that sees the syncs verifies it again. An AV mute is the source's word and no fault: the
lock stays.

The check `tests/host/test_state_docs.py` also fails when a sub-step constant (`RXP_*`, `RXV_*`, `RXM_*`, `RXZ_*`, `RXO_*` of
`svc/svc_hdmi.c`) is missing here.

```mermaid
stateDiagram-v2
    [*] --> RXP_BEGIN: RXS_PHY entered (stable clock or level-2 re-set)
    RXP_BEGIN --> RXP_LOCK: band chosen, lock begun
    RXP_LOCK --> RXP_LEARN: locked; search (rx.quiet) or a cached cell
    RXP_LOCK --> [*]: locked, no cached cell: RXS_VERIFY
    RXP_LEARN --> [*]: picked or cached cell set: RXS_VERIFY; past the bound: RXS_LOST
```

## Standby over CEC (DEBUG images, spec/power/power.md C1-C5)

`EV_CEC` from the CEC service: a Standby leaves every state past `RXS_WAIT_CLK` by the loss path (`RXS_LOST`) and saves
power at once. Until the source has been gone for `nosignal`, a wake over CEC or a key, `RXS_WAIT_CLK` and `RXS_SLEEP`
look every 500 ms, and a source found there goes back to `RXS_LOST` at the start of `RXS_MEASURE`: nothing is measured or
shown.

## Storm guard (design:rx-rules storm guard)

INT0 is a level interrupt: the handler masks and acknowledges the detector and turns EX0 off; only the service turns it
on again (`k_int0_arm()`). Up to `RX_REARM_MAX` re-arms per `RX_STORM_WINDOW_MS` the service is interrupt driven; above
that it polls the detector every `RX_POLL_MS` (HR flag `HRF_POLL`, counter `HR_STORM`) until the window ends.

```mermaid
stateDiagram-v2
    [*] --> irq_driven
    irq_driven --> polling: more than RX_REARM_MAX re-arms in the window
    polling --> irq_driven: window ended (next re-arm)
```

INT0 has one more source than the detector: the pending flag of the receiver MAC comes up when the source switches its
display off, with the MAC interrupt enables 0. The service therefore clears that flag
(`hdmirx_mac_irq_ack()`) after every INT0 entry, before the watch is armed again. When the guard does trip, the states
that wait for the detector go on with the polling period at once (`rx_watch_again()`).

## Glitch class (design:glitch, beta-2)

In `RXS_LOCKED` the service looks at the on-line measure every `RX_STEP_POLL_MS` (storm guard and `RXS_GLITCH`: `RX_POLL_MS`). With the
detector count inside its window, a pop that does not count, no pop for `MEASURE_WAIT_MS`, a pop on another timing, a
new on-line range flag or (after svc_disp's `EV_DISP_ARMED`) a scaler fault or a display watchdog trip enters
`RXS_GLITCH` and posts `EV_IN_GLITCH`: svc_disp parks the picture black, nothing of the link is written. A pop with an
error flag (P30.03) also stops the off-line measure and the next look starts it again, because a digital overflow stays
in every result until then (`measure_watch_poll()`). N_ok pops on the held timing (`GLITCH_NOK_FAST_FRAMES` at
`GLITCH_NOK_EDGE_HZ` or more, else `GLITCH_NOK_SLOW_FRAMES`) post `EV_IN_RESUME`. `GLITCH_ESCALATE_MS` without that
return, or `POP_AGREE` agreeing pops on another timing, post `EV_IN_LOST` and measure again (`RXS_MEASURE`) on the
locked link. A pop whose V total alone is one line off the held one is jitter and no trigger, but it is no good pop for
the return either, and the same line off again and again is a source that changed its V total:
measured again after `POP_AGREE` such pops in `RXS_GLITCH`, after `POP_STEP_SHOWN` while the picture is shown. The two
fields of an interlaced input differ by that line and are not counted. Another format at two packet looks in a row (`PKT_WATCH_MS` apart) does not wait for that bound: the format
is verified again at once (`RXS_VERIFY`). A count out of the window is the loss path. A count inside it but more than
1/512 away from the one of the PHY lock (`rx_clock_moved()`) sends the new measure through `RXS_PHY` first.

## Receive path away (DP builds, spec/dp/README.md "Input select")

The measure and the on-line watch read the shared receive path. While the DP input holds it (`P0B.00.hdmi` = DP)
`RXS_LOCKED` and `RXS_GLITCH` keep only the clock window check (the loss path stays; no escalation), a shown and
armed picture parks once (`RXS_GLITCH`) when the DP link is trained or the path has stayed DP longer than 42 ms,
one 24 Hz frame (shorter, while the DP training runs, `svc_input_hdmi_park()` refuses: no park), and
`RXS_MEASURE` waits at its start; the held timing stays published. When the path is HDMI again the measure starts
over and the on-line watch starts again on the held timing: with the HDMI input shown all along without a new plan
(`SVC_PATH_KEEP`) a parked picture stays in `RXS_GLITCH`, its escalation time from then, and returns by N_ok pops,
and a picture never parked goes to `RXS_LOCKED` and is armed again by the input service's `EV_DISP_ARMED`; else
(`SVC_PATH_BACK`) `RXS_LOCKED` with the glitch class not armed (the display path's new plan brings
`EV_DISP_ARMED`). A timing change is then found by the usual look (three agreeing pops, `RXS_MEASURE`). Builds
without the DP receiver: the path is HDMI.
