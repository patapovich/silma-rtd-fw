# M1b spec

Receiver rules of M1b, first alpha (HDMI receiver up to the timing measure); beta-1 adds the display path
(ip/scaler, ip/dpll under svc_disp: rows of `owners.tsv`).

- `spec/chip/rl6492/never_write.tsv`, rows `M1B.*`: never-write rules of the receiver blocks; read by
  `tools/gen_never_write.py`, every key has its rule there.
- `owners.tsv`: which file is the only writer of a register family (the block owns its registers, the service owns
  the block). `match` is a functional-name prefix (`*`), a sequence file or a register key; the first matching row
  wins. The rows are data for the ownership check of the receiver code (open: the gate that keys on these files
  comes with the receiver code).

bench_checks.tsv: B1b bench checks of the band-row values that rest on a copy of the B3 column
(copied from B3) and of the time-code fields whose unit is still unknown (open item of alpha).

cta_vics.tsv, dmt_timings.tsv: the CTA-861 and VESA DMT timings behind the EDID's format codes; the EDID gate
(tests/host/test_edid_caps.c, design:edid-caps) sends them through the mode policy.

hdmi_std.md: the HDMI input against HDMI 1.4, HDMI 2.0 and CTA-861-F, rule by rule: what is done, the proof, what needs test gear.

disp_timing.tsv: timing choices of the display path outside the plan (boot backlight hold of design:boot-hold: the
panel holds the first backlight-on until the picture is on or this long after video on; B1b.0 checks it).

disp_plan.tsv: the N30 display plan of beta-1 (reference DH 2208 and policy DH 2348): every value an expression of
named inputs (measured N30 input, panel profile, reference run constants); columns expect_ref / expect_policy are the
evaluated values (stage check script of M1b beta-1).

lab_tmds_crc.md: the receiver's TMDS CRC-48 on LAB builds (command C5 3D, export block DB40-DB4F, sequence
`spec/chip/rl6492/seq/rx_tmds_crc.tsv`, bench steps); open fact OF-TMDSCRC.

lab_ring.tsv: the receiver event ring on LAB builds (export block DE00-DEFF, BL-157 stage s): one entry per receiver
event of a return window (state entered, publish, measure result change, measure failure, loss, glitch with its
trigger), armed at the first leave of a published timing; an observer, no register access. Layout 2 (stage u):
runs of measure results folded into one entry plus a count, and the display states entered (svc_disp) on the same
clock.
