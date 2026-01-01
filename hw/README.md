# Hardware files

One file per board (`boards/`), one per panel (`panels/`). `./silma setup` asks which of each you have and writes the answer into
`silma.conf`; `./silma build` makes the image for that pair. Any board can be named with any panel: whether the two work together is
judged from the values of the two files (`./silma check`), before anything is built.

An image is made from the panel's file: a new panel needs its file and nothing else, whatever its size and resolution. The menu gets
the text size that suits the panel, and the list of timings that a computer reads names what this panel can show. For another
panel than the one a board usually has the first build takes about half a minute longer, with very fine pixels up to two.
`./silma check` says so when a panel is too small for the menu (fewer than about 600 lines) or its limits leave no picture.

For the people who build the firmware (somebody who only writes a file needs none of this): of a board's file the chip, the pins, the
LEDs, the wiring of HDMI and of the lanes, the kind of sound, the dimming, the crystal, the drive level and the buttons go into the image:
`make` makes the C files of every board from them when it starts, in `build/board/`. The places in the flash follow from `flash`, `flash status` and
`[protected flash]` and from the project's table for a flash of that size (`spec/flash/README.md` "Places"). `infrared = fitted` and, on another line than `backlight dimming`, the
words `with option NAME` are for the file of a new board: no release image has infrared, and none takes the other from the file, so the gate refuses them in the
file of a board that has images. Another gate (`hwdata`) keeps code out: no file is written for a board, and
no shared source, tool or table of `spec/` is for one board or one panel. It has no list of exceptions.

`./silma check FILE` finds every mistake in a file, says the line, and lists what is still to fill in. A file name is small letters,
digits and `_`, then `.conf`: `pcb800869.conf`. The text printed on the hardware goes into the file (`printed` of a board, `label` of a
panel), in its own spelling. A file with a mistake is left out of `./silma setup` and `./silma list` until it is corrected; the
other files keep working.

## How far a file gets you

- **A new panel: its file is enough, once every line has a value.** A file made from a data sheet alone is enough: for the three lines that no
  data sheet names (`vertical blank`, `v total in a window`, `stream timing ignored`) `not known` is an answer, and `./silma check` says
  what an image takes in their place. Every other open line keeps the file from an image; it can still be checked, kept and shared. With
  a board whose status is `works`, `./silma check BOARD PANEL` says whether the two fit, and `./silma build` makes the image.
- **A new board: its file is not enough yet.** The firmware also needs a table of the pins of the board that are
  never written, and somebody has to prove them on a real board. `./silma check BOARD PANEL` still compares your two files line by
  line (supply, lanes, speed, clock, backlight, connector) and says last that no image exists. What you can do: keep the files,
  `./silma share BOARD PANEL`, and for a device that still runs its factory firmware `./silma learn`.
- `./silma check FILE` lists under "Still to do" what is open, and also every line that is right and that no image can follow yet.

