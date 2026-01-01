# Display path states (svc/svc_disp.c, M1b beta-2)

The display path service runs one state machine. The state numbers are `DS_*` in `svc/svc_disp_int.h`; a DEBUG
build shows the state and the last error in the HR block of the debug view (offsets in `svc/hr_disp.h`, generated from `spec/video/hr_disp.tsv`). The
receiver service reaches it only through events (`EV_IN_STABLE`, `EV_IN_TIMING` after it published `svc_in`,
`EV_IN_LOST`); every frame wait and the 1 s monitor is the soft timer `TMR_DISP`. "Black" is always the free run
at the present clock with the background forced, written as one register write, then the display watchdog off;
the stream to the panel and the backlight stay on. `DS_PLAN` takes several main-loop passes, each
started by the service's own `EV_DISP_PLAN` (design:mode-policy cost): the policy decision in steps, then the plan,
then the set-up, which enters `DS_SETUP`; a policy refusal holds at once. `DS_SETUP` is passing: it runs inside that
last event.

On a chip with `CHIP_DPLL_STEPS` (the RL6432) `DS_SETUP` lasts until the display clock is there. `svc/svc_disp_boot.c` makes
its steps, one per `EV_DISP_PLAN`, beside the states: a loss or a new timing meanwhile ends the state but not the clock,
so the panel is never left without one. When the running multiplier reaches the new clock, only its offset is written, and
the frames go on. Otherwise the clock stops for some 40 ms, and the panel service is asked first (`svc_panel_gap()`): it
switches the backlight off, waits, sends the idle pattern for 45 ms and says yes; when the clock is back the frames follow
and `EV_PNL_VIDEO` takes the plan on (`DS_HOLD` E_STREAM until then).

```mermaid
stateDiagram-v2
    [*] --> DS_FREERUN: EV_START (M1a panel free run, background forced)
    DS_FREERUN --> DS_PLAN: EV_IN_TIMING
    DS_HOLD --> DS_PLAN: EV_IN_TIMING, another timing
    DS_PLAN --> DS_SETUP: 1:1 plan of the timing
    DS_PLAN --> DS_HOLD: no plan (size, clock)
    DS_SETUP --> DS_STREAM: capture, sync delay, display timing, DPLL to the plan clock; EV_DISP_STREAM
    DS_STREAM --> DS_TUNE: EV_PNL_STREAM_OK (MSA totals, Mvid, TU written)
    DS_STREAM --> DS_HOLD: panel without video, or no answer in 20 ms
    DS_HOLD --> DS_STREAM: EV_PNL_VIDEO after E_STREAM (the panel video runs again; timing still locked; held set-up, stream only)
    DS_HOLD --> DS_STREAM: late EV_PNL_STREAM_OK (taken) after E_STREAM (the 20 ms wait ran out first)
    DS_HOLD --> DS_PLAN: EV_PNL_VIDEO after E_STREAM and a panel bring-up (boot timing and clock wrote over the set-up)
    DS_STREAM --> DS_HOLD: EV_IN_LOST
    DS_SETUP --> DS_HOLD: sync delay or DPLL refused
    DS_HOLD --> DS_TUNE: EV_IN_TIMING, same timing and line rate (fast path, no DPLL or stream write)
    DS_TUNE --> DS_ACTIVE: frame sync on, clean frames (DVS seen, no fault)
    DS_TUNE --> DS_HOLD: DVS flag stuck or missing, FIFO fault
    DS_ACTIVE --> DS_TUNE: watchdog trip seen by the monitor
    DS_ACTIVE --> DS_HOLD: EV_IN_LOST
    DS_TUNE --> DS_HOLD: EV_IN_LOST
    DS_ACTIVE --> DS_GLITCH: EV_IN_GLITCH (park black, backlight on, nothing else written)
    DS_TUNE --> DS_GLITCH: EV_IN_GLITCH
    DS_ACTIVE --> DS_QUIET: EV_IN_QUIET (link-quality level 2, same park)
    DS_GLITCH --> DS_TUNE: EV_IN_RESUME (N_ok good frames; up to 3 fault clears)
    DS_QUIET --> DS_TUNE: EV_IN_SHOW (PHY set again on the same band)
    DS_GLITCH --> DS_HOLD: EV_IN_LOST (clock lost, or 1.0 s escalation)
    DS_QUIET --> DS_HOLD: EV_IN_LOST (3 s bound)
```
