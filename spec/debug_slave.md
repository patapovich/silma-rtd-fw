# Debug slave 0x35 (protocol v1) and the XDATA records it exposes

The debug slave is the IIC slave block of the MCU (FF22-FF2B) set to address 0x35 on the HDMI DDC (DDC1). Silma
serves every command completely inside the INT1 handler, so the slave answers while the main loop is stuck or held.
The protocol is the one the existing bench reader (`pcb800869_trace.py`, 2026-12-05) speaks; commands `C5 xx` are
new.

## Transport

| item | fact |
|---|---|
| bus | HDMI DDC (DDC1), shared with EDID 0x50 and ISP 0x4A |
| address | 7-bit 0x35 (FF23 = 0x6A) |
| speed | at most 100 kHz |
| command write | START, 0x35 write, command byte, argument bytes, STOP. The first byte after the address is latched as the command (FF24, SUB_I); the following bytes go to the 16-byte data buffer (FF25, D_IN_I) |
| interrupts | SUB_I and STOP_I only (FF28 = 0x12). D_IN_I is not enabled: the argument bytes (at most 5 in protocol v1) wait in the buffer and the handler reads them at STOP_I. So no INT1 entry depends on the chip clearing D_IN_I, and a byte that arrives while the handler runs is never taken for an overflow |
| service | at STOP (STOP_I) the handler reads the argument bytes from the buffer, decodes the command and, for a read command, loads the reply into the data buffer |
| reply read | a separate read transaction (START, 0x35 read, n bytes, STOP) without a sub-address |
| host wait | at least 1 ms between the command STOP and the reply read (the bench reader waits 10 ms) |
| SCL hold | the handler first checks the arguments and the address range against the peek allowlist (`debug_peek_allow.tsv`) without the hold. Only an accepted read command sets FF2E bit 0; it clears it after the reply is loaded, on every path before it returns, so a reply read that starts during the read is stretched, never answered with stale bytes. A refused or malformed read command gets its error reply without the hold: nothing is read, so nothing can stall with SCL held. A reply read that starts during the checks can see the previous buffer content; the host waits at least 1 ms. Every reset path releases the hold first (`seq/reset_paths.tsv`) |
| hold limit | at most 1 ms at the XTAL clock, 0.2 ms at the RUN clock (recovery rule R2 allows 10 ms) |
| buffer | one 16-byte data buffer for both directions: a reply holds at most 16 bytes here. The buffer takes more: a 27-byte reply reads right, and 32 bytes can be written before it is full |
| MCU halted | while the ISP host holds the MCU halted, nothing serves 0x35: never send 0x35 commands then. At the release the chip restarts the MCU (new boot about 6 ms later); until the new boot connects the slave, a reply read returns the command's own argument bytes; the first correct reply comes about 24 ms after the release |
| MCU stopped by step trace | the write `6F 5A 81` at the ISP slave stops the MCU with its timers and the watchdog; clearing bit 0 of 21A0 lets it go on in the same boot. While it stands nothing serves 0x35: the same rule as for an ISP halt. Release images behave the same |

## Commands

All addresses are XDATA addresses: MCU registers FD00-FFFF, scaler register = page << 8 | register, RAM D700-FCFF.
The debug slave reads scaler registers only as XDATA (page << 8 | register); it never uses the
indirect port FFF4/FFF5. Which addresses it reads and writes is set by two allowlists (section "Allowlists").