`./silma learn` writes both files for a device that is in no list and shows a picture with its own firmware (`spec/learn/README.md`), and
`./silma share BOARD PANEL` puts files with `status = new` into one text for others: `silma-share-BOARD-PANEL.txt`, plain ASCII, first the pair,
then each file line for line under its path, and an end line that shows whether the text is whole. A shared file carries letters,
digits and plain signs only: no quote sign, no `< > | $` and no backslash, in notes too. `./silma check FILE` names such lines of a file with
`status = new`. (The project's own files have quote signs in notes; they are never shared.)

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
| a place in the flash | start in capital hex, length in KB | `0x5F000, 4 KB` |
| a supply that a jumper chooses | every voltage it can choose | `by jumper: 3.3 V, 5 V, 12 V` |
| not known | `not known`, `not measured`, `not read yet` | on the lines named under "Three rules" below |

A value that is not known is written as such, never guessed. The pair check then says which missing fact stops a new pair. Plain
bounds catch typing mistakes: a link has 1, 2 or 4 lanes; a panel supply is 1 to 20 V; a diagonal is 1 to 100 inches.

Three rules for the person who writes a file:

- **A line that must be there and that you cannot fill: `not known`.** A board file with `status = new` may say it on any line, a
  panel file with `status = new` on every line of `[power]` and `[limits]` and on `spread`, `stream timing ignored`, the syncs and the
  back porches. The file is then kept, listed and shared; no image is made from it, but for the three lines named above. If the tool refuses `not known` on a line, that
  line is one the checks cannot do without: find the fact first.
- **A fact that has no line: a note.** Write it after a `#` on the line it belongs to (the type of a part, a measured value, the
  number of a jumper). Nothing reads a note, the next person does. Never bend a fact into a line that means something else.
- **A measured voltage is written as the value it is meant to be** (`3.3 V`, the measured 3.29 V in the note). The pair check takes
  two voltages within 5 % as the same.

## A panel file

| part | lines | meaning |
|---|---|---|
| `[panel]` | `name`, `label`, `status`, `size`, `active area`, `resolution`, `colour depth` | what it is; `label` is the text on its sticker |
| `[connection]` | `kind`, `connector`, `lanes`, `lane speeds`, `use lane speed`, `spread`, `stream timing ignored`, `supply` | how it connects; `supply` is the voltage of the panel logic. Each line: "From a data sheet" below |
| `[backlight]` | `kind`, `strings` (may be left out), `supply` (may be left out) | `kind`, and then one of the other two. `kind = led strings`: bare LEDs that need a driver outside; the line is `strings = 6 x 20 mA` (how many, the current of each). `kind = own driver`: the driver is in the panel; the line is `supply = 5 .. 21 V` (what the driver takes). What the data sheet says about the dimming input of such a driver has no line: a note |
| `[timing]` | `pixel clock`, `refresh`, `h total`, `h sync`, `h back porch`, `v total`, `v sync`, `v back porch` | the panel's own timing: the column "typical" of the data sheet. The front porches are not written: they are what is left of the totals. The pair check takes its pixel clock from here (h total x v total x refresh) |
| `[power]` | `supply on to link start`, `wait for panel ready`, `panel ready to link training`, `picture to backlight`, `backlight off to picture off`, `picture off to supply off`, `supply off to supply on` | the waits of the data sheet's power sequence |
| `[limits]` | `pixel clock`, `vertical blank`, `refresh`, `h total`, `v total`, `v total in a window`, `v front porch`, `variable refresh blank` (may be left out) | what the firmware allows by default. A data sheet that gives only one end of a range: write that end (`up to 275 MHz`), and `./silma check` says which other end an image needs. Each line: "From a data sheet" below |
| `[seen working]`, may be left out | `pixel clock`, `line rate`, `vertical blank`, `refresh`, `h total` | limits that were watched on a real panel; the firmware tries to stay inside these first |
| `[limits preferred]`, may be left out | `pixel clock`, `line rate`, `vertical blank`, `refresh`, `h total` | in place of `[seen working]`: limits to stay inside first that nobody has watched yet |
| `[limits experimental]`, may be left out | `pixel clock`, `vertical blank`, `refresh`, `h total` | used only when the user has switched experimental modes on |
| `[measured light]`, may be left out | `white`, `black` | the light of a full white and a full black picture with the backlight fully on, in cd/m2, read with a light meter. With `HDR = On` the source is told both numbers and fits its picture to them. Only readings, never the data sheet: without the part the source uses its own default |
| `[reports]` | `ids` | what the panel answers when it is asked for its id, like `APP C116`: the three letters of its maker, a space, and its product number as four hex digits (0-9, A-F). Up to four, with commas. A program that reads the panel on a computer may print the product number in decimal ("Model: 6707"): that is `1A33` here. A wrong id keeps the panel dark, so when you are not sure which form you have, write `not read yet`. Silma lights only a panel that gives one of them. With `not read yet` the panel's own resolution has to be the one of `[panel]`. `./silma status` shows what the panel answers. One more for your own image: `accept panel id = XMP 0133` in `silma.conf` (`spec/edp/panel_id.md`) |

### From a data sheet

Nobody has measured a new panel, so its file is the data sheet in these words. `not known` where the data sheet is silent.

| line | what it is | in a data sheet |
|---|---|---|
| `colour depth` | the bits per colour the panel takes over its link | "16.7M colours" = `8 bit`, "262K" = `6 bit`, "1.07G" = `10 bit`. A panel that makes more shades by flicker ("6 bit + FRC, 16.7M") is written with what it takes: `8 bit`, the rest in a note |
| `connector` | a name of `connectors.conf` | the name says which contact carries what. Equal numbers of contacts are not enough: compare the contact table of your data sheet with the one of that name in `connectors.conf`, the supply contacts first. The same table: write the name. Another one: a new name. No table to compare: `not known` |
| `lane speeds` | every speed the panel can run | "link rate": 1.62, 2.7 or 5.4 Gb/s per lane |
| `use lane speed` | the one of them Silma runs | the lowest that carries the picture. A lane carries 0.8 of its speed as picture (2.7 Gb/s: 2.16); the picture needs pixel clock x 3 x colour depth. `./silma check BOARD PANEL` reckons it and stops when the speed is too low |
| `spread` | `on` = Silma lets the clock of the link swing a little (less radio noise) | `on` only when the data sheet says the panel takes it ("SSC", "down-spread supported"). In every other case `off`, also when the data sheet is silent: it works with every panel |
| `stream timing ignored` | `yes` = the panel shows the picture by the picture's own start and end and does not need the timing numbers sent beside it | "MSA timing parameters ignored: supported". `no` when it says "not supported". `not known` when it says nothing: Silma asks the panel at every start and uses it only when the panel says it can |
| `supply` | the voltage of the panel's logic | "VDD", "VCC": the typical value |
| `supply on to link start` | from supply on until Silma's signals start | the shortest time from supply on to the first signals or to a usable AUX channel; where only a rise time of the supply is given, its longest value |
| `wait for panel ready` | the longest Silma waits for the panel to say it is ready | "supply on to HPD high": the largest value (this is the one wait that is a longest time) |
| `panel ready to link training` | after the ready signal, before Silma starts the link | "HPD high to link training": the smallest value |
| `picture to backlight` | picture there, then light | "valid video to backlight on": the smallest value |
| `backlight off to picture off` | light off, then the picture | the smallest value |
| `picture off to supply off` | picture off, then supply off | the smallest value; `0 ms` is a value |
| `supply off to supply on` | how long the supply stays off before it may come on again | the smallest value. Too short harms a panel: never round down |
| `[limits] pixel clock`, `refresh`, `h total`, `v total` | what Silma may run | the columns "min" and "max": `132 .. 150 MHz`, `48 .. 60 Hz` |
| `[limits] v front porch` | the fewest lines between the last picture line and the sync | its "min", or the one value given, as `from 3` |
| `[limits] vertical blank` | the longest time without picture lines in one frame, in us | no data sheet names it. `not known`: an image takes (largest v total - lines of the picture) x (h total / pixel clock), with the typical h total and pixel clock: 220 lines of 15 us are 3300 us. With no largest v total it takes the blank of the panel's typical timing. A measured limit is written, as `up to 2000 us` |
| `[limits] v total in a window` | the smallest v total while the picture does not fill the panel's full height (black bars above and below) | no data sheet names it. `not known`: an image takes the typical v total, or the smallest one and 8 lines where that is more. Somebody who has tried a smaller one on the panel writes it, as `from 1553` |
| `variable refresh blank` | the longest vertical blank of one single frame while the source changes its refresh | measured; leave the line out. Without it `vertical blank` counts |
| `line rate` (in `[seen working]`) | lines per second, in kHz | measured |

`[seen working]` is for what somebody watched on a real panel: a file made from a data sheet has no such part.

## A board file

| part | lines | meaning |
|---|---|---|
| `[board]` | `name`, `printed`, `chip`, `status`, `crystal`, `flash`, `flash status` (may be left out), `buttons`, `audio`, `interrupt lines`, `infrared` (may be left out), `frame memory` (may be left out) | what it is; `printed` is the text on the circuit board; `chip` is the text on the largest chip, one of the names in `chips/`; `buttons` is a key set of `spec/keys/keysets.tsv` (the set with your buttons; `+` and `-` are its `up` and `down`). `audio` = how the sound leaves the chip: `dac` as an analog signal (a headphone jack, or an amplifier and speakers behind it), `dout` as a digital signal to another chip, `none`. `flash` = the size and the three bytes of the id that a flash program reads from the chip; the print on the chip is a note. `flash status` = the two status bytes of that chip as the board came (`FC 18`; a flash program shows them as SR1 and SR2, or as the answers to the commands 05h and 35h): the chip gets them back whenever an image has saved something, so no image is made without them. `interrupt lines` = `held low` when something on the board holds the chip's two interrupt inputs low all the time, else `quiet`; `not known` until you have looked, and then only a first image can be made. `infrared` may be left out: `fitted` when a receiver for a remote is soldered, `not fitted` when the board has the place for one, `none` otherwise. `frame memory` may be left out: `used` only when the chip is marked RTD2556T, which has a memory in its package; the image then switches the memory's supply on at one of the chip's pins. The chip without the T at the end of that name looks the same and has none, that pin may be wired to something else there, and no image can tell the two apart: leave the line out for it |
| `[inputs]` | `hdmi`, `hdmi 2`, `usb-c`, `vga`, `displayport` | one line per input the board has; an input it has not has no line. The value says how far Silma is with it on this board: `new` (it is there, nobody has run it), `test images only`, `in test`, `works`. In a file you start, every input is `new`. `displayport` is a full-size DisplayPort connector: the file can say that it is there; how it is wired has no lines yet (a note), and no image uses it. `hdmi 2` is a second HDMI connector |
| `[vga]`, may be left out | `syncs`, `timing list` | only with a line `vga` in `[inputs]`. `syncs` = `separate` (H and V each on its own wire, the plain VGA cable), `on green` or `composite`; `timing list` = who answers a computer that asks for the timings: the `chip`, a small memory chip beside the connector (`own memory`) or `none`. Images can use `separate` and `chip` so far (`spec/vga/README.md`, "On a board"). The pins are fixed in the chip and need no line |
| `[hdmi]` | `receiver port`, `ddc channel` (may be left out), `swap blue-red`, `swap polarity` | how the HDMI connector is wired to the chip. `receiver port` = the number in the name of the chip's input (D0 is `0`, D1 is `1`); `swap blue-red` = `yes` when the blue and the red pair are crossed; `swap polarity` = `yes` when the two wires of every pair are; `ddc channel` = the chip's two-wire bus behind the connector, on which a computer reads the list of timings. The images know channel 1 only |
| `[hdmi 2]`, may be left out | `receiver port`, `ddc channel` (may be left out), `swap blue-red`, `swap polarity` | the same for a second HDMI connector. It goes together with the lines `hdmi 2` in `[inputs]` and `hdmi hot plug 2` in `[pins]`. The images know channel 3 for it, and no image shows its picture yet |
| `[panel port]` | `kind`, `connector`, `lanes`, `lane speed`, `lane order`, `lane polarity`, `drive`, `pre-emphasis`, `supply`, `backlight` | what the board offers a panel. `lane speed` = the highest speed somebody has run on this board, for a new board the one its factory firmware runs (`not known` until somebody has read it; the pair check stops there). `lane order` = the chip's lane behind lane 0, 1, 2 and 3 of the panel (`1 0` for two crossed lanes); `lane polarity` = `swapped` when the two wires of every lane are. `supply` = what the board gives the panel's logic: one voltage, or `by jumper: 3.3 V, 5 V, 12 V` when a jumper chooses it. A file never names the jumper's place on one copy: each user measures at the panel connector and has `panel supply = 3.3 V` in `silma.conf` (`./silma setup` asks for it), and the pair check stops without it. `backlight` is `none`, `led strings` (the board drives bare LEDs) or `supply 12 V` (a feed for a panel with its own driver) |
| `[adapter NAME]`, may be left out | `name`, `backlight`, `backlight switch` (may be left out) | a small board between this board and a panel, and what it adds |
| `[option NAME]`, may be left out | `question`, `choices`, `default`, a name of your own (may be left out) | a thing that differs between copies of the board, with one line per choice that says what it means; `./silma setup --all` asks it |
| `[pins]` | one line per use, below | a pin that is not listed and has no fixed job in the chip is never written |
| `[backlight dimming]`, may be left out | `frequency`, `shortest pulse` | only for a board that dims by an output of the chip (a line `backlight dimming` in `[pins]`): the frequency in Hz and the shortest pulse that still gives steady light, in us, both measured on the board |
| `[button readings]`, may be left out | a name of your own | one line per button of the key set, and `idle` = no button: what the chip reads on a buttons pin (0 to 255) while that button is held: `menu = buttons, 64 .. 88`; `buttons 2` for a button on the second pin. The chip reads in steps of 8, and a range is at least one step wider on each side than what you read, for copies of the board with other parts; no two ranges may meet. With buttons on two pins `idle` is a range up to 255 (`buttons, 232 .. 255`). `./silma learn` writes these lines. When up and down run the wrong way, the option `button-direction` with the choices `mirrored, normal` swaps them |
| `[sound]`, may be left out | `outputs`, `amplifier` | needed with `audio` other than `none`, and only then. `outputs` = what is connected, in words (`speaker, headphone`); `amplifier` = `none` (no amplifier on the board), `always muted` (nothing is connected to it, or nobody knows which amplifier chip it is) or `released to play` (speakers are connected and it plays; then its pin stands in `[pins]` as `amplifier mute`) |
| `[protected flash]` | `keys of the board`, a name of your own (may be left out) | what must stay: no image is ever put there. Any other place stands under a name of your own: data of the factory firmware as `factory data 1`, and Silma keeps its settings somewhere else then. The names `settings N` and `calibration N` are for Silma's own places: never give them to data you want to keep. Naming a place too many costs nothing, so a place you only believe in is written, with the doubt in a note. `keys of the board` must be known before the status can be `works`. `none` = somebody has read the whole factory firmware and it keeps no keys; it is never a way past the check, because keys that were written over cannot be made again |

### A pin line

`USE = PIN, WORDS`, for example `panel supply = pin 78, push-pull, on high`.

- PIN: the number of the pin on the chip (`pin 78`) or its port name (`P6.2`: port 1 to 9 or A to D, a point, bit 0 to 7).
- how the pin drives: `push-pull` (a normal output: it drives high and low), `open drain` (it only pulls low and is released otherwise),
  `input` for a pin that is only read, `analog` for a buttons pin. When you cannot tell the first two apart for a pin, leave its
  line out and write the pin as a note. `./silma check FILE` names the four uses every board needs when one has no line: panel
  supply, backlight enable, hdmi hot plug, flash write protect.
- which level means what: `on high` / `on low` (a switch), `show low` / `show high` (hdmi hot plug: the level that tells the computer a
  monitor is there), `protect low` / `protect high` (flash write protect), `mute high` / `mute low` (amplifier).
- `with option NAME` as the last words: the pin has this use only on a copy of the board for which the question of `[option NAME]` is
  answered `yes` (a wire somebody soldered, a part that is not on every copy). Such an option has the choices `no, yes`.
- `pwm N` (backlight dimming: the chip's dimming output number N; `reversed` after it when a high level makes the screen darker),
  `analog` (buttons), a colour (`red`, `green`, `blue`, `white`, `amber`) for a led.
- a dimming pin needs the word for how it drives as well (`P6.5, push-pull, pwm 5`): the chip can do both, and what the pin is soldered to
  decides which is right.
- `hold N = PIN, KIND, released` (or `low`, `high`): a pin whose use nobody knows and which the factory firmware keeps in one state all the
  time. Silma keeps it in that state and never moves it.
- `with picture N = PIN, KIND, on high` (or `on low`): a pin whose use nobody knows and which the factory firmware switches with the picture. No image
  does that yet: a board with such a line can be written and checked, not built.

<!-- the uses of a pin: from schema.conf -->
The uses: `panel supply`, `backlight enable`, `usb-c power out`, `display supply`, `hdmi hot plug`, `hdmi hot plug 2`,
`flash write protect`, `amplifier mute`, `led 1`, `led 2`, `hdmi 5 V detect`, `buttons`, `buttons 2`, `backlight dimming`,
`cec line`, `hold N`, `with picture N`.
<!-- end -->
`cec line` is the HDMI CEC wire (`pin N, open drain`), left out when no pin is known to reach it. The firmware knows the safe state of each use; the
file says only which pin it is and which level means "on". The lines stand in the order in which the pins are made safe at start; the
backlight goes off before the panel supply whatever the order.

## The other files

- `schema.conf`: every part and line that a file may have and what each line holds, with its plain bounds. The tools check a file against it,
  and the names in the tables above are written from it (`make boardgen`).
- `connectors.conf`: one line per connector, a name and what it is, and per name a table of what each contact carries (`[contacts NAME]`).
  A name stands for one arrangement of contacts, not only for their number. A connector that is not in the list, or whose table differs from
  your data sheet, gets a new name and a table there first; then a board and a panel file can use the name.
- `tested.conf`: the pairs somebody has run. The first line of a board is the pair that a plain `make BOARD=` builds. A new pair is built only when every check passed and `silma.conf` says `untested = yes`.
- `chips/`: what the pair check needs of a chip. The board names its chip; nobody picks one.

## status

`works` = shows a picture as a monitor; such a board must have every fact that an image is made from. Only the project sets it, after
the board ran on a bench: writing `works` into your own file does not make an image. `test images only` = the project has it on a
bench, and no image for users exists. `new` = a file somebody has started.
