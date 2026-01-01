# Settings log (milestone M3, exit E3.1)

The user's settings live in two 4 KB flash sectors of the board as an append-only, power-cut-safe A/B log. Which
sectors, and every other flash fact, come from the board's file and the table of places (`spec/flash/README.md`, "Places") and the
flash engine (`spec/flash/README.md`); nothing here names an address. The values and their ranges are
`values.tsv`. The pure log logic is `lib/settings_log` (host-tested: every byte of every program and erase cut);
the service that saves is `svc/svc_set`.

## Words

| word | meaning |
|---|---|
| sector | one of the two settings sectors (A = first row of the board table, B = second) |
| slot | 32 bytes at a 32-byte boundary of a sector: 128 slots per sector, slot 0 = the sector header |
| free | all 32 bytes read 0xFF |
| record | a slot that holds the values 0-23 |
| extension | the slot right before a record of payload version 2: the values 24-47 |
| save | an extension and its record: one complete copy of every setting |
| committed | a record whose commit byte reads 0x00 and whose CRC matches (rule SL.COMMIT) |

## Layout

| item | fact |
|---|---|
| slot size | 32 bytes; a slot never crosses a 256-byte program page (8 slots per page) |
| header (slot 0) | bytes 0-1 magic 0x53 0x48 ('SH'), byte 2 log format 1, bytes 3-4 erase count (big-endian, +1 per erase of this sector, informational), bytes 5-29 0xFF, bytes 30-31 CRC-16 of bytes 0-29 |
| record (slots 1-127) | byte 0 kind 0x52 ('R'), byte 1 payload version (2; 1 = written before 2026-12-23, without an extension), bytes 2-3 sequence number (big-endian), bytes 4-27 payload (24 value bytes, `values.tsv` column `index` 0-23), bytes 28-29 CRC-16 of bytes 0-27, byte 30 0xFF (reserved: programmed as 0xFF with the last data piece, which leaves it erased), byte 31 commit = 0x00 |
| extension (slots 1-126) | as a record, but byte 0 kind 0x58 ('X') and the payload = the values of `index` 24-47; the sequence number is its record's; a byte without a value is 0xFF |
| CRC-16 | CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no final XOR), stored big-endian |

## Rules

