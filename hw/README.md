# Hardware files

One file per board (`boards/`), one per panel (`panels/`). `./silma setup` asks which of each you have and writes the answer into
`silma.conf`; `./silma build` makes the image for that pair. Any board can be named with any panel: whether the two work together is
judged from the values of the two files (`./silma check`), before anything is built.

An image is made from the panel's file: a new panel needs its file and nothing else, whatever its size and resolution. The menu gets
the text size that suits the panel, and the list of timings that a computer reads names what this panel can show. For a new size
the first build takes about half a minute longer, on a panel with very fine pixels up to two. `./silma check` says so when a panel is too
small for the menu (fewer than about 600 lines) or its limits leave no picture. Of a board's file the pins, the LEDs, the wiring of HDMI and of the lanes, the crystal and the drive level go into the image (`make
boardgen` after a change). Flash places, keys and sound still stand in tables of the board too; a gate of the build (`hwfiles`) keeps
the file equal to them.

`./silma check FILE` finds every mistake in a file, says the line, and lists what is still to fill in. A file name is small letters,
digits and `_`, then `.conf`: `pcb800869.conf`. The text printed on the hardware goes into the file (`printed` of a board, `label` of a
panel), in its own spelling. A file with a mistake is left out of `./silma setup` and `./silma list` until it is corrected; the
other files keep working.

`./silma learn` writes both files for a device that is in no list and shows a picture with its own firmware (`spec/learn/README.md`), and
`./silma share BOARD PANEL` puts files with `status = new` into one text for others: `silma-share-BOARD-PANEL.txt`, plain ASCII, first the pair,
then each file line for line under its path, and an end line that shows whether the text is whole.

## The whole format

```
# a note for people                      the tools skip everything after a #
[part]                                   a part starts with its name in square brackets
name = value      # a note               one value per line
```

That is all. There is no include, no variable, no formula, no condition and no register name. A value is a word from a short list, a
text, or a number with its unit:

| kind of value | written as | examples |
|---|---|---|
| number with a unit | number, space, unit | `3.3 V`, `50 ms`, `205.21 MHz`, `2.7 Gb/s`, `9.7 in`, `8 bit` |
| two numbers | `A x B` | `2048 x 1536`, `196.608 x 147.456 mm`, `12 x 18.5 mA` |
| a range | `A .. B`, `up to B`, `from A`, or one value | `83 .. 218.7 MHz`, `up to 2000 us`, `from 23 Hz`, `12 V` |
| a connector | one of the names of `connectors.conf` | `edp 30 contacts` |
| a choice | one of the words | `edp`, `yes`, `works`, `led strings` |
| a list | commas | `1.62 Gb/s, 2.7 Gb/s` |
| a pin | pin, kind, meaning of its level | `pin 78, push-pull, on high`; `P6.2, push-pull, on low` |
| a place in the flash | start, length | `0x5F000, 4 KB` |
| not known | `not known`, `not measured`, `not read yet` | only where a missing fact is safe to carry |

A value that is not known is written as such, never guessed. The pair check then says which missing fact stops a new pair. Plain
bounds catch typing mistakes: a link has 1, 2 or 4 lanes; a panel supply is 1 to 20 V; a diagonal is 1 to 100 inches.

## A panel file

| part | lines | meaning |
|---|---|---|
| `[panel]` | name, label, status, size, active area, resolution, colour depth | what it is; `label` is the text on its sticker |
| `[connection]` | kind, connector, lanes, lane speeds, use lane speed, spread, stream timing ignored, supply | how it connects; `supply` is the voltage of the panel logic |
| `[backlight]` | kind, strings or supply | `led strings` = bare LEDs that need a driver; `own driver` = the panel takes a supply |
| `[timing]` | pixel clock, refresh, h total, h sync, h back porch, v total, v sync, v back porch | the panel's own timing, from the data sheet |
| `[power]` | seven waits in ms | the shortest waits of the data sheet's power sequence |
| `[limits]` | pixel clock, vertical blank, refresh, h total, v total, v total in a window, v front porch, variable refresh blank (may be left out) | what the firmware allows by default, and in the other two parts' place when they are not there. The last one is the longest vertical blank of a single frame when the source changes its refresh; without it the line vertical blank counts |
| `[seen working]` | optional | limits that were watched on a real panel; the firmware tries to stay inside these first |
| `[limits preferred]` | optional, in place of `[seen working]` | limits to stay inside first that nobody has watched yet |
| `[limits experimental]` | optional | used only when the user has switched experimental modes on |
| `[reports]` | ids | what the panel answers when it is asked for its id, like `APP C116`; up to four, with commas. Silma lights only a panel that gives one of them. With `not read yet` the panel's own resolution has to be the one of `[panel]`. `./silma status` shows what the panel answers. One more for your own image: `accept panel id = XMP 0133` in `silma.conf` (`spec/edp/panel_id.md`) |

## A board file

| part | lines | meaning |
|---|---|---|
| `[board]` | name, printed, chip, status, crystal, flash, buttons, audio | what it is; `printed` is the text on the circuit board; `chip` is the text on the largest chip, one of the names in `chips/`; `buttons` is a key set of `spec/keys/keysets.tsv` |
| `[inputs]` | hdmi, usb-c, vga | which inputs it has and how far each is |
| `[vga]` | syncs, timing list | only with a line `vga` in `[inputs]`. `syncs` = `separate` (H and V each on its own wire, the plain VGA cable), `on green` or `composite`; `timing list` = who answers a computer that asks for the timings: the `chip`, a small memory chip beside the connector (`own memory`) or `none`. Images can use `separate` and `chip` so far (`spec/vga/README.md`, "On a board"). The pins are fixed in the chip and need no line |
| `[hdmi]` | receiver port, ddc channel, swap blue-red, swap polarity | how the HDMI connector is wired to the chip; `ddc channel` = the chip's two-wire bus behind the connector, on which a computer reads the list of timings. The images know channel 1 only |
| `[panel port]` | kind, connector, lanes, lane speed, lane order, lane polarity, drive, pre-emphasis, supply, backlight | what the board offers a panel. `lane order` = the chip's lane behind lane 0, 1, 2 and 3 of the panel; `lane polarity` = `swapped` when the two wires of every lane are. `backlight` is `none`, `led strings` (the board drives bare LEDs) or `supply 12 V` (a feed for a panel with its own driver) |
| `[adapter NAME]` | name, backlight, backlight switch | a small board between this board and a panel, and what it adds |
| `[option NAME]` | question, choices, default, one line per choice | a thing that differs between copies of the board; `./silma setup --all` asks it |
| `[pins]` | one line per pin whose use is a choice of the board | a pin that is not listed and has no fixed job in the chip is never written |
| `[protected flash]` | places | what no image ever writes; `keys of the board` must be known before the status can be `works` (`none` = nothing to keep) |

### A pin line

`USE = PIN, WORDS`, for example `panel supply = pin 78, push-pull, on high`.

- PIN: the number of the pin on the chip (`pin 78`) or its port name (`P6.2`: port 1 to 9 or A to D, a point, bit 0 to 7).
- how the pin drives: `push-pull` or `open drain`; `input` for a pin that is only read.
- which level means what: `on high` / `on low` (a switch), `show low` / `show high` (hdmi hot plug: the level that tells the computer a
  monitor is there), `protect low` / `protect high` (flash write protect), `mute high` / `mute low` (amplifier).
- `pwm N` (backlight dimming: the chip's dimming output number N; `reversed` after it when a high level makes the screen darker),
  `analog` (buttons), a colour (`red`, `green`, `blue`, `white`, `amber`) for a led.
- `hold N = PIN, KIND, released` (or `low`, `high`): a pin whose use nobody knows and which the factory firmware keeps in one state all the
  time. Silma keeps it in that state and never moves it.
- `with picture N = PIN, KIND, on high` (or `on low`): a pin whose use nobody knows and which the factory firmware switches with the picture. No image
  does that yet: a board with such a line can be written and checked, not built.

The uses: panel supply, backlight enable, backlight dimming, display supply, usb-c power out, hdmi hot plug, hdmi 5 V detect, flash write
protect, amplifier mute, led 1, led 2, buttons, buttons 2, hold N, with picture N. The firmware knows the safe state of each use; the
file says only which pin it is and which level means "on". The lines stand in the order in which the pins are made safe at start; the
backlight goes off before the panel supply whatever the order.

## The other files

- `connectors.conf`: one line per connector, a name and what it is. A name stands for one arrangement of contacts, not only for their
  number. A connector that is not in the list gets a new line there first; then a board and a panel file can use the name.
- `tested.conf`: the pairs somebody has run. The first line of a board is the pair that a plain `make BOARD=` builds. A new pair is built only when every check passed and `silma.conf` says `untested = yes`.
- `chips/`: what the pair check needs of a chip. The board names its chip; nobody picks one.

## status

`works` = shows a picture as a monitor; only such a board must have every fact filled in. `test images only` = the project has it on a
bench, and no image for users exists. `new` = a file somebody has started.