| command | bytes written | reply | builds | meaning |
|---|---|---|---|---|
| peek | `3A lo hi` | 1 byte | release, DEBUG | read XDATA (hi << 8 \| lo); an address outside the peek allowlist or an argument count other than 2: reply 0xFF without the SCL hold, refused counter + 1 |
| burst | `BB hi lo n inc sum` | `BB n d0 .. d(n-1) cs` | release, DEBUG | n bytes from (hi << 8 \| lo); inc = 1: address + 1 per byte, inc = 0: the same address n times; sum = (hi + lo + n + inc) & 0xFF; cs = (d0 + .. + d(n-1)) & 0xFF |
| burst errors | - | `BB E1` | | n = 0 or n > 13 (13 = a reply of 16 bytes), an argument count other than 5, inc not 0 or 1 |
| | - | `BB E2` | | sum mismatch |
| | - | `BB E3` | | refused: the range a..a+n-1 does not lie inside one range of the peek allowlist (a range that wraps past FFFF never does); new in v1. Error replies (`E1`, `E2`, `E3`) are loaded without the SCL hold |
| poke | `3B lo hi v` | none | DEBUG | write v to XDATA (hi << 8 \| lo) only if the poke allowlist (`debug_poke_allow.tsv`) allows that address and value; every other poke is refused and counted. Release builds refuse every poke |
| hold | `80 01` | none | DEBUG | hold the main loop at the end of the current pass; the hold loop still checks in (no watchdog trip), the tick and both handlers run |
| release | `80 00` | none | DEBUG | release a hold |
| hang | `C5 01` | none | DEBUG | main loop spins without checking in: tests the INT2 crash path (bench B0.3) |
| hang, interrupts off | `C5 02` | none | DEBUG | main loop spins with EA = 0: tests the hardware watchdog backstop |
| reset | `C5 03` | none | DEBUG | deliberate reset (`seq/reset_paths.tsv`) |
| next boot safe | `C5 04` | none | DEBUG | set the next-boot-safe flag (boot record) |
| slave pause | `C5 05 t` | none | DEBUG | park the slave for t x 100 ms with the park sequence of `debug_slave_park.md` (FF28 = 0x00, FF23 = 0xFE, FF22 = 0x00), then connect it again (FF27 = 0x00, FF2A = 0xC0, FF28 = 0x12, FF22 = 0x02, FF23 = 0x6A last): bench test. Bench of the old park (FF22 = 0x00 only): the slave kept acknowledging 0x35 and replied with buffer bytes |
| clear boot record | `C5 06` | none | DEBUG | boot_count = 0, flags = 0 |
| clear crash record | `C5 07` | none | DEBUG | crash record invalid |
| watchdog latch | `C5 08` | none | DEBUG | FFEB = 0x1C (the phase-06 value: latch strobe, configuration kept): copies the watchdog counters to FFAA-FFAD (open fact OF-WDT-FFEB) |
| OSD page | `C5 09 a` | a = 00 hide, 01 show (`DBG_OSD_OFF`, `DBG_OSD_ON`); other values and safe mode: refused | DEBUG | svc/svc_osd.c: the first show plays the generated page program of the chosen page and orientation from code bank 2 (colour table, corner profiles, rows and map, tiles in L6 steps, windows; tools/gen_osd_page.py), places it, starts the OSD engine and shows it after the engine wait; later shows / hides switch the overlay mix only. Release images have no caller: the OSD stays off (spec/osd/) |
| OSD panel orientation | `C5 0A o` | o = 0..3 = 0, 90, 180, 270 degrees (`DBG_OSD_ORIENT_MAX` = 03); higher values and safe mode: refused | DEBUG | svc/svc_osd.c `svc_osd_orient()`: the page program of that orientation (90 / 270 = the chip's auto rotation with the font library turn, spec/osd/README.md "Rotation"; 180 = turned tiles, reversed map); a built page is built again (now if shown). Writes no flash. Errors stay in the OSD service state `err` (byte 3 of `osd_svc`: phase, want, orient, err, page) |
| OSD page choice | `C5 0B p` | p = `OSD_PG_PAGE_*` of ip/osd/osd_tiles.h: 0 menu (the first page), 1 picture, 2 white (White balance), 3 hub (Settings), 4 colour (Source), 5 osd (Menu), 6 led (Status lights), 7 settings (System), 8 quick card, 9 details (Signal), 10 signal card, 11 system (About), 12 no signal card, 13 refused card, 14-16 the cards of the first start; with the audio output 9 is the page audio (Sound) and the later ones are one more, with a frame memory two more (`DBG_OSD_PAGE_MAX` = 12); higher values and safe mode: refused, a page the image does not hold: `E_ARG` in `osd_svc` | DEBUG | svc/svc_osd.c `svc_osd_page()`: the page of the next build (byte 4 of `osd_svc`); a built page is built again (now if shown). The page is drawn with its built values; the key-driven menu is `C5 1F` |
| Aspect setting | `C5 42 a` | a = 0 Full, 1 Keep aspect, 2 1:1, 3 Integer, 4 Integer square (`DBG_DISP_ASPECT_COUNT` = 5); higher values and safe mode: refused | DEBUG | svc/svc_disp.c `svc_disp_aspect_set()`: a new value plans a held picture again without a receiver re-lock (design:aspect, spec/video/aspect.md) |
| Input range setting | `C5 4A m` | m = 0 Auto, 1 Limited, 2 Full (`DBG_RANGE_MAX` = 02); higher values and safe mode: refused | DEBUG | the live value input_range of the settings store, not saved; before the store is loaded svc/svc_disp_pic.c `svc_disp_range_set()`: Limited (or Auto with a limited source) expands 16-235 to 0-255 in the display path, Full turns the expansion off; written in the next vertical blank while the picture shows, else at the next show (design:range, spec/colour/range.tsv) |
| D-dither setting | `C5 4B m` | m = 0 on (default), 1 off (`DBG_DITHER_MAX` = 01); higher values and safe mode: refused | DEBUG | svc/svc_disp_pic.c `svc_disp_dither_set()`: off at once in any state (a steady display CRC for the proofs), on at once while the picture shows, else at the next show (design:dither, spec/colour/dither.tsv) |
| Audio registers | `C5 48 o v` | o = 0 rate detector (v = 0 off, 1 on), 1 one look (v = 0 or 1, not used), 2 packet store from address v (any), 3 EDID with audio (v = 0 off, 1 on; hot-plug low for 200 ms), 4 audio output (v = 0 down, 1 up at volume 0), 5 internal generator (v = 0 off, 1 on), 6 volume (v = 0-100, bit 7 = mute), 7 peak detector threshold (v, 0 = off), 8 the setting Audio as a key change (v = 0 Off, 2 On); higher o, other v and safe mode: refused; LAB images refuse it | DEBUG | svc/svc_audio_dbg.c `svc_audio_dbg()`: HDMI receiver audio registers into `svc_audio_win` (spec/audio/README.md "Debug window", spec/chip/rl6492/seq/rx_audio.tsv); o = 4-7: the audio output of svc/svc_audio_run.c, the speaker amplifier stays muted (S9, "Run block") |
| Infrared remote | `C5 46 o v` | o = 0 decoder (v = 0 off, 1 on; another v does nothing), 1 feed command v of the board's remote, 2 feed a repeat code (v not used), 3 feed command v with a wrong inverse, 4 feed command v of another address (`DBG_IR_MAX` = 04); higher o and safe mode: refused; LAB and DP images refuse it | DEBUG (not LAB, not DP) | svc/svc_ir.c `svc_ir_dbg()`: a fed code takes the way of a decoded one to the menu at the next key sample (spec/ir/README.md); results in `ir_svc` and `ir_keys` |
| HDMI CEC | `C5 47 o v` | o = 0 driver (v = 0 off, 1 on without an address; another v does nothing), 1 logical address v (0-14, 15 = none), 2 byte v of the next frame, 3 send the bytes put before with v tries (1-6) (`DBG_CEC_MAX` = 03); higher o and safe mode: refused; LAB and DP images refuse it | DEBUG (not LAB, not DP) | svc/svc_cec.c `svc_cec_dbg()`: the CEC driver on the RAM byte `cec_wire`, no pin is driven (spec/cec/README.md); results in `cec_svc` and `cec_b_*` |
| LED menu row | `C5 45 o v` | o = 0..2 the rows of the page Status lights: Brightness, No picture, With picture (`enum led_menu_field`, `DBG_LED_SET_MAX` = 02), v = the field's choice index; higher o and safe mode: refused; LAB and DP images refuse it | DEBUG (not LAB, not DP) | svc/svc_set.c `svc_set_put()`: the change of the LED menu as a key change (spec/led_menu.md); the store refuses a v out of range, and every change before the read arm (rule SL.ARM). Without the write arm the flash stays as it is |
| eFuse dump | `C5 4C t a` | t = address type 0 / 1 (`DBG_EFUSE_TYPE1` = 01), a = start address (any); higher t and safe mode: refused; LAB and DP images refuse it | DEBUG (not LAB, not DP) | ip/edp/edp_efuse_dbg.c `edptx_efuse_dump()`: the efuse read of spec/chip/rl6492/seq/dptx_init.tsv steps 25-32 with t and a, 16 data bytes + status + sequence into `edptx_efuse_win`; never the program enable (spec/edp/efuse_dump.md, BL-159) |
| spread spectrum sampler | `C5 4E s` | s = 00 transmitter link clock P38_D8 (`DBG_SSC_TX`), 01 display PLL P01_DC (`DBG_SSC_DPLL`); higher s and safe mode: refused; LAB and DP images refuse it | DEBUG (not LAB, not DP) | ip/edp/edp_ssc_dbg.c `edptx_ssc_sample()`: 64 reads of that one live N.F byte, each with Timer2's low byte, interrupts off for the run, + status + source + Timer2 reload low byte + sequence into `edptx_ssc_win`; writes no register (spec/edp/edp_phy.md "Spread spectrum", BL-178) |
| OSD range value | `C5 0C r v` | r = menu row (title 0; first page: Brightness 1; picture page: Contrast 1), v = value on its step grid (spec/menu/values.tsv); safe mode: refused | DEBUG | svc/svc_osd.c `svc_osd_redraw_value()` -> ip/osd `osd_page_value()`: writes only the map cells whose words differ between the shown and the new value (the cells of tools/osd_design.py value_change(), host test test_value_table); no tile upload. `err` = E_ORDER (0x22) before the page is built, E_ARG (0x1F) for a row without a value table or a value off the grid |
| OSD value edit | `C5 0E r e` | r = menu row of a range item (first page: Brightness 1), e = 00 list page (from either state), 01 value-edit state, 02 compact card of a picture item (USER Amendment 15: one-row card at the quick-card preset; 00 brings the full page back on the same row), higher refused by the INT1 handler (tests/host/test_int1_dbg.c); safe mode: refused | DEBUG | svc/svc_osd.c `svc_osd_redraw_edit()` -> ip/osd `osd_page_edit()`: plays the generated section list of the state change (tools/gen_osd_page.py edit_page, card_compact: the changed map words, the changed windows), draws the rows and loads the bottom line of the state, in bounded steps while shown; value changes work in both states. Page = tools/osd_design.py layout_pages(edit=True) of the board's key set. `err` = E_ORDER (0x22) before the page is built, during a change or with another row in edit, E_ARG (0x1F) for a row without an edit record |
| OSD position preset | `C5 0F s` | s = 0..8 = top-left, top, top-right, left, centre, right, bottom-left, bottom, bottom-right (viewer frame; `DBG_OSD_PLACE_MAX` = 08); higher values and safe mode: refused | DEBUG | svc/svc_osd.c `svc_osd_place()` -> ip/osd `osd_page_move()`: a placed page moves at once, only the position registers are written (the place record of the page's directory, spec/osd/STYLE.md "Position"); otherwise the next build uses it. The quick card keeps its own preset (style.tsv quick_position) unless quick_with_menu. Byte 7 of `osd_svc` = preset. No flash write |
| OSD quick card step | `C5 16 d` | d = 00 down, 01 up (`DBG_OSD_QUICK_UP`); higher values and safe mode: refused | DEBUG | svc/svc_osd.c `svc_osd_quick()`: stands in for the closed-menu rocker (Amendment 8): page quick (built if needed), value index (byte 9 of `osd_svc`, start = the menu value) one step, card shown, auto-hide after spec/keys/timing.tsv quick_hide. `err` = E_ORDER (0x22) while a menu page is shown. The backlight follows with the key-reading stage |
| OSD blend | `C5 0D b` | b = 00 opaque OSD, 01 the panel-colour windows blended at OSD_BLEND_LEVEL (style.tsv blend_opacity; the default; text opaque), 02 at OSD_BLEND_LEVEL_LOW (blend_opacity_low); saved as the menu row Transparency (osd_blend); higher values and safe mode: refused | DEBUG | svc/svc_osd.c `svc_osd_blend` -> ip/osd `osd_blend`: level and transparency type WINDOW (registers only; a built page switches at once, else the next build uses it). Level curve and type |
| deferred AUX read | `A0 ah am al n sum` | none | release, DEBUG | M1a: native AUX read of n bytes (1-16) at DPCD address (ah << 16 \| am << 8 \| al), answered later in the AUX request block D8A0-D8BF (`edp/debug_panel.md`) |
| background colour | `C5 10 r g b` | none | DEBUG | M1a: background colour of the free-running display; refused while the DPLL is down (DCLK_UP = 0) |
| panel off / on | `C5 11 00`, `C5 11 01` | none | DEBUG | M1a: panel power-off and hold / release the hold and clear FAULT; per panel state as `edp/debug_panel.md` |
| retrain | `C5 12` | none | DEBUG | M1a: link training now, as a link loss; only in VIDEO or LIT |
| backlight duty | `C5 13 d` | none | DEBUG, not LAB | backlight duty d = 1-100 per cent (`backlight.md`); 100 = steady on, the value after every boot; taken in every panel state, in force while LIT. A board dimmed by a PWM of the chip (`backlight.md` "Hardware PWM") has this command and not `C5 14`, `C5 15` and `C5 4D` |
| backlight PWM frequency | `C5 14 hi lo` | none | DEBUG, not LAB | 1000-2400 Hz in steps of 1 Hz (`backlight.md`); 1815 after every boot |
| backlight frame lock | `C5 4D m` | none | DEBUG, not LAB, not DP | m = 00 free-running PWM, 01 the same with its phase against the display frames logged, 02 locked to the display frames and logged (`backlight.md` "Frame lock"); 00 after every boot |
| backlight pulse limits | `C5 15 on off` | none | DEBUG, not LAB | shortest ON and OFF time in us, each 20-255 (`backlight.md`); 75 and 41 after every boot |
| colour stage proof | `C5 49 o v` | none | DEBUG (not LAB, not DP, not L1b: `lib/study_image.h`) | design:colour "Proofs": o = 00 every colour stage off (the matrix too), 01 identity gamma table, 02 inverting table (all channels), 03 inverting table on the one channel v (R = 0, G = 1, B = 2), the others identity, 04 gain code v x 16 on all channels, 05 offset code v x 4 on all channels, 06 a gamma table load form under test, 07 the display background forced over the shown picture (v = 1) or released (v = 0, OF-COLOUR-BGPOS; colour by `C5 10`), 08 the computed tone-map curve v on all channels (0 PQ, 1 HLG: spec/colour/curves.tsv, design:hdr), 09 the input gamma stage of the PCM chain (OF-PCM-IGNODES): v = 0 off, 1 identity, 2 identity under other thresholds, 3 kink, 4 half-code table, 5 sixteenths table (OF-PCM-IGOUT), 6 eighth-code table, 7 latch end table, 8 half latch end table (OF-PCM-LATCH), 10 and higher the identity with node 1 stored as v (spec/colour/pipe.tsv ig_*), one table for all channels, then the stage on; the first 09 saves the control byte it finds in `colour_ig_found` (RAM peek: A5 then the byte); 0A the PCM part of the output gamma (OF-PCM-MODE, OF-PCM-LATCH): v = 0 / 1 the PCM mode bit clear / set, 2 / 3 the zero / ramp latch on all channels (the output gamma left on or off as found), 0B the 3x3 colour matrix (OF-COLOUR-MATRIX): v = 0 off, 1.. 12 a computed proof table with its scale (zero, red / blue swap, half, minus one code, plus one code, one code pair, green + red / 2, green - red, double, reset scale, red offset, negative green offset: ip/colour/colour.h enum colour_matrix + 1), 13.. 15 a computed preset matrix with its scale (sRGB / BT.709, BT.2020, half BT.2020 to the panel primaries: spec/colour/matrices.tsv, design:colour "Preset matrices"), then the stage on (`colour_matrix_res` RAM peek: A5 loaded, 5A nothing written), 0C offset code v x 4 on all channels with the gain and the offset stage both on, the gain codes as the last 04 left them (OF-COLOUR-GAINOFS; 04 and 05 turn the other stage off), 0D the display pattern generator at the head of the display path (OF-COLOUR-DPG): v = 0 off, 1.. 10 a computed pattern (white, grey, red, green, blue, horizontal ramp of one level per 8 pixels, vertical ramp of one level per 6 lines, mix: red horizontal / green vertical / blue grey, fine ramp of one 12-bit code a pixel, the same in the 10-bit form: ip/colour/colour.h enum colour_pg + 1) loaded, then the generator on; 0E / 0F / 10 a solid patch level v (start value v x 16) on red / green / blue, the generator on, the other channels kept; 11 the display sharpness block (OF-COLOUR-SHP): v = 0 the reset pair (enable off), 1 the factory pair (enable on, every part off), 2 enable on with the three peaking parts, 3 edge peaking only, 4 every bit off, 5 enable on with only the edge clamps (the block enable written last), 6 / 7 the block's clock gate (P01.C7 bit 6) opened / closed, the control bytes kept, 8.. 12 the block's debug byte (P12.A3, OF-COLOUR-SHP-PEAK): 8 horizontal edge detection, 9 texture detection, 10 horizontal peaking output, 11 the detail level, 12 no debug view (the reset value), the rest kept, 13.. 17 the paths in which the block may take part (OF-COLOUR-SHP-PEAK): 13 the RGB to YCbCr conversion (P00.9C / P00.9D) on with its identity table (Y = G, Cb = B, Cr = R), 14 the same plus the YCbCr to RGB block (P14.A1) in its identity form with offsets 0 and gains 1.0 (a round trip that passes every channel unchanged), 15 both off, 16 / 17 the vertical scale-up enable (P00.32 bit 1) on / off at the 1:1 factor, 18 the round trip with the diagonal table (Y = R, Cb = G, Cr = B: R, G, B come out as B, R, G when the conversion runs), 19 / 20 / 21 the display double buffer off / on / on with its ready bit set: while it is on, as in every shown picture, the enables of the block and of the RGB to YCbCr conversion wait until 21, or act by themselves after 19 (OF-RANGE-DBUF), 22.. 25 the luma form (OF-COLOUR-SHP-LUMA, spec/colour/luma.tsv: full-range BT.709): 22 the RGB to YCbCr conversion alone with its real table, 23 the YCbCr to RGB block alone with the inverse matrix, 24 both, 25 both with the limited to full expansion in the second block (ip/colour/shp.h enum colour_shp; higher v: nothing done); 12 the peaking gain v in 64ths (0 adds nothing) on both sides of the edge, texture and vertical peaking; 15 the Sharpness setting v (spec/colour/sharp.tsv: 0 off, 1.. 4 the steps; the live value of the settings store as DDC/CI sets it, before the store is loaded svc/svc_disp_pic.c `svc_disp_setting`: written in the next vertical blank while the picture shows and again at every show, saved only by 1D; higher v: nothing done); 16 / 17 the index / one byte v of the gain / offset port, at once (OF-COLOUR-CB-ORDER); 18 the Contrast setting v (spec/colour/contrast.tsv: 0.. 100, 50 the exact picture with the colour preset native; as 15; the same v again: nothing written; a show, so also a re-show after a glitch, writes the setting and the preset again: a gain of 04 / 0C ends there; higher v: nothing done); 19 the colour preset v (0 native, 1 neutral, 2 warm, 3 cool, 4 sRGB, 5 the user colours: spec/colour/matrices.tsv), written like 18 in the same stage; 1A the gamma choice, 1B saturation, 1C hue, as 15; 1D the live value of setting v (index of spec/settings/values.tsv) saved as if a key had set it, 1E the setting HDR v (0 Off, 1 On), not saved, 1F the picture as if the HDMI source sent transfer function v (0 none, 1 PQ, 2 HLG; FF: by the source again), design:hdr; higher o refused by the INT1 handler; safe mode: refused. svc/svc_colour_dbg.c -> ip/colour; the bench reads the D CRC (expected values: computed from the picture with the stage applied) |
| LAB park | `C5 20 p` | none | LAB | M1a round 3, LAB builds only (`edp/lab.md`): p = 01 park the panel powered (LAB_PARK), 00 leave it (normal off, HELD_OFF), 02 go on with link configuration |
| LAB AUX probe | `C5 21 k` | none | LAB | one native AUX transaction from a fixed menu of four, raw evidence in the LAB block D8C0-D8FF; only in LAB_PARK |
| LAB CMU restart | `C5 22 v` | none | LAB | restart the CMU lock poll in one of five variants (v 3 reads only); v 0-2 and 4 only with panel VCC off (HELD_OFF or FAULT, with GA_UP = 1); the watchdog ends off and the next bring-up reprograms the CMU |
| LAB write | `C5 23 lo hi v` | none | LAB | deferred write of an eDP transmitter register listed in `edp/debug_lab_write_allow.tsv`, made by the panel service in LAB_PARK or HELD_OFF |

- A burst reply has n + 3 bytes, at most 16: n <= 13 (the bench reader's default chunk). Larger n are refused with
  `BB E1`; the handler also stops loading at buffer full. (review finding F6)
- Why 13 and not 24, which the buffer takes (2026-12-25): the reads run with the Timer2 interrupt masked, 4.7 us
  a byte. In the emulator that is 56 us for n = 13 and 108 us for n = 24 (SCL held 68 and 120 us). The bit engine of the
  CEC line (`cec/README.md`, DEBUG images) takes a step every 100 us and loses one when it waits longer; on the board
  its longest wait with n = 13 is already 89 us. The gain would be about a quarter of the bus
  time per byte, for long reads by a bench host only.
- The allowlist check of a burst is one pass over the generated table: the whole range a..e must lie inside one
  entry. It runs before the SCL hold, so the hold covers only the reads and the reply load. (review
  finding F3; review 2026-12-06)
- Unknown commands and commands refused by the build are ignored; the refused counter goes up.
- Release builds are read-only: peek and burst only (decision 2026-12-05). The deferred AUX read `A0` (M1a) is a read
  as well and is served in release builds; it issues native AUX reads only.
- Release state trail (user decision 2026-12-11): a release image carries a minimal read-only state and fault trail,
  the rows of `release_state_trail.tsv` (boot record, crash record, breadcrumb index and ring, the display_power breadcrumb
  D750-D752, the status block and the M1a status block with the panel's last E_* code). It is state reporting, not
  debug: a host reads it with peek and burst through the peek allowlist, which already allows D700-DFFF in every
  build (row PK.RAM.FIXED), so the trail adds no code, no command and no write path; release still refuses every
  poke, hold and `C5` command. Gate `dbgallow` (check PK-TRAIL) fails a build in which a trail row is not plain RAM
  or not wholly inside one ungated peek table entry (a burst must lie inside one entry). The DEBUG-only export
  blocks (HR, HR2 at DA00-DB3F, the LAB block) are not part of the trail.

## Handler rules (INT1)

| rule |
|---|
| clear the buffer over/underflow flags on entry (FF29 AND 0xCF) |
| SUB_I: take the command from FF24, clear SUB_I (FF27 with bit 1 = 0), host becomes the buffer writer (FF2A bit 5 = 0) |
| STOP_I: clear it (FF27 with bit 4 = 0); if a command byte came since the last STOP: read the argument bytes from FF25 until FF29 bit 1 (empty) = 1, at most 16; if the buffer is still not empty after 16 (a deeper buffer, OF-IICBUF), reset it (FF2A bit 6) and count the write as too long. A write of more than 16 argument bytes is a wrong argument count for every command; no command is dropped |
| read command (peek, burst): the argument checks and the peek allowlist check first. Accepted: FF2E bit 0 = 1 (hold SCL), FF2A OR 0x60 (reset the buffer, MCU writes), the reads, the reply bytes to FF26 while FF29 bit 2 (full) = 0, FF2A AND 0xDF, FF2E bit 0 = 0. Refused or malformed: FF2A OR 0x60, the error reply, FF2A AND 0xDF, FF2E not written. Every read command gets a reply, also a refused or malformed one (peek: 0xFF; burst: `BB E1` / `E2` / `E3`), so the host never reads the reply of an earlier command |
| no calls, no runtime helpers, no generic pointers, DPS untouched, FFF4 saved and restored |
| the reads of an accepted burst of more than one byte run with ET2 masked, so multi-byte status block fields (D800-D83F) are consistent; a peek (one byte) does not mask it. This is the only section that masks Timer2 (watchdog.md, halt evidence) |
| the mask covers the fields Timer2 writes. Fields of more than one byte that the main loop writes (HR block counters, times and sizes, pass and handler maxima) are stored byte by byte with INT1 on, so a read may fall between two bytes: a host reads such a field until two reads agree before it judges the value |
| every enabled flag (SUB_I, STOP_I) is cleared before the return: INT1 is level triggered |
| INT1 entries per command: about 3 (the command byte, the STOP of the write, the STOP of the reply read; fewer when they come together). Status block 0x26 counts them; hundreds per command would mean a flag that is not cleared (bench check in B0.1) |

## Allowlists

Both are generated into the handler's tables by `tools/gen_debug_tables.py`. A row is `allow` or `refuse`; the
allowed set is the union of the `allow` rows minus every `refuse` row. A `refuse` row outside every `allow` row only
records why that range is refused. Gate `dbgallow` checks the generated sets on every build (never-write targets,
the linker XRAM window, specified scaler pages) and that the tables in the image equal them.

**Peek and burst (`debug_peek_allow.tsv`), release and DEBUG builds.** M0 allows:

| range | what |
|---|---|
| P01, P06, P10 (XDATA 0100-01FF, 0600-06FF, 1000-10FF) | the scaler pages M0 itself uses (M2PLL, oscillator trim, pin functions) |
| D700-DFFF | no-init records, status block, M3 state block D900-D9FF |
| E800-FCFF | SDCC linker XRAM |
| FD00-FFFF | MCU registers, minus the reads with side effects (data and buffer ports, flash and scaler access ports, and FF81-FF82 / FFF6-FFFB until their read effect is known) |

Every other scaler page is refused: a read of a register whose power domain is off may stall the MCU bus cycle
(open fact OF-VCCKOFF), and no interrupt runs during a stalled cycle. Pages join the list with the milestone that
specifies them and the power state they need. The DDC RAM window E000-E7FF is refused too.

M1a adds rows in `edp/debug_peek_allow_panel.tsv` and `edp/debug_poke_allow_panel.tsv` (the generator reads both files
next to these; columns as here plus `gate`): page 00 power controls always; the rest of page 00 and pages 38, 39, 55
behind the gate `GA` (display group A up); pages 9C and 9D behind `TX` (eDP transmitter clock on); page 36 behind
`DCLK` (DPLL running); refused in every state: the page 00 data ports, the AUX FIFO ports P9D_A8-P9D_AA and the efuse
page 24. Poke: P36_2C (0x00, 0x08, 0x80, 0x88) behind `DCLK`. A row whose gate bit is 0 is not in force: the request
is refused like an address outside the list (`edp/debug_panel.md`, "The gates"). DEBUG DP builds add
`dp/debug_peek_allow_dp.tsv`: the register rows of pages 66, 7F, B7 (B760-B7B1) and 1C behind the gate `TC` (USB-C
and receive PHY groups up; `dp/README.md`, "Debug peek"); no other image reads that file. The images with the infrared decoder add
`ir/debug_peek_allow_ir.tsv` (`ir/README.md`).

**Poke (`debug_poke_allow.tsv`), DEBUG builds only.** M0 allows XDATA D700-DFFF (any value) and the LED pin registers
FE0E/FE0F (0x00 or 0x01). An entry gives a value mask; a value with a bit outside it is refused. Everything else is
refused, in particular every never-write register, the second IIC slave (FE86-FE93), the flash port, the
MCU-to-scaler interface (FFF3-FFFB), the cache (LAB builds alone allow its meter control FDB3, `edp/lab.md` "Cache
meter"), the clocks and the linker XRAM E800-FCFF (the reason is in its `refuse` row). No M0 bench test needs a register poke: OF-SCALER-RESET and OF-VCCKOFF move to M1 and OF-EDIDWRITE
later (`open_facts.md`). `C5 08` stays the only way to strobe a watchdog register.

## Status block v1 (XDATA D800-D83F, cleared at boot)

All multi-byte fields are big-endian (most significant byte at the lowest address).

| offset | size | field |
|---|---|---|
| 0x00 | 2 | magic 0x53 0x54 ('ST') |
| 0x02 | 1 | layout version, 0x01 |
| 0x03 | 1 | mode: 0 BOOT, 1 RUN, 2 SAFE, 3 HOLD-OFF, 4 held by `80 01` |
| 0x04 | 4 | tick, ms since the Timer2 start |
| 0x08 | 4 | main loop passes |
| 0x0C | 4 | build id (same value as in the boot record) |
| 0x10 | 1 | build flags: bit 0 DEBUG, bit 1 RUN clock enabled at build time, bit 2 LAB (`SILMA_LAB=1`, M1a round 3; never set in a release image) |
| 0x11 | 1 | clock profile now: 0 XTAL, 1 RUN |
| 0x12 | 1 | errors: bit 0 EDID read-back mismatch, bit 1 IOSC trim timeout, bit 2 M2PLL abnormal, bit 3 stack canary reached (the top 8 bytes 0xE0-0xE7 of the stack area) |
| 0x13 | 1 | boot_count (copy of the boot record) |
| 0x14 | 1 | reset cause (copy) |
| 0x15 | 1 | LED state: 0 BOOT, 1 HOLD-OFF, 2 RUN, 3 SAFE |
| 0x16 | 2 | longest handler run, ms |
| 0x18 | 2 | longest main loop pass, ms |
| 0x1A | 1 | stack high-water: highest address of the stack area 0x80-0xE7 that no longer holds 0xA5 (0x7F: unused) |
| 0x1B | 1 | reserved, 0 |
| 0x1C | 2 | age of the main-loop check-in at the last tick, ms |
| 0x1E | 2 | ticks with the kick withheld |
| 0x20 | 2 | 0x35 commands served |
| 0x22 | 2 | 0x35 commands refused |
| 0x24 | 1 | last command byte |
| 0x25 | 1 | last command length |
| 0x26 | 2 | INT1 handler entries |
| 0x28 | 2 | IOSC trim: count of the chosen code (target 1956) |
| 0x2A | 1 | IOSC trim: chosen code (fine in bits 5:3, coarse in bits 2:0) |
| 0x2B | 1 | pins: bit 0 FE05, 1 FE04, 2 FE02, 3 FE21, 4 FE23, 5 FE24, 6 P3.7 (levels read each pass) |
| 0x2C | 2 | Timer2 reload in use (RCAP2H, RCAP2L) |
| 0x2E | 2 | busy-wait loop count per 5 us |
| 0x30 | 1 | release state trail: last E_* of the HDMI receiver at its last state change (0 = none; `lib/records.h` E_* list; the DEBUG HR block keeps the same value at HR 0x05) |
| 0x31 | 1 | release state trail: last E_* of the display service at its last state change (as 0x30; DEBUG HR display error) |
| 0x32 | 1 | backlight PWM: 0 no PWM in this image or no backlight yet, 1 steady on, 2 PWM running, 3 backlight off |
| 0x33 | 1 | backlight duty asked for, per cent |
| 0x34 | 2 | PWM frequency, Hz (nominal): the one set, or the lower one of a brightness at the dark end (`backlight.md` BLD.DARK) |
| 0x36 | 2 | ON time in force after the limits, Timer0 counts (12 MCU clocks, 0.1368 us) |
| 0x38 | 2 | pulses whose end was more than 2 us late since the PWM started (a new duty does not clear it) |
| 0x3A | 2 | largest delay of the end of a pulse since the PWM started, Timer0 counts from its time to the pin write (low byte of it: a delay over 35 us shows less) |
| 0x3C | 2 | PWM periods since boot (wraps; two reads give the real frequency) |
| 0x3E | 1 | shortest ON time set, us |
| 0x3F | 1 | shortest OFF time set, us |

Offsets 0x32-0x3F belong to the DEBUG backlight PWM (`backlight.md`, BLD.OBS); release and LAB images keep them 0.
The Timer1 handler writes 0x38-0x3D and interrupts a burst read: read such a field twice and take equal values.
0x33-0x37, 0x3E and 0x3F are 0 until the first backlight on or the first PWM command.
With a PWM of the chip (`backlight.md` "Hardware PWM") 0x36 counts light in 1/4096 of a period and 0x38-0x3F stay 0.

## M1a blocks (XDATA D840-D8BF, cleared at boot)

M1a status block D840-D89F and AUX request block D8A0-D8BF: layout in `edp/debug_panel.md`. Panel id record D8D0-D8DE (not in LAB builds):
`edp/panel_id.md`; the firmware writes it once per panel power-on. RAM scratch for poke tests: D8C0-D8FF and DA00-DFFF (D900-D9FF is the M3 state
block, no poke: row PO.NO.M3, `settings/README.md` "State block"; DD28-DD77 are the CEC frames and DD81-DDFF is the
cell search state, no poke: rows PO.NO.CECBUF, PO.NO.LEARN; DE00-DEEF holds the live OSD values, DF00-DF83 the window of the spread
spectrum sampler). LAB builds use D8C0-D8FF for the LAB block (`edp/lab.md`) and refuse pokes there (row PO.NO.LABBLK, `edp/debug_poke_allow_lab.tsv`);
their scratch is DA00-DFFF only.

## Records in the no-init area (XDATA D700-D7FF, never cleared by crt0)

| range | content |
|---|---|
| D700-D71F | boot record |
| D720-D73F | crash record |
| D740 | breadcrumb index |
| D741-D74F | free |
| D750-D752 | M1a: the display_power breadcrumb (`edp/power_domain.md`): 0x47, open count, check byte 0xA5 XOR the two |
| D753-D755 | M1a round 3, LAB builds only: the LAB options record (`edp/lab.md`): 0x4C, options, check byte 0xA5 XOR the two; takes effect only at a boot with reset cause 2 (`C5 03`) and is invalidated (D753 = 0x00) at a boot with any other cause; other builds never read it |
| D756-D75F | free |
| D760-D769 | crt0 snapshot (scratch of the boot record's snapshot, below) |
| D76A-D76C | M1a: crt0 snapshot of the panel pins as the reset left them, before crt0 writes them (seq crt0 steps 10a-10e): FE21 (pin 78: the pin level where FE60/FE61 select levels, else the latch), P10_31 and P10_33 (pin 78 and pin 79 functions: 00 after a chip reset); open facts OF-VCCGLITCH, OF-SCALER-RESET |
| D76D-D77F | free |
| D780-D7FF | breadcrumb ring |

### Boot record (D700-D71F)

| offset | size | field |
|---|---|---|
| 0x00 | 2 | magic 0x53 0x42 ('SB') |
| 0x02 | 1 | version 0x01 |
| 0x03 | 1 | boot_count: crash-path and deliberate resets since the last cold boot or the last 30 s of stable running |
| 0x04 | 1 | reset cause of this boot: 0 cold, 1 watchdog crash path, 2 deliberate reset, 3 warm, cause unknown (ISP restart, FFEE = 02 from the ISP host, hardware watchdog, short power dip), 4 watchdog crash path that ran while the kicks were still written and the Timer2 interrupt was enabled (the MCU stood still: an ISP halt; `watchdog.md`, halt evidence) |
| 0x05 | 1 | flags: bit 0 next boot safe, bit 1 safe mode now, bit 2 deliberate reset requested, bit 3 crash path ran, bit 4 crash path ran with the check-in age below 500 ms and ET2 = 1 at the INT2 entry (halt evidence) |
| 0x06 | 4 | build id of the image that wrote the record |
| 0x0A | 4 | uptime of the previous boot at its last record update, ms |
| 0x0E | 9 | snapshot read by crt0 before its first watchdog write: FFEA, FFEB, FFAA, FFAB, FFAC, FFAD, FFE9, FFED, FFEE |
| 0x17 | 4 | uptime of this boot at its last record update, ms (every second, and in both reset paths; the update each second masks interrupts only while it stores these bytes and the check byte); moved to 0x0A at the next boot |
| 0x1B | 1 | FF2E as crt0 found it, before its release (0x19: a warm reset kept the SCL hold, open fact OF-SOFRST) |
| 0x1C | 3 | reserved, 0 |
| 0x1F | 1 | check byte: 0xA5 XOR bytes 0x00-0x1E |

crt0 rules (all):

1. Record not valid (magic, version or check byte wrong): cold boot. boot_count = 0, cause 0.
2. Record valid but written by another build id: treated as a cold boot (a reflashed image starts at 0).
3. Otherwise the cause: 2 if the deliberate flag is set, else 1 if the crash-path flag is set (4 if its halt flag is
   set too), else 3; the flags are cleared. Only causes 1 and 2 add 1 to boot_count (saturating at 255): an ISP
   restart, FFEE = 02 from the ISP host or a crash path after an MCU halt must not push the board into safe mode
   (decision 2026-12-06, review finding F1). A hardware watchdog reset (all interrupts dead) is cause 3 and does
   not count either, as long as no register tells it apart from an ISP restart (open fact OF-RESETCAUSE).
4. Safe mode if boot_count >= 4 (four resets in a row without 30 s of stable running) or the next-boot-safe flag is
   set (the flag is cleared at once: it holds for one boot).
5. After 30 s in RUN with the main loop checking in, boot_count = 0. In safe mode boot_count is not reset; a power
   cycle or `C5 06` ends it.

### Crash record (D720-D73F)

Written by the INT2 handler before the soft reset.

| offset | size | field |
|---|---|---|
| 0x00 | 2 | magic 0x43 0x52 ('CR') |
| 0x02 | 1 | version 0x01 |
| 0x03 | 1 | boot_count at the crash |
| 0x04 | 2 | interrupted PC (from the INT2 stack frame) |
| 0x06 | 1 | SP at INT2 entry |
| 0x07 | 1 | PSW |
| 0x08 | 1 | FFFF (code bank) |
| 0x09 | 1 | service id running at the crash (0xFF = kernel) |
| 0x0A | 1 | event being handled |
| 0x0B | 4 | tick |
| 0x0F | 2 | age of the main-loop check-in, ms |
| 0x11 | 1 | IE at INT2 entry |
| 0x12 | 12 | IRAM below the INT2 frame (caller return addresses) |
| 0x1E | 1 | valid flag 0x01 (cleared by `C5 07` or when copied to a host) |
| 0x1F | 1 | check byte: 0xA5 XOR bytes 0x00-0x1E |

### Breadcrumbs (D740 index, D780-D7FF ring)

D740 holds the index of the next entry (0-31). Each entry is 4 bytes: tick bits 15:0 (big-endian), service id,
event id. The kernel writes one entry per handled event.
