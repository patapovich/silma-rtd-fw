# Design notes

Code comments and spec rows cite these notes as `design:<slug>`. Each note states the design choice
the code follows and why. Measured facts stay in `spec/`. A note never replaces a spec row: `spec/` is the only source of
register values and of the current numbers. Where a number below may have moved, the note names the
spec file that holds it.

## architecture: event kernel plus services

The firmware is an event kernel plus a set of services. Services never call each other across code
banks or directly; they talk only through events. Phase 1 is a single code bank. Code banking came
later as a re-link step (see `design:banking`), not as a change of this shape.

## kernel: tick, soft timers, events and dispatch

- One tick of 1 ms from Timer2. The reload per MCU clock comes from the spec. Reading the 16-bit
  tick masks the timer interrupt for the read.
- A fixed table of soft timers; long work is a step machine on a soft timer (eDP training, CDR
  adaptation, panel power, flash erase).
- Raw event bits live in bit-addressable RAM. Only the kernel reads them. It fans each raised event
  out to per-service pending masks through a subscriber table, so a broadcast such as "input lost"
  reaches every service that subscribed.
- Each service has 16 pending bits. One event per service per pass, the lowest pending bit first
  (kernel/sched.c run_services): the bit number is the event's priority inside its service, and
  the services run in their table order. An event a service posts to itself in every pass would
  starve its higher bits; step machines therefore post their step event only while a step is due
  (design:events, bound on one main-loop pass). The earlier plan of a rotating start bit was not
  built.
- Each service has one entry function and its state in XDATA. A shared state struct has one owner,
  and only the owner writes it (a link-time gate checks this).
- Handler budget: 5 ms hard, 2 ms target, measured with the tick and exported over the debug slave.

## interrupts: vectors and the mask-and-post rule

- INT0 carries scaler and TMDS status, INT1 the IIC slave (debug slave, later DDC/CI), Timer2 the
  tick and the watchdog kick, INT2 the watchdog interrupt that writes the crash record. Every other
  vector is a bare return.
- Level-triggered sources: the handler masks that source's enable bit, acks the flag and posts an
  event. The owning service re-arms the enable after it handled the event. This stops interrupt
  storms. Every enable bit Silma writes has a row in `spec/chip/rl6492/irq.tsv`; any other enable is written 0.
- A register written by both an interrupt handler and main code is written in main only with that
  interrupt masked (a gate compares the two sets).
- Handlers save and restore the scaler address register, never touch the second data pointer, and
  reach only common code with no runtime helper calls. They assume DPS = 0: main code selects the
  second pointer only with EA = 0 (`design:xcopy`).
- The debug slave answers inside the INT1 handler from allowlists and refuses side-effect reads.
  Work that needs main context is posted and answered on a later read with a busy/done byte.

## events: event-driven video path

BL-180 makes the video path react to interrupts where it polls today. It extends the kernel above
(services, EV_* bits, TMR_* timers, the mask-and-post rule); it is no new architecture and no
RTOS, and no work moves into a handler. The plan, the budgets and the stages are in
`docs/event_path.md`.
- Hardware first, firmware reacts: the display watchdog free run, the hardware measure and the
  fast path keep the picture; the firmware is never in the path that keeps a picture on screen.
- Events are latest-state flags: a source bit in a latch byte (as the TMDS bits today) and a raw
  bit for the kernel. A flag cannot overflow and costs no IRAM beyond the bit. A time-stamped
  queue exists only for diagnostics, in XDATA (as the LAB event ring).
- Level-triggered sources: the handler writes the source's enable 0, then its W1C flag, latches
  and posts; the owning service clears and re-arms after it handled the event. The storm guard of
  design:rx-rules covers every new source. A source whose flag the service already reads as its
  state (the on-line timing watch of step E1: the over-range flags and the input sync errors of
  design:glitch) keeps its flag: the enable 0 alone drops the level, the flag is the latch, and
  the service arms only a source whose flag is clear, so it comes at most once per clear.
- Bound on one main-loop pass (the most important rule): every service event has a time budget
  (2 ms target, 5 ms hard, as the kernel's handler budget); long jobs are step machines that post
  their next step. Measured by the kernel's handler and pass maxima, in emu2 runs and in the LAB
  ring, and held by a gate, so a polled source reacts within one pass too.
- Priorities: signal or lock loss first, then the frame tick, then the user interface. The order
  comes from the service table order and the bit numbers (kernel note above), not from a second
  scheduler.
- Frame waits: the display service waits two frame periods by the clock and wants two display frame starts
  in them (P00:0x0008 bit 4, polled once a tick; it latches without its interrupt enable), so frames
  really came and one ran whole. With fewer starts the wait takes one frame of slack more and the older
  DVS event (P00:0x0003 bit 3) decides; that one alone is no proof, as the panel's CRC copy clears it
  too. The V sync interrupts stay off:
  a tick is short against a frame, and no user of a frame edge gains from them (docs/event_path.md
  section 14).
- The keys stay a poll, also in power saving (docs/event_path.md section 18).
- Idle between the passes with the 1 ms tick running: design:idle.
- The 1 ms tick also runs in power saving, and so does the crystal (docs/event_path.md section 17). PCON STOP is
  never used (it ends only by reset).
- A pass walks the timers only when the nearest one is due (250 ms at the latest) and the services only
  after a post. Both marks may be early, never late; a timer ends in the first pass after its time.

## idle: the core sleeps between main loop passes

- A main loop pass that leaves nothing to do ends in PCON.IDL (kernel/idle.s): the core clock stops
  until the next interrupt. Nothing to do means no event posted (k_posted), no raw bit and no tick since the
  start of the pass. The 1 ms tick is always on, so a wait is never longer than one tick, and a timer
  or a poll that is due comes no later than before.
- The last look and the write of PCON.IDL are one section: interrupts off, look, interrupts on, and
  the core takes no interrupt before the instruction after that write has run. So an interrupt either
  comes before the look and is seen, or it ends the idle. If it were ever missed, the cost is one tick.
- Not in safe mode, in the debug hold-off or before run mode: a board that has trouble runs the plain
  loop.
- Not while something is attached to the USB-C port (DP builds): the DP link training is answered by
  the pass, and a source reads its answer about 100 us after its write.
- PCON.STOP is never used. DEBUG DP images have no room and keep the busy loop.
- Evidence before the switch: 600 s of one idle entry per pass on the board with the picture shown
  (spec/core_test.md test 8). With the switch: 10 min and the wakes from power saving on the board.
  What it saves in power is not measured.

## memory-map: IRAM, XDATA and code areas

- IRAM: registers, DATA up to 0x7F, a bit area for event and status bits, a 104-byte stack at
  80-E7 and the IDATA area E8-FF for cold variables (`__idata`, reached through R0/R1; budget.toml
  [idata]). The stack is filled with a pattern at boot so its high-water mark can be read; crt0
  clears the IDATA area. Gate imgcheck G6: the worst-case stack stays below the IDATA area, and
  stack + IDATA leave 16 bytes of the upper IRAM free.
- Most of DATA is not named variables but the compiler's spill temporaries (`<function>_slocN`):
  one set per function, never shared, for a value that outlives a call or a register shortage.
  They need direct addressing, so they cannot move to IDATA; per-module compiler options in the
  Makefile (IRAM relief) keep their number down. The gate memory report lists every IRAM symbol
  (named or temporary) with its size, references and the threads that touch it.
- A variable an interrupt handler writes with an atomic direct instruction (ORL direct, SETB)
  stays in DATA or the bit area; moving a handler's variable to IDATA costs code in the main area.
- XDATA: scaler pages below D700 (8-bit access only); D700-D7FF is a no-init area that crt0 never
  clears (boot record, crash record, next-boot-safe flag, breadcrumbs); D800-DFFF holds fixed
  buffers placed in one file; E000-E7FF is the DDC RAM window, which only the EDID code writes;
  E800-FCFF is the linker's XRAM; FD00-FFFF are MCU registers.
- crt0 clears only the fixed-buffer area and the linker XRAM.
- EDID load order: force NACK on the EDID address, write both copies, set the DDC pointers, release.
- Flash outside Silma's own sectors keeps its bytes; the writer refuses the settings sectors.
- Current layouts: `spec/debug_slave.md` (RAM areas), `docs/banking.md` and `spec/image.md` (code).

## banking: one bank first, banks when size forces it

The plan is to stay in one 64 KB code bank as long as the code fits, keep size budgets from the
first commit, and treat code banking as a re-link only, with the cross-bank gate running from the
start. The project later started code bank 1 earlier than first planned. Cold code moves there;
the interrupt path and the kernel hot path never do, and a common area is copied byte for byte
into each bank. The early size estimates are out of date: the current budgets are in
`budget.toml`, the mechanism in `docs/banking.md`.

## hal: register access and wait rules for SDCC

- Each register is one volatile byte in XDATA. Wider values go through helpers: big-endian (most
  significant byte first), bytes written upward, the value computed only once.
- Changing a field costs exactly one read plus one write; the field macros are generated from the
  register spec.
- Every pointer has an explicit memory space, so generic pointer helpers never link. No stdlib
  copy or string functions; typed helpers instead.
- Delays are minimums. The busy-loop count per microsecond is calibrated against Timer2 at boot
  and after every MCU clock switch, because code runs from SPI flash through a cache. Longer waits
  use the tick, and a service never busy-waits for 1 ms or more.
- Exception: inside a PHY step whose window length is the parameter, a calibrated busy wait below
  1 ms is allowed. Such waits are listed in the spec.
- The compiler version and flags are pinned in `toolchain.lock`.

## xcopy: XDATA copies on the second data pointer

- `xdata_copy()` (`lib/xcopy.h`, every XDATA struct copy) runs in the image on both data pointers
  of the core (`kernel/xcopy.s`): the source in the first, the target in the second (DPL1 / DPH1,
  loaded by direct writes while DPS = 0), DPS.SEL 0 -> 1 -> 0 around each target write. The host
  tests and the loader (no interrupts, a link of its own) keep the C loop of `lib/xcopy.c`.
- Gain, emulator (DW8051 cycles, MOVX at 2 cycles as `hal/clk.c` sets it): 18.5 instead of 32
  cycles per byte, 1.64x at 16 bytes and 1.73x at 255 bytes (255 bytes: 376 -> 218 us at the PLL
  clock). The second pointer works on the board (core test T4).
- Interrupts: every handler uses the first pointer and assumes DPS = 0, and the second pointer is
  not saved by any handler. So DPS = 1 only inside a window with EA = 0 of at most 16 bytes (about
  320 cycles, 15 us at the PLL clock); after each window EA goes back to its value at the start of
  the window, so a caller that runs masked stays masked. Between windows a handler may run: it
  saves the first pointer, and the second is not its own. Not for handlers (static parameters).
- Gate neverwrite: DPS is written only by crt0, the DEBUG core test and this copy (NW-SFR); the
  copy's DPS writes lie inside its EA = 0 window, with no call or return in it (NW-DPSWIN).

## recovery: the ISP slave must always work

The chip's ISP slave at address 0x4A is the way back from any bad image, so nothing may break it.
- Never-write list: `spec/chip/<chip>/never_write.tsv` (the chip) and `spec/board/<board>_never_write.tsv` (its pins) hold the bytes and bits Silma must never change; a
  static gate checks every extracted write against it.
- An emulator gate checks that the ISP slave ACKs at every 1 ms step through boot, active video,
  no signal, a forced watchdog reset and safe mode, and that SCL is never held over 10 ms.
- A boot-loop breaker counts crash and deliberate resets in the no-init area. At 4 in a row, or on
  request, the firmware boots into safe mode (EDID, ISP set-up, read-only debug slave, LED blink).
- The debug slave is enabled only after its handler runs and is disabled first on a crash path.
- After a warm restart every block writes its full state; no reset value is assumed.
- No flash-write code before settings exist; the writer accepts only the settings sectors.

## register-model: fields and sequences come from the spec

- No magic values in register code. `spec/` is the single source; code and emulator data are
  generated from it.
- A generator turns the register tables into field masks, shifts, widths, access kinds and named
  values. Writes to read-only fields fail the build; write-1-to-clear fields use a clear helper.
- Fixed write runs (power on and off, PHY init, CMU, AUX init) are data: step tables of op,
  address, mask, value, wait or timeout and error code, run by a small sequencer. The same tables
  feed the emulator. Logic (retries, timers, state machines) stays C with named fields.
- Panel profiles hold physical units; register values are computed from documented formulas.
- Every generated constant carries its spec key and source tag; a gate fails on a raw literal
  register write outside generated files.

## build-gates: no image unless every gate passes

`make` produces an image only when every gate passes. Source gates cover risky C patterns of the
compiler (narrowing, bitwise not, signed char, read order, struct return, generic pointers).
Linked-image gates check vectors and crt0, stack and DATA limits, cross-bank calls, the interrupt
call graph, the DDC window, the interrupt table, the never-write list and the size budget (fail at
the limit, warn at 85 %). Tests run on the host and on the target simulator. Builds are
deterministic and record a sha256. The list of gates is in `tools/gates/README.md`.

## work-order: what comes now and what comes later

Nothing is scoped out; features are only ordered. The receiver and display milestone does RGB
4:4:4 8 bpc over HDMI and DVI, all receiver band rows and both CDR paths, the line-buffer frame
sync with scaling up and down, frame-period waits, pixel repetition, the link-quality monitor and
re-adaptation, the source glitch ride-through and the CDR learning with a RAM cache. YCbCr 4:4:4 and
4:2:2 came later (`design:ycc`). YCbCr 4:2:0, deep colour and interlaced input are detected and
reported out of range until a later milestone.
HDMI 2.0 scrambling, HDCP and audio stay off; no-signal power saving, user picture settings, the
OSD and the second input port come later. Reason: what the EDID offers and the board uses first.

## measure: input timing measure and the timing-change check

- The off-line measure block counts H total, V total per field, sync periods, widths and
  polarities against a fixed measure clock; its timeout and overflow flags reject a result. The
  half timeout flag does not: a frame over about 47.8 ms (below 20.9 Hz) sets it on valid counts.
- The auto-function block gives the active window from DE after two frames.
- Stable means identical H and V totals on three consecutive measures with the clock detector
  count still in its window. V total min and max are kept for the VRR range.
- The result is published once as the input timing and an event; an input gate rejects timings
  outside the limits (out of range).
- While the picture runs, off-line pops keep coming. A pop "counts" when its flags are clean, the
  periods are plausible and H total x line rate matches the detector clock within count >> 6.
  Only three counting pops in a row that agree on another timing mean a real timing change; any
  other bad pop is a glitch (`design:glitch`). Values: `spec/video/rx_timing.tsv`.
- A V total one line off the published one is measure jitter when it comes and goes, and a change of the source when it
  stays: then the picture stands one line off, and the jitter on the far side, two lines from the held one, makes it
  black now and then, so a long run of the same value (`pop_step_shown`)
  is a timing change too, and a parked picture returns on the exact V total only.
- A measure that gets no stable result fails only at the settle window (`meas_settle`), also on
  results that do not count. Failing it at once on a few non-counting results was tried at N60
  and taken out: after a quiet return the totals were garbage for a window of up to 40 s, every
  try inside it read garbage, and about 15 times more tries brought the picture back no sooner.
  The window itself is the open question (BL-157), not the time to notice it.
- The published pixel clock is the middle of the clock detector count's interval in kHz, not
  the 100 kHz band rate: it is the display plan's line-rate source, so its error is the start
  error of the display clock. The 100 kHz rounding put the planned clock 335 ppm low at N30
  (98.633 MHz read as 98.6), beyond the fine tune's 200 ppm (`spec/open_facts.md`
  OF-M1B-FINETUNE). The middle of the interval is off by about half a count: 137 ppm at N30,
  more at low clocks, so the fine tune still closes the rest.

## link-watch: active watch, link quality and re-adaptation

- Loss: the unstable-clock interrupt, the no-clock flag, failed clock or CDR checks and lane clock
  drift lead to loss. Faults with the clock stable are glitches, never loss.
- Link quality is judged in 1 s windows from two things sampled every 100 ms: the MAC bit-error
  count, summed over the window, and a proxy, the channel-0 character-error flag (0-10 per
  window). The PHY lane counters are export only (below).
