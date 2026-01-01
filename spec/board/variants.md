# Parts that differ between copies of one board

Two boards with the same print can carry other parts. Rules:

- What the hardware says safely about itself is read when it is needed, not written down as a guess.
- What it cannot say is a fact of a file, and a person answers it once.
- An unknown or wrong answer ends in the safe state: no write to the flash, no backlight, a pin left as an input.
- A part nobody has seen gets no values. It stands below as open.

## The parts

| part | can the firmware tell? | where the fact goes | until then |
|---|---|---|---|
| panel | yes, by the panel's own identification over the link. The reader is there (`lib/panel_facts.h`), the reads are not yet | a file of its own, `hw/panels/<panel>.conf`, with its `ids`; a line in `hw/tested.conf` once somebody has run it | the text on the sticker decides. We have no data sheet of that other panel, so it has no file |
| resistor R4 of the small backlight board | no: pin 79 reads 0 either way | `[option backlight-switch]` of the board file, default `no` | the same image for both. With R4 empty the light is on whenever there is power: brightness, POWER and power saving do not change it |
| wire from pin 80 to the backlight board | no | `[option dimming-wire]` of the board file, default `no`, and the line `backlight dimming` that goes with it (`../backlight.md`, "Board mod") | full light at every brightness, if the image is made without the wire |
| supply, 5 V or 12 V | no divider found: all four converter lines of PCB800869 read the top of the range; on `rtd2556t_97` the two lines in use are the keys | none: nothing in the firmware would do something else on 5 V. A person changes the plug | - |
| resistors of the keys | no: the idle level is the same for every ladder | windows wide enough for resistors 5 % off, checked by the generator (`../keys/README.md`, "Another ladder on the same board"). Another ladder = a board file of its own | a level outside every window is no key |
| EEPROM for settings | probably, by the answer to its address; not tried | none: both factory firmwares keep settings in the flash, and so do we | the pins stay inputs, so a part that is there keeps its content |
| power chip of the USB-C port | probably, by the answer to its address; not tried, and the pins of that master are not known | the board file, once a board has one | the master stays off; the 5 V switch of the port is `usb-c power out` and off |
| infrared receiver | no: an empty input and a silent receiver look the same | `infrared` of the board file; the remote is the project's (`../ir/remotes.tsv`) | the decoder is off, only a DEBUG image starts it by command |
| amplifier | no | `audio`, `[sound]` and `amplifier mute` of the board file | no sound code in the image, the pin is not touched |
| flash | yes, by its id | `flash` of the board file; the parts are in `../flash/parts.tsv` | the tools refuse every other id before a write |
| chip with or without a frame memory | not by reading (`rtd2556t_97.md`) | `chip` and `frame memory` of the board file | with `frame memory = used`: interlaced inputs whole, 70 to 76 Hz inputs, the turned picture; none of it when no memory answers |
| crystal | only against an input whose clock is known; not built | `crystal` of the board file | - |

## Where a new difference goes

1. Another pin, or the other level on the same pin: a board file of its own, `hw/boards/<board>_<what>.conf`, with its own folder and its own
   line in `hw/tested.conf`. A wrong pin must never be one wrong answer away.
2. A thing that only a person can see: an `[option ...]` of the board file. The one an image depends on so far is a pin that dims `with option`.
3. A number that goes with the panel: the panel's file.
4. A part that Silma does nothing with: a row above and nothing else.

## Is the EEPROM there? (open, needs a board)

Nothing in Silma uses it, so no image looks for it. The look is a job for the bench, with the processor halted and the pins moved from
outside. The write protect pin is left alone.

1. Light off, then halt. Both pins of the pair to open drain, let go: that is the state the factory firmware leaves them in.
2. Pull each line low and let it go. It has to come back high, else there is no pull-up and the answer below means nothing.
3. Start, the address with the READ bit, look at the answer, clock one byte in, refuse it, stop. The odd addresses A1 to AF. Never
   an address with the write bit: a byte after it would be taken as a place or as data.
4. Pins back to inputs, go on.

An answer says that something has this address, not what it is. No answer on lines with a pull-up says that nothing is there.