| key | rule | reason |
|---|---|---|
| SL.APPEND | A save is written only into the first two free slots after the last non-free slot of the active sector: the extension, then the record; a slot that is not free is never programmed again | NOR programming only clears bits: a second program over a written slot would mix two records |
| SL.ORDER | A slot is programmed in pieces in address order (bytes 0-30), read back and compared; only then is the commit byte (31) programmed in its own piece and read back | a cut before the commit leaves a slot that is not committed: the previous record stays the newest |
| SL.COMMIT | A record counts only when byte 0 = 0x52, the CRC of bytes 0-27 matches and byte 31 = 0x00 | a torn program leaves a short prefix (CRC fails); a torn erase sets bits (the commit byte is no longer 0x00) |
| SL.EXT | The extension is written and complete before the first byte of its record, so the record's commit byte commits both. A load takes the values from 24 on only from a record of version 2 or later, and only when the slot right before it is a complete extension with the same sequence number; else they get their defaults. When a value changes while the extension is written: the record takes the values of that moment if the extension still has the right ones, else no record follows it, its slot is used up and the change is saved by its own debounce | a cut between the two slots leaves an extension nobody asks for, and the previous save stays the newest: the user never gets half of a save |
| SL.VGA | Only in images with the analog input (`lib/input_image.h` SILMA_VGA_IN): the three slots of "Analog input slots" come before the extension of each save, all with its sequence number, so the record's commit byte commits them too. A save is then 5 slots and 25 fit in a sector. A load takes them only when all three stand complete right before the extension with its number; else nothing is known of any mode. When what they hold changes while they are written, no record follows and the change is saved by its own debounce | the user never gets the values of two moments |
| SL.NEWEST | The newest record is the committed record with the highest sequence number, in either sector, compared in serial-number arithmetic (16 bits: a is newer than b when (a - b) mod 65536 is in 1..32767). At most 254 records exist (all of version 1; 126 saves of version 2), so two live numbers never differ by 32768 or more | a sector switch or a cut erase must never bring back an older record |
| SL.HEADER | A sector is writable only with a valid header (magic, format, CRC). The header is programmed right after an erase that was read back all 0xFF | an interrupted erase can leave cells that read 0xFF but are not fully erased; the header marks a completed erase |
| SL.SWITCH | When the active sector has less than two free slots, the next save goes to slots 1 and 2 of the other sector, which must be header-valid and hold no non-free slot after the header | a switch never needs an erase at that moment |
| SL.ERASE | Only the sector that does not hold the newest record is ever erased (then its header written). An erase is allowed only in a dark window (rule BLD.FLASH): the backlight is off or steady (no PWM edges), e.g. at boot before the backlight comes on, in power saving | an erase stalls the MCU for up to ~130 ms (`spec/flash/README.md` FL.STALL): the backlight PWM would freeze into a visible blink. In images with HDMI CEC the erase also waits (asked again after 1 s) while a CEC frame runs: a pull of the line would last as long as the stall. In images with the USB-C input it waits in the same way while USB PD messages go (`typec_talks`: an attach, a message or a hard reset less than 1 s ago): a source waits 30 ms for some answers, and a Linux source gives DP up without one. The erase at boot is not held up by it: the release image asks for it 150 ms after its start, before a source can have attached |
| SL.SPARE | After a switch the old sector is erased in the next dark window, so the spare sector is ready before the active one fills (63 saves later). If both are full and no dark window came, the save waits (the values stay live; the service counts the wait and tries again 1 s later; the host log model answers E_BUSY) | the dark-window rule wins over saving at once |
| SL.LOAD | At boot the service reads both sectors (flash port reads only, no write), takes the newest record (SL.NEWEST) and checks each value against `values.tsv`; a value out of range or no record at all gives the default of that value. The bytes 0-23 mean the same in every payload version (a later version only adds values), so the version decides only about the extension (SL.EXT). DEBUG builds load only when the bench arms reading (hook byte DB65, "Power-cut hook" below); until then the store holds the defaults and refuses changes (E_BUSY, as before any load) | defaults are always safe values |
| SL.FIRST | No header-valid sector (a new board, or the factory's own data in the sectors): defaults; the first dark window erases sector A and writes its header, the next one sector B. The factory data is then gone: a bench board keeps its backup of the sectors before the first Silma image that writes them. DEBUG builds erase and program only after the bench's write arm (hook byte DB66) | the factory format is unknown and never parsed |
| SL.ARM | DEBUG builds only: at boot nothing new runs on the flash controller or on the IIC slaves (no status read, no load, no erase or program, no DDC/CI window: slave 0 stays at 0x35); the bench arms reading (DB65) and then writing (DB66) one step at a time, after it has seen 0x35 answer. Every boot starts unarmed (EV_START clears both), so a watchdog reset or a power cut returns the board to the safe boot. Release builds have no arms: they load, erase and program at boot as the rules above say (open point for the merge to main, below) | m3-3 2026-12-15: the first M3 debug image erased sector A at its first boot (SL.FIRST over the factory data; the ISP crc-map of sector A changed from 00 to B2, which is neither "erased" nor "erased + header"; sector B unchanged) and the board went silent on 0x35, the ISP's JEDEC command did not finish with the MCU running. The arm order lets the bench prove 0x35 alive before each new step. m3-3c 2026-12-15 (run 20261215T202619-silma_m3_arm-hw): the safe boot holds (0x35 alive, DB63-DB66 00); the READ arm alone (status read, load start and `iic1_on` in one 5 ms tick, no erase) left 0x35 silent within 50 ms of the poke; a plug cut gave the safe boot back. So the m3-3 silence is not the erase: one of the three read-arm steps; the next image takes them one per arm step (m3-3d: five steps, `iic1_on` split into buffer / channel / address, DB65 row) |
| SL.DEBOUNCE | A save starts 2 s after the last saved-value change (`values.tsv` save = yes) and only when the stored image differs from the live one | spare the flash; save only stable values (BLD.FLASH) |
| SL.RESET | A settings reset (the power-on reset hold of `../keys/README.md` "Settings reset at power-on"; the menu row "Reset all settings", `../keys/README.md` "Confirm row") puts the default of every `values.tsv` row into the live store and the saved image, gives the values to their consumers like a load (`values_out()`), then blinks the LEDs once (EV_LED_WINK, `../led_menu.md` "Reset blink"), and saves the image at once, without the SL.DEBOUNCE wait, when it differs from the image saved last; it is an ordinary save (SL.APPEND .. SL.ONLY hold, a full log waits for its dark window as any save). A store not read yet refuses it (E_BUSY) and the caller asks again | one way to the defaults for every trigger; the log keeps its rules, nothing else of the flash is touched |
| SL.FLUSH | Before the reset of an update (`../update/protocol.md` UP.T.SAVE) a change whose debounce still runs is saved at once, and the reset waits for the end of that save, or of a save or erase already running, at most 2 s. An ordinary save (SL.APPEND .. SL.ONLY hold). A store that has given up after failed steps holds nothing back | the update must not lose what the user has just chosen |
| SL.SOURCE | A change from the OSD or the keys changes the live value and the saved image; a change from DDC/CI changes the live value only (rule BLD.DDC) | automated changes never wear the flash |
| SL.ONLY | Every program and erase of the service goes through the flash engine with the settings sectors as its whole allow list; any other address is refused before a flash command is sent (`spec/flash/README.md` FL.ALLOW) | E3.1: every other sector and the key area stay byte-identical |

## Load time

A release image reads the log at its start, while the core still runs on the crystal clock (some 3.6 cycles per us; 22 with the RUN clock). One call of the
service takes two slots, and a slot in use has its CRC checked, so the calls get longer with the first saves. An emulator start with blank sectors does not show it.

| log | longest service call | RUN clock at |
|---|---|---|
| blank | 2 ms | 62 ms |
| 27 slots used | 3.0 ms (17.0 with four slots a call and the CRC as a bit loop, until 2026-12-25) | 63 ms (134) |
| sector A full | 3.0 ms (16.9) | 66 ms (162) |

From emu2 with the image of the second board. The board itself is some 2 to 3 ms a call slower with four slots (19 ms for 17.0, 9 ms for 6.0 with the byte CRC): the emulator takes no time
for a read of the flash port. With two slots its longest call is 6 ms, the same as in a DEBUG image, which reads no log at its start. The picture came at the same time in
the last two rows, because the panel's own off time is longer. DEBUG images load on the RUN clock, after the read arm, and never showed it.

## The menu and the store (m3-4b)

One value per setting: the store's live value. The firmware menu (`svc/svc_menu.c`) keeps a copy in its value slots
for drawing and editing, and the two meet at two points only:

- key change: `values_put()` gives the value to its consumer first, then `svc_set_put(SV_*, v, SV_SRC_KEY)` (saved,
  SL.SOURCE). A store not read yet (E_BUSY: DEBUG before the read arm) changes nothing for the user: the load
  brings the saved value afterwards.
- load (and the DEBUG hook save): the store gives Brightness, the LED values, the aspect setting, the picture's values (Contrast, the colour preset, Sharpness and the rows 25-35,
  `svc_disp_values()`) to their consumers itself (`values_out()`), since the keys and the menu start later.
