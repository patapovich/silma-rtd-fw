# Is it the panel of this image? (`design:panel-id`)

An image is made for one panel (`hw/panels/<panel>.conf`). Another panel can need another supply sequence, link or timing, so
Silma asks the panel who it is before it lights it. Code: `svc/svc_panel_id.c`, steps `S_ID` .. `S_ID_REV` of the panel
service (`docs/panel_states.md`).

## When

Once per panel power-on, right after the receiver capabilities (`seq/link_training.tsv` step 5) and before the first training
pattern. The panel's T3 (`PANEL.t_lt_after_hpd`, 50 ms) runs meanwhile, and a good read takes 8 to 15 ms of it: the picture comes no
later than without the check. A retrain reads nothing: the panel has kept its supply.

## What is read

The EDID base block (128 bytes) over I2C-over-AUX, address 0x50, in requests of 16 bytes. Every
request but the last says that more is to come. The only byte ever sent is the address 00 that a read starts from, in a request that
says more is to come: a device that keeps the block in a memory chip gets no data to store. Rule M1A.DPCDW (`safety.md`).

- A DEFER, or fewer bytes than asked: 2 ms later the read goes on where it stands.
- No answer, a NACK, a wrong header or checksum: the whole block again, 3 reads in all.
- No new request later than 100 ms after the first one.
- AUX_STUCK (`aux.md`): no further request.

## What is compared

| the panel file says | compared |
|---|---|
| `[reports] ids = APP C116, ...` (at most 4) | the maker's letters and the product code, EDID bytes 8-11, with every id of the line |
| `ids = not read yet` | the active size of the preferred timing (EDID bytes 54-61) with `resolution` |

The ids are the rows `id_1` .. `id_4` of `spec/video/panel_limits.tsv`. The image reads them from the block of the panel's data
(`panel_block.md`).

## What follows

| found | result | then |
|---|---|---|
| the panel of the image | 1 match | the training goes on |
| another panel | 2 other | the block is read a second time (one read is no reason to go dark). Again another panel: transmitter off, panel supply off, state FAULT with error 0x2D E_PANEL_ID. The backlight has never been on. No second try: not by the back-off, and not by the wake from power saving, which leaves this state alone (`svc/svc_panel_psave.c`). A new start of the device asks again |
| no readable block, although the panel answers on AUX | 3 not read | the training goes on (a pair that works must never go dark for a failed read, and a panel without this data is allowed) |
| a good block without a timing, and the panel file has no id | 4 no size | the training goes on |

A panel that answers nothing at all never gets here: the write of 0x600 fails (E_AUX_D0) and the bring-up ends dark after its
bounded tries (`safety.md`).

## The eDP version

After the check, and only for a panel that stays on, one native read of DPCD 0x700 (codes 0 to 5 = 1.1, 1.2, 1.3,
1.4, 1.4a, 1.4b). It is for the row eDP of the info page About and for nothing else: without an answer the row has dashes and the
bring-up goes on, with no second try. T3 runs meanwhile, as for the EDID. Every panel power-on reads it again. After AUX_STUCK it is
not asked. The panel of the RL6492 bench board answers 00, version 1.1 or lower.

## A version of the panel that its file does not know

The owner accepts it with one line in `silma.conf`, `accept panel id = XMP 0133`. No hardware file is edited. `./silma status` says
the line, with the id the panel gave, when the panel is another one for the image and its size is the one of the chosen panel (or
the panel names no size). The person compares the sticker first: only they can say that it is the same model.

| the panel file | the line |
|---|---|
| has 1 to 3 ids, not this one | `./silma build` runs `make ACCEPT_ID=XMP0133`: the image compares this id too: it stands in the last place of the block. The image has its own folder, `build/<board>-id-XMP0133/`, and its own build id |
| has this id | changes nothing; `./silma check` says so |
| has none | changes nothing: the image compares the size alone |
| has 4 ids | refused: an image takes no more |

- The id decides, as with an id of the file: the image does not compare the size of an accepted panel.
- The device does not remember the line. An image made without it keeps that panel dark, also one that comes as an update.
  `./silma status` then says that the image in the device does not know the panel yet.
- `./silma setup` keeps the line while the panel stays the same, and drops it with another panel.
- An id that belongs to the panel for everybody goes into the line `ids` of its file.

## The record (XDATA D8D0-D8DE, every image but LAB)

Read over the debug slave (`../debug_slave.md`), in release images too. crt0 clears it; no decision of the firmware reads it.

| offset | bytes | meaning |
|---|---|---|
| 0x00 | 2 | 'I' 'D'; anything else: the panel was not asked since the start |
| 0x02 | 1 | the result, 1 to 4 as above; 0x10 + a code of `panel_block.md`: the panel was not asked, because its data in the image are bad |
| 0x03 | 4 | EDID bytes 8-11 of the last read: maker (three letters of five bits, high byte first), product code (low byte first) |
| 0x07 | 8 | EDID bytes 54-61: the preferred timing up to the height |

With result 3 the bytes behind the result are of no use.
