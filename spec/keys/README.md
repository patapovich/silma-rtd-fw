# Keys: logical events, key sets, menu navigation rules

A board has a rocker / joystick (3-way: up / down / press; 5-way: up / down / left / right / press) or separate push
buttons (3: menu, -, +; 5-6: power, menu, up, down, exit or left / right), read through the AD key inputs or GPIOs.
The key reading block (later M3 stage, with the AD ladder thresholds as facts) gives a mask of the pressed keys; the
pure step `lib/key_event` turns the mask and the time into **logical events**; the menu state machine `lib/osd_menu`
sees only logical events. Files:

| file | content |
|---|---|
| `keysets.tsv` | named key sets: physical key (bit order) -> event of a short press, event of a long press, repeat, samples of the debounce, key of the settings reset |
| `timing.tsv` | long press, repeat, idle, debounce and quick card times -> `lib/key_timing.h` (only rows whose column `user` names C code: a row with user `-` waits for its code) |
| `hints.tsv` | hint line of the menu card per key set and state (data, never fixed text in code) |
| `hw/boards/<board>.conf` | what a board has: its key set (`buttons`), the pins, `[button readings]` = the value window of each button, `[option button-direction]` -> `build/board/<board>/keys_cfg.[ch]`. The line of the converter behind a pin: `spec/chip/<chip>/boot.tsv` row `pins_buttons` |
| `../menu/values.tsv` | range and step of each number item of `spec/osd/menu.tsv` |
| `../menu/consumers.tsv` | the firmware consumer of each value item (`-` = none yet) -> `build/board/<board>/menu_cfg.[ch]` |

`tools/gen_keys.py` makes the generated files (`make keys`; `--check` in the build's gen gate).

## When the keys are read (svc/svc_keys)

The keys service starts the SAR ADC and its `debounce_period` sampling when the board reaches RUN (the clock service's
finish(), where it sets mode RUN and posts EV_RUN to the LED and boot services: after phase 08, after an M2PLL fault
and in crystal-only builds), not at the kernel start (BL-152). A refused board table (E_* in the service's
err) leaves the sampling off.
Before RUN no key has a consumer: the quick card and the menu need the RUN display, and keys held at the start give
nothing until all keys are up once anyway. Sampling through the DEBUG hold-off and the boot phase only took main-loop
passes: in the ucsim smoke test, where the crystal-clock tick runs about 9 times faster than the board's, the sampling
cost about 40 % of the passes, and RUN came at 404 ms instead of 394 ms (simulated), past the smoke test's 400 ms.
Safe mode reads no keys.

## Logical events (interface codes of lib/key_event.h)

| event | meaning |
|---|---|
| MENU | open the menu; when open: close it at once from any depth |
| UP, DOWN | previous / next row; while editing: value up / down |
| LEFT, RIGHT | value down / up of the selected row without entering editing; RIGHT opens a page row; LEFT on a row without a value goes back one page |
| OK | open the menu; open the selected page row; start / end editing of the selected value |
| BACK | leave editing; else back one page; on the first page: close |
| CLOSE | close the open menu from any depth; a closed menu and the quick card ignore it |
| POWER | not a menu event: the display off (`../power/power.md` "Off and on by the POWER key") |

## Press kinds (timing.tsv)

- A key with **repeat** gives its event at the press, again after `repeat_delay` and then every `repeat_period` while
  held. A repeat key has no long event (the generator refuses both).
- A key with a **long** event gives its short event at the release when it was held less than `long`, else its long
  event once when the hold reaches `long` (at once, not at the release); the release then gives nothing.
- A key held on after its long event gives CLOSE once at `menu_close` (1.5 s after the press; USER U3 2026-12-16): out of
  the whole menu from any page with one hold, the step back first. No key set needs a key for it. A press that gave its
  short event early on the closed menu (below) gives no CLOSE either.
- While the menu is closed such a key gives its short event at the press (`key_event_early`, the menu
  came too late): the closed menu has no use for a held press, and waiting for the release cost the whole press. That
  press then gives nothing more, so holding it does not leave the menu it opened. The quick card keeps the release (a
  held PRESS hides it).
- On a Back or Exit row of the list such a key gives its short event at the press too (`KEY_EARLY_BACK`, BL-623): a held
  press goes back as well, so there is nothing to wait for. Held on it still gives CLOSE at `menu_close`, but no long
  event: one press never goes two pages back.
- Everywhere else the short event waits for the release, and the screen answers the press meanwhile: the pill lights up
  (`key_event_waits()`, `../osd/README.md` "Pressed row"). The key's own part of the wait is its debounce (`debounce_period`
  x `samples` of `keysets.tsv`): 80 ms for the centre of the PCB800869, which a side press brushes, and
  20 ms for its release. Time from the finger to the screen: `../osd/README.md` "Page change".
