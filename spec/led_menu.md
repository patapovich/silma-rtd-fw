# LED menu: every colour, style and level per state (BL-155 part 3)

Design of the LED settings that replace the rows 'Active' (On | Off | Dim) and 'Power save' (Off | Breathing |
Steady) of `osd/menu.tsv` page "led" (every possible choice per state, red <-> green, neither, only
one, swap; a Preset row with the common sets). The drivers it uses are done: the red LED's hardware PWM0
(`led.md`, part 1) and the green LED's software PWM on the kernel tick (`led.md` "Green LED", part 2). This file is
the design; the code stage follows it (section "Code plan").

## States the user sets

| state | when (`power/power.md`) | factory look (PCB800869) | default (the factory look) |
|---|---|---|---|
| Picture | the picture is on (EV_LED_ACTIVE, `board/pcb800869.md` "M2 states" picture active) | green steady | Green, Steady, 100 % |
| Searching | the published timing went away or never came, before power saving (P1, D2; M0 RUN), also an input outside the mode list (RXS_OOR: panel on, "not supported" card) | red steady | Red, Steady, 100 % |
| No signal | power saving after `nosignal` (P2, EV_LED_SAVE), and a key wake without a source (BL-164: the LED keeps the no-signal look while the panel is awake) | red steady | Red, Steady, 100 % |

Not user states: BOOT (both dark), the DEBUG hold-off (both lit) and SAFE (red blinks every 500 ms) keep
their fixed looks: they tell a fault or a boot phase and must look the same on every unit. 'Swap colours' applies to
them too (it describes the wiring, below).

## Choices per state

| setting | choices (menu order = stored order) | meaning |
|---|---|---|
| colour | Green, Red, Both, Off | which LED lights: Both = the two LEDs together, in phase, at the same level and style; Off = both dark (style and level are kept but unused) |
| style | Steady, Breathing, Blink | Steady = the level all the time; Breathing = a slow fade between dark and the level; Blink = the level on, then dark |
| level | 100 %, 50 %, 25 %, 20 % | the light of the lit phase; 100 % = the steady pin (no PWM); 50 / 25 / 20 % = `led.md` levels: red PWM0 duty 2048 / 1024 / 819, green software PWM periods 2 / 4 / 5 with one lit slot |

The level choices are the ones both LEDs make exactly (`led.md` "Slots, levels and frequency": the green LED cannot
make 10 %), so Both mixes evenly at every level. 'Swap colours' Off | On (default Off): On exchanges red and green at
the pin level for a board or case wired the other way; it is a property of the unit, not of a state.

### Style timing

| style | timing | reason |
|---|---|---|
| Blink | 0.5 s at the level, 1.5 s dark (period 2 s) | slower and uneven against SAFE's even 1 Hz, so a user's blink never reads as the fault blink |
| Breathing | period 4 s: 16 steps up and 16 steps down of 125 ms (LED timer TMR_LED); step k (0..16) gives the level x (k / 16)^2 | the square follows the eye (a linear duty looks fast at the dark end); 4 s = today's 3 s pulse made calmer |

Breathing on each LED:

- Red (PWM0, 4096 steps): duty = 4096 x k^2 / (256 x den) rounded to the nearest count, with den = 1 / 2 / 4 / 5
  for 100 / 50 / 25 / 20 % (the top step gives 4096 / 2048 / 1024 / 819, the level duties); k = 0 = the steady dark
  pin, 4096 = the steady lit pin.
- Green (tick slots, periods <= 5 for the 200 Hz floor): only the slot fractions 0, 1/5, 1/4, 1/3, 2/5, 1/2, 3/5,
  2/3, 3/4, 4/5 and 1 exist; each step takes the largest fraction not above the exact light level x k^2 / 256. At
  100 % the green breath has 9 of them (the squares of k / 16 pass 1/5 and 2/3 between two steps: dark up to k = 7,
  then 1/4 at k = 8); at 20 % it has two (dark, 1/5): a slow soft blink (counted by `tests/host/test_svc_led.c`). Documented, not a
  fault: the green pin has no PWM (`led.md` "What the board allows").
- Both: the two LEDs take the same step at the same time (one timer).
- A state shows its breath from the top step (a state change shows its level at once), then goes down.

### Reset blink (BL-165)