- The MAC count needs a load before every read; one sample covers two input frames. It sees
  errors the proxy misses: on a link disturbed on purpose the count stayed high while the proxy
  read 0.
- Classes: BAD when the proxy is high in 2 windows in a row;
  CLEAN when all are low and the proxy stayed 0 for 5 s; INIT for the first 5 s after link-up or a
  suspension; else MARGINAL. Windows are suspended during glitches, learning and parks.
- Level 1: reload the equaliser and DFE and run one adaptation window, no lane reset, picture
  shown. Level 2: park the picture, do a full PHY set (and the learning search), then show again;
  never a loss. MARGINAL runs level 1, at most once per 10 s; BAD runs level 2. A rate limiter
  bounds level-2 tries per 10 s and per minute; both limits re-arm after 5 s CLEAN.
- Any counted bit error keeps the class from CLEAN, so it leads to level 1. A limit from which the
  count alone means BAD is not set: the bench has no source whose link is weak by itself. The
  proxy threshold rests on bench samples. Values: `spec/video/lq_limits.tsv` and `spec/video/rx_timing.tsv`.
- The PHY lane error counters are exported but take no part in the class: on a clean picture they
  read a nonzero count in most windows that did not move with the extreme equaliser start and
  tap values.
  The equaliser and clock-recovery band values sit inside a clean plateau at every bench source
  mode: no knob value beats the reference's until a weaker source shows
  an edge.
- DVI look: a DVI input sends no packets, so its packet-watch tick reads only the HDMI flag
  (no clears). The flag up means the source changed to HDMI without a clock loss: the same
  format trigger as an HDMI to DVI change, so the picture parks and the format is verified
  again, whose detection restart puts the receiver back in HDMI mode. Whether the flag rises
  while the DVI mode bit is set is not proven on the chip (belief).

## glitch: riding through source timing glitches

A source can send single bad frames or short garbled-sync bursts while its clock and link stay
clean. The stock firmware treats each as a new mode and turns the backlight off for about a second.
Silma treats them as their own class: ride through, backlight on, about 0.1 s black.
- Trigger: a bad measure pop, a measure error flag, an over-range flag, a display watchdog trip,
  or a format/infoframe change, always with the clock stable. The link class does not gate it.
  The over-range flag, the scaler faults and the watchdog count only after the display path armed
  them; before that the display path's own tune judges them.
  An AVI InfoFrame counts as changed when it says another colour format, picture aspect, RGB range
  (`design:range`) or pixel repetition: what the receiver publishes from it. Another VIC with the
  same range, the content type or the colorimetry changes nothing on the panel and parks nothing.
- Action: park the picture at the last display clock; no PHY, HPD, DPLL, scaler or stream change.
- Return: after N_ok good frames that match the stored plan (2 at 48 Hz input or more, 1 below).
  The on-line measure starts again with it: a source silent past the measure's V sync timeout
  stops it, and the armed watchdog takes a stopped measure for a lost input, so every arm went
  black again at once.
- Escalation: no matching frame within 1.0 s re-measures; three agreeing counting pops re-measure
  at once; clock loss is loss.
- A re-measure whose clock moved by more than 1/512 since the PHY lock, still inside the tracking
  window (1/64), locks the PHY again first, and level 2 of the link watch locks on a count taken
  then: the VCO band and the window are chosen for one clock. The picture is
  black in both cases anyway. A glitch that returns on the held timing keeps its lock.
- More than 6 glitches per minute set a "source unstable" flag (export only, never a PHY action).
- The hardware over-range watchdog stays armed. Values: `spec/video/rx_timing.tsv`.

## cdr-learning: on-the-fly CDR and equaliser learning

- When: only at a link-up whose first 1 s window is BAD, and as part of the level-2 re-tune. Never
  for a glitch and never with the picture shown; the display is parked first. A clean or marginal
  link-up costs no search, so a normal mode change keeps its short black time.
- Grid: two knobs, three values each. Analog-CDR path: charge-pump current x equaliser start.
  CMU path: proportional gain x equaliser start. Values: `spec/chip/rl6492/learn_grid.tsv`.
- Each point is applied by one re-trigger routine (the same one level 2 and the LAB sweep use),
  then a settle time and a score window of 200 ms. The search has a time bound, then loss.
- Score: weighted bit errors per second, proxy fraction and lock anomalies. The PHY lane counts
  are not scored: they read a steady rate on a clean picture whatever the knobs are,
  which made every point look alike or worse. The
  pick is the centre of the largest connected region of good points, not the single best point.
- Cache: key = source id (hash of infoframe bytes and timing) + band row + CDR path; 8 RAM entries,
  least recently used out. A cached entry is tried first. It is dropped, and the next lock
  runs on the default cell, when the measure of its link fails before a picture was shown or the
  picture glitches before the first window has passed; also after two level-2 re-tunes in 10 min
  (`drop_retunes`). A search during a short disturbance can pick a cell that locks but decodes no
  steady frame: at 210 MHz the three cells with the high charge pump failed in 12 of 12 locks, the
  six others in 0 of 24. Such a pick made every later lock fail.
- Values: `spec/video/learn_limits.tsv`. A bench sweep may replace the knobs, grid and window.

## readapt-timing: when re-adaptation may run

The design asks for re-adaptation before the picture breaks, with three limits. The K-offset re-run
happens only in level 2, because it needs lane resets and blacks the picture. Level 1 (equaliser and
DFE only, picture shown) runs on a MARGINAL class, because a forced run on the bench left the
picture and the link untouched. A clean link never reaches MARGINAL, so
nothing is re-adapted there. A glitch closes an open adaptation window at once. Whether level 1 repairs a weak link is not measured: no bench source is
weak enough. The switch is `level1_enable` in `spec/video/lq_limits.tsv`.

## lab-sweep: debug-slave commands for the CDR sweep

The bench sweep that sets the learning knobs runs on Silma's own debug slave, in LAB builds only;
DEBUG and release builds are unchanged.
- `C5 35 lo v`: write one page-1D register through a LAB write table
  (`spec/chip/rl6492/debug/video/lab_write_cdr.tsv`); `C5 36 lo v` the same for its page-02 row (the decoder
  error-correction level). The receiver service does it in main context against a fresh
  read; bits outside the row's mask must stay unchanged, else the write is refused. Only while
  armed.
- `C5 33 s`: arm the sweep for s seconds, with a firmware dead-man: no renewal in time means disarm
  and re-search. The display stays parked while armed.
- `C5 34 k`: re-trigger the CDR with the written knobs (the same routine as the learning).
- `C5 37`: fixed canary reads. `C5 38 n`: learning off (cache emptied) or back on.
- `C5 30`: restore everything with a full PHY set. While armed the firmware does not read the PHY
  error counters, so the host is the only reader. Built codes: `spec/debug_cmds.tsv`.

## hdmi14-receiver: a pure HDMI 1.4 receiver for now

The chip's HDMI input is rated for HDMI 1.4 clocks, so Silma runs it as an HDMI 1.4 receiver.
- Scrambling is off, the SCDC slave is off, and the EDID is an HDMI 1.4 EDID: no HF-VSDB and no
  SCDC_Present bit, so a compliant source never asks for HDMI 2.0 features.
- The HDMI 2.0 function bit (receiver register 0x0200 bit 0) is written 0, with the other HDMI 2.0
  controls. A LAB run compares the values 00 and 01 first; if 0 shows any difference, the fallback
  is 1 with scrambling detect still off.
- HDCP 1.4 runs as `design:hdcp` says; HDCP 2.x stays off.
A later receiver policy may widen this. EDID content: `spec/edid_m0.md` and
`spec/edid.tsv`; receiver writes: `spec/chip/rl6492/seq/rx_mac_init.tsv`.

## hdcp: HDCP 1.4 receiver with the board's own keys

M5a (run-time key load). The receiver block does the whole protocol in hardware
(`spec/hdcp/README.md` H1-H15); Silma loads the board's key block and arms the block.
- **Where**: the sector is a board fact (`keys of the board` in `hw/boards/pcb800869.conf`), the block's place and lengths in it
  stand in `spec/hdcp/block.tsv`; `tools/gen_flash.py` makes `build/board/pcb800869/hdcp_cfg.h` from both. Migration to a fixed Silma key slot and an installer that finds
  other boards' blocks are later user decisions, not part of M5a.
- **How**: after every receiver init (the init writes the HDCP enables 0), `hdcp_rx_load()` counts
  the ones of the 5 KSV bytes through the flash read port; with exactly 20 it opens the download
  port, streams the 320 key bytes and the 5 KSV bytes from the flash port straight into the
  receiver ports (one register read and one write per byte, no buffer), writes Bcaps 0x81 (HDMI,
  fast re-authentication, no repeater), closes the port and enables the Aksv interrupt. A KSV that
  fails leaves HDCP off: "not available", the picture path unchanged.
- **Interrupt**: the INT0 handler acknowledges the Aksv flag and sets key ready (direct registers,
  no port), counts it and leaves EX0 off as for every INT0 source; the receiver service re-arms.
  EX0 stays off from a detector interrupt through the PHY lock and in the storm guard, so the
  service also answers a pending Aksv at every event (`hdcp_rx_aksv()`, a few ms apart, counted in
  `hdcp_st.late`), inside the source's 100 ms before R0'. The key stream runs with EA = 0, so no
  handler pushes a key byte onto the stack. Input loss clears key ready; a re-authentication on
  the same link sets it again without a clear, as the reference does; each new Aksv then gets its
  own R0'.
- **Status only**: the export block `hdcp_st` says available / not available, the number of loads,
  the last authentication status bits and whether the frame counter moved (encryption); the
  kernel counter `k_hdcp_aksv` counts the Aksv interrupts. Never a KSV, An, Aksv, Ri or key byte,
  in no build. The debug command code reserved for HDCP (C5 44) stays unused: the status is read
  by its map address.
- **Gates**: `gate_hdcpguard.py` refuses an image byte in the key range, a packed 1 MB image whose key
  range is not erased (pack blanks it in a base image), any copy of the public facsimile test keys
  in an image or a tracked file, untagged HDCP test data, a flash port byte that goes anywhere but
  the HDCP ports or registers (assembly check), and another reader of the flash port. The key
  loader is the only writer of the flash port and the download port (never-write R1.FLASH,
  M1B.HDCP.*). Silma's host test uses a synthetic block; emu2 uses only the public facsimile keys
  of the standard, injected into the emulated flash.

## hr-block: debug status blocks HR and HR2

Two export-only status blocks in XDATA let a host read the receiver and display state over the
debug slave. The firmware never takes a decision from them. Poke scratch shrank to DB40-DFFF.
- HR at DA00-DAFF: states, counts, measured timing, DPLL and frame-sync data, CRC copies,
  timestamps and PHY readbacks. Sub-ranges the spec cites: 50-6F the plan fields
  (`spec/video/hr_disp.tsv`), D0-DF the link-quality detail (`spec/video/hr_lq.tsv`), F4-FF the
  export copy of the LAB sweep write request and result (`spec/video/hr_lab.tsv`).
- HR2 at DB00-DB3F: glitch counts and black times, link class and proxy detail, the learning
  export, the counts read during a suspension and the source's word on variable refresh
  (`spec/video/hr2.tsv`).
The spec rows decide which builds carry each block.

## display-path: the display service and its states

A display service owns the path from capture to the panel stream. Its states: the boot free run;
plan (mode policy on the measured timing, or out of range); set-up (park, capture, scaler, FIFO,
frame-sync delay, display totals, DPLL in place, with the eDP stream told at once); stream (wait for
the panel's answer, then frame sync); tune (frame sync on; once per plan the DPLL fine tune by
region counts, below: the counts start, two frames later they are read and
the trim is written; then clean frames are waited for (both waits: design:events "Frame waits"); a fast-path or glitch return runs no
counts); active (arm the
watchdogs, release the background); hold (loss: free run at the last display clock); glitch and
quiet parks; out of range. The receiver and display services talk only through events.
See `docs/disp_states.md`.
- Fine tune (`lib/disp_tune`, `spec/chip/rl6492/seq/dpll_plan.tsv` steps 14-15): one pass reads the input and
  the display active-region counts of the same frames (each = measure clocks over its region,
  lines - 1 whole lines + the active width, at its own clock). The clock is right when the count
  ratio equals the display region's share of the target frame over the input region's share of
  the input frame; the target frame is DV total x DH total less 150 display clocks, so the last
  line of frame sync is DH total - 150 (the factory target). N.F moves by that ratio in one
  trim: at 1:1 this is the factory form N.F x D / I with the last-line retarget folded in, and
  it also holds for scaled plans. The plain D / I form misses the last partial line: 18 ppm at
  N30. A correction above 800 ppm, or counts whose ratio is more than 1953 ppm from the plan's,
  is not applied (counts of other units or regions, as in some bench pairs): the
  planned code stays. The counts are `ip/measure` verbs (`spec/chip/rl6492/seq/meas_region.tsv`), the trim is
  `dpll_trim` in `ip/dpll`, the caller is the tune state of `svc_disp`. The math keeps every
  temporary in one XDATA scratch struct: the module uses no internal RAM (design:memory-map).
  The debug HR block shows each tune's result (trim written, counts refused, math refused), the
  steps written and a run count (`spec/video/hr_disp.tsv` fine_*, HR 84-87).
  The V sync delay is not written again after the trim: the first delay is already the factory's
  tuned steady state, and the tuned clock moves the picture start by less than one clock
  (`spec/chip/rl6492/seq/disp_sync_delay.tsv` step 13 note).

## mode-policy: line-buffer mode policy

- Scope: the line-buffer part of the mode policy for any timing and every aspect setting
  (`design:aspect`). OSD texts come later.
- Steps: input gate, requested geometry, the line-buffer band from frame rate and size ratio,
  display V total and V start rules (normal and edge branches of Dt), even sizes, then the DH
  choice (`design:dh-rule`) clamped to the display clock window.
- Panel limits come from the board's panel description (`design:panel-limits`), chip and scaler
  limits from `spec/video/policy_limits.tsv`; no constant in the policy code.
- Integer math only: line rate in Hz (32 bit), frame rate in mHz, display clock in kHz, ratios as
  16.16 fixed point. Host tests compare it with a reference model.
