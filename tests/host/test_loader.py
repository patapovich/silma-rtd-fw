#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_loader.py SDCC_BIN   (make host-test)

The loader bank of layout L1b (spec/update/boot.md, layout.md UP.L1B.*), built with `make loader` into a folder of
its own (LDR_B) on the target compiler, and its packer tools/ldr_pack.py:
  * the link succeeds (every platform primitive of lib/upd, upd_fl_key_byte() included, is the loader's own) and
    tools/ldr_pack.py writes a 64 KB bank 0: the boot marker 55 AA at 0x7000, the rest of the marker sector and
    0xFE00-0xFFFF erased, the hand-over bytes at 0x0078 (UP.B.HAND), the code below the marker sector
  * no banked call and no banked-call trampoline in the link (the loader has no code banking), internal RAM data
    within the loader's small budget (no spill growth of lib/upd: 0 B of the core)
  * UP.L.BP: the write window opens with the status that protects bank 0 alone (24h, the loader_unlock_sr1 of the board
    table), and ldr_main() opens and closes it after the PLL clock and before upd_boot()
  * ldr_pack.py refuses (nothing written) a byte linked in the marker sector, a byte at 0xFE00+, other hand-over
    bytes, a record type of a banked link, and a bad checksum
"""
import os, re, shutil, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PACK = os.path.join(ROOT, 'tools', 'ldr_pack.py')
BANK = 0x10000
MARKER_AT = 0x7000
HAND_AT = 0x0078
HAND = bytes([0xF0] + [0x00] * 7)       # MOVX @DPTR,A + 7 x NOP (UP.B.HAND)
TOP_FREE = 0xFE00
DATA_MAX = 16                           # DSEG of the loader link (11 B today: register bank 0 and spills; core 0)
WINDOW_SR1 = ['24', 'fc']               # open = bank 0 alone protected, closed = the whole part
MAIN_CALLS = ['ldr_fl_init', 'clock_pll', 'flash_lock', 'upd_boot', 'ldr_fl_close', 'clock_xtal']
LOCK_CALLS = ['ldr_fl_ready', 'ldr_fl_close']
fails = 0


def check(cond, msg):
    global fails
    print('%s %s' % ('ok  ' if cond else 'FAIL', msg))
    if not cond:
        fails += 1


def ihx_line(addr, kind, data):
    raw = bytes([len(data), addr >> 8, addr & 0xFF, kind]) + data
    return ':' + (raw + bytes([(-sum(raw)) & 0xFF])).hex().upper() + '\n'


def ihx(path, chunks, extra=''):
    with open(path, 'w') as f:
        for addr, data in chunks:
            for i in range(0, len(data), 16):
                f.write(ihx_line(addr + i, 0, data[i:i + 16]))
        f.write(extra)
        f.write(':00000001FF\n')


def pack(tmp, chunks, extra=''):
    src, out = os.path.join(tmp, 't.ihx'), os.path.join(tmp, 't.bin')
    if os.path.exists(out):
        os.unlink(out)
    ihx(src, chunks, extra)
    r = subprocess.run([sys.executable, PACK, src, out], capture_output=True, text=True)
    return r.returncode, os.path.exists(out), r.stdout + r.stderr


def build(sdcc_bin, tmp):
    env = dict(os.environ)
    for k in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL'):
        env.pop(k, None)
    ldr = os.path.join(tmp, 'ldr')
    r = subprocess.run(['make', '-s', '--no-print-directory', '-C', ROOT, 'loader', 'LDR_B=' + ldr,
                        'SDCC_BIN=' + sdcc_bin], capture_output=True, text=True, env=env)
    return r.returncode, ldr, r.stdout + r.stderr


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    tmp = tempfile.mkdtemp(prefix='test_loader_')
    try:
        rc, ldr, log = build(sys.argv[1], tmp)
        check(rc == 0, 'make loader links (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-400:]))
        if rc != 0:
            return
        img = open(os.path.join(ldr, 'loader.bin'), 'rb').read()
        check(len(img) == BANK, 'loader.bin is one 64 KB bank (%d)' % len(img))
        check(img[MARKER_AT:MARKER_AT + 2] == b'\x55\xAA', 'boot marker 55 AA at 0x7000')
        check(img[MARKER_AT + 2:MARKER_AT + 0x1000] == b'\xff' * (0x1000 - 2), 'rest of the marker sector erased')
        check(img[TOP_FREE:] == b'\xff' * (BANK - TOP_FREE), '0xFE00-0xFFFF erased')
        check(img[HAND_AT:HAND_AT + len(HAND)] == HAND, 'hand-over bytes at 0x0078 (UP.B.HAND)')
        mp = open(os.path.join(ldr, 'loader.map')).read()
        for sym in ('_upd_fl_key_byte', '_upd_keys_guard', '_upd_fl_read', '_upd_fl_erase', '_upd_fl_prog',
                    '_upd_boot', '_ldr_main'):
            check(re.search(r'\b%s\b' % sym, mp) is not None, 'link holds %s' % sym)
        check('__sdcc_banked_call' not in mp and '__sdcc_banked_ret' not in mp, 'no banked call in the loader')
        m = re.search(r'^DSEG\s+\S+\s+([0-9A-F]+)\s*=\s*(\d+)\.\s*bytes', mp, re.M)
        dseg = int(m.group(2)) if m else -1
        check(0 <= dseg <= DATA_MAX, 'internal RAM data (DSEG) %d B <= %d' % (dseg, DATA_MAX))
        for seg in ('ISEG', 'BSEG', 'OSEG'):
            m = re.search(r'^%s\s+\S+\s+([0-9A-F]+)\s*=\s*(\d+)\.\s*bytes' % seg, mp, re.M)
            n = int(m.group(2)) if m else 0
            check(n <= DATA_MAX, '%s %d B <= %d' % (seg, n, DATA_MAX))
        # UP.L.BP on the compiler's output: the window's status, and the order of the calls of ldr_main()
        asm = open(os.path.join(ldr, 'loader', 'ldr_flport.asm')).read()
        sr1 = re.findall(r'^\tmov\tdpl, ?#0x([0-9a-f]{2})\n\t[la]call\t_fl_wrsr$', asm, re.M)
        check(sr1 == WINDOW_SR1, 'write window opens / closes with SR1 %s, want %s' % (sr1, WINDOW_SR1))
        asm = open(os.path.join(ldr, 'loader', 'ldr_main.asm')).read()
        for fn, want in (('ldr_main', MAIN_CALLS), ('flash_lock', LOCK_CALLS)):
            m = re.search(r'^_%s:\n(.*?)(?=^;-+\n;Allocation info|\Z)' % fn, asm, re.M | re.S)
            got = re.findall(r'^\t(?:[la]call|ljmp)\t_(\w+)$', m.group(1), re.M) if m else []
            check(got[:len(want)] == want, '%s calls %s' % (fn, ', '.join(got)))
        code = max(a for a in range(MARKER_AT) if img[a] != 0xFF)
        print('     loader code up to 0x%04X (%d B below the marker sector free)' % (code, MARKER_AT - 1 - code))

        # ldr_pack.py refusals on made-up links
        body = (0x0090, bytes(range(1, 64)))
        hand = (HAND_AT, HAND)
        rc, out, log = pack(tmp, [(0, b'\x02\x00\x90'), hand, body])
        check(rc == 0 and out, 'ldr_pack: a plain link packs (%s)' % log.strip()[-80:])
        for what, chunks, extra in (
                ('a byte in the marker sector', [hand, body, (0x7800, b'\x00')], ''),
                ('a byte at 0xFE00+', [hand, body, (0xFF00, b'\x00')], ''),
                ('other hand-over bytes', [(HAND_AT, bytes([0xF0] + [0x00] * 6 + [0x22])), body], ''),
                ('no hand-over routine', [body], ''),
                ('a banked link (record type 4)', [hand, body], ihx_line(0, 4, b'\x00\x01')),
                ('a bad checksum', [hand, body], ':0100A00012FF\n')):
            rc, out, log = pack(tmp, chunks, extra)
            check(rc != 0 and not out, 'ldr_pack refuses %s (rc %d, out %s)' % (what, rc, out))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    main()
    print('%s: test_loader (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)