When the settings store takes a settings reset (`settings/README.md` SL.RESET: the power-on hold or the menu row
"Reset all settings") it posts EV_LED_WINK after the defaults reached the LED service. The LEDs then blink once over
the shown state: both dark 250 ms, both lit at 100 % for 500 ms (Both is the two pins: the same with Swap; a one-LED
board lights its one LED), then the shown state from its first phase (a breath from its top, a blink lit). Dark first,
so the blink shows over any look, a lit one too; both LEDs, so it reads as none of the user looks of the factory
defaults (green, red). A state change or a user value change during the blink ends it at once (the new look wins).
Never over SAFE or the DEBUG hold-off: their fixed looks tell a fault or a boot phase. `svc/svc_led.c`
LED_WINK_DARK_MS / LED_WINK_LIT_MS, `tests/host/test_svc_led.c` test_wink.

## Swap and the pins

The LED service works in colours; one table of the board's LED data turns a colour into a pin and its dimming method
(today PCB800869: red = LED1, pin 45, PWM0; green = LED2, pin 46, tick slots). Swap On exchanges the two pins of the
table: 'Red' then lights pin 46 by tick slots and 'Green' pin 45 by PWM0. Every level of the menu works on either
pin, so a swapped unit keeps every choice.

## Boards with fewer LEDs (universal, board data)