- Audio, Volume and Audio mute: the store hands them to the audio output (`svc_audio_values()`) in the images that have
  one; no menu slot yet.
- Sharpness and the colour preset: the store is their only consumer path (`svc_disp_values()`, spec/colour/sharp.tsv), so a DEBUG image shows a
  chosen step only after the read arm.
- load or DDC/CI change: the store posts EV_OSD_VALUES; `svc_osd values_take()` takes the card value,
  then `svc_menu_values()` puts every store value into its slot; a changed slot goes to its consumer
  (orientation, position, blend, signal card) but never back to the store, so a DDC/CI value is not saved (BLD.DDC); a consumer's
  refusal keeps the menu's value while the store keeps its own, and the next
  EV_OSD_VALUES tries again; a shown page draws the new values at the next key sample. The menu also
  takes the store values once after `svc_menu_start()`, which posts EV_OSD_VALUES (keys from RUN on; the store has its defaults or the load by then).

The store row of each menu row is the column `store` of `../menu/consumers.tsv` (`board_menu_store[]`).

Menu value vs store value: Brightness (per cent), Rotation (orientation), Position (osd_position), Close after (menu_time) and Sharpness are the same number (the
choice order of `spec/osd/menu.tsv` = the value order of `values.tsv`), and so are the rows of the colour pages but Temperature, which counts from 0 K where
the store counts from 3000 K (both in 100 K); the LED values (led_picture,
led_nosignal: one byte of colour and level per state, `../led_menu.md` "Stored values") are split over the rows
of the page Status lights: the menu passes a row's choice to the store as the id `SV_LED_MENU` + the field (`svc/svc.h`),
and the store changes the colour of one byte or the level of both. Notifications is one row over two stores: Off = signal_info 0, On = 1, With
delay = signal_info 1 and signal_delay 1 (Off and On store signal_delay 0; a record with the delay and without the card shows
Off). Transparency (osd_blend): High, Low, Off are 1, 2, 0 in the store, so a
record from before the choice Low keeps its meaning. Picture size: the store keeps the setting id of `spec/video/aspect.md`
(`aspect_id` of `svc/svc_menu.c`), Colour mode the preset number (`colour_id`): the menu shows both in another
order. Power saving: 1 = On, 0 = Off (On is choice 0). Rocker
direction (rocker) is the same number in both. Rocker direction, Power saving and Close after have no call of their own: the keys, the
receiver service and the menu read the value when they need it, so a value the store refuses (the log not read yet) is not shown
either. The byte of the row Quick card (quick_with_menu) holds start_cards now, that of the row Picture edit fields_way (Motion start: Fast is 1 in
the store, Clean 2). A store value without a menu row on this board (input: no
consumer) is not in the menu slots.

