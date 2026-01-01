# Status lights: the LED settings of the menu

Design of the page Status lights ("simple and working", BL-659). It replaces four pages with colour, style
and level for each of three states, a row of common sets and an exchange of red and green (BL-155 part 3,
BL-602; removed: "What the page was before"). The drivers are those of `led.md`: the red LED's hardware PWM0 and the green
LED's slots on the kernel tick.

What a user wants of the lights: less light at night, no light at all, or another colour for "on" and "waiting". Nothing may
light that was not chosen, less light must be less, and a choice must be seen while it is made.

## States the user sets

| state | when (`power/power.md`) | factory look (PCB800869) | default (the factory look) |
|---|---|---|---|
| With picture | the picture is on (EV_LED_ACTIVE, `board/pcb800869.md` "M2 states" picture active) | green | Green |
| No picture | everything else after the start: the published timing went away or never came (P1, D2; M0 RUN), an input the display refuses or one outside the mode list (RXS_OOR), power saving (P2, EV_LED_SAVE), a key wake without a source (BL-164), the time from the wake by a source to the picture (P4, KW7) | red | Red |

Searching and power saving are one state: searching lasts under 2 s before the saving, and to the user both are "no
picture".

Not user states: BOOT (both dark), the DEBUG hold-off (both lit), SAFE (red blinks every 500 ms) and the reset
blink below keep their fixed looks: they tell a fault or a boot phase and must look the same on every unit.

## Reset blink (BL-165)

When the settings store takes a settings reset (`settings/README.md` SL.RESET: the power-on hold or the menu row
"Reset all settings") it posts EV_LED_WINK after the defaults reached the LED service. The LEDs then blink once over
the shown state: both dark 250 ms, both lit at 100 % for 500 ms (a one-LED
board lights its one LED), then the shown state. Dark first, so the blink shows over any look, a lit one too; both LEDs,
so it reads as none of the user's looks: no setting lights both. A state change or a user value change during the blink ends it at once (the new look wins).
Never over SAFE or the DEBUG hold-off: their fixed looks tell a fault or a boot phase. `svc/svc_led.c`
LED_WINK_DARK_MS / LED_WINK_LIT_MS, `tests/host/test_svc_led.c` test_wink.

## Page and rows

The page `Status lights`, opened by its row on the page Settings (`osd/STYLE.md` "Page tree"):

| row | choices | default | line at the bottom |
|---|---|---|---|
| Brightness | 20 %, 50 %, 100 % | 100 % | How bright the light is |
| With picture | Green, Red, Off | Green | The light shows this choice now |
| No picture | Green, Red, Off | Red | The light shows this choice now |
| Back | | | |

- **One brightness for both states**: the wish is "the light is too bright", not "too bright in one state". Dark in
  one state only is the choice Off of its row.
- Three steps: what both LEDs make exactly and the eye tells apart (`led.md` "Slots, levels and frequency"). 25 % beside 20 %
  could not be told apart. Below 20 % the green LED would flicker.
- Brightness is an amount (`acts` = `amount`, `keys/README.md` "One press rule"): UP is more light, DOWN is less, and it stops
  at both ends, so one press too many for less light never gives the most light.
- Brightness is the first row: the press that opened the page, given once more, starts a change of the light's
  amount, never of a colour.
- No choice lights both LEDs. "Both" was the accident of BL-659: one press on the row Colour lit the green LED beside the red
  one while the user wanted less red.
- **On the rows With picture and No picture the LEDs show that row's choice**, whatever the monitor's own state is:
  the menu is seen with a picture on, so No picture would else be chosen blind. On every other row, on another page and
  after every way out (BACK, a close, the idle close) the LEDs show the monitor's own state (`svc_led_look()`, called by
  `svc/svc_menu.c` after every key and value). The fixed looks are not changed by it.

### Boards with fewer LEDs (universal, board data)