- A key with neither gives its short event at the press.
- A release seen in the same sample as the long time is a short press (the release is checked first).
- One key at a time (no chords): a second key pressed while one is held is ignored until all keys are up.
- While the backlight is off no key gives an event, and a press that began then gives none later either
  (`key_event_drop()`; `../power/power.md` "Keys on a dark display").
- Repeats carry a repeat flag (`KEV_REPEAT`); the menu uses a repeat only when the press of the held key moved the
  row or stepped a value, so a held key opens, enters, goes back or closes once (a held RIGHT on a page row
  opens that page once, it does not then change the first value there; a held LEFT goes back one page, not out to
  closed).
- After a stalled sampler (a redraw longer than the repeat period) the next repeat comes one period after the late
  sample (no burst of catch-up steps).
- The time is the caller's millisecond clock (16 bits, wraps; differences only). Debouncing belongs to the key reading
  block.

## Menu states and the rules per state (lib/osd_menu)

States: closed, list (a row of a page is selected, or none when the page has no selectable row), edit (the value of
the selected row is being changed). Rows: number items (range, step of `../menu/values.tsv`), enum items (choices of
`menu.tsv`, on / off is an enum of two), read-only lines, page rows (open a page). Disabled items and lines are never
selected (the selection skips them, so no key reaches a disabled value). The selection wraps from the last
selectable row to the first and back; an enum value wraps; a number value stops at its min / max, and so does an enum that is an amount.

| state | MENU, CLOSE | OK | BACK | UP / DOWN | LEFT | RIGHT |
|---|---|---|---|---|---|---|
| closed | MENU: open | open | - (quick card: hide it) | quick brightness (Quick adjust) | - | - |
| list | close | page row: open it; value row: edit | back one page (first page: close) | previous / next row | value row: value down; else back one page | value row: value up; page row: open it |
| edit | close | done | leave edit | number, amount: more / less; choice: the one before / the next one | number, amount: less; choice: the one before | number, amount: more; choice: the next one |

OK on a value row always starts a change and changes nothing by itself, whatever the row holds (rule 7).