## A retired byte used again

The record's 24 bytes were full before the extension, so a retired value's byte may hold one later value, when the load can tell a record of the old form
from one of the new form without a payload version. Bytes 12 and 13 (led_active, led_save until the LED menu) are Volume
and Audio mute now. A record of the old form has 0xFF in the LED bytes 19-21 (above every maximum): the load takes the
old LED choices from bytes 12 / 13 and then makes the two bytes 0xFF, so the range check gives Volume and Audio mute
their defaults. The firmware between the two forms wrote 0xFF into both bytes: defaults again. Older firmware with the
LED menu that reads a new record ignores the two bytes and writes 0xFF back. The payload version stayed 1. Byte 7 (quick_with_menu until BL-602) is start_cards now, how often the
cards of the first start came: a record of the old form has 0 or 1 there, which reads as never or once, so such a board is asked too; older firmware
takes a 2 as out of range and has no use for the value. Byte 9 (picture_edit until BL-602) is fields_way now in the same way: 0 or 1 of a record of the
old form reads as Fast, the default, and only a 2 is Clean. Audio (byte 14)
kept its place and its record value 1, which now means "never chosen" and works as Off: no menu row ever set it.

## Keys kept for other owners (m3-4c)

Rows 15 and 16 of `values.tsv` (vrr, freesync) are stored, loaded, range-checked and saved like every
other value, and read by `svc/svc_vrr.c` and, for what the two inputs offer, `svc/svc_audio_set.c` (`design:vrr`); their rows are VRR and AMD VRR of the page Source, both Off
by default. Row 17 (rocker) has its consumer, the keys service (`../keys/README.md` "Rocker direction"), and
its row. Audio (row 14) has one in the
images with the audio output (`spec/audio/README.md` S10) and its menu page there (`../osd/README.md` "Audio page"). Each owner adds its row to `spec/osd/menu.tsv` and its
consumer the way "The menu and the store" above says; the store side needs no change. A record written before these rows (payload version 1, bytes
14-17 0xFF) loads them as their defaults by SL.LOAD (0xFF is above every maximum), so the payload version stays 1.

## The extension and other firmware versions (BL-350)

Row 23 (sharpness) took the last byte of the record. The values from 24 on sit in a slot of their own, the extension, and
not in a longer slot, for these reasons:

- **Old records load.** A record of version 1 gives its 24 values; the values of the extension get their defaults. The
  load writes nothing: the first change after it is saved as version 2.
- **Older firmware still finds its settings.** It takes the record of version 2 (it never looked at the version, and the
  bytes 0-23 did not change) and passes over the extension as a used slot. What it saves is version 1 again, so the values
  from 24 on are back at their defaults after a return to new firmware.
- The sectors, the header, the slot size and the pieces stay, and with them everything the bench has proven about them.

Room: 24 values, of them `cec` (24) the colour values (25-35), `hdr` (36), `picture_turn` (37) and `menu_time` (38) in use. A new value is a new row in `values.tsv` and needs no new version while the bytes
of the older records read 0xFF there and 0xFF is above its maximum; a value that uses all of 0-255 needs a different way to
tell "never saved" (the gains: 255 is their default, so it needs none). The state block has room for 1 more value.