- Cost: the policy divides in its own shift-and-subtract step (quotient and remainder in one pass,
  only as many steps as the quotient has bits), not with the compiler's 32-bit divide (always 32
  steps, the remainder a second call). Measured in the emulator at the first lock of a 2048 x 1536
  at 30 Hz source (Keep aspect, 174 divisions): one decision 68 ms with the library routines (83 %
  of it in them), 26 ms with its own step. The results are the same (host vectors). The step is
  lib/long_div.h, shared with the display plan and the display fine tune (their quotients have
  few bits: the fine tune's ratio digits 4 bits each); its operands are the first bytes of the work
  arena.
- Steps: the host vectors need up to about 500 divisions for one decision, so the search runs in
  steps, one per main-loop pass (`mode_policy_start()`, then `mode_policy_step()` until it ends; the
  display service posts itself EV_DISP_PLAN): a step is the gate and request, one band estimate,
  one line-buffer check of a band edge, the candidates of one height (their height errors once per
  height), or the plan. The steps give the decision of one call (host test). The values stay in the
  work arena from the start to the last step; a sum of them taken after each step finds another
  arena user or decision in between (the step refuses, the caller starts again). N30 first lock:
  14 steps of at most 3.3 ms (docs/event_path.md section 8). After the decision's end the display
  service makes the plan in a pass of its own and the set-up in the next one (each a long event
  alone); the plan is kept in the service (disp.plan), outside the arena.

## aspect: picture size setting (Full, Keep aspect, 1:1, Integer, Zoom)

- One policy for every mode: the setting changes only the requested window of `design:mode-policy`; the band
  search, the grades and the fallback are the same for all modes, so a setting never refuses an input. Values,
  the display-aspect order and the test vectors: `spec/video/aspect.md`.
- The line buffer fixes the vertical size: frame sync ties the vertical scale to the source V total (DV floor,
  line-rate cap, V-blank limit of the panel), so letter box and 1:1 are exact only for tall-blank sources; with a
  standard 16:9 timing Keep aspect falls back to the whole panel (grade reshaped). This is stated to the user (OSD
  status later), not hidden by a different window rule.
- Default Keep aspect: the shipped behaviour since the policy port; Full and the others are a setting.
- Zoom is Keep aspect with the reference model's zoom fallback: where the aspect cannot be kept,
  the reshaped grade goes to the zoom candidate (panel width, sides cropped) instead of the squeezed one. One style
  byte in the grade, no new candidate. With a tall-blank source it is the same exact letter box as Keep aspect.
  Whether Keep aspect itself should fall back to Zoom instead of the squeeze is the user's decision (open); until
  then Keep aspect keeps the reference default (squeeze) and Zoom is its own setting.
- An exact letter box needs the bars inside the source's own V blank (a few lines of line buffer, frame sync): a
  source V total of at least 1553 x lines / window height. Only tall-blank detailed timings in the EDID give it;
  the source classes that read them: `spec/video/aspect.md` "Sources and tall-blank timings".
- A board with a working frame memory has the letter box for every progressive 16:9 and 16:10 timing:
  the picture is read faster than it is written, one display frame for each input frame. `spec/video/aspect.md` "Out of the
  frame memory".
- Display aspect: AVI picture aspect first, then SD and low-resolution 4:3, else square pixels. Active format and
  bar data come later as a capture crop.
- Integer: the vertical factor is whole, the width follows the display aspect (Integer) or a whole horizontal
  factor (Integer square). The scaler keeps its smooth filter: a sharp (nearest) filter needs its own coefficient
  tables and initial phases, a later step of the retro work.
- Integer is in the shipped image, behind a build flag that a tight image can turn off (then the
  Integer ids plan as Keep aspect). Code bank 4 holds the policy and the OSD tile pool; the integer request and grade
  did not fit beside the pool, so lib/video_timing moved on to code bank 5 (run there on the bench before, bl-148c).
- 1:1 rounds an odd captured size to the nearest even size (half to even) as the reference model does (a
  one-pixel scale), so the host vectors stay the reference's decisions without exceptions.
- Proof beyond the grid: a sweep of 3936 synthetic progressive inputs (320/256/720/1024 wide, 180 to 790 lines,
  V blanks of 5 to 110 lines, 60 Hz, six settings) against the reference. Keep aspect differs from the reference
  on no input where the policy before the aspect work did not; Zoom gives Keep aspect's results; the
  rest are same-grade choices (1 kHz of display clock, a pixel pair of width, a near-equal error), and Integer
  square of very wide sources (four times wider than tall) can pick another last-grade window. Two fixed-point
  points came out of it and stay: a cut aspect-kept width rounds half up (the reference rounds the true value), and
  a zoom capture width is graded in 1/16 px (a whole-pixel width added up to a pixel column of crop and pushed a
  2 % crop over the limit); a zoom of the same window ties with the earlier candidate within 4 error units.
- A change of the AVI picture aspect also closes the hold fast path; a plan that failed under one setting is tried
  again when the setting changes (the locked input sends no new timing).
- A setting change re-plans from the held input timing through the stream-update path of `design:loss-return`
  (DPLL in place, stream, no link training, receiver untouched): black for one set-up, backlight on. A change
  while a set-up runs takes effect when that set-up would show its picture (it plans again there); a change in a
  glitch or a quiet input takes effect when the picture returns.
- The bars are the background area of the display timing generator (background window = panel, active window =
  the plan's window), in the background colour (black); no register beyond the existing display-timing rows.

## range: input RGB quantization range and its expansion

- A source sends RGB in full range (0-255) or limited range (16-235, CTA-861). Shown as is, limited range looks washed
  out (black is grey 16, white is 235). The setting (`spec/colour/range.tsv`): Auto (default), Limited, Full.
- Auto follows the source: the AVI InfoFrame Q1:Q0 field when it says limited or full, else the default of the video
  format: VIC 0 (an IT timing) and VIC 1 (640x480) full, every other VIC limited. A DVI input is full, and so is an HDMI input that sends
  no AVI InfoFrame within 130 ms (no video code named counts as an IT timing; such sources are simple converters
  and FPGA boards with full-range RGB; the setting Limited is for the others): RGB, every pixel once, no picture aspect, the
  depth by its own packet. An AVI that comes later has the format verified again before the picture is shown, and counts as
  any changed one under a shown picture. A DP
  input follows the range bit of its stream attributes (MISC0 bit 3, `in_dp_fmt()`). Silma's EDID has
  a video capability block that says so (QS = 1, `spec/edid_m0.md`): without it a source may not send a non-zero Q
  (CTA-861), and one that sends full range at 1080p could not tell. A Q of 0 still means "by the VIC". A new Q or VIC that means the other range is a format glitch (`design:glitch`), so it is published.
- The expansion runs in the colour space conversion block of the display domain with the identity matrix plus one
  offset and one gain per channel (`ip/colour/csc.c`): out = (in - 16 + bias) x 255 / 219 in 12-bit steps, clamped.
  The bias (half an 8-bit step before the gain) makes the eight high bits the panel takes round to nearest: all 256
  levels equal round((v - 16) x 255 / 219) except six exact half-way ties (computed; `OF-RANGE-OUTBITS`).
- Bench proof (bench harness run 20261216T161639-silma_range_proof-hw, `C5 4A 01` on the Pi's grey50, hramp_rgb with
  all 256 levels, and fbpatA): the D CRC matches the computed 12-bit results in all 48 bits. The high half is the CRC
  of the eight high bits of each 12-bit result, the low half the same CRC of the four low bits (in the high nibble of
  each component byte). This proves the 8-bit input entering as v x 16, the offset and gain layout, and the rounding.
  It does not prove how the eDP output takes the 12 bits (`OF-RANGE-OUTBITS`).
- svc_disp writes it at every show (`disp_show` -> `svc/svc_disp_pic.c`) and in the next vertical blank when the setting
  changes while the picture shows, each time with the display double buffer off (the control byte is double-buffered).
  The RTD2556T does not take the byte before the buffer is on again right after it: the picture kept the conversion of
  the show before, so a source in limited range came up as full range and the next full one as limited.
  `disp_show` therefore ends with the ready bit. The block
  stays off (reset state) for a full-range input without a Sharpness step, so a full-range picture is bit-identical
  to before. A Sharpness step uses the same block for its inverse matrix; `colour_csc_set()` writes both jobs.
- A YCbCr input uses the same block with a real matrix (`design:ycc`). The setting is `input_range` of the settings store (saved like any value), the row RGB range of the menu page Source, and the debug command `C5 4A` sets
  the live value.

## ycc: YCbCr input and its matrix

- `struct svc_in_timing.fmt` says what a pixel of the input means: limited range, YCbCr with one of three matrices
  (BT.601, BT.709, BT.2020), 4:2:2. Its bits are those of `colour_csc_set()`, so `svc_disp_pic.c` hands them on.
- The HDMI receiver fills it from the AVI InfoFrame: Y1:Y0 the format, C1:C0 and EC2:EC0 the matrix, YQ1:YQ0 the range
  (limited unless it says full). Without a colorimetry the lines of the picture decide: up to 576 BT.601, above it BT.709
  (CTA-861). Another value in any of these is a format glitch (`design:glitch`). 4:2:0 and the reserved code are refused
  (`E_FMT_CS`); deep colour is `design:hdmi-deep`. A 4:2:2 source sends 12 bits in the same 24 without a depth code.
- The DP receiver fills it from the stream attributes (`in_dp_fmt()`): MISC0 bits 2:1 the format, bit 4 the matrix
  (BT.709, else BT.601), bit 3 the range of RGB. YCbCr is limited with bit 3 and without it: there the bit tells ITU-R from
  xvYCC, which codes the same range. BT.2020 has no code in them.
- The receiver puts Cr, Y, Cb on the lanes of R, G, B. That is the order the display side block takes and the one the
  RGB to YCbCr block makes for a Sharpness step, so with a YCbCr input that first block stays off and Sharpness
  finds luma on its lane.
- The matrices are computed (`spec/colour/ycc.tsv`): 13 fraction bits, the limited ones with 255 / 219 and 255 / 224 in the
  coefficients. The black level of a limited input is in the offset, not in the block's own luma shift: offsets,
  gains and matrix act at once, the control byte waits in the double buffer, and one place less has to agree. White
  235 gives 4080 = 255 x 16 and black 16 gives 0, both exact.
- The setting Input range overrides the range as for RGB; a change rewrites the matrix with the offsets in one blank.
- 4:2:2: a block before the line buffer makes up Cb and Cr of every second pixel (P31.40); it is written only when the
  input changes. Cb and Cr both belong to the first pixel of a pair; the second gets the mean with the next pair,
  computed on 12 bits, and 8 bits of each go on.
  The HDMI word has the low bits of C on B; the DP receiver gives the whole C on R and B, and the same setting is right.
- The receiver's porch colour is black in YCbCr (`hdmirx_mac_porch_ycc()`, `strm_timing()`), which RGB black is not (it is
  green).
- The EDID of the HDMI input declares YCbCr 4:4:4, 4:2:2 and BT.2020 YCbCr only with the setting HDR = On.
  Every HDMI source has to send RGB, so without the declaration none is lost, and one that sends YCbCr anyway is shown. With it
  some sources change over by themselves: the Linux driver amdgpu takes YCbCr 4:4:4 whenever the EDID has it. At 8 bits
  that keeps 16.5 % of the RGB colours apart in limited range, 24.7 % in full range (computed over all of them, BT.709),
  and 4:2:2 halves the colour detail too. HDR = On is for players and consoles, and BT.2020 often comes as YCbCr there:
  its matrix and the HDR chain together give the computed picture.
- Pro, every matrix and range in 4:4:4, two of them in 4:2:2, all 48 bits of the display CRC.
  The source sent 8 bits in the same 24 as RGB; no real YCbCr source (a console, a player) has been tried.
- Proof over DP, 4:4:4 and 4:2:2 at 8, 10 and 12 bits, from a laptop's RGB symbols with only the
  format bits changed. One size, 1280x720 as 4:2:2, was steady but not the computed
  picture (OF-DP-10). No source that sends YCbCr itself has been tried; the USB-C EDID offers RGB only.

## dither: the D-domain dither on for a shown picture

- The display path works with 12 bits per channel; the panel takes 8. The D-domain dither (the last stage before the
  panel, `ip/colour/dither.c`) turns the bits below the eight into a pattern that changes over space and frames, so a
  smooth gradient shows no bands. The factory firmware runs it for every picture (temporal mode, P00.6A = 0x30), so
  Silma does too by default: the setting (`spec/colour/dither.tsv`) is On (default) or Off.
- At every show svc_disp loads the dither, sequence and temporal tables and the port registers
  (`spec/colour/dither_tables.tsv`, generated into `ip/colour/dither_tables.c` by `tools/gen_dither.py`: the values
  and the order reference build uses; how the block reads them: `spec/colour/dither.tsv`) and turns the dither on. Loading at
  every show costs 242 register writes and needs no fact about what keeps the tables. The display free run (boot) keeps it off,
  so the background before the first picture is not dithered.
- With the dither on, the display CRC (taken after the dither) changes from frame to frame. Every proof that judges
  the display CRC turns it off first: the debug command `C5 4B 01` turns it off at once in any state (and keeps it off
  at the next shows), `C5 4B 00` turns it on again. A release image has no such command: a release proof of the
  display CRC needs the dither-aware check or an image without the dither (the bench harness caps `ddither`).

## refusal-facts: what a refused input was and the range the image takes

- Receiver policy (BL-126): the receiver locks and measures any signal it can;
  the mode policy decides what is shown; an input it refuses gets a clear "not supported" message,
  never black without a word. The message names the measured value that is out of range and the
  range the image takes, not only a reason code.
- Every refusal of `mode_policy_decide()` therefore fills four fields next to the reason: a unit
  (`POLICY_UNIT_*`: line rate in Hz, frame rate in mHz, input pixels, input lines, or none), the
  measured value in that unit, and the lowest and highest value the image takes (0 = no limit on
  that side). Counter and capture limits give the chip's limit; a frame rate outside the panel's
  window gives the nominal tier's floor and the full-height top (the widest window any tier
  allows), so the text the user sees is the range the firmware really uses.
- The band reason (no window height fits) gives the same frame-rate range, but its measured value
  can lie inside it: the message then says the timing does not fit, not that the rate is out of
  range. Every other reason's value lies outside its range (host test).
- A line rate is cut down to whole Hz, as the gate compares it, so a shown value never equals the
  floor it failed.
- A plan found sets the unit to none and the three values to 0.
- The fields are data for the OSD signal card and the debug block (`design:hr-block`); the words
  of the message belong to the OSD. The signal facts themselves (size, rates, colour, VIC) stay
  where the receiver publishes them.
- The DP input (`design:input-verbs`) describes its stream itself (the attributes the source
  sends). A description the receiver refuses gives a reason of the same list: `stream` when the
  description is inconsistent (a size 0, a start past its total, a reserved format, a link
  setting outside DP 1.2; unit none: no range of the image applies), `link_bw` when the stream
  needs more than the trained link carries: the pixel clock from M / N in kHz and, as the upper
  limit, the highest clock that link carries at the stream's bits per pixel (always below the
  value; when M / N gives no clock at all, unit none and both 0). An accepted description goes
  to the display service, which asks the mode policy in steps as for an HDMI input's measure,
  with its own refusal facts.

## refusal-card: the card a refused input shows

- A new lock or mode change that the mode policy refuses shows the refused card: `Input` and
  `Unsupported`, the measured size and refresh, and the range the image takes. It takes the signal
  card's place: the display service posts it where a shown picture would post the signal card, once
  per new timing, never for a re-decision of the same timing. Same rules as the signal card: setting
  "Notifications" On, at the quick card place for the card time, never over a shown menu page. With
  the backlight off nobody would see it, so it waits: the display service looks for the lit
  backlight every 100 ms while the refused input is there. So a refused input at boot
  (after the boot hold, `design:boot-hold`) and one that wakes the panel from power saving, over
  HDMI or DP, show the card too (before: none). On the
  board over HDMI; over DP the wait is proven by host tests only.
- An HDMI input that comes to no measure (RXS_OOR: pixel format, colour depth, a TMDS rate without a
  band row) shows the same card: no size and no rate (dashes), and `Timing` with a dash. The
  receiver service asks for it once the backlight is on (`spec/power/power.md` P4b).
- The range row reads `Refresh  23.00 - 75.00 OK`: its label names what was refused, its value is
  the lowest and the highest value the image takes (`design:refusal-facts`). The label follows the
  unit of the facts: `Refresh` (Hz), `H frequency` (kHz), `Resolution` (pixels or lines), and
  `H / V total` for the two counter limits, whose values are totals and not the size above. The
  measured value of a counter or line-rate refusal is not on the card; the HR block has it.
- The band reason, an interlaced input and any refusal without a unit show `Timing` and a dash: the
  measured value can lie inside the range, so a range would read as a contradiction.
- A rate is rounded half up to two decimals like the measured refresh, so an input at a limit and
  the limit show the same digits. No upper limit leaves nothing after the `-`; no lower limit is 0.
- An input its own receiver refuses (the DP receiver: a line too long, a link too slow) shows the same card in
  DP builds; a refusal in pixel clock has no label on it and shows `Timing` and a dash (`spec/dp/README.md`
  "Input select").
- the card is a page of its own, not more forms of the no signal line, which would need
  rows that hide. Its labels are words the info pages have already, so the only new tiles are
  `Timing`, `-` and `OK`. The word is "Unsupported", not "Not supported", for the tile pool too.

## hdmi-deep: 10 and 12 bits per component at the HDMI input

- A deep colour source sends 10 / 8 or 12 / 8 TMDS characters for a pixel, so the TMDS clock is no longer the pixel
  clock. The receiver unpacks the stream on a path of its own and hands it on with a pixel clock the firmware makes from
  the TMDS clock, by the generator a DP stream has (`spec/chip/rl6492/seq/rx_deep.tsv`). The ratio is exact, so
  nothing tracks: the PLL numbers come from `lib/deep_clk.c`.