| board LEDs (`BOARD_LEDS` + LED data) | page |
|---|---|
| 0 | no page and no row Status lights on the page Settings (`tools/osd_design.py` board_rows) |
| 1 | the rows With picture and No picture show On, Off (On = the board's LED, whatever its colour); a stored Green or Red lights the one LED. The firmware of such a board still needs a choice map in `svc/svc_menu.c`; a build check stops it until then |
| 2 | every row |

A board whose LEDs are wired the other way round says so in its data (`tools/gen_board.py`, the colour words of the LED
rows); it is not the user's to set.

## Stored values

`settings/values.tsv`, one byte per state:

| index | name | default | value |
|---|---|---|---|
| 19 | led_picture | 0 (Green, 100 %) | level + 4 x colour |
| 21 | led_nosignal | 4 (Red, 100 %) | the same, always with the same level |
| 20, 22 | led_search, led_swap | | retired: read by the load as below, then 0xFF |
| 12, 13 | volume, audio_mute | | were led_active and led_save |

- level = bits 1:0 (100 / 50 / 20 % = 0, 1, 3; 2 = 25 % of older firmware), colour = bits 3:2 (Green, Red, Off = 0, 1, 3; 2 =
  both LEDs, of older firmware and the fixed looks). The encoding stayed, so the values a user of the older firmware most
  likely has need no change, and older firmware reads a new record right (its searching and Swap take their defaults).
- The range stays 0..47, so that a record of older firmware reaches the load's conversion.
- The menu's rows are the store ids `SV_LED_MENU` + `enum led_menu_field` (`svc/svc.h`): `svc/svc_set.c` splits the bytes and
  writes both for Brightness; `svc/svc_menu.c` only passes the choice numbers on.

## Records of older firmware

At every load `svc/svc_set.c` led_unite makes the two bytes what the menu can show. A record of today comes out as
it went in.

| in the record | after the load |
|---|---|
| colour Both | the colour of the state's default: Green with a picture, Red without. Nobody chose "both" to say something |
| style Breathing or Blink | steady, colour and level kept |
| led_swap 1 | red and green exchanged in both values, so the pins stay as they were (Both: as above) |
| two levels | the lower one of the states that light an LED: no state gets brighter |
| level 25 % | 20 % |
| led_search | not used: searching looks as no signal |

A record from before 2026-12-19 has 0xFF in bytes 19 and 21 and the choices of led_active and led_save in 12 and 13
(led_migrate(), before the range check):

| old value | new value |
|---|---|
| led_active 0 On, 1 Off, 2 Dim | With picture Green 100 %, Off, Green 50 % |
| led_save 0 Off, 1 Breathing, 2 Steady | No picture Off, Red, Red; the level by the row "two levels" above |

`tests/host/test_svc_set.c` test_led_migrate, test_led_unite: every pair of values with and without Swap against a second
model of these tables.

## What the firmware does

- `svc_led` keeps the two bytes and the row the menu shows (`svc_led_values()`, `svc_led_look()`), and sets both LEDs on every
  state change and every change of these. Only SAFE and the reset blink use its timer.
- A look = per LED pin: dark, lit (steady pin) or dimmed: the red LED by `led_pwm_on(duty)` / `led_pwm_off()` (duty 2048 / 819
  of 4096), the green one by `led_soft_set(n, p)` (1 of 2 / 5 slots). With the backlight on PWM0 both take the slots (`led.md`
  "Red LED without PWM0"). Which pin a colour is comes from the board data (`BOARD_LED1_FOR`, `BOARD_LED2_FOR`).
- Flash erases: the tick driver holds the green LED dark during the stall; PWM0 is hardware and keeps its duty.
- DEBUG: `C5 45 o v` makes the change of row o as a key does (`debug_slave.md`).

## What the page was before

| removed (BL-659) | why |
|---|---|
| the choice Both | one press beside the wanted colour; two LEDs lit look like a fault |
| Breathing, Blink | a status light that moves draws the eye; the green LED's breath had two steps at 20 % |
| the pages Look: picture / searching / no signal | three pages with three rows for one wish; the LEDs changed when a page opened, before anything was chosen |
| the row Lit (Always .. Custom) | said by the two colour rows; choosing it threw dimming away (every set wrote 100 %) |
| Swap red / green | the wiring of a unit, now board data; it is known for both boards (`led.md`) |

Board result: (every choice with and without a picture by keys, an older record). On the RTD2556T board: (the pins at every choice). Of the earlier form: (duties, slots, states, the picture's CRC unchanged while an LED dims),
(searching on a refused input, key wake). They hold for the drivers and the states.
