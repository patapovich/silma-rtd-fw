# Board tables

One set of files per board, named `<board>_*.tsv` and `<board>.md`; docs/porting-guide.md, section 4, lists them.

## Pins: `<board>_pins.tsv`

One row per pin function register (page 10) of the chip, in the order of the addresses. Lines that start with `#` are
comments. The first twelve columns are the same for every board, in this order; `tools/gen_board.py` reads them and no
other. The columns behind them are the board's own notes (what the factory firmware does, where a value comes from).

| column | content |
|---|---|
| `fn_reg` | address of the pin function register |
| `level_reg` | register of the pin's level (`0xFE04`), a port bit of the SFR space (`SFR 0xB0.7`), `-` = none or not looked up |
| `pin` | the pin by its package number or its port name |
| `board_net` | what the board connects to it |
| `reset` | function register after a chip reset; `-` = not read |
| `role` | short name of the pin's job, the same for the same job on every board; `-` = the firmware has no use for the pin |
| `kind` | how the firmware uses the pin, see below |
| `fn` | code of the function register while the firmware uses the pin; the chip's register table has to name it |
| `active` | outputs: level of the pin that means "on" in the sense of the role (`flash_protect` on = the flash is protected, `amp_mute` on = muted); `?` = not known |
| `safe_level` | outputs: level that harms nothing, whatever the rest of the board does |
| `level_step`, `fn_step` | place of the two writes in the safe set-up at the start (`gpio_safe_init`): one count over both columns, 1, 2, 3 ...; `-` = not written there |

| kind | the pin is |
|---|---|
| `out` | a push-pull output |
| `od` | an open-drain output |
| `in` | an input whose function register the firmware writes |
| `alt` | on a function of the chip: converter line, PWM, AUX, display link, audio, infrared |
| `keep` | in use at its reset function; no image writes the register (DDC, the AUX pair of the USB-C port) |
| `reg` | no pin: a register of another job that lies in the same page |
| `-` | not used; no image writes the register |

Levels are those at the pin of the chip. An inverting stage behind it shows only in `active`: a hot-plug line behind a
transistor has `active` 0.

Rules the tools check: a role stands once; the level of a pin is written before its function, so an output starts at its
safe level; the backlight's enable is switched off before the panel's supply; an output without steps is an input after a
reset. A pin you do not know has role and kind `-`: it stays at its reset state (`design:pin-park`).

- `make boardgen` writes `board/<board>/board_gen.h` for every board: `BOARD_PIN_<ROLE>_FN_REG`, `_FN`, and for a port pin
  `_REG` or `_BIT`, `_ON`, `_OFF`, `_SAFE`, each one a name of the chip's register model. The build stops when the file
  is not a fresh one.
- The gate `board` compares the table with the image: the writes of `gpio_safe_init` one by one, the pins that the reset
  entry (`crt0_pins.s`) writes, and the never-write rules of the board (a pin with kind `keep` or `-` is refused).