- After the packets say 10 or 12 bits the verify starts the clock (`RXV_DEEP`), one PLL step a service tick, then looks at
  the phase error flag. Only then the video path goes on and the measure starts. A clock that never fits is refused like a
  depth Silma does not take (`E_FMT_DEPTH`), and not tried again until the link is lost. 16 bits stay refused, and
  so does a depth code beside 4:2:2, which has none.
- The depth code comes later than the AVI InfoFrame, after a source loss by more than 100 ms. An
  8-bit source may send none at all, so a fixed wait would cost every one of them its length and still not be enough.
  the first look decides, and every look of the measure and of the locked state reads the code again. Another
  depth has the packets verified anew on the locked link: before a picture is shown nobody sees it, with one shown it is black
  as at any new format. The detection is not restarted for it, which might take the code away again.
- A source that ends deep colour may send no code any more (a PC sends 0 at 8 bits), and its clock can stay:
  1080p48 with 10 bits and 1080p60 with 8 both have 148.5 MHz. So the code gone for `RX_CODE_GONE_MS` (200 ms, longer than the
  four fields after which a sink has to leave deep colour) ends the depth too; for less the picture stays.
- An image without the path looks for the code in the same places and refuses the depth (`E_FMT_DEPTH`) when it comes late or
  on the running clock. Before BL-705 such a source gave a picture of too many pixels a line.
- The H sync made from DE starts 9 TMDS clocks after the last pixel: 9, 7.2 and 6 pixels at 8, 10 and 12 bits. The measured
  active start (71, 72 and 73 of a blank of 80) is the one the capture needs at every depth; no depth has a rule of its own.
  A sweep of capture start and delay on the board says so.
- 10 and 12 bits of one mode have the same totals and another start, so with deep colour the
  display's fast return compares the start too (`SVC_IN_DEPTH_SAME()`); without, 10 bits after 12 kept the capture of 12.
- Everything that took the TMDS clock for the pixel clock asks `RX_PIXEL()`: the published pixel clock, the
  measure clock's range and the glitch votes. The band row, the lane counters and the tracking window stay on the TMDS clock.
- The maker's driver for another chip resets the lane clock recovery for 10 ms after this PLL is set and waits 50 ms more, against
  wrongly found modes (`PUB:bpi-w2/hdmiHdmi.c@6e6aefc3`). not here. In 59 entries into 10 and 12 bits no timing was wrong,
  and a wrong one would not stay: three equal measures are asked for, then the on-line watch goes on.
- The line buffer keeps ten bits a component, as for a deeper DP stream; the dither takes them to the panel.
- The path is in every image of the RL6492 but LAB (`lib/deep_image.h`). The EDID of the PCB800869 declares 30 and 36 bits, with HDR On
  and Off (`spec/monitors.tsv`): the dither shows ten bits on the 8-bit panel either way. The line buffer keeps
  ten of the twelve; 36 are declared because HDMI asks for them of a display that takes any deep colour (6.2.4). A source
  sends them only where the clock stays under the limit of the HDMI block. A DEBUG image has shown both depths on a board (OF-HDR-DEPTH); the release images and the
  EDID bit are proven in the emulator. A LAB image serves the same EDID and refuses the depth: it is for the bench only.
- A DP image shares the generator between its two inputs, and the HDMI receiver verifies a source while a DP picture
  runs. So the input that has the receive path has the generator: the deep clock starts only on a path of the HDMI
  input's and waits at the packets until then, a stream is not set up on it. The generator's input (TMDS or link clock)
  tells whose clock runs: each input powers down only its own, and a stream that finds the other's starts from its
  attributes again. A deep picture whose path was away is verified anew.
- Both inputs load and calibrate the PLL by the same steps (`ip/dp_rx/sclk_pll.c`) and take the charge pump from one line
  with a gain table each (`lib/sclk_pll.c`).

## input-verbs: one verb set for every input kind

- BOARD_SPEC section 11 (design repository): one set of input verbs and codes (`ip/in/in.h`), so
  the receiver policy treats every input kind alike: one status scale (none, clock, locked,
  video), the pixel facts (colour, depth, interlace), the measure source, an error code and the
  policy's input or the input's own refusal.
- Each kind implements the verbs in its own block as `in_<kind>_<verb>()`; a service that serves
  several kinds in one image picks the kind from the board's port list, with no function pointers.
- The DP input (`ip/dp_rx/in_dp.c`, DP builds) is the first kind behind the verbs. The HDMI
  receiver moves behind them with the input service split (first DP picture, M4 beta-1), so the
  HDMI images stay byte for byte as they are until then. The analog input (`ip/vga/in_vga.c`, images for the
  emulator only, `spec/vga/README.md`) is the second.
- Pixel formats: the DP input takes RGB, YCbCr 4:4:4 and 4:2:2 at 6, 8, 10, 12 and 16 bits per
  component; the receiver hands the scaler the high bits of a component in the same place at every
  depth. One component alone gives the HDMI receiver's code (`E_FMT_CS`) with the facts as sent.
  YCbCr goes through the conversion of the HDMI input (`design:ycc`). The line buffer keeps eight bits a component of an 8-bit source and
  ten of a deeper one; the dither brings the two more to the 8-bit panel. At 30
  bits a pixel the buffer holds a fifth fewer pixels.
- The delay of a height scale-up: the display starts 2.6 input lines after the capture, at both depths. Later
  the line buffer overflows, earlier it runs dry, and both are black. The display total is a whole number of
  lines, so over a frame the display gets up to half a line ahead of the input or falls behind it. Both ends of
  the room move with that, and the delay by 0.7 of it: 2.28 to 2.91 lines. One fixed number did not fit all
  inputs of 1920 pixels a line: 2.46 was too short for one, 2.56 too long for another.
- The EDID of the USB-C input names ten bits (EDID 1.4, `spec/edid_m0.md`); the HDMI
  input's names ten with HDR On (`design:hdmi-deep`).
- The DP service decides each new description once (the record's change count) and keeps the
  verdict for the debug port; the display path takes it with the input service split.

## pd-sink: USB-C power delivery sink and DP Alt Mode answers

- The USB-C video input is a power delivery sink and an upstream-facing port only (`lib/pd.c`,
  own code from the USB Power Delivery 3.0 and DisplayPort Alt Mode 1.0b standards). The monitor
  has its own supply: it asks for the first source object (safe 5 V) at the board's current, and
  says so in its request (no USB suspend) and its sink capabilities (unconstrained power).
- It answers; it does not ask: no discovery of its own, no Get_Sink_Cap / Get_Source_Cap of its
  own, no role swaps (Reject). The laptop drives the discovery, Enter Mode, DP Status Update and
  DP Configure; the port answers each at once. The reference build asks the laptop for its sink
  capabilities after the contract, gets a Reject from a source-only laptop and restarts with a soft
  reset (emulator run with a scripted laptop): about 110 ms more before HPD.
- HPD to the laptop is the DP input's word (`svc_dp` reports the level it wants the source to
  see). The module tells it with Attention, the board's hold time (135 ms) after DP Configure at the
  earliest; until then every DP Status answer says low, also when the receiver is ready. The factory
  firmware does the same, and no lane carries DP before DP Configure. Going back to USB or leaving
  the mode counts as low, so a new DP Configure brings a new Attention.
- DP Configure is taken with the signalling field 1 (DP) or 0. Linux from 6.7 on sends 0 where its
  kernel runs the port itself, and gives DP up after a NAK. The factory firmware takes any value;
  2 and up ask for signalling rates this input does not have, so they get NAK.
  The pin assignment is read from bits 15:8, and from bits 23:16 when those are 0: sources of the
  first DP Alt Mode text put it there (the factory firmware refuses them; no such source was tried).
- Revision: the board description names the highest one (2.0, as both reference firmwares answer a
  3.0 laptop); the module speaks 3.0 when the row says so. At 2.0 the structured VDM version is 1.0
  and what the sink does not take gets Reject. A 3.0 source has to lower itself.
- A message of the source that comes first displaces ours: the block reports it as discarded or as
  a conflict (both seen with a laptop). That is no failure: the source's message is served and no reset starts. An
  Attention, a structured VDM answer and a Request go out again after it, other answers are
  dropped (the source asks again when it needs them). The factory firmware repeats its Attention
  but not its answer; Silma repeats both, because Linux gives DP up when an
  answer takes longer than 30 ms and does not ask again. Displaced four times in a row counts as
  a failure (Soft_Reset). Before, every displaced message cost a Soft_Reset, and the source's
  message stayed without an answer.
- An answer leaves about 10 ms after the question at the latest (emulator: longest 8.9 ms in the
  DEBUG image, 10.3 ms in the release image, through boot, attach, link training, a new picture,
  input changes and a walk through the menu). Two rules keep it
  there: the receiver policy runs in the display path only, in steps, and no settings sector is
  erased while USB PD messages go (`typec_talks()`, `spec/settings/README.md` SL.ERASE), because
  the core stands still for the erase. An erase that began in a quiet port can still hold up the
  first message after it, once in 63 saves at most.
- After a hard reset the port waits for VBUS to go and come back, 3 s at most, as before. A source
  that keeps VBUS on sends its capabilities again after that, and the block acknowledges them by
  itself: the wait ends with them and they get their Request. Left without it, such a source sent
  two more hard resets and gave power delivery up, and the picture never came back (emulator; no
  such source was on the bench). The factory firmware stays silent there.
- After a hard reset by the laptop itself the picture comes back by itself when the laptop's output
  goes off at the detach, as a desktop should do it (imitated on the bench, no desktop was run). A
  program that keeps its output on through the detach keeps the laptop's USB-C port out of DP Alt
  Mode: the laptop's display driver looks at the connector for about 7 s more and then lists no
  monitor, though the board tells it everything again (the messages:
  ). A restart of the board under such a program ends the same way.
  Once the output is off, one new HPD pulse brings the monitor back: select
  HDMI and then USB-C. The board sends no such pulse by itself: it does nothing while the
  output is on, and the board cannot see when it goes off. A laptop that sleeps needs none: told HPD
  high by a restarted board, it slept on and listed the monitor when it woke.
  A pulse did not wake it either, unless its own USB-C controller may wake it; then it wakes by
  itself within 15 s and the effect of a pulse cannot be told.
- At a hard reset the block's two state machines start over, so that a retry of a message from
  before does not reach a source that has started again. No fault came from such a retry in the
  emulator; the factory firmware stops the transmitter there too.
- The protocol module is pure (messages as numbers, the caller's millisecond clock); the USB-C
  driver owns the wire byte order, the PHY FIFOs, CRC acknowledgment and the hard reset signalling.
- Identity: product type Alternate Mode Adapter with modal operation, no USB device, the vendor id
  of the board description (0 = none assigned) and its adapter object (0x09 as both reference
  firmwares: the first try with a laptop changes as little as it can against the answer that is
  known to work; its USB 3 speed is not true for this board). Differences that stay, each because
  the standard or the board asks for it: no chip maker's vendor id (it is assigned to somebody
  else), no "USB device" and "USB communication" (no USB behind the port), pin assignment D
  offered but not preferred (two DP lanes for docks; no USB 3 path behind the other two pairs), 500 mA. Whether laptops take that is open (OF-PD-1).

## panel-limits: the panel's limits are the panel's description

- Receiver policy: what the image shows is limited by the board and the
  panel it is built for, at build time. The limits that belong to the panel are lines of the
  panel's file `hw/panels/<panel>.conf`; `spec/video/panel_limits.tsv` names each of them. The code
  reads them from the panel's block in the image (design:panel-block); `make consts` writes the same numbers as
  `panel_policy.h` (`PANEL_POLICY_*`) for the EDID and the host tests. They are the display clock window, the line-rate
  cap, the longest input blank, the frame-rate floor and the display H total range of each
  confidence tier, the shortest display H total, the shortest display V totals (full height and
  window), the shortest display V front porch, the typical clock the DH rule aims at and the DH
  rounding step.
- What belongs to the chip or to the policy itself stays in `spec/video/policy_limits.tsv`: the
  measure and capture counters, the wide measure path, Dt and the scale-factor limits, the tier
  and decision ids, the grade and crop rules.
- A board file names no panel. An image is built for a pair, a board and a panel
  (`tools/target.py`): `make PANEL=`, or the panel of the board's first line in `hw/tested.conf`.
  The files made for a board and its own panel are in `build/board/<board>/` (`tools/board_files.py`). Those of another pair
  have a folder of their own (`tools/gen_pair.py`), which comes first on the include path, so
  the image has the data of that panel and of no other. One image per pair: no panel switch at run time.
- A mix is refused. Files generated for one panel are stale for another (the `--check` of each
  generator). Another panel than the board's own builds in a folder of its own
  (`build/<board>-<panel>`), so objects of two panels never meet. `manifest.json`, the image
  header and the update package carry the number of the panel (`spec/panel/panels.tsv`);
  `tools/silma_update.py` refuses a package for another panel, also with `--any-variant`. A panel
  file without a row there has the number 15, which says nothing about which panel it is: such a
  package needs `--own-panel`. The updater in the image does not look at the panel:
  that refusal is the host tool's alone.
- The EDID gate (`design:edid-caps`) and the policy host test run the policy built with the same
  pair's panel, so every listed format is checked against the limits that image uses.
- A new panel brings its own file with every line of `[limits]`. `[seen working]` is only for what
  was seen working on that panel; `[limits preferred]` holds limits that are tried first without
  that proof. A file without either has the numbers of `[limits]` in every tier.

## edid-caps: the EDID lists only what the image shows

- The receiver locks and measures any signal it can; the mode policy decides what is shown; the
  EDID offers a source only formats the policy of the same image shows. A source that picks a
  listed format must never get a refusal or a wrong picture.
- Gate: the host test `tests/host/test_edid_caps.c` sends every VIC and every detailed timing of
  the generated EDID through the policy with the panel profile's geometry, for each aspect setting
  and for the 1000/1001 rate of the CTA 59.94 Hz families. A VIC needs a row in
  `spec/video/cta_vics.tsv` (CTA-861 timings as seen on the wire).
- The established and standard timings name VESA DMT timings, so each needs its row in
  `spec/video/dmt_timings.tsv` and a plan inside the range limits. A standard timing whose size and
  rate a detailed timing gives is that timing: DMT has no 2048x1536, and a formula timing of that size
  (CVT: about 267 MHz) is over the EDID's own clock limits, so a source has only the detailed one.