`cec` (24): `../cec/README.md` "The setting". An image without the CEC driver keeps the value and does nothing with it.

`hdr` (36): `../video/hdr.md`, set by the menu row HDR of the page Colour settings; an image without the HDR chain keeps the value and does nothing with it.

## Analog input slots (BL-585)

What the analog input keeps (`../vga/README.md` "What is kept", `lib/vga_store.h`): 72 bytes in three slots, laid out as a record,
with byte 0 = 0x41, 0x42 and 0x43 ('A' to 'C') and 24 bytes of payload each.

| byte | what |
|---|---|
| 0-63 | 8 modes of 8 bytes, the last used one first; a mode of 0xFF only is none |
| 64-66 | gain of red, green, blue |
| 67-69 | offset of red, green, blue |
| 70 | 1 = these levels were measured |
| 71 | 0xFF |

For an image without the input these are used slots without a meaning, as the extension is for old firmware. What such an image
saves has no such slots, so the modes are forgotten when the image with the input comes back; the other values stay. No new
flash sector is used.

## Colour values (BL-365)

Rows 25-35: the input range, the user colours (`colour_temp`, the gains, the black levels), saturation, hue and gamma. Contrast, the preset and
Sharpness are older rows.

- The input range, saturation, hue and gamma are values like any other: a key change saves the one value.
- The user colours are one picture, and Colour = 5 selects it. A change of one of them makes 5 the preset; under another preset they first take what
  that preset has, so only the changed value moves the picture (`../ddcci/README.md` "User colours"). A key change of one of them, or the choice of 5 by a
  key, saves all seven and the preset as they are at that moment: also the values DDC/CI set among them. That is how a calibration over DDC/CI is kept:
  the user chooses `User` in the menu. DDC/CI alone saves nothing (SL.SOURCE); its command "Save Current Settings" neither: it only commits an uploaded calibration table and saves
  its preset, Colour = 6 ("Calibration sectors").
- Choosing another preset keeps them: 5 brings them back.
- Pro (plug cuts, the D CRC of the picture, the flash slots).
- The menu rows (BL-511, `../osd/STYLE.md` "Page tree"): Input range, Gamma, Saturation and Hue on the page Colour settings, the user colours on the
  page White balance. While a preset is in use, the rows of White balance show what that preset has (`svc_vcp_preset()`): the values the first change starts
  from. A key change there makes the row Colour `User`. The store is the only consumer of these rows, so a value it refuses is not shown.
- `C5 49 1D` of a DEBUG image saves a live value as a key would.
- A DEBUG DP image has no user colours: it keeps the values, and reads Colour = 5 and 6 as Neutral.
- Colour = 6 (the calibration table; `Calibrated` in the menu, offered while there is a table) saves the preset alone; without a table that passes its check the picture is Neutral.

## Calibration sectors (BL-366)

The calibration table that a host sends over DDC/CI (`spec/ddcci/README.md` "Calibration table") has two sectors of its own, `calib_a` 0xFE000 and
`calib_b` 0xFF000 of `spec/flash/places_1mb.tsv`: the settings sectors have no room for its 2 KB. `svc/svc_calib.c` is their one writer, through the
flash engine (FL.ALLOW, FL.WINDOW, FL.VERIFY). The rows are for boards with an RL6492; another board has no such table.

| offset | bytes |
|---|---|
| 0x000 | head, 16 bytes: `S` `C`, format 1, sequence number (2), CRC-16 of the 2048 table bytes (2), with a colour matrix the CRC-16 of its 24 bytes (2) and 00, FF up to byte 11, CRC-16 of bytes 0-11 (2), FF, commit byte 00 |
| 0x100 | 256 points of 8 bytes: R, G, B (2 each, big-endian), mark 00, FF |
| 0x900 | the colour matrix, 3 rows of 8 bytes in the form of a point; FF without one |
| 0x918 | free |

