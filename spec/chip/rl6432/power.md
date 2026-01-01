# RL6432 power groups

Desk facts for the second die. Seen on hardware: that without the group A supply the ready probe fails 30 times out
of 30 with nothing isolated (P00.F0 = 00), and that P01.DC and page 9D then read 00 whatever is written; the function registers of the port pins that the group feeds keep nothing either. Registers: `regs.tsv` of this directory, pages 00, 6F and
C0. Sources: for the bits and their reset values, for the order and the waits,
`@f578296` as a second source for group A.

## Differences from the RL6492

| | RL6432 | RL6492 |
|---|---|---|
| analog isolation bits (P00.F0, P00.F1) | 1 = isolated, 0 = normal | 1 = normal |
| group A supply | switched outside the chip by a port pin of the board; P00.09 has no switch and no flag | weak and strong switch in P00.09 |
| groups with their own switches | B, ADI and input ports D0 to D3 | A, input ports D0 and D1, ADI, DP PHY, USB3 retimer, HDCP 2.2 |
| groups at power-up | switches on (group registers read 0xF0) and nothing isolated | the same, but for the USB-C group: its switches are off |

A byte written with the RL6492 values isolates what it should connect. `ip/pwr/pwr_group.c` is therefore no source for this
die; it needs a file of its own.

## Order

| step | up | down |
|---|---|---|
| 1 | reset of every group held (bit 0 = 1) | output pads off |
| 2 | group A: supply pin on, 10 ms | isolation on in the order A, B, ADI, D1, D2, D3, D0: per group the analog bit first, then the digital bit |
| 3 | B, ADI, D2, D3, D0, D1 in this order: weak switch on, wait for its flag, strong switch on, wait for its flag | switches off in the order B, ADI, D1, D2, D3, D0: per group the strong one first, then the weak one |
| 4 | isolation off in the order A, B, ADI, D2, D3, D0, D1: per group the digital bit first, then the analog bit; right after the analog bit of group A the ready probe below | group A supply pin off, last |
| 5 | resets released, output pads on | |

- Steps of B, ADI and D0 to D3 as tables: `seq/pwr_groups_rl6432.tsv`; group A is `ip/pwr/pwr_group_rl6432.c`.
- A flag wait is at most 50 polls, 5 us apart. No group needed one: each flag was up at the first read, 35 us behind its switch.
  The switches of a group are touched only when the group was isolated.
- **Ready probe**: `EDPTX_OUT_TYPE` (P39.00) keeps no value while group A is off; write 1 until it reads 1 (one
  source tries 20 times, the other 30, 1 ms apart), then wait 10 ms. The same probe as on the RL6492.
- Group A feeds the analog part of the HDMI receiver on page 7A as well: without it the terminations and the clock count work, but the
  offset calibration reads 00 and no lane locks.
- After group A was off, the pin settings that lose their value with it have to be written again: the panel's two pins and the eDP
  pins (`pwr_group_release()`, `edptx_pins_init()`), the brightness PWM's pin before the light.
- The factory firmware goes by this order into the power saving and out of it, for a lost source and for the POWER key alike, with the frame
  memory off before it: clock and pads of the memory, then P00.F8 = 19 (PLL off), then the groups. With every group off it
  goes on reading the clock detectors of the inputs, about every 6 ms.
- What works without the groups: keys (P3.4, P3.5), hot plug (P8.3, P1.1), LEDs (P8.4, P8.5), EDID, DDC/CI and ISP. None of their pins or
  blocks is in a group, so none of the groups stays on for them [belief: by the pins and by the factory firmware, which sleeps so].
- Silma's order differs in one place: the isolation of group A goes on when A itself goes, after the switches of the others, and
  A comes back with the others for every look (`chip/rl6432/chip.c`, `../../power/power.md` P11).

## Open

- Which port pin switches the group A supply, and whether a board has the switch at all, is a fact of the board. RTD2556T
  board: P8.0, 1 = on (spec/board/rtd2556t_97.md).
- The up order of the input ports and the times are one source's choice; which of them the die needs is not known.