- What the panel decides is derived, not typed: the image size, the native detailed timings, the range
  limits (tier 0 of the panel's limits) and the detailed timings' pixel clocks (of two native ones the H total, `design:edid-clocks`) are formulas of the
  board's EDID table (`spec/edid.tsv`) over the panel's profile and limits
  (`design:panel-limits`). `make edid` works them out, writes the byte images and the table the image
  serves; the C generator (`lib/edid_gen.c`) makes the same bytes on the host as a second opinion. A
  moved panel limit changes the bytes, so `spec/edid_m0.md` (it states their SHA-256) is reviewed with
  it, and a listed format the new limits refuse fails the gate. Which formats are listed, their order
  and their blanks stay a choice of the board's table.
- Interlaced formats are refused by the policy unless the image is built with bob deinterlace
  (`design:interlace`, flag `bob` of `spec/video/policy_limits.tsv`); their VICs are listed only in such an image.
- An image that uses a frame memory shows inputs of 70 to 75 Hz too, so only its EDID names them; the test runs a second
  time with that image's bytes and policy (`test_edid_caps_mem`). While the setting `picture_turn` is at 180 degrees they
  are left out (`lib/edid_feat.h` EDID_FEAT_NO_FAST): they would be shown upright. They are left out too once the memory has
  not answered: the receiver service gives one hot-plug pulse and serves the bytes without them. The same run judges
  those bytes too, against the policy without a memory.
- The TMDS limit is the board's own (`spec/monitors.tsv`), a choice and not a measured receiver edge: 260 MHz for the PCB800869, the
  first step above the 255.85 MHz of 2048x1536 at 60 Hz with ten bits a colour (shown at 241.5 and 262.75 MHz); 225 MHz for the RTD2556T board,
  whose receiver has shown nothing above it with ten bits.
- What HDMI 1.4 and CTA-861-F ask of a display is listed rule by rule in `spec/video/hdmi_std.md`; `tests/host/test_edid_feat.c`
  (test_standard()) asks the rules about the EDID of every set of the menu's blocks, for both boards.
- The manufacturer id is `SMF`, for good. It is not a registered id: new three-letter PNP ids are no
  longer issued (since the end of 2024, VESA FAQ), and the image does not use the reserved id "CID"
  with an IEEE number instead.
- The USB-C input serves the same bytes as EDID 1.4 with ten bits a component (`spec/edid_m0.md`,
  "The copy of the USB-C input") and without the HDMI block of the extension.

## edid-clocks: native timings that every computer takes

A computer leaves a timing of an EDID that it cannot or will not send out of its list of modes without a word, and then offers no
full resolution at all. Two such rules are known, and no one timing at 60 Hz suits both:

- **The clock.** Some make only the pixel clocks of a list on their HDMI output (29 clocks with one
  driver). The shortest timing of the panel, 197.27 MHz at 60 Hz, is not on that list.
- **The H blank.** Some leave out a short one (144 pixels are taken, 136 are not). HDMI sets no least blank
  (6.1: any timing is allowed), but the shortest one of the CTA-861 formats is 138, and that is what two packets a line
  need beside the 58 pixels that HDMI 1.4 keeps for the content protection (7.3.3; packets of 32, guard bands of 2 + 2, a control period
  of 12). That the computers' rule comes from there is a guess.

So the resolution is listed twice at 60 Hz:

- The preferred timing has the H blank of the reduced blanking of VESA CVT, 160 pixels: 204.68 MHz. The clock follows from the totals.
- The second one has the next clock of the list above the shortest timing, 198.00 MHz, and the H total that gives the rate with it
  (`lib/edid_gen.h` EDID_H_TOTAL): 2136, a blank of 88, 59.998 Hz. No clock of that list under 241.5 MHz gives 60 Hz with a blank of
  144 or more.
- At 50 Hz one timing suits both: 198.00 MHz with an H total of 2564, a blank of 516, 49.982 Hz.

The V total is the panel's shortest in all three, so none needs more of the line buffer than the others. With 10 bits a colour
the preferred one needs 255.85 MHz, hence the TMDS limit of the PCB800869 (`design:edid-caps`). The second one took the place of the 1680x1050
letterbox: the extension has no room for one more. Both inputs serve these timings: a DP source makes any clock. The older
native timings, with 197.27, 167.00 and 164.39 MHz, are still shown when a source sends them.

The letterbox timing 1920x1200 (189.70 MHz) is on neither computer's list. it stays, a source that leaves it out has the native timing.
For a panel of another size `tools/edid_fit.py` works the clock out from the shortest timing with a blank of 160, or of 80 where the longer one
does not fit the limits.

## interlace: bob deinterlace on the line buffer

- Interlaced HDMI (480i, 576i, 1080i) is a stream of fields. Without a frame store (this board) the
  only deinterlace is bob: every field is captured as a picture of its own (240 / 288 / 540 lines),
  scaled to the full window height, and the second field is moved by half an input line so the
  two fields land on their own lines. Detail is the field's (half the vertical resolution); no
  motion artefacts, no added latency (frame sync stays on). Facts: `spec/video/interlace.md`.
- Weave and motion-adaptive deinterlace need both fields in memory (B4 there: 1 MB for 480i,
  6.2 MB for 1080i at 3 bytes per pixel) and the chip has no deinterlace block: not possible here;
  a board with a frame store would revisit it (priority, not "not needed").
- Detection: the MAC's even / odd toggle latch after a clear (two input V syncs later), with the
  error latch 0; a DE-only stream would use the capture's field latch instead. Every pop of the
  stable measure repeats the check, so one stray latch cannot make a progressive input
  interlaced. The capture's field latch alone is not trusted: it read 1 on progressive 30 Hz.
- The record stays per field (V total = the shorter field, V active = field lines, V rate = field
  rate) and carries the field source (`svc_in.field`: none, MAC, capture); the policy core plans the field like a
  progressive frame and never takes the 1:1 path for it.
- Display: frame sync at the field rate; V scale-up with the video-mode compensation and its
  initial-phase offset, the frame-sync fine tune that starts the two fields half an input line
  apart. The sense of the compensation follows the detection path. The progressive path writes
  exactly what it wrote before the change (also in a bob image); only a field writes the second
  delay, and the field mode going off clears it, so a progressive input after an interlaced one
  keeps nothing of it.
- Build flag: `bob` (`spec/video/policy_limits.tsv`, `POLICY_BOB`) switches the bob plan and
  the six interlaced VICs of the EDID together; default off until a bench run with a real
  interlaced source shows a still picture (no line-step between fields) and Silma >= reference build.
  Without the flag an interlaced stream a source sends anyway (it is not in that EDID) is taken as a
  progressive field and scaled without the offset (emu2 run 2026-12-16: 1080i60 published as
  1920x540); the policy's interlace refusal bites only for an input marked interlaced.
- The receiver looks at the field latches in every image, so that the OSD can name what the source sends
  (`spec/osd/README.md` "Interlaced sources"). Without `bob` only the OSD hears it: every look before the
  timing is published must say interlaced, a look that does not costs no further measure, and the
  display service drops the fact from its copy of the timing (`disp_plan_begin()`), so the picture is
  what it was [a word on a page must not change a picture]. The HDMI MAC's latches are then
  cleared once, before the measure, and gather until its last look: with a clear between the looks
  the measure of a progressive source started anew more often, and the light after a wake came later.
- DisplayPort: the source marks its fields, and the receiver makes the V syncs, so it gives the
  field with the longer blank a V sync a line later and both start at the same line; no field latch
  and no V start rule there. Same flag; without it such a stream is refused by its mark. Fields of
  equal length are shown as they come. Facts: `spec/video/interlace.md` P1 to P5.
- Open: the per-field V start rule (D5), the + 0x40 meaning (B5), the measured width under pixel
  repetition (R3), all for the bench.

## vrr: variable refresh over HDMI

- A VRR source keeps its pixel clock, H total and active size and changes the V total (the V
  blank) from frame to frame. Without a frame memory the display runs in frame sync, one
  display frame per input frame, with the display line rate locked to the input line rate. The
  display timing generator starts each display frame on the input V sync, so a longer input
  frame gives a longer display V blank by itself, frame by frame, up to the watchdog DV total
  (frame-sync total + 64 lines today; past it the watchdog falls back to free run with the
  background; register database, `spec/open_facts.md` OF-VRR-WINDOW). The chip side of VRR is
  therefore the watchdog and free-run DV totals taken from the longest V total of the range
  instead of the present one.
- The limit is the panel: in frame sync the display V blank lasts as long as the input V blank,
  and the panel goes dark when that blank is too long (`verified_vblank_max` of the panel
  description: 1.84 ms shown, 2.67 ms and 2.78 ms black at two very different line rates and
  line counts, with frame sync on and the eDP link trained). The edge is
  a time, not a line count. So the range is f_min = 1 / (active time + blank limit) up to the
  rate of the timing: with the native timing (92.7 kHz, 1536 active lines, 16.6 ms) 54.3-60 Hz at
  tier 0 (53.9 Hz at the 2.0 ms tier 1 limit); at the tier 0 line-rate cap 101.2 kHz
  58.8-65.5 Hz. The ratio of the range ends is about 1.1 whatever the line rate.
- 30 Hz today is not a stretched blank: the display plan of a 30 Hz input halves the display
  line rate (46.35 kHz at the Pi mode, display clock 108.8 MHz, DV total 1545,
  `spec/video/disp_plan.tsv`), so each line is twice as long and the V blank stays 9 lines
  (0.19 ms). The panel takes long frames made of long lines; it does not take a long blank. A
  VRR source cannot use that: its line rate is fixed, and 30 Hz at 92.7 kHz needs a 16.8 ms
  blank. A fixed odd rate (50 Hz, an arcade 53-58 Hz) is a mode of its own and gets its own
  display plan; VRR is for a rate that changes every frame.
- The edge with Silma's own transmitter set-up: the panel reports its receive port in sync up to
  a blank of 2.416 ms and out of sync from 2.438 ms, a time at two line rates.
  Lowest frame rate = 1 / (1536 display lines + blank), at the tier 0
  limit, the tier 1 limit and the edge (the edge itself has no margin, no limit is set from it):

| Display line rate | Active time | 1.84 ms | 2.0 ms | 2.416 ms |
|---|---|---|---|---|
| 46.35 kHz | 33.1 ms | 28.6 Hz | 28.5 Hz | 28.1 Hz |
| 60.0 kHz | 25.6 ms | 36.4 Hz | 36.2 Hz | 35.7 Hz |
| 75.0 kHz | 20.5 ms | 44.8 Hz | 44.5 Hz | 43.7 Hz |
| 84.6 kHz | 18.2 ms | 50.0 Hz | 49.6 Hz | 48.6 Hz |
| 92.7 kHz | 16.6 ms | 54.3 Hz | 53.9 Hz | 52.7 Hz |
| 101.2 kHz | 15.2 ms | 58.8 Hz | 58.2 Hz | 56.8 Hz |

- Open: a look at the glass between 1.84 and 2.4 ms (`spec/open_facts.md` OF-VRR-WINDOW).
- Follow (`svc/svc_vrr.c`, settings `vrr` or `freesync` On; both Off: every V total change is a
  timing change as before). The images with the DP receiver follow a DP source and have no room for
  the HDMI part (`SILMA_VRR`), see the DP input below. The window of V totals the display follows: from the panel's shortest
  frame up to active time + `follow_vblank_max` (2.3 ms, the panel description), counted in input
  lines: the panel's height lasts 1536 x captured / shown lines of the input. At 92.7 kHz that is
  1545-1749 lines, 53.0-60 Hz.
  - Receiver: a pop inside the window is the held timing. The first measure does not compare the V
    total and keeps the shortest frame. A source caught in a frame past the tier 1 blank limit
    publishes the V total of that limit, so the picture is not made smaller.
  - Receiver output: the source's own syncs, turned high-going by their signs, instead of syncs made
    from the data enable. A made V sync comes 2 lines after the last picture line, so the place of
    the next picture behind it is the blank of that frame: with a held plan a V total 200 lines
    longer puts the picture 200 lines low. The source's own V sync stands a fixed back porch before
    the picture (a longer frame has a longer front porch). Seen on the board at 53.3-60 Hz, another V
    total in every frame. Not covered: an interlaced input, and the
    capture start of a 12-bit input which is set for the made syncs.
  - On-line measure: V change tolerance 0 (not checked), H as before.
  - Display: watchdog total = longest frame + 65 lines, free run of a shown picture = the longest
    frame, so the panel stays in sync in it. The plan and the eDP stream are the ones of the
    fixed rate. A new lock on the held timing plans again when the setting changed or the picture
    stands elsewhere behind the source's sync; on a short blank the capture start is the picture's
    first line, and the display's sync delay gives the line (`disp_vary_start()`).
  - Outside the window: a frame parks the picture (`design:glitch`), three agreeing pops are a new
    timing. 9 such pops in 10 s refuse the input once, with the card; it is measured on, and taken
    again after 90 pops (about 3 s) inside the window or on one V total.
    Before the refusal each new timing gets the plan of a fixed rate: 1931 lines at 92.7 kHz a
    smaller picture (1350 lines), and the window moves with it. The old plan stands for one measure
    after each change, 36 to 76 ms (`:bl-592`, 12 cases of 1760-2400 lines).
- Follow on the DP input (same settings, the DP images):
  - Offered only with a setting On: DPCD 0x007 bit 6 and three EDID bytes (`spec/edid_m0.md`). The
    source answers with DPCD 0x107 bit 7 at link training; the receiver takes the changing blank for
    a stream only then.
  - Receiver: the made timing follows the data enable. A V sync a fixed way before the picture does
    not exist there: how long the blank is is known only when the first line comes. So the V sync
    comes with that line, half a picture FIFO (0.06 to 0.12 line) before its first pixel.
  - Capture: the V sync goes past the capture's own sampling, which loses it; V start is the first
    line. On-line measure as for HDMI.
  - Display: the line buffer takes no picture whose first pixel comes before the display's V sync.
    So the display V sync comes 80 clocks after the input's, in every mode, and the line buffer's
    latency is the window's start, whole display lines: as near 2.6 input lines as they go (3 at
    1:1), `disp_sync_calc()`.
  - A picture lower than the panel (bars above and below at a fixed rate) stands at the top while
    the display follows: there is no time for a bar above it.
  - Longest frame, watchdog and free run as for HDMI, but from the input's own V total: the policy
    does not see the longest frame, so its limits are those of the fixed rate.
  - Not covered: an interlaced input (its fields have fixed delays, design:interlace), and 1600x900 with the standard timing of 1000 lines,
    not listed but a Linux source may add it: its longest frame at 57 Hz has a blank of 2.55 ms,
    longer than the panel stays in sync. The listed modes end at 2.32 ms. And 10 bits with very wide
    H blanking (1920x1280, 720 blank pixels, a made-up timing): no whole line fits the line buffer,
    black while the setting is On.
- Ways to a wider range, and what each gives:

| Way | Gives | State |
|---|---|---|
| Blank up to the measured edge | 60 -> 53.0 Hz (2.3 ms), 52.7 Hz at the edge itself | used, 5 % kept to the edge |
| Faster base timing (shorter active time) | the same 2.3 ms: 101.2 kHz lines 57.2-65.5 Hz, a wider ratio never | out: line rate cap of the panel |
| Slower base timing (48 Hz) | about 43-48 Hz, a band of its own | a fixed-rate plan does the same |
| Source repeats frames under the range | needs highest >= 2 x lowest rate; here 1.13 x | out |
| Frame memory in the chip | a full picture at any steady rate from 24 Hz up, following as before around it | the RTD2556T board; the RL6492 has none |

- Frame memory (`POLICY_OWN_LINES`, `spec/board/rtd2556t_97.md` "Frame memory" 11): an input whose
  blank is too long for the panel gets display lines longer than its own, still one display frame
  for one input frame. The picture is as late as any out of the memory, nothing is repeated.
- HDMI mode against DVI mode on the RTD2556T board: with a DVI source every
  frame is right. In HDMI mode the first line of the picture is missing in the measure of each
  frame that has not the length of the one before, and the scaler's fault flags come with it.
  The receiver and `svc_vrr_fold()` give the size its line back, which is enough for a rate that
  settles. For a rate that moves all the time `scaler_loose` is set at the first lost line: the
  sync and fault flags then end no picture and the display watchdog stays off, as each of them
  parked the picture again and again on the board. What still ends it: a lost clock, an overflow
  of the measure, a new format, three pops that agree on another timing, and pops that do not
  count or show other timings for longer than 250 ms (`svc/svc_hdmi_glitch.c` `ODD_RUN_MS`). Such
  pops come from a good source too: one result in 40 is junk, now and then two
  or three in a row, 127 ms at most, and one in some 3000 shows a V total short of the picture. With
  this rule the picture stayed for 19 minutes of moving lengths. A source with whole frames keeps
  every check, so does a varying one until its first lost line is seen. A MiSTer sends
  DVI to a display whose EDID offers no sound, as this board's does. Whether its transmitter or
  the receiver loses the line is not known: no other source was tried, and the runs of the RL6492
 had another one.

- EDID: the generator can write the AMD VRR data block (OUI 00-00-1A, version 1.1, minimum
  and maximum refresh; layout as the public decoder edid-decode prints it, no public AMD
  document). The served block belongs to the settings: row `edid_amd_vrr` of
  `spec/audio/offer.tsv`, a feature of the EDID as the audio and HDR blocks. It is `none` until the follow is
  seen on a board with a real VRR source; then it lists the followed range only. The HDMI Forum
  block (HF-VSDB) is written too, but cannot say this panel's range: its lowest rate is at most
  48 Hz and its highest at least 100 Hz, or not given (edid-decode). A source would go to 48 Hz.
