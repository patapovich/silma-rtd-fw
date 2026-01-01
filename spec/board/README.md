# Board tables

One set of files per board, named `<board>_*.tsv` and `<board>.md`; docs/porting-guide.md, section 4, lists them.
`variants.md`: parts that differ between copies of one board.

## Pins

What the firmware does with the pins of a board stands in its file, `hw/boards/<board>.conf` (`hw/README.md`, "A pin line"): which
pin has which use, how it drives and which level means on. What a pin of the chip can do, its reset state and the jobs that are
fixed in the chip are in `spec/chip/<chip>/pins.tsv`, the chip's rules for the start in its `boot.tsv` (`spec/chip/README.md`,
"Pins"). From these `tools/gen_board.py` makes for every board, whenever `make` starts (`tools/board_files.py`):

| file | content |
|---|---|
| `build/board/<board>/board_gen.h` | `BOARD_PIN_<ROLE>_FN_REG`, `_FN`, and for a port pin `_REG` with `_MASK` or `_BIT`, `_ON`, `_OFF`, `_SAFE`, each one a name of the chip's register model; the writes of the safe set-up in order |
| `build/board/<board>/board_wiring.h` | the LEDs, how many and which of them a colour lights; the wiring of the HDMI connector and of the lanes to the panel |
| `build/board/<board>/crt0_pins.s` | the pins the reset entry sets and what it keeps of them |
| `build/board/<board>/bl_pin.s` | the backlight pin of the Timer1 handler |
| `build/board/<board>/first_writes.tsv` | the pins a first image writes (`spec/first.md`) |

They are not in the repository. Rules the generator keeps, whatever the file says: every level is written
before its function, so an output starts at its safe level; the backlight's enable is switched off before the panel's supply; an
output that the safe set-up leaves alone is an input after a reset; a pin that is not in the file is not written.

The gate `board` holds the same file against the image: the writes of `gpio_safe_init` one by one, the pins that the reset entry
writes, and the never-write rules of the board. Those rules (`<board>_never_write.tsv`) are a second, separate table on purpose: a
wrong line in the file of a board that has rules of its own stops there. `tools/gen_never_write.py` makes the rules of the gate `neverwrite` for
the pins from the file of the board and stops when that table says anything else, the rows with a condition or a path in them
(`M1A.BL.FIRST`, `M1A.ISR` and the like) and the level at which the hot plug shows a display among them.

### Notes: `<board>_pins.tsv`

One row per pin function register (page 10), in the order of the addresses: what the board connects to the pin (`board_net`), what
the factory firmware does with it, and where that is known from. No tool makes code from it. Lines that start with `#` are
comments. A tool that recognises a board by its pins, and the host tests, compare the columns of the factory firmware.
