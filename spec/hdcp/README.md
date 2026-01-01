# HDCP 1.4 receiver (M5a): facts

The HDMI receiver of RL6492 holds a complete HDCP 1.4 receiver: the key memory, the DDC slave at 0x74, the
Km / Ks / R0 / Ri computations and the decryption all run in hardware. The firmware only loads the board's
key block once, names the receiver's capabilities (Bcaps), turns the block on and answers one interrupt per
authentication. Design: `design:hdcp` (docs/design_notes.md). Key handling: the board's key data is read at
run time from the board's own flash area; its place is a board fact (`hw/boards/pcb800869.conf`, `keys of the board`), never a
value of it is stored, logged, peeked, packed into an image or written to any file.

The public HDCP specification, revision 1.4 (Digital Content Protection LLC, 2009) is the reference for the
protocol facts.

## The receiver block

| key | fact |
|---|---|
| H1 | The HDCP port (index P02.C3, data P02.C4) holds the receiver side of the HDCP DDC register map at the offsets of the standard: Bksv 0x00-0x04, Ri' 0x08-0x09, Pj 0x0A, Aksv 0x10-0x14, Ainfo 0x15, An 0x18-0x1F, Bcaps 0x40, Bstatus 0x41-0x42, KSV FIFO 0x43; plus chip ports 0xC0 (frame counter, bits 6:0), 0xC1 (authentication status), 0xC2 (slave address, reset 0x3A = 8-bit 0x74) |
| H2 | The source writes Aksv / Ainfo / An over the DDC (read-only for the MCU); the MCU writes Bksv and Bcaps. Bcaps resets to 0xD1 (REPEATER = 1, 400 kHz bit set): a receiver must write it before it offers HDCP |
| H3 | Bcaps of a plain HDMI receiver: 0x81 = HDMI_RESERVED (bit 7) + FAST_REAUTHENTICATION (bit 0); REPEATER (bit 6), READY (bit 5) and the 400 kHz bit (bit 4) = 0. 0x83 adds the 1.1 features (bit 1). The reference build answers 0x83 on the bench board; Silma offers 0x81, so no source asks for the options of 1.1 |
| H4 | Port 0xC1 status bits: 7 = Bksv accepted by the source (authentication started), 6 = Km and R0 computed, 5 = the source admitted Ri (authentication done), 4 = re-authentication request (RW), 2 = encryption enable error, 1 = no CTL3 signalling. On the bench bits 6 and 5 read 1 as soon as R0' was read over the DDC, before any source judged it: bit 5 is no proof of a finished authentication |
| H5 | Encryption runs when the frame counter of port 0xC0 advances: the reference build reads it twice, two frames apart, and calls HDCP active when the two differ |
| H6 | The key memory is filled through the device-key download port P02.C1: 320 bytes, written one by one to the same address (no auto increment), with P02.C0 dkapde = 1. Layout: 40 keys of 56 bits, 8 bytes per key with 7 key bits each (bit 7 = 0), key 0 first. The port does not take such a stream as it is: plain test keys and a load of zeros do not give the R0 of the standard ("Form test"), so a block must come from the vendor's key tool. The firmware copies the bytes unchanged from flash to the port |
| H7 | Key load order of the reference build: P02.C4[40] bit 6 (REPEATER) = 0; P02.AE bits 1:0 = 01 (key ready 0, authentication mode 1); P02.A9 bit 4 = 0 (manual key memory access); P0B.00 bit 0 = 1 (HDMI path); P02.C0 bits 7, 1, 0 = 1 (advanced cipher, download port, enable); P02.C2 bits 7, 6 = 1 (key memory and HDCP clock gating select); P02.AC bit 4 = 0 (Km clock = MCU clock); 320 bytes to P02.C1; Bksv bytes 0-4 to ports 0x00-0x04; P02.C0 bit 1 = 0 then bit 7 = 1; P02.A9 bit 4 = 1 (automatic key memory access); P02.A9 = Aksv flag cleared (bit 7 written 1, the other flags 0); P02.AA bit 4 = 1 (Aksv interrupt); EX0 = 1 |
| H8 | The Aksv interrupt: P02.A9 bit 7 (W1C) is set when the source writes Aksv; with P02.AA bit 4 = 1 it raises INT0. The reference handler clears the flag (bit 7 written 1, bits 6, 5, 2 written 0) and sets P02.AE bit 1 (key ready); the hardware then computes Km, Ks, M0 and R0 |
| H9 | Key ready P02.AE bit 1 is cleared again when the input is lost or the port changes, so the next Aksv starts a fresh computation |
| H10 | The MCU computes nothing of the protocol: Km (sum of the device keys picked by the source's KSV), Ks / M0 / R0 (hdcpBlockCipher over Km and REPEATER, An), Ri (every frame, read by the source every 128 frames) and the pixel decryption are hardware |
| H11 | The HDCP slave answers on the DDC channel chosen by P02.C2 ddcsel: 00 = DDC1, the HDMI connector's DDC on PCB800869 (reset value, never written) |
| H12 | A valid KSV has exactly 20 ones and 20 zeros in its 40 bits; a source refuses any other Bksv |
| H13 | The flash read port reads any flash byte without banking: FF78-FF7A = 24-bit address (high, middle, low), FF7B = data (each read returns the next byte with FF7C bit 1 = 1), FF7C bit 0 = port enable. The reference build's flash-located key path reads the key block this way (port on with bits 1, 0 = 1, address, n data reads, bit 0 = 0) |
| H14 | The key block is 325 bytes: Bksv (5 bytes, byte 0 = KSV bits 7:0, the order the source reads them) then the 320 bytes of the download port |
| H15 | The reference build reads its key block from code space (a constant table of bank 5): Bksv at flash 0x5FBD8, the 320 port bytes at 0x5FBDD, inside the board's protected sector 0x5F000. An earlier reference build (b12) placed the same table at 0x5FBEA: the place is a property of the build that wrote the sector, not of the chip. The firmware the board came with has the block among the constants of bank 2, at 0x25A59, and code at 0x5F000 (`spec/update/keys.md` KM.PCBLOCK). Firmware for other boards may have a second block for the DisplayPort output, or the keys of the unit in a sector of their own that comes first (KM.PCPORT, KM.PCFIRST) |

## What Silma does (M5a)

| key | rule |
|---|---|
| S1 | The sector of the keys comes from the board's file (`keys of the board`), the block's offset and lengths from `block.tsv`; `tools/gen_flash.py` makes `build/board/pcb800869/hdcp_cfg.h` from them and refuses a block that does not lie inside that sector |
| S2 | The Bksv is checked first (20 ones, H12) by counting bits while the bytes stream past; no byte is kept. A KSV that fails leaves HDCP off ("not available") and the receiver unchanged |
| S3 | The 320 port bytes and the 5 Bksv bytes go straight from the flash port to the receiver ports, one register read and one register write per byte; no buffer, no XDATA variable, no log, no debug reply ever holds one |
| S4 | Silma reports only: available / not available, the port 0xC1 status bits, whether the frame counter advances, and counts (Aksv interrupts, loads). Never Bksv, Aksv, An, Ri or key bytes |
| S5 | The HDCP loader only reads the flash port (address and enable writes, data reads); no flash command register is written outside the M3 flash engine (ip/flash: the settings sectors only, spec/flash/README.md FL.ALLOW, which also keeps its reads out of the key sector), the key sector is never erased or programmed (never-write R1.FLASH; pack.py and the sector list refuse the `hdcp_key` range; gate_hdcpguard K1) |

## Form test (LAB builds)

OF-HDCP-FMT was settled with the public test keys of the standard (Appendix A), never with a board's or an
owner's keys. The bench host is the source: R0' depends only on the 40 keys, the Aksv, An and the REPEATER bit, so no
video and no KSV write is needed. The pokes are the rows PO.HDCP.* of `edp/debug_poke_allow_lab.tsv` (rule
M1B.LAB.HDCP); An, Aksv and R0' go over the HDCP slave 0x74 on the DDC.

1. Read Bcaps (port 0x40): bit 6 = REPEATER, which goes into the expected R0.
2. Load, in the order of H7: P02.AE = 01, P02.A9 = 00, P02.C0 = 83, P02.C2 = C8, the 320 bytes of a test receiver to
   P02.C1, P02.C0 = 81, P02.A9 = 90.
3. Authenticate: P02.AE = 01, write An (port 0x18), then Aksv (port 0x10); P02.A9 = 90 and P02.AE = 03 (the firmware's
   Aksv answer writes the same two bytes); after at least 100 ms read R0' (port 0x08, low byte first).
4. Compare with the R0 of the standard. Every reading of the stream gives its own R0 (order of the 7-bit fields, plain
   bytes, order of the KSV bits), so one load tests them all. Compare also with An, R0' and REPEATER taken the other
   way round. A load of zeros is the second check: Km = 0 when the port changes nothing, and with an An of equal bytes
   (all 00, all FF) no byte or bit order is left that could hide it.

A form is proven when the same reading gives the right R0 for all four pairs of the two test transmitters and the two
test receivers. The board's own keys are back after the next receiver init. A host must not log an R0' that it can not
name: before the first good load the key memory holds the board's keys.

Result: no reading fits, not even the load of zeros with an An of equal bytes. An and Aksv
read back as written, every load gives its own R0' and gives the same one again after other loads. So the bytes reach
the key memory, but not as they were written: the port changes them, as its register description says. A standard key set (KSV and 40 keys of 56 bits) can
not be loaded without the vendor's key tool; a block that tool made is copied as before.

## R0' against the reference build

The board's own key block can not be checked against the standard without a transmitter's keys, but against the reference
build it can: same board, same block, same An and Aksv must give the same R0'. The bench host plays the source as in the
form test, without a poke: the firmware loaded the block and answers the Aksv interrupt itself. Eight pairs of An and
Aksv, among them four made-up KSVs of 20 ones that use each of the 40 keys. The host keeps no R0': it compares keyed
hashes whose key never leaves its memory.

Result: every pair gives the same R0' on Silma and on the reference build, also after source
losses in power saving and after a restart, with the HDCP 2.2 group off. Not covered: the source's own judgement, the
link checks (Ri) and the decryption; they need a real source (OF-HDCP-RI).