- A change of `vrr` or `freesync` gives a hot-plug pulse as a changed EDID does, block or not: the
  source starts anew and that lock takes the setting. Images without the audio service take it at
  the next lock, but for those with a frame memory, which have the two rows in their menu. There a
  change of `picture_turn` gives the pulse too (`design:edid-caps`), so its row acts at the OK like theirs.
- Images with a frame memory and no audio (`svc/svc.h` SVC_RX_REPLUG): the settings store posts
  EV_REPLUG and the receiver service (`svc/svc_hdmi.c` `rx_replug()`) does the rest with the states
  it has for a start: the line low, the EDID written, the lock given up, the line up again after
  200 ms in RXS_HPD. A source that takes no notice of the line gets a new lock with the setting all
  the same. Asleep, the line rises with the next look. There `vrr` only makes the display follow;
  `freesync` puts the AMD VRR block into the EDID too [a source that is told by hand needs no block, and in HDMI mode this board does not follow yet, BL-643, so a computer should not start it by itself]. The block's lowest rate is the slowest that the display follows in the preferred
  timing, worked out by `tools/gen_edid.py` `followed()` from the panel's limits: 53 Hz. The highest
  one is 64 Hz, not the timing's own 60: a Linux source takes a display for variable only with more
  than 10 Hz between the two, and no source goes above the rate of the
  timing, whose blank it can only make longer. On the RTD2556T board the picture of a MiSTer is back
  0.8 s after a change of a row at the latest.
- Gate: `tests/host/test_edid_caps.c` sends both ends of a listed AMD VRR range through the
  policy with the preferred timing's clock and H total and a stretched V total; both must plan at
  tier 0. The test also shows the gate bites (55-60 Hz passes, 30 Hz fails on the panel's
  blank limit).
- Order of the work: the follow above (done, emulator only), then a board with a VRR source, then
  the EDID block goes on.
- What the source says (`ip/hdmi_rx/mac_vary.c`, `spec/chip/rl6492/seq/rx_pkt_watch.tsv` steps 20-24): with a
  setting On, packet slot 2 is asked for the AMD VRR packet and the HDMI 2.1 packet in turn, one
  a look (130 ms). HR2 byte `vary` shows for each: it comes, it says that the rate varies now,
  looks left before it is forgotten (`spec/video/hr2.tsv`). Three misses in a row, 0.8 s, end it; a
  loss and a DVI input at once. A display of the fact only: the follow goes by the V totals
  themselves, as a source may vary them without a word. The images of the RL6492 board that follow
  their HDMI input (`lib/vary_image.h`) have it, for the row VRR of the page Signal.
- The row VRR of the page Signal (`spec/osd/menu_hdmi.tsv`, `svc_hdmi_varies()`): On while the
  source varies its rate, which is another thing than the setting. Either packet that says so makes
  it On; so does a V total that moved by more than a line within the last 60 results of the on-line
  measure (2 s at 60 Hz), because a source may send no packet at all. A packet that comes and says
  "not now" shows Off. A result comes every other frame, so a source without a packet that swaps two
  V totals in every frame looks steady and shows Off (so on the board, 2026-12-30). Not in the DP
  images: they do not follow HDMI, and what a DP source writes (DPCD 0x107 bit 7) says that it could
  vary, not that it does (Linux sets it at every link training). Not on the RTD2556T board: its
  receiver has no slot for the packets [BL-624].

## dh-rule: display H total rule

The policy picks the display H total so that the display clock lands nearest the panel's typical
clock (about 205 MHz). At the bench mode this gives DH 2348, where the stock firmware uses the
panel H total 2208 and a lower clock. The panel shows both. The policy rule is kept, the spec diff
against the stock firmware carries reasoned rows for the values that follow from DH, and a DEBUG
switch to 2208 allows one reference run comparison. Values: `spec/video/panel_limits.tsv` (`dclk_typ`,
`dh_mult`, `dh_min`, the tier `dh_max` rows).

## scaler: scaler and line-buffer set-up order

1. Force the background and turn the display and measure watchdogs off.
2. Select the input of the format conversion path; set up capture with polarities and the window
   from the plan. The capture control byte is written whole from a RAM shadow; capture on last.
3. Scale down: factor 2^20 x in / out per axis (1:1 = 0x100000). Rounding is still open.
4. Scale up: 20-bit factors round(2^20 x in / out); an axis without scale-up takes the bypass
   value with fixed coefficients. Control written whole.
5. FIFO window, then line-buffer geometry, committed by a self-clearing bit.
6. Display totals and windows; watchdog DV total and fixed DV total from the line-buffer rule.
7. DPLL with the stream values right after it, then frame sync in one write.

## scaler-coef: own scaler coefficients

Silma does not copy coefficient tables. Its own generator (`tools/gen_coef.py`) builds them from a
windowed sinc with a documented window: Lanczos with a = 2. Phase 0 of each table is exactly the
unit tap, so the M-domain CRC equals the I-domain CRC at 1:1. The second factor and coefficient bank
at port index 0x20 is never used. Values and format: `spec/video/scaler_coef.tsv`.

## colour: display colour stages, proofs and calibration

The display side has, in order: gain (12-bit code per channel, 0x800 = unity), offset (10-bit code,
0x200 = none), a 3x3 colour matrix with offsets, an output gamma table (1025 nodes x 14 bits per
channel), then the dither to the panel's 8 bits. Up to M3 every stage is off or at its reset value
and the D CRC after the dither equals the input CRC at 1:1 (bench). Formats: `spec/colour/pipe.tsv`;
registers: `COLOR_*` rows of `spec/chip/rl6492/regs.tsv`; open points: `spec/open_facts.md` OF-COLOUR-*.

- **Verbs, not policy**: `ip/colour` writes registers only. A later colour service turns settings
  (preset, gains, gamma, contrast) into stage values; the menu and DDC/CI write the settings.
- **Gamma table write**: only with the stage off (it has no second buffer), so a change is gamma off,
  write, gamma on in one main-loop pass (one frame without the table, never a torn table). The load
  opens the port with no address bytes: the first word is node 0, then 1025 nodes and the pad word
  (the port stores a word when the next one comes, so the pad carries node 1024 in). The address
  mode is not used: it stores the address word a itself at node 2a and goes on from 2a + 1,
  so a part load would always overwrite one node with its own address;
  every change reloads the whole channel.
- **Frame-synced writes (BL-255)**: the matrix enable takes effect at once, so a write in the middle
  of a frame shows one torn frame, a horizontal stripe at a varying line; the
  pattern generator level is taken at a frame start. A stage change therefore loads its table at once
  (the matrix port holds it behind the apply flag, taken at the next display enable stop, but only while the input
  gamma is off: with it on every byte acts as it is written, and the scale always does) and writes the
  enable in the vertical blank right after a display enable stop,
  sought with bounded waits (`scaler_blank_enter()`, 4 ms, a pass at a time, as the OSD fades), at
  once when no fresh stop comes for 200 ms (no frames, nobody sees it; or every stop came late, which can tear). The apply flag set in that blank is
  taken a frame later than the enable, so with the stage off the scale and the
  flag are written with the load and only the enable waits; with it on all three wait (one clean
  frame of the old table, with the new scale if that differs, then the new). Tables without a second buffer
  (input gamma, output gamma) are turned off in one blank, loaded, and turned on in the next: one
  whole frame without the stage, none torn. The gain / offset port has no second buffer either:
  every byte acts at the next pixel (OF-COLOUR-CB-ORDER), so the codes of
  all channels and the stage enables go together in the blank, and the output gamma enable as well.
  **Two blanks**: the capture side runs the line buffer ahead of the display (2.5 lines at
  N30), so its blank opens and ends that much earlier. The seek takes the input enable stop (`scaler_blank_enter()`), then waits for
  the display enable stop (`scaler_blank_show()`); the stages of the display side are written after it. What the picture
  does not show yet (tables, codes of a stage that is off) goes in before.
  **Conversions through the double buffer**: the enable of the first conversion (P00.9C) acts some
  lines late when it is written with the double buffer off, so at 60 Hz a change showed one mixed frame nearly every time.
  Under a shown picture both conversion bytes are therefore written with the double buffer on, where they wait, and the
  ready bit lets the chip take them together between two frames; no blank is needed for that. The ready bit goes off
  before the group and on after it (`scaler_double_buffer_ready()`), and the next change waits until a blank has passed.
  The peaking, the gains and the offsets of a running conversion act at once: they go in the display blank, the peaking
  on after the luma form is taken and off before it goes. Without a picture (the show) everything is written with the
  double buffer off, as before.
  **The stop must be fresh**: the search polls a flag with interrupts on, and a handler that runs over the stop shows
  it late. The debug slave's handler takes up to 0.5 ms for one command (emulator), the blank is 0.19 ms at N30, so a
  bench that reads all the time now and then pushed the last write into the picture. Only a stop at most 26 us old
  counts, by the timer of the tick, a later one is left for the next frame; INT1 and the edges of the backlight PWM
  (`ET1`) stay masked from there until `scaler_blank_leave()`. At 60 Hz the two stops are 27 us apart, less than a run of
  the PWM handler (33 us in the emulator), so one gap between two polls can hold both: the display flag is read before the
  input flag and cleared only when it is from the frame before, and a stop under such a run is not taken. The writes must
  end 97 us after the display stop, so the gain codes are computed before the blank. A PWM edge comes up to about 0.1 ms
  late, once per change. A DEBUG
  image counts what the searches met (`scaler_blank_seen`).
  Today this is the C5 49 path (svc/svc_colour_dbg.c, where a table load still turns an output gamma
  that is on off at once); the later colour service takes the same order for presets.
- **Proofs**: no CRC point sits between the stages, so each stage is proven alone (the others off) by
  the D CRC: the expected value is the 24-bit CRC of the source picture with the stage applied to
  every pixel. The computed proof tables (identity, inverting) give outputs that are exact in the
  eight high bits with zero bits below, so the low half of the D CRC stays 0 and the high half
  follows from the picture alone; a gain, offset or table whose output has bits below the eight high
  ones needs the low-half layout first (a learn step on the bench). The grey ramp pattern gives every
  8-bit level of each channel in one frame.
- **Dither**: off for every proof (a temporal dither changes the CRC frame by frame); on for the
  picture once its arithmetic is modelled.
- **Gain and offset arithmetic**: the gain result is the input times the code over 2048, truncated
  to the 12-bit code, and both stages clamp to 0.. 4095 (OF-COLOUR-ROUND
  closed). No fraction reaches the output gamma, so a colour preset below unity gain loses up to
  one code per channel; a finer white point comes from the output gamma table, not the gain.
  With both on, the offset follows the gain with one clamp after the pair (
  OF-COLOUR-GAINOFS closed): a gain above unity keeps its highlights through a negative offset.
- **Input gamma (PCM chain)**: the linearising table before the matrix (P09.A0, 130 packed 12-bit
  nodes, two thresholds that pick the output scale x16 / x4 / x1 per node range: OF-PCM-IGNODES).
  It is proven alone like the other stages, with computed tables whose expected D CRCs differ for
  every reading of the layout (identity, identity under other thresholds, one kink per range, half
  a code per range; the layout holds, the end node stands at input 4096 as
  stored; the stage rounds half up in the unit of the left node of an
  interval, 1/16 / 1/4 / 1 code, and the D CRC shows that value floored to a quarter code). With the input gamma and the output gamma on together
 the output gamma takes the input gamma output with 4
  fraction bits and every fine-node bit, so a calibration table keeps its fine nodes there; the
  output gamma inputs below 32 codes come from the latch of the PCM form, not the table SRAM. The
  latch holds 74 nodes from 1/256 code apart at black to 1 code apart below 32 codes (spec/colour/
  pipe.tsv pcm_latch_seg*), interpolated like the SRAM nodes: a PCM chain writes the dark end of
  its output curve there (unwritten it reads 0 and everything below 32 codes turns black), or keeps
  the input gamma off; PCM mode 0 takes the input gamma and the latch out of the path while the
  output gamma still maps the plain input from its table SRAM, so a plain
  output gamma table needs no latch write even with an input gamma table loaded. C5 49 0A loads
  computed latch tables. The tables are computed in code, not stored.
- **Colour matrix**: the 3x3 stage after the offset (P00.63: nine coefficients as changes from the
  identity, then three offsets; P00.68 the coefficient scale) serves the calibrated preset's gamut
  matrix, an sRGB or BT.2020 mode and hue / saturation. Its arithmetic is proven:
  R' = R + the sum of the three products rounded half up to the 12-bit
  code + the offset, clamped to 0 .. 4095; coefficients are 12-bit two's complement, srgb_preci
  0 / 1 / 2 / 3 scales them by 2 / 4 / 8 / 1 over 4096, an offset is a 13-bit two's complement
  count of whole codes. Unlike the gain stage, the matrix rounds, so a preset matrix carries no
  systematic darkening. C5 49 0B loads computed proof tables (the tables are computed in code); a
  preset matrix is computed from primaries the same way, at the finest scale that holds its
  largest term. The matrix sits after the gain, the offset and the input gamma and before the
  output gamma, whatever order the registers are written in, so the
  calibrated chain is input gamma (linearise) -> gamut matrix -> output gamma (encode), and a
  colour preset's gain acts before the gamut matrix. With all three on, the output gamma input of
  the matrix result selects the latch of the PCM form. With the input gamma
  in the path the matrix is finer (OF-COLOUR-IGFRAC closed): it multiplies the
  input gamma value as it is, cuts each product to 1/512 code (with the input gamma off as well) and rounds the sum half up to a 12-bit count of a power-of-four
  step, never finer than 1/256 code (1 code from 1024, 1/4 from 256, 1/16 from 64, 1/64 from 16),
  so dark codes keep sub-code detail; the D CRC shows a quarter code of it. The output gamma takes
  that result as it is (matrix_og_in_step): the latch at 1/256 code, the SRAM
  nodes unchanged, so the calibrated chain loses no matrix detail before the output curve. Read flat: a solid patch of the display
  pattern generator inverts from one D CRC read to its three values (the CRC is linear over
  GF(2)), so a rule is read value by value, not only matched. A calibration table needs no
  whole-code outputs then; what the output gamma takes of a result finer than a code is read next
  (the small-coefficient reads).
- **Preset matrices**: `spec/colour/matrices.tsv` holds the source primaries (sRGB / BT.709, BT.2020, D65) and
  the panel's typical primaries and native white from its datasheet; tools/gen_colour_matrices.py (make matrices)
  computes each preset as the linear-light matrix source RGB -> XYZ -> Bradford adaptation of D65 to the panel
  white -> panel RGB, so every row sums to 1: a grey passes unchanged and the white point stays the colour preset
  gain's job. The stored codes are the matrix minus the identity at the finest scale they fit (sRGB at s0.011,
  BT.2020 at s0.11; the half BT.2020 preset I + 0.5 (M - I) has the same codes at s0.011), each rounded to the
  nearest code with a row's rounding error moved to its diagonal, so the codes of a row sum to 0 and a grey stays
  exact in the stage arithmetic (with the input gamma on up to 3/512 code low before the rounding). `colour_matrix_fill(COLOUR_MATRIX_PRESET + p)` loads preset p like a proof
  table (C5 49 0B 13 .. 15 on DEBUG images). The presets assume linear light at the stage input: on signal codes
  (input gamma off) the sRGB preset only partly corrects the panel's gamut (desk, panel typical primaries, gamma
  2.2 source and panel, CIEDE2000 over primaries / secondaries at four levels and ten natural colours: mean 1.86
  without the matrix, 1.50 with it on codes, 0.65 in the linear chain input gamma -> matrix -> output gamma; the
  rest in the linear chain is the panel gamut edge near cyan). So the sRGB mode and the Calibrated preset use the
  linear chain (its matrix hand-over read, OF-COLOUR-IGFRAC); a meter reading replaces the
  datasheet primaries. The three generated presets give the D CRC computed from their codes on the bench.
- **Patches for a meter**: the display background colour (10 bits per channel, forced over the whole
  panel, C5 10 + C5 49 07 on DEBUG images) needs no source picture; it bypasses the output gamma
  table and the gain / offset stage, so it gives the native panel response:
  the patches a calibration measures first. The corrected path (verification after the table and
  gains are loaded) is measured with a source picture or the D-domain pattern generator (BL-168).