A value change takes effect at once (STYLE.md: no animation, live value); leaving editing keeps the value (no cancel). The
exception is a row whose value takes force at the press ("In force at the press" below).
A value outside its row's range (set from elsewhere) is brought to the nearest end before the step, for numbers and
enums alike. Opening the closed menu starts on the first page with its first selectable row (a fixed start is
easier to learn than the place where the menu was closed), but for a menu that closed by itself a moment ago ("Idle
close" below). Page links may open
at most 4 pages in a row (`MENU_DEPTH_MAX`) and may not form a cycle; the host tests refuse other page sets
(`tests/host/osd_menu_check.h`; the firmware takes its constant table as it is).
The first page is the first page of `menu.tsv`, `menu`: the values changed often, then the doors to the other pages ("Page row and Back row" below;
`../osd/STYLE.md` "Page tree").

## Quick adjust (closed menu, USER Amendment 8, lib/osd_menu `MENU_ST_QUICK`)

UP / DOWN of the closed menu are a quick brightness adjust (replaces the earlier choice "closed UP / DOWN do
nothing"): the value changes at once on the first press and repeats while held (the repeat times of a repeat key);
the change record carries `MENU_CH_QUICK` (with `MENU_CH_VALUE` when the value changed) and the row's value and range
for the quick card (a small brightness-only card with the slider, drawn by the caller). The card hides when no key
event came for `quick_hide` of `timing.tsv` (`osd_menu_tick()`; `MENU_CH_QUICK` with the state back to closed).
While the card shows: UP / DOWN step again, OK / MENU open the menu (the card goes: `MENU_CH_QUICK`
with `MENU_CH_OPEN`), BACK hides the card, LEFT / RIGHT do nothing (every key set has UP / DOWN, so the quick
keys are the same on every board, and LEFT / RIGHT stay free). The quick row is data: the caller names it with
`osd_menu_set_quick()` (a number row; Brightness); without it the closed UP / DOWN do nothing.
`tests/host/test_osd_menu.c` `check_quick()` proves it for every key set.

## Compact edit (USER Amendment 15, lib/osd_menu `MENU_CH_COMPACT`)

An item that changes the picture (`picture` = yes in `../osd/menu.tsv`: Brightness, Picture size, Colour mode, Contrast,
Sharpness, Gamma..., the values of White balance) is edited on the compact card (BL-602: always; until then a
setting "Picture edit" could keep the full page): the edit state starts as above and the change
record carries `MENU_CH_COMPACT` with `osd_menu_compact()` true; the caller shows the selected row alone (label + slider +
value, the quick card look) at the quick card place. The edit starts with OK on the row and with LEFT / RIGHT in the list (the
step lands on the compact card, so a set without OK, `buttons6`, edits picture values there as well). OK / BACK (the long
press of the rockers) leave the edit; the full page comes back with the same row selected (`MENU_CH_EDIT |
MENU_CH_COMPACT`, `osd_menu_compact()` false). The idle time on the compact card closes the card and the menu
together, as MENU does (`MENU_CH_CLOSE | MENU_CH_COMPACT`): the full page does not come back for a user who has left (USER
2026-12-28; "Idle close" tells where the next OK opens). Every other value row edits
in place. `tests/host/test_osd_menu.c` `check_compact()` proves it for
every key set.

## Exit row

The last row of the first page the menu opens is `Exit`: an `item` of `../osd/menu.tsv` without a value (vkind `none`),
row kind `MENU_ROW_EXIT`. OK or RIGHT on it closes the whole menu, as MENU does; UP / DOWN pass it as any row. It is one
UP from the first row (the selection wraps). BACK (the held press of the rockers) and the idle time still close the
menu. It needs no consumer and has no edit state.

## Page row and Back row

An `item` with vkind `page` opens the page whose title is its label (tools/gen_keys.py refuses a label that is not the title
of exactly one other page; row kind `MENU_ROW_PAGE`; no value, the value column holds an arrow). OK or RIGHT opens it on its first row. The last row of such
a page is `Back`, an `item` without a value (vkind `none`, row kind `MENU_ROW_BACK`): OK or RIGHT go one page back to the
row that opened the page, as BACK (the held press of the rockers) does; a held OK does nothing more there. On the first
page of a menu it closes the menu. Every page but the first is reached so and has its Back row.

## Confirm row

An action that must not happen by one stray press is a `confirm` row: an `item` of `../osd/menu.tsv` with vkind
`confirm` and two choices, the idle text first (the value) and the asked text second; row kind `MENU_ROW_CONFIRM` with
value 0 = idle, 1 = asked. OK or RIGHT on it asks (0 -> 1, the row shows the asked text); OK or RIGHT again is the action
(1 -> 0): the consumer acts on that change alone (`spec/menu/consumers.tsv`), and a refusal keeps the row asked. Any
other key on the asked row (UP / DOWN, LEFT, BACK, MENU), and every close (the idle time too), puts it back to idle
without a value change record: the drawer shows the idle text again then (`svc/svc_menu.c` react(): a move away from a
confirm row draws the page's values; a page that opens draws them anyway). A refusal
(E_BUSY before the settings load) keeps the row asked, so the next OK tries again. A held OK never confirms (two
presses: the repeat is not used), and the row has no edit state. two presses on the same row, no extra page (a
confirm page would cost a page of OSD memory) and no hold (holds are BACK on the rocker sets).

### Action row

An action that takes a moment and can fail is an `action` row: an `item` with vkind `action`, no value, and the choices nothing (empty), the word while
it runs, then one word for each end; row kind `MENU_ROW_ACTION`, value 0 = nothing, 1 = it runs, above = how it ended. OK or RIGHT makes the value 1 and the
consumer begins the action; on a row that shows 1 already a press does nothing. A refusal puts the word before back. The menu never leaves 1 by itself:
the service that does the action tells the value (`svc/svc_menu.c` `vga_row_in`). LEFT is one page back, and the row has no edit state. The end of an earlier run is gone when the page opens again. one press, not
two as below, because the action changes only what it finds better, and the four numbers under it can be set by hand.

The action rows: Auto adjust and Auto colour of the analog input (`../osd/README.md` "Rows of the analog input"), only in the images that have it.

### The confirm rows

"Reset all settings" on the page System (consumer `settings_reset`: `svc_set_reset()`,
design:settings-reset), "Reset picture" on the page Picture (`picture_reset`) and "Reset white balance" on the page of
that name (`white_reset`). The last two are the menu's own: `svc/svc_menu.c` puts the default of each value into the store
as a key change. Reset picture: Contrast, Sharpness, Gamma, Saturation, Hue, the seven values of White balance and Colour
mode; Reset white balance: the seven values, and Colour mode only when it was User, whose values they are.
Brightness and Picture size stay [they are not on the page]. The host tests prove its keys, its text and its consumer (`tests/host/test_osd_menu.c`
`check_confirm()`, `tests/host/test_svc_menu.c` `test_reset_row()`, `test_group_resets()`, `test_every_row()`).

## Fallback rules: navigation with the smallest key sets

These rules make every key set complete; `tests/host/test_osd_menu.c` proves it per set of `keysets.tsv` (every page,
every selectable row, every editable value both ways, no disabled item edited, back out to closed from every depth,
and the same scripted task list with every set).

1. **No LEFT / RIGHT** (rocker3, buttons3, buttons5): OK on a number row starts editing, UP / DOWN change the value,
   OK or BACK leaves editing (rule 7). Page rows open with OK.
2. **No BACK key** (rocker3, rocker5, buttons3): a long press of the OK key (press / menu) is BACK.
3. **No MENU event**: OK opens the closed menu; BACK on the first page closes it.
4. **No OK** (buttons6): RIGHT opens page rows; LEFT / RIGHT change values in place; LEFT on a page row or on a page
   without values goes back; MENU closes; the menu key held is BACK (on a page where every row has a value,
   such as Picture, LEFT only changes the value, so without a held BACK the only way out would be MENU, which closes
   the whole menu and loses the page; the held menu key mirrors rule 2 and needs no new state rule). A set without OK
   never enters the edit state; its edit hint is `-`.
5. **Three keys** (buttons3: menu, -, +): + is UP (previous row, value up), - is DOWN (next row, value down); the menu
   key is OK, held is BACK. Every row and every value is reachable, and BACK from every depth reaches closed.
6. **Value steps**: a held UP / DOWN / LEFT / RIGHT repeats at the repeat rate, one value step per repeat. A number
   row with `accel` above 1 in `../menu/values.tsv` accelerates: once its key is held `accel_after` (timing.tsv)
   each further repeat steps `accel` steps ("1 % kiihdytyksellä": fine steps for a press,
   a quick sweep for a hold; the menu counts the repeats since the press, so a stalled sampler delays the switch, it
   never makes it early). The end of the range stops a fast step too. The quick card (closed menu) follows the same
   rule. Enum rows never accelerate. The repeat keeps the wrap rules: a held UP / DOWN goes round the page, a held step of an
   enum goes round its choices, a number and an amount stop at their ends (the lists are short, a stop at the wrap would need
   one more state).

7. **One press rule** (every set with OK): OK starts the change of the row, UP / DOWN change it, OK ends
   it, on every row with a value. Before, OK stepped a short enum, started the change of a long one and opened a card for a
   picture row, and nothing on the row told which. In a list of choices DOWN goes to the next choice and UP to the one
   before, as the cursor goes over the rows; a number and an enum that is an amount (Sharpness Off .. High;
   `acts` = `amount` in `../menu/consumers.tsv`, `MENU_AMOUNT`) go up with UP and stop at both ends (BL-659: one press too many for less light gave the most). Other choices wrap. A choice the row's consumer
   refuses is skipped, so every step shows a new choice (`../osd/STYLE.md` "No silent choice").

### In force at the press

A row with `acts` = `press` in `../menu/consumers.tsv` (`MENU_AT_PRESS`: Input, HDR, Turn picture, VRR, AMD VRR, Sound / Output) costs the picture or the sound a
moment at every change, so UP / DOWN change only what the row shows (`osd_menu_pending()`), and the OK that ends the change
gives the one value record, from the value in force to the one shown. BACK, MENU, a close and the idle time leave the
value in force and the row shows it again, without a record. A value that comes from elsewhere meanwhile (DDC/CI, a load) is
the one in force; the shown one stays until the change ends. A consumer that refuses the value at the OK leaves the old one: there
is no next choice to try. LEFT / RIGHT in the list change such a row at once, as any row [a set without OK has no second press to ask]. `tests/host/test_osd_menu.c` `check_press` and `tests/host/test_svc_menu.c` `walk_choices` prove it.

`tools/gen_keys.py` checks only that each set has some event of each kind (up, down, open, enter, leave); the host test
is the real proof that a set can reach everything.

## Rocker direction

The menu row Rocker direction (Settings; store value `rocker`, `../settings/values.tsv`) is for a rocker that is mounted
the other way round, or a panel that is turned with its keys. Normal = the sides as the file of the board gives them (`[button readings]`
and the default of `[option button-direction]`), Reversed = UP and DOWN swapped, LEFT and RIGHT too. It works on every key set (the + and - of `buttons3` too). The
keys service swaps the logical event (`svc/svc_keys.c`), so the quick card and the menu follow at the next event without a
restart, a held side goes on in the new direction, and OK, BACK, MENU and the reset hold at power-on never change. The debug
command MENU_KEY gives events behind the keys service: it is not swapped.
Proof: tests/host/test_svc_keys.c test_rocker (both values, every event code). The first start asks for it too: the side pushed on
its second card becomes up (`svc/svc_start.c`).

## Idle close (lib/osd_menu `osd_menu_tick()`)

An open menu closes when no key event came for the time of the row Close after (page Menu; store value `menu_time`): 10 s, 15 s
(the default, `idle_close` of `timing.tsv`), 30 s, 60 s, or Never. Editing ends with it and keeps the value (a
change not yet in force is dropped). The time counts from the last key event, so a new choice counts from the press that made it.
On a dark display (power saving) an open menu closes within `idle_close`, whatever the
choice: nobody sees it there, and the display clock stops only when no menu is open (`svc/svc_disp_sleep.c`). So Never
means: as long as the display is lit. With Never a value left in change stays so, on its compact card: every step is in
force and saved already, and closing it would be the thing the user switched off. The quick card keeps its own time.

Within `resume` of `timing.tsv` (60 s) after such a close the next OK
or MENU opens the menu where it was: the same page, the same row, the same way back (a user who looked at
the picture for a while goes on where they were). The time starts again with a push of the quick card meanwhile [one clock of the menu counts both]. After it, and after
every close by a key, the menu opens on the first page.
`osd_menu_open_page()` names the page, so the OSD has it ready. `tests/host/test_osd_menu.c` `check_resume()`. The menu does not read a clock: the caller passes its millisecond time to `osd_menu_tick()` at every
key sample (16 bits, differences only), so the rule stays pure and host-tested.

## The bench board PCB800869: rocker3

The bench board has a 2-way rocker with a centre press (USER, hand-held board): key set `rocker3` = UP, DOWN, PRESS
(OK; held = BACK). No LEFT / RIGHT, no MENU / BACK / POWER key. Navigation:

| situation | UP / DOWN | PRESS | PRESS held (`long`) |
|---|---|---|---|
| closed | quick brightness at once, repeats while held; the quick card hides after `quick_hide` | open the menu (first page; the quick card goes) | hide the quick card |
| list | previous / next row | page row: open; value row: edit; Back: back one page; Exit: close (both at the press) | back one page; first page: close; held on to `menu_close`: the menu closes |
| edit | number: up / down (held: repeats); choice: the one before / the next | done (keeps the value) | done; held on to `menu_close`: the menu closes |
| any open state, no key for the time of Close after | | | the menu closes |

Hint lines (`hints.tsv`): the menu pages show the short list form "{up}{down} choose  press select"; while a value is changed
the line is "{up}{down}" and what the row is for (../osd/STYLE.md "Bottom line").

## Keys on two lines

A board can have its keys on two ADC lines (pin lines `buttons` and `buttons 2`; the reading `idle` is on the first one and its lowest
value is the lowest sample that is idle). The keys service then reads the first line, and the second one only while the
first is idle, so one position at a time counts, as on one line. The debounce sees one number for both, `KEY_SCAN_CODE()` of
`lib/key_scan.h`: the line number over the 5-bit value of the sample. The generator writes the windows in the same codes. A
board with one line keeps plain samples, and nothing of this is in its image. Proof: tests/host/test_svc_keys_lines.c.

## Another ladder on the same board

Copies of a board can carry other resistors behind the keys. The windows are fixed: the start does not measure the idle level and move
them by it (against an earlier plan):

- The idle level is the top of the converter's range on both boards, F8: nothing pulls the line down
  then, and it reads the same whatever the resistors are. It says nothing about where the keys lie.
- A key held at power-on is a normal case (the settings reset below). A start that took this level for idle would lose the keys.

What takes the spread instead is the width of the windows. A key's level is a divider, so resistors 5 % off in opposite ways move it by at
most 6.4 of 256 levels, in the middle of the range; one code of the 5-bit converter is 8. The reader of the files works out for the
code in the middle of each range what the key can give then, and refuses a range that does not hold it (`tools/silmalib/values.py`
`KEY_PARTS`; test_gen_keys.py).
Not in the sum: the converter's own error, and a pull-up that is not on its reference voltage (belief: it is).

A ladder with other values than that is another file, so a board of its own (`../board/variants.md`), with its levels
read while each key is held. Until then its keys do nothing or, where a level falls into the window of another key, that key's work:
a level outside every window is no key.

## The RTD2556T board: buttons5

Five separate buttons, the same as under the factory firmware. Which line and which sample belong to which
button, and what each does, is read from the factory firmware's code: it takes a sample at once, without a debounce of
its own; ours needs 4 equal ones. The user has pressed all five: each level lies in its window.

| button | line, pin | sample | closed | list | edit |
|---|---|---|---|---|---|
| MENU | ADC0, P3.4 | 48 or 50 | open the menu | page row: open; value row: edit; held: close | done; held: close |
| plus | ADC0, P3.4 | 88 | brightness up | previous row | value up; the choice before |
| minus | ADC0, P3.4 | D0 | brightness down | next row | value down; the next choice |
| EXIT | ADC0, P3.4 | 00 | hide the quick card | back one page; first page: close | done |
| POWER | ADC1, P3.5 | D0 | display off; the next press: on | the same, the menu closes | the same |

- No button = F0 and up on both lines (F8).
- EXIT gives the sample 00, and that is the one sample inside the converter's threshold window as a reset leaves it. A sample in
  its window stops the converter for all keys, so `sar_adc_start` sets a window that no sample is in, on every
  line, before the converter runs (`CHIP_SARADC_WINDOW`). Proof: tests/host/test_sar_adc.c, and on the
  board, where MENU still works after EXIT.
- POWER switches the display off and on (`../power/power.md` "Off and on by the POWER key"); in the dark it wakes as every key.
- Settings reset at power-on: hold MENU.
- The menu pages show the short line "{up}{down}  MENU  EXIT" of `hints.tsv`: the board has a page stream of its own
  (`../osd/README.md` "Page stream of a second board").

## Settings reset at power-on (`design:settings-reset`)

A key set names the key of the reset hold in `keysets.tsv` column `reset`; a board whose set has none has no reset hold. When the keys start (RUN) the keys service watches the debounced mask: if within
`reset_window` of `timing.tsv` after the first sample the mask is exactly those keys, and it stays exactly those keys
for `reset_hold`, the service asks the settings store for the defaults (`svc_set_reset()`, `../settings/README.md`
SL.RESET). Any other mask (a release, another key) before that, or no reset keys by the end of `reset_window`, ends the
watch for this power-on. A store that is not read yet (DEBUG before the read arm) refuses with E_BUSY; the service asks
again at every sample until the store takes it.

While the watch sees the reset keys held (and until the store takes the reset) no key gives an event
(`key_event_drop()`): the hold opens no menu, and after the release the keys work as usual. A press of the reset keys
inside `reset_window` that ends before `reset_hold` gives nothing; any other key ends the watch at once and acts as
usual. A release counts at the end of its debounce (`timing.tsv` row `release`, or that of the key set), a shorter bounce does not end the
hold.

The hold works only at power-on: on the running board it would meet the menu's own holds (a held BACK, an
accelerating value), and a thumb resting on a key could reset the board. Settings at any other time: the menu row "Reset all settings"
of the page System ("Confirm row" above). Both ways end in `svc_set_reset()`, which blinks the LEDs once when it takes
the reset (`../led_menu.md` "Reset blink") and posts `EV_OSD_RESET`: the "Settings reset" card.

The "Settings reset" card is the no signal card in its last form, `Settings` and `Defaults` in place of `HDMI` and
`No signal` (`../osd/menu.tsv` page nosig: an enum line whose label column `HDMI|Settings` names one label per
choice, in DP builds `menu_dp.tsv` with a label per input; one value record changes both, `tools/osd_design.py` label_forms). It shows at the quick card place for the
card's hide time (3 s; the no signal card stays), and whatever the setting "Notifications" (it answers a key hold, not a
signal); not with the backlight off (nobody sees it) and not over a shown menu page (the menu row's own value, back to
`Press OK`, answers there). At a power-on reset the backlight is on in both starts (emulator, 2026-12-21): with a
source since the picture (1.4 s after the power), without one since the end of the boot hold (`design:boot-hold`,
3.8 s) until power saving (12.6 s), so the card shows at the reset (5.2 s) in both. A later no signal card shows its own form again.
(measured 2026-12-21 with `tools/gen_osd_page.py --tiles`): a card page of its own costs 782 bytes of the bank 2 part
of the stream (DP builds 814: 466 above POOL_AT), the form on the no signal line 225 bytes of bank 2 and
about 1.1 KB of the tile pool.

PCB800869 (`rocker3`): one ladder line gives one position at a time, so the reset is one key, `press` (the centre):
hold the centre press while the board powers up and keep holding it until `reset_hold` after the keys start (RUN: on the
emulator 0.1 s after the power in a release image, the centre counts as held at 0.23 s and the reset comes at 5.2 s; a
DEBUG image adds its hold-off before RUN, 2.1 s, and its store takes the reset only after the read arm).

## Menu in the firmware (svc/svc_menu.c)

The keys service hands every logical event (for POWER a CLOSE) and, at every sample, its time to the
firmware menu `svc/svc_menu.c`, which runs `lib/osd_menu` over the board's generated table `build/board/<board>/menu_cfg.c`
(code bank 4; the OSD service is in bank 1, the keys service in bank 7). The table is universal data: the pages of `menu.tsv`, the ranges of
`../menu/values.tsv`, the board's key set only through the logical events, the board's LEDs through
`tools/osd_design.py board_rows` (`BOARD_LEDS`: no page Status lights without LEDs), the panel and chip only through the OSD page stream. Each change record goes to the OSD service:
open / page = `svc_osd_page()` + show; close = hide (an edit state is left first, so the next open builds no stale
state); edit / compact = `svc_osd_redraw_edit()`; a value = `svc_osd_redraw_value()` of its row (OSD row = menu row + 1 on a page
with a title); the quick card = `svc_osd_bright()` + `svc_osd_quick_show()`, and `svc_osd_quick_end()` when BACK or
the quick idle time closes it. Drawing the OSD refuses while a page builds or a state change plays (E_ORDER) waits
and is tried again at the next key sample (10 ms). Every key event ends a running page fade first (`svc_osd_key()`,
USER Amendment 17); the menu's own redraws use `svc_osd_redraw_value()` / `svc_osd_redraw_edit()`, which leave a fade
alone, so the values of a page whose fade-in just began do not cut it short. UP / DOWN of the closed menu while
another card is up (the signal card, or a hide still queued) change nothing: the quick card is refused, the value goes
back and the menu stays closed (as before the menu: a value changes only with its card). Each changed value goes to its consumer (`../menu/consumers.tsv`):
Brightness -> the quick card value (`svc_osd_bright`; the backlight follows with `svc_bl`, M3),
Rotation -> `svc_osd_orient`, Position -> `svc_osd_place`, Transparency -> `svc_osd_blend`, Notifications (Off, On, On + delay) -> `svc_osd_card`, the rows of the status lights -> the settings
store itself (`svc_set_put()` with the id `SV_LED_MENU` + the field, `../led_menu.md` "Page and rows"), the rows of the pages Picture,
Source and White balance -> the settings store alone
(`../settings/README.md` "Colour values"; Colour mode and the rows of White balance follow each other); a refusal (E_ARG) puts the old value back. Start values = `menu.tsv`, but
Notifications and Rotation start at the OSD service's build defaults; then the settings store's values
come in (`../settings/README.md` "The menu and the store"): a key change goes to the store through `values_put()`, the
one hook, and the store's load or a DDC/CI change comes back through `svc_menu_values()`.

**Only what the OSD can draw**: the OSD page stream holds pre-built page programs (the pages of
`../osd/STYLE.md` "Page tree" and the cards). `tools/gen_keys.py fw_pages` keeps in the firmware table the first page and
the pages its page rows open, and on them only the rows the OSD can show selected (select records, ../osd/README.md
"Select records") and that have a consumer or need none (page row, Back, Exit). A page row to a page without a page program
stops the build. A page no row opens is left out of the table; its values keep their slots and consumers, so the store's
values reach them.

## Hint line

The hint line of the card comes from `hints.tsv` for the board's key set and the menu state (list / edit): short
English words, arrows as glyph names `{up}` `{down}` `{left}` `{right}`, a short form for narrow panels. The host design
tool and the firmware generator read the same rows; `build/board/<board>/keys_cfg.c` carries the board's rows as strings with
the glyph names kept (the OSD generator maps them to glyph codes).

State `edit` holds the keys alone; the sentence behind them is the row's (`../osd/lines.tsv`, `../osd/STYLE.md` "Bottom line").
State `back` is the name of the menu row Back. The other states of `hints.tsv` are lines of cards, texts that name keys: `input` (the no signal card), `upright`, `side` and
`closed` (the cards of the first start, `../osd/STYLE.md` "First start"). Only the OSD tools read them (`{NAME}` in
`../osd/menu.tsv`); `side` is `-` for a key set without a rocker.

## Open facts

- PCB800869: the key set is known (rocker3; mirrored against the factory firmware). The ladder is known (`hw/boards/pcb800869.conf`,
  ): one line ADC1 (0xFF0A, pin 87), idle 0xF8, centre 0x08-0x1C, sides 0x20-0x30 and 0x38-0x48; ADC0 (0xFF09) is
  not a key (phantom ladder), ADC2 / ADC3 unused; debounce 4 equal-window samples 10 ms apart. The pin needs its SAR ADC function (0x103B = 0x03, spec/chip/rl6492/seq/gpio_safe.tsv): at its reset
  function the line keeps its reset result F8 whatever is pressed. Open: the power path: the rocker has no power key; whether a long press while closed should switch
  power, or the board powers by its supply only, is open (no key is invented for it).