| board LEDs (`BOARD_LEDS` + LED data) | LED pages |
|---|---|
| 0 | hidden (as today, `tools/gen_keys.py` PAGE_NEEDS) |
| 1 | colour rows show On, Off (On = the board's LED, whatever its colour); no Swap row; a stored Green / Red / Both lights the one LED; the style rows stay; the level rows only if the LED's pin can dim (PWM pin or tick slots) |
| 2 | every row |

## Pages and rows (two pages: the OSD memory)

One page with every row does not fit the OSD memory of the bench panel: every choice of an enum row has its tiles
loaded with the page (`osd/STYLE.md` "Memory"), and the 11 rows need 152 tiles = 11115 words at the menu's text size
(limit 10240 - 216 headroom = 10024), which would force the whole menu set down to the small 12 x 18 cell mode.
Measured with `tools/osd_design.layout_pages` on the board profile (lp097qx1, key set rocker3), the menu set
(info, picture, quick) plus the page, 24 x 36 cells, em 33, at 0 and 90 degrees (AUTO, bl-155e):

| layout | page tiles | page words | room left of 10024 | new tiles in flash |
|---|---|---|---|---|
| one page "LED", 11 rows | 152 | 11115 | -1091 (does not fit) | - |
| page "LED": Preset, Picture, Searching, No signal, Swap colours | 84 | 6132 | 3892 | 74 |
| page "LED style": Picture / Searching / No signal style and level | 99 | 7253 | 2771 | 99 |

two pages, in this order after the picture page:

| page | row | label (short) | choices | default |
|---|---|---|---|---|
| LED | Preset | Preset | Factory, No signal only, Picture only, All off, Custom | Factory |
| LED | Picture | Picture | Green, Red, Both, Off | Green |
| LED | Searching | Searching | Green, Red, Both, Off | Red |
| LED | No signal | No signal | Green, Red, Both, Off | Red |
| LED | Swap colours | Swap | Off, On | Off |
| LED style | Picture style | Pic. style | Steady, Breathing, Blink | Steady |
| LED style | Picture level | Pic. level | 100 %, 50 %, 25 %, 20 % | 100 % |
| LED style | Searching style | Search style | Steady, Breathing, Blink | Steady |
| LED style | Searching level | Search level | 100 %, 50 %, 25 %, 20 % | 100 % |
| LED style | No signal style | No sig. style | Steady, Breathing, Blink | Steady |
| LED style | No signal level | No sig. level | 100 %, 50 %, 25 %, 20 % | 100 % |

The pages are drawn by the OSD page stream once it has page programs for them and select records for their rows
(open item OSD-MENU-DRAW, `keys/README.md` "Only what the OSD can draw"): until then the firmware menu table leaves
them out like today's LED page, the values are reached by the store (load, DEBUG set) and the consumer code is
host-tested. The flash cost of the 173 new tiles (24 x 36, 2-bit, zero-run packed in the pool banks) is checked by
the stream build of that work (`tools/gen_osd_page.py --tiles`), not here.

## Preset row (derived, not stored)

| preset | Picture | Searching | No signal |
|---|---|---|---|
| Factory | Green, Steady, 100 % | Red, Steady, 100 % | Red, Steady, 100 % |
| No signal only | Off | Red, Steady, 100 % | Red, Steady, 100 % |
| Picture only | Green, Steady, 100 % | Off | Off |
| All off | Off | Off | Off |
| Custom | any other set | | |

- 'No signal only' lights the LED whenever there is no picture: Searching is a no-signal state for the user too
  (USER example "red only when there is no signal").
- The row shows the preset the three states match (an Off state matches whatever its style and level are);
  otherwise Custom. It has no stored value: it is computed from the state values after the load and after every
  change, so a change in a state row shows Custom at once.
- Choosing a preset writes the three state values (colour, Steady, 100 % for a lit state; Off keeps the stored style
  and level). Swap is not part of a preset.
- Choosing Custom brings back the last custom set of this power-on (kept live, not saved; a loaded custom set
  counts) if there is one; with no custom set yet the store refuses it and the menu skips it in the direction of the
  press like any refused choice (`osd/STYLE.md` "No silent choice", every press shows a new choice),
  so the press lands on the next preset.
- In the firmware (bl-155f2) the store owns the Preset: `svc/svc_set.c` works it out from the three state values
  (`svc_set_get(SV_LED_MENU + LED_MF_PRESET)`), writes a preset's three values as key changes and keeps the custom
  set (no set between two writes of a preset counts); `svc/svc_menu.c` only passes the choice indexes on (code bank
  1 had 124 bytes left in the DP release image: the menu part costs 50, the rest sits with the store in bank 6).

## Stored values (`settings/values.tsv`)

The record payload has 24 value bytes and before them used 0..18 (18 = aspect); the 10 new settings do not fit as one byte each.:
one byte per state holds its three choices, plus one byte for Swap:

| index | name | range | default | value |
|---|---|---|---|---|
| 19 | led_picture | 0..47 | 0 (Green, Steady, 100 %) | level + 4 x colour + 16 x style |
| 20 | led_search | 0..47 | 4 (Red, Steady, 100 %) | the same |
| 21 | led_nosignal | 0..47 | 4 (Red, Steady, 100 %) | the same |
| 22 | led_swap | 0..1 | 0 | 0 Off, 1 On |
| 12 | (reserved) | - | - | was led_active; read only by the migration below |
| 13 | (reserved) | - | - | was led_save; read only by the migration below |

- level = value bits 1:0 (100 / 50 / 25 / 20 % = 0..3), colour = bits 3:2 (Green, Red, Both, Off = 0..3), style =
  value / 16 (Steady, Breathing, Blink = 0..2): every value 0..47 is a valid set, so the store's plain range check
  (SL.LOAD) is the whole check and the decode is shifts and masks only.
- Indexes 12 and 13 are never reused (values.tsv rule); the store writes them as 0xFF from now on.
- Payload version stays 1: an older record has 0xFF in bytes 19-22 (above every maximum), so SL.LOAD gives the new
  values their defaults first and the migration then replaces them. An older firmware reading a new record finds
  0xFF in 12 / 13 and takes its own defaults for those two only.

### Migration of the old rows

At the load, when byte 19 or 21 came back out of range and the old byte 12 or 13 is in range, the new value comes
from the old one; the next save writes the new form (and 0xFF in 12 / 13):

| old value | new value |
|---|---|
| led_active 0 On | led_picture Green, Steady, 100 % |
| led_active 1 Off | led_picture Off (Steady, 100 %) |
| led_active 2 Dim | led_picture Green, Steady, 50 % (the user asked for a dim LED; Dim was On until now) |
| led_save 0 Off | led_nosignal Off (Steady, 100 %) |
| led_save 1 Breathing | led_nosignal Red, Breathing, 100 % |
| led_save 2 Steady | led_nosignal Red, Steady, 100 % |
| (none) | led_search Red, Steady, 100 % (it had no setting), led_swap Off |

## What the firmware does

- `svc_led` keeps the three state bytes and Swap (from the store's load and the menu), shows the state's look on
  every state change and value change, and runs the style with its one timer (TMR_LED: Blink phases, Breathing
  steps); SAFE keeps its own 500 ms toggle on the same timer.
- A look = per LED pin: dark, lit (steady pin), or dimmed: pin 45 by `led_pwm_on(duty)` / `led_pwm_off()`, pin 46
  by `led_soft_set(n, p)`. Both LEDs change in one service step. The two-pin write `gpio_leds()` stays for the steady
  ends; it already leaves a dimmed pin 46 to the tick driver.
- Flash erases: the tick driver's erase hook (part 2) keeps pin 46 dark during the stall; PWM0 is hardware and keeps
  its duty through the stall, so pin 45 needs nothing.
- Linking: the LED drivers move from the core test images to every image of a board with a dimmable LED
  (LED_SOFT_IMAGE: a board with a second LED on a pin without PWM; the PWM0 driver: a board LED on a PWM0 pin). The
  release cost (bank 0 / common area for the tick slot work, the drivers' bank) is measured against main's build in
  the code stage, never guessed.

## Code plan (stage cut)

1. Code (bl-155f): `settings/values.tsv` rows 19-22 (18 went to the aspect row first) + reserved 12 / 13, migration in the settings load, host test
   of every old value; `osd/menu.tsv` the two pages (rows above, notes), `tools/gen_keys.py` page "ledstyle" needs
   and the one-LED rule (choices On | Off, no Swap row, level rows by the LED data), `menu/consumers.tsv`,
   `svc_menu` values_put / svc_menu_values() pack and unpack the state bytes, the derived Preset slot; `svc_led`
   looks + styles + Swap through the board LED table; board LED data (colour, pin, dimming method per LED);
   LED_SOFT_IMAGE / PWM0 linking widened; host tests: every state x colour x style x level (pins, PWM0 duty, slot
   bytes per step), Swap, presets and Custom, migration; the CI build of the touched scope with release + debug.
   Done in two cuts. Store and service (bl-155f): the values.tsv rows, the retired rows (`tools/gen_settings.py`
   save = retired: record byte, range and default 0xFF, SV_RETIRED_<NAME> / _MAX for the migration), the migration
   in the store's load (`svc/svc_set.c` led_migrate(), `tests/host/test_svc_set.c` every old pair and the new form),
   `svc_led_values(pic, search, nosig, swap)` and the looks, styles and Swap in `svc/svc_led.c` with the board's LED
   data (`board/pcb800869/board.h` BOARD_LED1_FOR / BOARD_LED2_FOR), both LED drivers linked in every image
   (`spec/build/modules.tsv`; the tick driver masks EA, not ET2: `led.md` "What the firmware does"), the old menu
   rows Active / Power save without a consumer (`menu/consumers.tsv`); `tests/host/test_svc_led.c` every state x
   colour x style x level x Swap against an independent model. Release cost measured against the base build (BL-155
   part 3 design commit, `make firmware`): bank 0 + common area +1078 B (svc_led +691, led_pwm +144, led_soft +173,
   Timer2 handler +61, gpio +9), 40719 -> 41797 code bytes; no DATA and no bit variable (the IRAM of the DEBUG and
   LAB images is nearly full: the green fraction in XDATA with byte products, the saved EA in an XDATA byte). Menu (bl-155f2): the two pages in `osd/menu.tsv`, one
   consumer per row in `menu/consumers.tsv` (their names sort in the order of `enum led_menu_field`, checked at build
   time), the store ids `SV_LED_MENU` + row (`svc/svc.h`) through the store's own get / put, the Preset and the
   custom set in `svc/svc_set.c`, `lib/osd_menu` value slots 16 -> 24 (the firmware table keeps the slots of every
   page: 20), `tools/gen_keys.py` page "ledstyle" needs and the one-LED rule (On | Off, no Swap row; host-tested in
   `tests/host/test_gen_keys.py`; the firmware of a one-LED board still needs a choice map in `svc_menu`, a build
   check stops it until then); host tests `test_svc_set` (every part x choice, the Preset of all 48^3 triples
   against the table, presets from a custom set, Custom back and refused) and `test_svc_menu`. Release cost: code
   bank 1 +50 B (312 -> 262 free; DP release 74 free), the OSD page stream unchanged (66585 / 71323 bytes).
   Not done: level rows by the LED's dimming data (every board LED today dims).
2. Emulator + bench (bl-155g): an emulator run of the DEBUG image with the values put through the DEBUG settings path
   (pin levels, PWM0 duty and the slot bytes per state, LED models of part 1 / 2); bench gate on the merged main's
   DEBUG image: per state the PWM0 rows, P10.1E, FE0E / FE0F and the slot bytes read back over 0x35, and the
   picture CRC unchanged while an LED dims (left open by part 2). No photo, no eyes.
3. The two OSD pages: page programs + select records with OSD-MENU-DRAW (OSD owner), proven by the stream build.

## Open facts

| id | question | belief now | test |
|---|---|---|---|
| OF-LED-BREATHFLICK | Does the green breath's coarse step (two levels at 20 %) read as flicker rather than a fade | acceptable: 125 ms steps of a level the tick makes exactly; no eye test, the design says what it is | none planned (USER review point if wanted) |
| OF-LED-PRESETUX | Is a skipped Custom choice (no custom set yet) clear enough without a message | yes: the press goes on to the next preset, like every refused choice (`osd/STYLE.md` "No silent choice") | menu UX review with the pages drawn |