- **Pattern generator**: the display pattern generator (P07.F0-FF, `colour_pg_*()`) makes the picture at the
  head of the display path, before the colour stages (its picture passes the gain stage and
  the forced background covers it; the vendor self-test drives the sharpness, conversion, DCC, ICM, contrast,
  sRGB, gamma and dither checks from it), in place of the input picture and without a source. Each channel has a 12-bit start value and grows by a shared pixel delta
  every pixel step and a shared line delta every line step (steps in eighths), clamped at 0xFFF; the 10-bit form
  keeps two fraction bits. The proof patterns (C5 49 0D v on DEBUG images) are solid colours, ramps of one 8-bit
  level a step (every value a multiple of 16, so the 10- and 12-bit forms agree and the D CRC model of an 8-bit
  picture applies) and a fine ramp of one 12-bit code a pixel in both forms (the D CRC low half reads the four
  low bits); C5 49 0E / 0F / 10 v set a solid patch level per channel, the meter patches of the corrected path.
  The generator writes the registers with itself off and sets the enable bit last; a level change
  leaves it on, so patches change without a frame of the source picture.
- **Sharpness**: the display sharpness block (P12.A0-E7, `COLOR_SHP_*` rows) sits after the scale-up and peaks
  edges and texture (horizontal and vertical high-pass filters, a gain per side, coring below a low level,
  edge clamps that hold an overshoot near the local extremes). It resets with its enable off and its peaking parts
  on; the factory firmware turns the enable on with every part off, and its vendor library turns the peaking off
  again after each picture-quality table on this chip. Silma keeps the reset values with the setting at Off. The factory menu's Sharpness
  (0..4) picks scale-up filter tables instead, which act only when the source is scaled (scaler path, not the
  colour chain); at 1:1 the panel's native picture has no scale-up. The reset pair, the factory pair and every
  setting with the peaking gains 0 are pass-throughs on the D CRC path, mid-level edges included
  (C5 49 11 / 12 on DEBUG images: `colour_shp_set`, `colour_shp_gain`, code bank 6).
  The block enable is double-buffered: a shown picture keeps the display double buffer on (P31.C0), so the enable
  waits there until the ready bit is written or the double buffer is off (`C5 49 11` 19 .. 21 on DEBUG images,
  so does the enable of the RGB to YCbCr conversion). Once taken, the factory pair and the
  peaking pair with gains 0 still pass the picture through (the edge clamp pair was not read again).
  The edge peaking changes one lane only, which on the RGB path is green (red and blue pass,
  ), so a peaked grey edge should get coloured fringes. The luma form puts luma on that lane:
  the RGB to YCbCr conversion of the capture side with a full-range BT.709 table before the block, the inverse
  matrix in the YCbCr to RGB block after it (`spec/colour/luma.tsv`, `C5 49 11` 22 .. 25 on DEBUG images); the
  limited to full expansion goes into the offsets and gains of that second block. The lanes between them carry 8
  bits, the rest cut off: greys keep their value, colours move by up to 2.8 codes (computed), so the pair belongs
  to a step above Off only.
  The edge peaking alone (0xC0 / 0x00) is computed exactly, on grey and coloured edges, on
  10-bit values with the reset shape registers: an 11-tap symmetric high-pass filter along the row, a coring of 40
  (twice the coring level register) taken off the magnitude, the gain in 64ths, a bound of 450 for a positive and
  600 for a negative result, the sum bounded to the 10-bit range, then blended with the source value by a weight
  of 0 to 16 from a 3-line Sobel detector. Beside a straight vertical edge
  only two pixels on each side change; a horizontal edge is not sharpened. A one-code ramp passes.
  The Sharpness setting (`spec/colour/sharp.tsv`, stored setting `sharpness`, menu row Sharpness): Off (default) = no conversion for a
  full-range source and the sharpness block a pass-through, an exact picture: the factory pair (block on, every part off)
  from the first show on, because clearing the block enable under a picture froze the green lane at one
  level in 7 of 10 changes on the bench (OF-COLOUR-SHP-FREEZE) and turning it on there can spoil a frame
  (OF-COLOUR-SHP-FIRST); steps 1 .. 4 = the luma form plus the edge peaking at
  gain 4, 8, 16, 32. `svc/svc_disp_pic.c` writes it at every show and, while the picture shows, in two parts: the luma form
  (its tables while the first conversion is off, `colour_csc_prepare()`, then both enables through the double buffer), and the
  peaking in a display blank after it; off the other way round ("Frame-synced writes"; not seen on a
  panel). The settings store hands the value
  over (`svc_disp_values()`) at its load, at a menu change and at a reset. The strength of the steps is a choice from the
  computed overshoot: nobody has looked at them (OF-COLOUR-SHP-STEPS). On the bench the edge peaking has no effect
  any more once the display pattern generator has been on, until the image restarts (OF-COLOUR-SHP-DPG). The generator
  feeds the path behind the first conversion, so its patches are RGB in front of the inverse matrix: pattern proofs
  need the setting at Off.
- **Contrast** (`spec/colour/contrast.tsv`, `svc_disp_values()`): the stored setting `contrast` (0 .. 100, VCP
  0x12) in the gain stage, the same code on the three channels so greys stay grey (then the colour preset, below). 50 = with the
  preset Native the stage off, an exact picture; one per cent = 16 codes, 1/128 of unity, so 0 = 0.61 and 100 = 1.39, the law of the factory firmware.
  Above 50 the gain clips: input levels from 237 (setting 60), 207 (80) or 184 (100) up all become white. That
  is what the setting asks for, no soft knee: a table would cost the output gamma stage the presets need. Below 50 white gets
  darker and the backlight stays as it is. `svc/svc_disp_pic.c` writes the setting at every show and, while the picture shows, in
  the vertical blank after the next display enable stop (every byte of the port acts at the next pixel,
  ); the seek runs in passes of the settings service, before the steps of a running save. On the
  bench every setting read gave the computed picture and no change showed a mixed frame; the limited to full expansion
  comes before the gain and the OSD after it, so the menu keeps its colours. The settings store
  hands the value over at its load, at a change from the OSD or DDC/CI and at a reset. The menu row is still disabled: a DP build has no room for its records
  (spec/menu/consumers.tsv). The colour preset takes its part off the same codes.
- **Colour presets** (`spec/colour/matrices.tsv`, `svc_disp_values()`): the stored setting `colour` (VCP 0x14) in the
  same gain stage: Native = the panel as it is, Neutral 6500 K (the default), Warm 5000 K, Cool 9300 K. Each is three
  gains on signal codes, at most 1, computed from the measured primaries, white and mean gamma
  2.155 of one panel of the first board (tools/gen_colour_matrices.py; every board uses them): on a power-law panel a gain on codes is the same gain in light at every level, so all greys
  get the white of the preset. A preset keeps `code x cut / 256` off the gain code of a channel, after the Contrast. Neutral = 1,
  0.977, 0.914 (R, G, B), 5 % less light at white, Warm 18 %, Cool 13 %. The measured panel is no power law, so the greys still
  drift a little: reckoned from its readings Neutral has white at 0.3129 0.3292 and greys 1.9 off on average (CIEDE2000; 4.5
  Native); only Calibrated takes that out. The board gives the computed codes for every preset, by command and by DDC/CI;
  of 160 traced changes none showed a mixed frame.
  Computed for sRGB content on a panel of the datasheet's values (CIEDE2000 mean over the colours
  above, white = D65): 2.31 native, 1.69 Neutral, 1.47 with the sRGB matrix on codes added, 0.59 in the linear-light
  chain, which is the preset sRGB below. Limits: only Native at Contrast 50 passes the picture
  exactly, the others round in the gain stage (the D-dither covers the step to 8 bits); above Contrast 50 the uncut
  channel clips first, so near white the colour drifts to the native white. Until the store hands its values over (a DEBUG
  image before the read arm) the preset is Native, so a bench picture stays exact. The menu row shows only the
  default's name and cannot be changed yet (no OSD memory for the other names, spec/menu/consumers.tsv): DDC/CI is the way to another preset, not saved.
- **Colour preset sRGB** (value 4 of `colour`, VCP 0x14 code 01; `ip/colour/srgb.c`): sRGB content in linear light. The input
  gamma decodes sRGB, the 3x3 matrix takes sRGB / D65 to the panel, the output gamma is the panel encoding 1 / 2.11 (tone_panel_gamma); the gain
  stage before them keeps the Contrast alone. The matrix has no Bradford adaptation: its rows sum to the panel light of D65
  (1, 0.953, 0.824), so the white is right at every grey, where gains on signal codes are only right on a power-law curve.
  Reckoned from the readings of the measured panel (CIEDE2000, white D65, 216 colours / 51 greys): mean 0.9 / 1.8, largest 2.5;
  what is left is the panel's own curve, which no power law follows. The tables (`ip/colour/colour_srgb.c`, 399 B) go in while the stages are off, in parts of about 2 ms at most, a handler pass each; the
  three enables follow in the next display blank with the gain codes. The clean-frame wait before every show loads them again. Images: all but
  DEBUG DP, which has no room and shows Neutral. A linear-light chain keeps fewer steps near black than codes do; the
  latch of the output gamma (1/256 code) carries them. The board gives the computed values by command and by DDC/CI, after a
  source loss too, and none of 192 traced changes showed a mixed frame; that holds up to
  full scale with the stretched top of the input gamma (`ig_stretch_from`).
- **Calibration**: a host tool measures and computes; the values reach the board over DDC/CI as MCCS
  gains, black levels, preset and the table features (LUT size, single point LUT), stored in the settings log and the two calibration sectors.
- **Calibrated** (value 6 of `colour`, VCP 0x14 code 0C; `ip/colour/srgb.c`, `svc/svc_calib.c`): the 256 points a channel that a host
  stored (spec/ddcci/README.md "Calibration table") are the output gamma of that channel, with the gains of Native before it. A 16-bit point v
  gives node 4i = (v - v / 256) / 4 in 14 bits, so the points 257 i give the unchanged picture; the three nodes between two points are
  interpolated, rounded. The last point fills the nodes above 1020. All in 16-bit steps. The points are read from the flash in 96 parts of
  8, one a handler pass. A new table always lies in the other sector and is another form of the stages, so a change from one table to another
  takes the two blanks of a gamma change, Neutral between them. Whenever the table is not in the stages (no table, before the check
  after a boot, a show of the picture before the parts are in) the picture is Neutral: a show never waits for it. The computed values of four
  tables on three pictures are the ones of the emulated display chain, the same on the board.
  With a colour matrix (points 256 .. 258; `ip/colour/sathue.c`) the picture is a linear
  chain like the preset sRGB's: its input gamma, the matrix, then the table as output gamma. The places of the output gamma are light
  there, so `code_og` (tools/gen_colour_curves.py) has the sRGB signal code of each and the table is read at it, between two points in
  256ths; without a matrix this gives the table's own curve on greys. The light law is sRGB whatever the table makes.
  Saturation and hue act in the same matrix, C (L + a (I - L) + b K), the diagonal from the other two so that a grey stays.
  The computed values are the board's.
- **User colours** (VCP 0x16 / 0x18 / 0x1A, 0x6C / 0x6E / 0x70, 0x0C, 0x08; `svc/svc_vcp.c`, spec/ddcci/README.md "User colours"):
  gains and black levels a host sets over DDC/CI, as a sixth preset (value 5 of `colour`). The gains are cuts like those of the
  presets, off the gain code after the Contrast; the black levels are offset codes behind the gain with one clamp after both,
  so a gain and a black level never lose range to each other. The offset stage is on only while a black level is
  set. Codes are computed before the blank and written in it like every gain change. The first value set starts from the preset
  in use, so the picture does not jump. A colour temperature gives the gains of its point on the daylight locus from the
  panel's typical data, by the rule of the presets. The Colour row of the menu names them (`User`). They are values of the settings store: a key change of one, or the choice
  of the user colours by a key, saves them all as they are (spec/settings/README.md "Colour values"). Menu rows come later. Images: all but DEBUG DP. Pro.