| key | rule |
|---|---|
| CAL.OTHER | An upload goes into the sector whose table is not in use; the first one of a board into sector A. The sector is erased and read back blank first |
| CAL.POINT | A point is one program piece of 7 bytes, its mark last; it is read back |
| CAL.COMMIT | Only Save Current Settings commits: all 256 marks are there, the CRC is made from the flash, then the head is written, its commit byte alone and last. A power cut at any place before that leaves the table in use |
| CAL.MATRIX | The rows of the matrix are pieces as the points; the commit takes three or none. A matrix whose own CRC fails is left out and the table stays in use; an image without the matrix does the same, so the format number is still 1 |
| CAL.NEWEST | At the first ticks after a boot (DEBUG: after the read arm) the sector with the higher number (serial compare, as SL.NEWEST) is summed, 64 bytes a tick; if its CRC fails, the other one |
| CAL.SOURCE | The one flash write that DDC/CI can start in the settings area (exception to BLD.DDC and SL.SOURCE): only a host that uploads a table starts it, and the commit saves one settings record more, Colour = 6, as a key would. Without an upload, and at a boot, nothing is written or erased. SL.ARM's write arm does not cover the two sectors: a DEBUG image writes them when a host uploads; the settings record waits for the write arm as always |

Proof: `tests/host/test_svc_calib.c` cuts the power before every program byte and every erase step of three uploads, also with a part of the bits changed. On
the board: the supply cut after 128 points, after all 256 without the commit, and three times while a host started an
upload over and over (two of these left the sector blank, one left points 0 and 1): the old table and its picture came back each time, and the next
upload used the torn sector.

## Wear

63 saves of two slots per sector, two sectors: one erase per 63 saves. With 100 000 erase cycles per sector (typical NOR
endurance, to be confirmed for this part) that is about 12.6 million saves; at 100 OSD saves a day, about 345 years.

## State block (all builds)

The settings service state and the DDC/CI service state sit at fixed XDATA D900-D9FF (`X_SET_SVC` D900, `X_DDCCI_SVC`
D9A8, kernel/kshared.h; the calibration table's state `X_CALIB_SVC` D9EA at its end), not in the linker XRAM E800-FCFF: the DEBUG DP build had filled that window (m3-4b, AUTO: the
block was the EDID staging buffer until M1b beta-2, unused since then). crt0 does not clear D900-D9FF, so each service
clears its whole state as the first step of its EV_START, before it reads any member. No debug poke there (row
PO.NO.M3 of spec/chip/rl6492/debug/debug_poke_allow.tsv); peeks may read it (the emu2 / bench scripts read the members by offset).

## Power-cut hook (DEBUG builds, bench B3.2)

Fixed XDATA DB60-DB7F (`X_SET_CUT`, kernel/kshared.h; outside the linker window, poke row PO.RAM.FIXED; moved from
DB40 at the main merge 2026-12-15, AUTO m3-1: DB40-DB4F is the LAB TMDS CRC export block of main):

| byte | meaning |
|---|---|
| DB60 | trigger: the bench pokes 1-8; at the next DDC/CI poll tick (5 ms) the store takes the defaults with OSD position = the value, applies them and saves them at once (no debounce); 0 again when taken. Kept (taken later) before the load and while a write or erase runs; above the position maximum cleared and ignored |
| DB61 | busy: 1 from the start of a record write to its commit (or its failure); the erase and header of a sector roll before it are not flagged and not slowed |
| DB62 | pause before each piece of a hook save, in 50 ms units (0 = 300 ms); read when the trigger is taken. The bench raises it when its plug latency (busy seen -> power off) is longer than the 3 s write |
| DB63 | flash status SR1 (RDSR 05h) read once when the read arm is taken, before any write window of that boot (`spec/flash/README.md` FL.BP.READ, OF-FL-BP); 00 = not armed yet, FF = the read did not finish. The firmware never reads it back (a poke changes nothing) |
| DB64 | flash status SR2 (RDSR 35h), the same read |
| DB65 | read arm (rule SL.ARM) in three steps, one step per DDC/CI poll tick (5 ms), in this order: 1 the status read into DB63 / DB64; 2 the load (SL.LOAD); 3 the address share of slave 0 starts (`spec/ddcci/README.md` "Silma's share rule": the first CI window opens within one probe period). The bench pokes An, n = 1-3, the last step to take (values no cold RAM or stray poke is likely to hold; any other value does nothing); the next ticks take the steps not yet taken up to n. DB65 then reads the count of steps taken, 01-03. A3 alone takes the whole read arm in 15 ms; a later poke with a higher n goes on from there, a lower or equal one does nothing; every boot starts at 0. Before step 1 the poll tick runs (it reads the hook block) but touches no flash register and no slave register; slave 0 stays at 0x35 (DBG) until step 3. Slave 1 is never written (m3-3i 2026-12-16: the old step 4, slave 1 on channel DDC1, silenced 0x35; steps 1-3 of that image, status read, load and slave 1 set-up while parked, were clean) |
| DB66 | write arm (rule SL.ARM): A5 (the same), taken at the next tick (then 01): from here the store may erase and program (SL.FIRST, the SL.SPARE tidy, saves, the DB60 hook save). Before it a due step waits (the store stays idle and plans again every 1 s, the retry time) and runs once armed; the write arm alone (no read arm) writes nothing, as nothing is loaded |
| DB68-DB7F | the values 0-23 of the store's image (the record payload; the extension's values have no room here, peek `set_svc.img`): the loaded one after the read arm, the new one after a set |

