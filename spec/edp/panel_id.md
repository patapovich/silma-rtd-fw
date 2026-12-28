# Is it the panel of this image? (`design:panel-id`)

An image is made for one panel (`hw/panels/<panel>.conf`). Another panel can need another supply sequence, link or timing, so
Silma asks the panel who it is before it lights it. Code: `svc/svc_panel_id.c`, steps `S_ID` .. `S_ID_AGAIN` of the panel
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

The ids reach the image as `PANEL_POLICY_ID_1` .. `_4` (`spec/video/panel_limits.tsv`).

## What follows

| found | result | then |
|---|---|---|
| the panel of the image | 1 match | the training goes on |
| another panel | 2 other | the block is read a second time (one read is no reason to go dark). Again another panel: transmitter off, panel supply off, state FAULT with error 0x2D E_PANEL_ID. The backlight has never been on. No second try: not by the back-off, and not by the wake from power saving, which leaves this state alone (`svc/svc_panel_psave.c`). A new start of the device asks again |
| no readable block, although the panel answers on AUX | 3 not read | the training goes on (a pair that works must never go dark for a failed read, and a panel without this data is allowed) |
| a good block without a timing, and the panel file has no id | 4 no size | the training goes on |

A panel that answers nothing at all never gets here: the write of 0x600 fails (E_AUX_D0) and the bring-up ends dark after its
bounded tries (`safety.md`).

An owner whose panel is a version the file does not know adds the id to the line `ids`; `./silma status` names it.

## The record (XDATA D8D0-D8DE, every image but LAB)

Read over the debug slave (`../debug_slave.md`), in release images too. crt0 clears it; no decision of the firmware reads it.

| offset | bytes | meaning |
|---|---|---|
| 0x00 | 2 | 'I' 'D'; anything else: the panel was not asked since the start |
| 0x02 | 1 | the result, 1 to 4 as above |
| 0x03 | 4 | EDID bytes 8-11 of the last read: maker (three letters of five bits, high byte first), product code (low byte first) |
| 0x07 | 8 | EDID bytes 54-61: the preferred timing up to the height |

With result 3 the bytes behind the result are of no use.