- **Gamma** (`spec/colour/curves.tsv` gamma_choice_*, VCP 0x72; `ip/colour/srgb.c`): the light law of the picture: Native (no
  table, the default), 2.0, 2.2, 2.4 or the sRGB decoding. Under every preset but sRGB one output gamma table on all channels
  takes code E to law(E) ^ (1 / 2.2), 2.2 being the panel's typical gamma, so 2.2 needs no table and equals Native. White and
  black keep their codes. The gain stage is before the table, which would bend the preset's gains too: each cut goes through a
  computed map first (`colour_gamma_cuts()`), so white keeps the colour of the preset, the user colours or the temperature. For the power laws every
  grey keeps it; the sRGB law is no power law, so dark greys drift toward the native white (blue light over red under Warm:
  0.54 at white, 0.56 at level 128, 0.65 at level 32; under Neutral 0.90, 0.91, 0.93). The Contrast is a gain before the
  table and is not corrected: a setting away from 50 changes the light by its gain to the chosen law.
  Under the preset sRGB the choice replaces the decoding of its input gamma and the rest of the chain stays; Native and sRGB
  are its own decoding there. The table SRAM has no second buffer, so a change between two tables takes two blanks: the stages off (for one to four
  frames the panel's own gamma, in place of the preset sRGB the preset Neutral), the parts of the new tables, the stages
  on. Every frame is of one kind. The first table goes on in one blank. Tables: 0.3 KB for the output gammas, 0.6 KB for the input gammas,
  0.75 KB for the cut maps, in bank 7. The store saves it like any value (key change only); the menu page Picture has its row. Images: all but DEBUG DP. Pro.
- **Saturation and hue** (`spec/colour/matrices.tsv` mtx_sh_*, VCP 0x8A and 0x90; `ip/colour/sathue.c`): settings 0 .. 100 that go with every
  colour preset, the user colours, the gamma choice and the Contrast. 50 / 50 = the matrix stage off, the picture unchanged.
  Saturation 0 is a grey picture, 100 is 1.5 times the chroma; a hue step is 0.6 degrees, 30 at each end. The matrix is
  M = L + s cos h (I - L) + s sin h K, L the BT.709 luma in every row, K a quarter turn of the colour differences; every row
  sums to 1, so greys stay. While the stage is on, the gains D of the white and the black levels o are in it too (D M, offsets o)
  and the gain stage has the Contrast alone: a new preset is then new values of one stage, in one frame. With the white in the gains
  the two had to change together, and the board showed frames with the new matrix and the old gains. The diagonal is formed from
  the other two codes of the row, so a grey is within one code of 4095 of the picture at 50 / 50. With Contrast above 50 the white of a
  preset stays in highlights that clip; at 50 / 50, with the gains, they go towards the panel's own white. Under the preset sRGB the
  turn is in linear light, in one matrix with that of the preset. The codes are formed in the firmware in passes of their own, a
  row in each; new values of a running stage go in a blank of their own. Other tables around the stage (a gamma choice, sRGB)
  take a picture without both first. Above 50 saturated colours clip, which is what the setting asks for. The numbers are
  computed: no meter, and nobody has looked at the panel. Images: all but DEBUG DP. The store saves both like any value; menu rows come later. Pro (settled pictures, and 224 changes without a mixed frame).

## panel-block: the panel's data are one block

- Every value of the panel that the code uses is a field of one block at a fixed place of the image: waits, timing, link,
  register values, limits, ids. No number of a panel stands in an instruction. That is the base for one code image
  for every panel of a board. Today an image is still built for a pair: the EDID and the menu's pictures are made for it.
- The block holds values only. Pins, safe levels, the order of the power sequence, register addresses, flash places and the bounds
  of the check are code, where the gates see them. So no block, damaged or wrong, can reach them.
- It lies in the common area, which every code bank has, and is read in place: no copy in RAM, no bank switch.
- It is checked once at start, before a value of it reaches a register and with the panel's supply off: head, layout
  number, size, sum, then the values that could hurt a panel or that the code cannot count with. A right sum does not make a wait safe.
- A bad block means dark for the whole run, never a guess. What brings the device back is another image, so the cable
  must work: the monitor stays visible to the computer, DDC/CI answers, and the update runs.
- The tool that makes the block refuses what the image would refuse, so a mistake in a panel file stops the build.
  Layout, codes and bounds: `spec/edp/panel_block.md`.

## panel-id: is it the panel of this image

- An image is made for one panel. Another one may need another supply sequence, link or timing, so the panel is asked
  who it is before the link training, long before the backlight: its EDID over the AUX channel, against the
  ids of the panel file, or against the resolution when the file has none yet.
- A pair that works must never go dark for a failed read. A block that does not come, or comes broken, is "not read", and
  the bring-up goes on. Only a whole, good block can say "another panel", and it has to say so twice.
- Another panel ends in the fault state at once: no back-off tries, since the answer will not change, and no wake
  from power saving, which would switch the supply on again. A new start of the device asks again.
- The read costs no time: it runs inside the wait the panel needs before the training anyway.
- Only reads. The one byte sent is the address a read starts from; the panel's data may lie in a memory that keeps
  what is written to it.
- What the panel answered lies in a record for the cable, in release images too: with a dark panel the computer is the only
  one who can say why (`./silma status`). Rules, times and the record: `spec/edp/panel_id.md`.
- The owner of a panel whose id the file does not have adds it with one line in `silma.conf`. It is a choice of the build and not
  a setting of the device: only the person can read the sticker, and a dark panel has no menu.

## hdr: HDR input on an SDR panel (Off by default)

The panel shows SDR only. `spec/video/hdr.md` holds the setting, the InfoFrame fields, the EDID blocks and the open
points (OF-HDR-DEPTH).

- **Off by default**: with Off the EDID declares no HDR, so a source sends SDR and nothing else changes.
- **On = tone map**: the EDID declares PQ, HLG, BT.2020 and YCbCr; the receiver reads the DRM InfoFrame and the AVI
  colorimetry; while the source says PQ or HLG the colour service loads a computed tone-map table into the output
  gamma table and a BT.2020 -> panel matrix (design:colour). The panel's luminance goes into the EDID only from a
  meter reading (`[measured light]` of the panel's file); a panel without one leaves it out.
- **8 bits first**: HDR On works first at 8 bits per component; 10-bit deep colour is a receiver item.
- **Proof without an HDR source**: the tables are computed, so the D CRC model predicts them on the bench patterns;
  the receiver part needs a source that sends the DRM InfoFrame (the bench Pi).
- **Curves as stored knots**: the PQ (BT.2390 tone map to the panel peak) and HLG curves are computed by a generator
  from `spec/colour/curves.tsv` and stored as one-byte knot steps, one knot per 8-bit level; the loader interpolates
  the nodes between. The panel peak and gamma are datasheet beliefs until the meter measures them; a new value is
  one row and `make curves`.

## boot-fast-path: boot coordination and the same-plan fast path

- Boot: the panel comes up with black free-run video, but the backlight is held
  (`design:boot-hold`), so the free-run black never flashes before the picture.
- Same plan (cable or power cycle, source reboot to the same mode): the plan equals the current
  one, so set-up only re-engages frame sync without a DPLL change, runs a short tune and the
  active-entry arm block. No blank, no stream change, backlight on. Expected re-lock 0.3-0.5 s.

## boot-hold: backlight hold at boot

The panel service holds the backlight until the display service shows the picture, or until 3 s
after video on, whichever comes first. With a source connected, the first light shows the picture.
Value: `bl_boot_hold` in `spec/video/disp_timing.tsv`.

## loss-return: loss, return and mode change

- Mode change: black picture with the backlight on, eDP stream kept valid, DPLL values precomputed,
  target black time 0.15-0.3 s. The backlight-off route is only for a change that shows a glitch.
- Loss: the armed watchdog blanks in hardware. The service forces background and free run in one
  write, then disarms the watchdog. It free-runs at the last display clock: DPLL, DH total and
  the eDP stream stay as they are. Backlight on, black. Return to the native 60 Hz free run comes
  with no-signal power saving.
- Return or new mode goes through the plan; the same plan takes the fast path.

## glitch-return: return from a glitch

On a glitch the hardware watchdog has already forced background and free run in the bad frame.
The service writes the same park (idempotent), then disarms. Plan, capture, scaler, DPLL, totals and
eDP stream stay unchanged, so the panel link never notices. On resume: frame sync with the
background still forced, one settle frame, the arm block with all write-1 clears, one clean input
frame (up to 3 tries), re-arm the watchdogs, release the background. Budget: N_ok + 2 frames after
the last bad frame. If no clean frame comes, the same-plan fast path runs, backlight still on.
A glitch that comes while the display already holds black for such a retry parks nothing, and the
retry may show the picture before the receiver has its N_ok frames. The glitch triggers cannot be
armed then, so the display path arms them when the receiver's return comes. Without that the next
glitch is seen only by the hardware watchdog and the 1 s monitor.

## rx-rules: safety rules of the HDMI receiver and display path

Seventeen rules every receiver or display change keeps. Comments cite one as `design:rx-rules
<rule name>` (the name in bold below); a test that guards a rule names it the same way.
- **storm guard**: the INT0 handler masks its own enable first and only main code re-arms it. More
  than 50 re-arms in one second switch the service to polling, so no interrupt source can starve
  main.
- **no port in a handler**: interrupt handlers never use an indirect register port; every port
  access runs in main through the `ind_*` helpers (gate isrgraph).
- **HDCP closed**: the HDCP key area is never written; only the key loader of `design:hdcp` reads
  it, byte by byte from the flash port straight into the receiver; the HDCP enables are written 0 at
  receiver init and set only by that loader; no key byte can reach a variable, a log or a reply.
- **DDC slaves**: the SCDC and HDCP slave address fields keep their reset values and the SCDC slave
  stays off; the DDC pin share, the debug slave and the ISP registers are on the never-write list.
- **HPD pin**: only the start-up code (low) and the hot-plug driver write the HPD pin; safe mode,
  the crash path and a deliberate reset leave it low.
- **bounded waits**: every receiver and display wait has a timeout scaled to the frame time and its
  own error code.
- **watchdog order**: the display watchdog is disarmed before any capture, display or DPLL write,
  and armed only at the end of the arm block that clears every latched source; the boot free run
  disarms it first, since an 8051 reset leaves it armed.
- **no garbage**: while the backlight is on the panel shows the forced black background or a frame
  synced picture whose FIFO flags stayed clean for at least two frames. Any loss forces the
  background; every PHY re-trigger with the picture up waits until the display is parked.
- **explicit init**: receiver init and display set-up write the whole block state and never rely on
  reset values or on the previous mode; a warm restart ends like a cold boot.
- **safe mode**: no receiver init in safe mode: termination off, HPD low, INT0 off.
- **debug hold-off**: receiver init starts only after the 2 s hold-off of a debug build.
- **state never-write**: the stream update writes only the stream registers; the eDP PHY rows stay
  as the panel bring-up left them; the DPLL power is never cycled while the stream runs.
- **power groups first**: no access to the receiver pages before the receiver power groups are up,
  nor while they are off in power saving. DEBUG builds alone read the clock detector there, for
  the record: its count cannot be trusted then;
  the debug peek refuses them until then; a missing power flag stops only the receiver bring-up.
- **glitch ride-through**: a timing glitch with a stable clock changes nothing in the PHY, HPD, DPLL,
  scaler, totals or eDP stream, keeps the backlight on, and never starts a re-adaptation
  (`design:glitch`, `design:glitch-return`).
- **whole band rows**: every PHY set writes each band-row register as a whole byte before any
  read-modify-write of it and checks the row at the end, so a new search undoes whatever learning,
  a LAB write or a sweep left.
- **page-1D writes**: LAB builds only (`C5 35`, and `C5 36` for the one page-02 row): an armed
  gate, only the rows of the LAB write table under their masks, run in main against a fresh read;
  the arm runs out on its own and ends in a new search (`design:lab-sweep`).
- **bring-up breadcrumb**: a counter in the no-init area records how far each receiver bring-up got,
  so a boot loop inside it shows up and can be broken.

## audio: audio as board-picked modules, muted until the board says otherwise

- The chip has one audio unit behind every input (`spec/audio/README.md` A1): an extractor per input kind
  (HDMI now, DP with M4) feeds one shared core (audio PLL, digital volume, generator, peak detector) and one
  output. So audio is a set of modules picked at build time by the board description
  (`audio` and `[sound]` of its file in `hw/boards/`): extractor x core x output (DAC, I2S, SPDIF, none) x amp control (mute pin,
  shutdown pin, I2C part, none) x jack detect. A board without audio rows links no audio code, lists no audio in
  its EDID and offers no audio controls.
- The file of the board names the kind of audio (`audio`; the Makefile's `AUDIO`: dac, linein = the DAC and a line-in, dout, none) and the module table picks the files by it.
  `make audio-configs` links a DEBUG image for a made-up board with I2S / SPDIF and for one without an output
  (`tests/host/boards/audio_*/`) and reads the linker maps: no DAC code in the first, no audio code in the second; a third has the line-in converter. The
  first board has no digital output, so that code has never run on a chip.
- One service, `svc_audio`, decides when; it writes no register. It owns the DAC start timers (A16), the play
  gate (user mute off, DAC ready, samples arriving, picture active: O2) and the order: unmute ramps the volume
  up first and releases the amp last, mute holds the amp first and ramps down after (O3, O4). The amp is the
  part that makes a pop audible; the order keeps it shut while the DAC and the volume move. The blocks get
  verbs (ip/hdmi_rx audio rows, ip/audio core and DAC), the amp a board hook.
- Pure math lives in `lib/audio` and is host-tested: fs from the rate code and from the 2 ms count, the
  expected CTS for a TMDS clock (the standard's 128 x fs = f_TMDS x N / CTS), the DAC clock range, the volume
  law, the ramp bound. These are the absolute checks a bench run compares with (no listening: the bench has no
  speakers, and a check by ear is not a check).
- The HDMI audio rows are a port behind the receiver's index register; the receiver stays the one writer of
  that index, audio rows are its verbs (no second owner of P02.C9).
- Safety: the amp mute pin is muted at reset, in safe mode and on every fault path, and PCB800869 keeps it
  muted in every image (`amplifier = always muted`) until the user allows a release. The jack
  output may carry audio once the gate opens; it drives a line-in, not a speaker.
- Order of the work: spec and the source model in the emulator; the service and `lib/audio` as host-only
  modules; then the receiver verbs with a DEBUG port read (C5 48) and an EDID with audio in a DEBUG image
  (rate code, count, N / CTS against the derived values, FIFO flags quiet); then the DAC start and the play
  gate with the amp still muted (DEBUG images, C5 48 04 01), measured at the jack with the line-in card; the DP
  extractor with M4; then every image but LAB, with the setting Audio Off by default.
- The output runs in code bank 7 with its state in fixed XDATA behind the debug window: the linker XDATA of a
  DEBUG L1b image has a few bytes left, and the large model never shares parameters or locals. So the service reads
  one view object instead of taking parameters.
- The EDID with audio is not a second 256-byte table: the board gives the blocks to insert and the place
  (`lib/edid_feat.h`), and the loader builds each byte from the table of the image and these blocks. One table
  stays the source of the picture timings, and the 256 bytes of a copy are saved.
- The feature blocks go in after the video data block, so the HDMI vendor block and everything behind it moves
  up; a source finds blocks by their tags, not by their place.
- The settings are values of the store; one small module (`svc/svc_audio_set.c`) turns them into the two things a user
  can see: what the EDID offers and what the output does. The EDID is loaded once at boot and the receiver raises its
  hot-plug line once, so a later change needs no hook in the receiver service: new bytes, a hot-plug pulse, and the
  receiver sees the source leave and come back like any other source loss. The pulse waits for the settings store
  because the change that asked for it is often saved at once, and the two need not meet.
- Off is stored as 0 and On as 2. The 1 in between is what every record held before the setting did anything (its
  default was On then); reading it as On would start audio on boards whose user never asked for it.
- Size: about 5 KB of code in total; it goes to a code bank of its own or the M4 bank, never bank 0 (audio
  needs no interrupt: the stream flags are levels, polled by the service).

## led-soft-pwm: dimming an LED without a PWM pin on the kernel tick

- An LED whose pin has no PWM function (LED2, the green LED of PCB800869) is dimmed by the 1 ms tick:
  the tick handler counts slots of a short period and writes the pin at two slots of it, lit at the
  first, dark after n slots. No new timer: Timer1 and Timer0 belong to the backlight's software PWM in
  release and DEBUG images, and the tick runs in every image and power state.
- The 200 Hz floor allows periods of at most 5 slots: levels 50 / 25 / 20 %. Finer steps would need a
  faster tick, which every Timer2 reader would have to follow; not now.
- The handler does no call and touches three XDATA bytes and the pin; one main-context driver owns the
  bytes and the pin and writes them with all interrupts masked for a few instructions
  (`design:interrupts`), never Timer2 alone (the watchdog's halt evidence needs a main loop that
  never clears ET2). Flash erases hold the slots and drive the pin dark first, so the stall of an
  erase never shows as a bright flash.
- Values, levels and the proof: `spec/led.md` "Green LED".

## led-menu: two colours and one brightness

- The user has two states, with a picture and without, each Green, Red or Off, and one brightness for
  both. Boot, hold-off and safe mode keep fixed looks because they report a phase or a fault.
- No choice lights both LEDs and none moves: before, one press beside the wanted row did both.
- The brightness stops at its ends: less light never goes on to the most.
- On a colour row the LEDs show that row's choice, so the look without a picture is not chosen blind;
  everywhere else they show the monitor's own state.
- The bytes of the store kept their encoding; the load turns a richer older record into one the page
  can show, never brighter than before. Tables and reasons: `spec/led_menu.md`.

## pin-park: pins the firmware does not use

- A pin without a proven role on the board keeps its reset function (an input) and is never written. A
  released open-drain output, the factory form of most unused pins, is high impedance like the input, so
  the two park the same way; a written park state would only add writes that a wrong pin number turns into
  a fault.
- A pin is driven only when its board net is proven. The factory firmware drives two leads Silma leaves
  floating (pins 14 and 80): each one waits for its net (a read of the level, or the work that needs it),
  not for a guess.
- A pin with a role keeps the one function the factory firmware gives it, as a never-write row of its own;
  the row PIN.UNUSED refuses a write to every other register of the page, so a new pin needs its row
  first. The audit of every page-10 pin
  register: `spec/board/pcb800869_pins.tsv`; summary in `spec/board/pcb800869.md` "Pin audit".

## unused-blocks: power of the blocks the board does not use

- A block nothing on the board uses is switched off at its power group when it has one of its own, not
  register by register inside the block: the group switch stops the block whatever its registers say.
  Its two switch flags read 0 once it is off; the firmware does not wait for them. Isolation goes on
  before the switches go off, so the dead block drives nothing into the running ones.
- The USB3 retimer has its own group and the chip starts with it on: it goes off once the receiver is up.
  The DP input over USB-C, which shares the connector, works without it.
- The HDCP 2.2 engine has its own group too, on when nothing writes it: it goes off at the same place. The receiver
  offers HDCP 1.4 only and the board holds no HDCP 2.2 key; the HDCP 1.4 block is part of the HDMI receiver
  (page 02) and answers as before with the group off. The DP receiver's page 0B holds HDCP 2.2 registers next to
  its own; its link and its picture are the same without the group.
- The VGA converter, its PLL and the sync processor, the USB billboard PLL and PHY and the analog part of
  the retimer start switched off: no write. The bandgap of the VGA converter stays on: the AUX channel
  is believed to need it (rule M1A.ADCBG).

## settings-reset: back to the defaults by a key hold at power-on

- One way to the defaults for every trigger: the settings store writes the defaults as an ordinary
  record of its log, so a reset is as power-cut safe as any save and touches no other flash.
- The key hold counts only at power-on: on a running board it would meet the menu's own holds (held
  back, value acceleration) and a resting thumb could reset it; any other time goes through a menu
  row with a confirm. While the hold is watched the held keys give no event, so it opens no menu.
- The keys are board data, like the key set: a board with one key ladder line holds one key, a board
  with separate buttons may name two. Rules and times: `spec/keys/README.md` "Settings reset at
  power-on", `spec/settings/README.md` SL.RESET.