A hook save pauses 300 ms (DB62 changes it) before each of its ten pieces (five a slot), so the write lasts about 3 s and a plug
cut (Zigbee latency 0.3-2 s) lands inside it, before or after the commit. The trigger replaces the whole image, so a pending key change (debounce or retry) is dropped. Expected image for trigger k:
the defaults of `values.tsv` with byte 6 = k and, in the extension (the rest of it the defaults too), `cec` = the lowest bit of k (so a load that mixed two saves would show): rows 0-23 = `64 32 00
01 00 01 0k 00 01 01 01 00 32 00 00 00 00 00 01 00 FF 04 FF 00` (images before BL-659: `04` and `00` for the two `FF`; before m3-3f: the first 10 bytes and 14 x `FF`;
m3-3f to m3-4b: the first 14, led_save 01 before the m3-4a merge, then 10 x `FF`; m3-4b to the aspect row: rows 0-17
with 12 / 13 = `00 02`, then 6 x `FF`; the aspect row to the LED menu store (BL-155 part 3): rows 0-18, then 5 x
`FF`; the LED menu store to the sharpness row: rows 0-22, then 1 x `FF`; the sharpness row to the audio settings: `FF FF 01`
in bytes 12-14). The release build has no hook (no DB60 code, no pause) and no arms.

Bench order for a DEBUG image (SL.ARM): boot, peek 0x35 (alive), poke DB65 = A1, peek DB65 (01), DB63 / DB64
(FC / 18 after the ISP flash, 00 / 18 after a plug cut: `spec/flash/README.md` FL.BP.READ) and 0x35 again; then A2, A3
the same way (DB65 = 02, 03, 0x35 watched after each step; after A3 a 0x35 transfer may meet a CI window and is
retried after errno 5), then DB66 = A5 (a board with the factory data in the sectors erases sector A now: SL.FIRST), peek 0x35
again, then the hook trigger DB60. 0x35 silent after a step names that step; a power cut gives the safe boot back.

The release image has no arms: it runs SL.FIRST / SL.SPARE at its first boot (the erase of a foreign or blank sector in
the first dark window). Closed before the merge to main (2026-12-17): the armed DEBUG image passed the erase
(OF-FL-STALL) and the port program (OF-FL-PORT; OF-FL-PROG answered no) on the bench, and the release build itself
erased a foreign sector A and wrote its header on the bench board, then showed the picture and woke 10 times (
m3-4d 2026-12-17, `spec/flash/README.md`). Not seen on hardware: a release first boot on a fully blank bank 11 (both
sectors erased); the emulator proof E3.1 covers it.

## Proof (E3.1)

- Host (`tests/host/test_settings_log.c`): a flash model with NOR semantics (program clears bits, erase sets all
  bits) runs the save sequence of `lib/settings_log` (the same plan the service plays) and cuts the power at every
  byte of every program and at every 32-byte step of every erase (torn erase: a prefix of the sector erased, the
  rest unchanged; torn program: the bytes before the cut programmed, the cut byte with a random subset of its zero
  bits). The run starts from a record of version 1. After each cut a new boot must load the newest committed values (the new ones if the commit byte was
  programmed, else the previous ones) and the next save must succeed. Every address outside the two sectors is
  never touched by the plan (checked on every operation).
- emu2: the firmware's own flash engine on the emulated flash controller, cut at every program piece and inside every
  erase (stall model on); every sector outside the two and the key sector byte-identical (`tests/emu`).
