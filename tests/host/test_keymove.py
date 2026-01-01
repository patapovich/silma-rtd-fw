#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_keymove.py SDCC_BIN   (make host-test)

The key move tool (spec/update/keys.md), built with `make keymove` into a folder of its own (KM_B) on the target
compiler, both directions, and the two that move the key block of the firmware a board came with (keymove-block, KM.BLOCK):
  * the links succeed and tools/ldr_pack.py writes two 64 KB bank 0 files: boot marker 55 AA at 0x7000, the hand-over
    bytes at 0x0078, the progress sector P (0x0F000) erased (KM.REC: path B writes it erased), the code below the
    marker sector; the two files differ (one direction each)
  * the link is the tool alone: its ldr_main, the bank 0 flash primitives, no lib/upd (no installer, no key guard,
    no upd_fl_key_byte), no banked call, internal RAM data within the loader's small budget
  * the write window opens the whole part (P lies in bank 0; the loader's own window keeps bank 0 protected)
  * KM.CHIP on the compiler's output: in the byte functions (km_ksv_ones, km_same, km_move1) the byte variable never
    touches its memory home (SDCC keeps it in a register: no `mov dptr,#_km_<function>_v_...`), every XDATA write
    goes to a register or to the counters km_i / km_k / km_ones and the function's arguments, and no function call
    falls between reading a byte from the port and its last use
"""
import os, re, shutil, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BANK = 0x10000
MARKER_AT = 0x7000
HAND_AT = 0x0078
HAND = bytes([0xF0] + [0x00] * 7)       # MOVX @DPTR,A + 7 x NOP (UP.B.HAND)
P = 0xF000                              # keys.md KM.ALLOW: the progress sector, bank 0 offset
DATA_MAX = 16                           # as test_loader.py: DSEG of a bank 0 link
WINDOW_SR1 = ['00', 'fc']               # keys.md KM.ALLOW: open for P in bank 0, closed = the whole part locked
BYTE_FNS = ('km_ksv_ones', 'km_same', 'km_move1')
COUNTERS = ('_km_i', '_km_k', '_km_ones')          # offsets and the public KSV count
fails = 0


def check(cond, msg):
    global fails
    print('%s %s' % ('ok  ' if cond else 'FAIL', msg))
    if not cond:
        fails += 1


def build(sdcc_bin, tmp, block='0x25A59'):
    env = dict(os.environ)
    for k in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL'):
        env.pop(k, None)
    km = os.path.join(tmp, 'km' + block)
    r = subprocess.run(['make', '-s', '--no-print-directory', '-C', ROOT, 'keymove', 'keymove-block', 'KM_B=' + km, 'KM_BLOCK=' + block,
                        'KM_PLACE=0x5F000', 'SDCC_BIN=' + sdcc_bin], capture_output=True, text=True, env=env)
    return r.returncode, km, r.stdout + r.stderr


def fn_body(asm, name):
    """the instruction lines of static function @name in an SDCC .asm listing"""
    m = re.search(r'^_%s:\n(.*?)(?=^;-+\n;Allocation info|\Z)' % name, asm, re.M | re.S)
    if not m:
        return None
    return [ln for ln in m.group(1).splitlines() if ln.startswith('\t')]


def chip_rule(asm, name, d):
    body = fn_body(asm, name)
    check(body is not None, '%s: %s in the listing' % (d, name))
    if body is None:
        return
    home = [ln for ln in body if re.search(r'#_%s_v_\d+_\d+' % name, ln)]
    check(not home, '%s: %s keeps the byte in a register (%d accesses of its memory home)' % (d, name, len(home)))
    # every XDATA write goes to a register (0xFxxx) or to the counters and the function's own arguments
    at, bad = None, []
    for ln in body:
        m = re.match(r'\tmov\tdptr,#(\S+)$', ln)
        if m:
            at = m.group(1)
        elif ln.startswith('\tmovx\t@dptr,a') and at is not None:
            ok = re.match(r'0x[fF][0-9a-fA-F]{3}$', at) or at in COUNTERS or \
                (at.startswith('_%s_' % name) and '_v_' not in at)
            if not ok:
                bad.append(at)
    check(not bad, '%s: %s writes XDATA only to registers, counters, arguments %s' % (d, name, sorted(set(bad))))
    # every port data read (FF7B) to the last use of the byte: no lcall in between; the byte functions read the port
    # and either compare, program or count before any call (km_move1 calls the busy wait after the program only)
    rd = [i for i, ln in enumerate(body) if 'movx\ta,@dptr' in ln]
    calls = [i for i, ln in enumerate(body) if '\tlcall\t' in ln or '\tacall\t' in ln]
    if name == 'km_move1':
        wr = [i for i, ln in enumerate(body) if re.match(r'\tmov\ta,r[0-7]$', ln)]
        last = max(wr) if wr else len(body)
        check(all(c > last for c in calls), '%s: km_move1 calls nothing before the byte is programmed' % d)
    else:
        check(not calls, '%s: %s calls nothing (%d calls)' % (d, name, len(calls)))
    check(bool(rd), '%s: %s reads the port' % (d, name))


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    tmp = tempfile.mkdtemp(prefix='test_keymove_')
    try:
        rc, km, log = build(sys.argv[1], tmp)
        check(rc == 0, 'make keymove links (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-400:]))
        if rc != 0:
            return
        asm = open(os.path.join(km, 'loader', 'ldr_flport.asm')).read()
        sr1 = re.findall(r'^\tmov\tdpl, ?#0x([0-9a-f]{2})\n\t[la]call\t_fl_wrsr$', asm, re.M)
        check(sr1 == WINDOW_SR1, 'write window opens / closes with SR1 %s, want %s' % (sr1, WINDOW_SR1))
        imgs = {}
        for d in ('up', 'down', 'in', 'out'):
            img = open(os.path.join(km, 'km-%s.bin' % d), 'rb').read()
            imgs[d] = img
            check(len(img) == BANK, '%s: one 64 KB bank (%d)' % (d, len(img)))
            check(img[MARKER_AT:MARKER_AT + 2] == b'\x55\xAA', '%s: boot marker 55 AA at 0x7000' % d)
            check(img[MARKER_AT + 2:MARKER_AT + 0x1000] == b'\xff' * (0x1000 - 2), '%s: marker sector erased' % d)
            check(img[P:] == b'\xff' * (BANK - P), '%s: the progress sector 0x0F000 erased' % d)
            check(img[HAND_AT:HAND_AT + len(HAND)] == HAND, '%s: hand-over bytes at 0x0078' % d)
            mp = open(os.path.join(km, 'km-%s.map' % d)).read()
            for sym in ('_ldr_main', '_ldr_fl_ready', '_ldr_fl_close', '_crc32_buf'):
                check(re.search(r'\b%s\b' % sym, mp) is not None, '%s: link holds %s' % (d, sym))
            for sym in ('_upd_boot', '_upd_keys_guard', '_upd_fl_key_byte', '_upd_fl_read', '_upd_install'):
                check(re.search(r'\b%s\b' % sym, mp) is None, '%s: no %s in the tool' % (d, sym))
            check('__sdcc_banked_call' not in mp, '%s: no banked call' % d)
            for seg in ('DSEG', 'ISEG', 'BSEG', 'OSEG'):
                m = re.search(r'^%s\s+\S+\s+([0-9A-F]+)\s*=\s*(\d+)\.\s*bytes' % seg, mp, re.M)
                n = int(m.group(2)) if m else 0
                check(n <= DATA_MAX, '%s: %s %d B <= %d' % (d, seg, n, DATA_MAX))
            asm = open(os.path.join(km, d, 'km_main.asm')).read()
            for fn in BYTE_FNS:
                chip_rule(asm, fn, d)
            code = max(a for a in range(MARKER_AT) if img[a] != 0xFF)
            print('     %s: code up to 0x%04X' % (d, code))
            erases = re.findall(r'^\t[la](?:call|jmp)\t_ldr_fl_erase$', asm, re.M)
            check(len(erases) == {'up': 2, 'down': 2, 'in': 1, 'out': 0}[d], '%s: %d erases in the code (KM.ALLOW)' % (d, len(erases)))
        check(len(set(imgs.values())) == 4, 'the four directions are four images')
        # KM.BLOCK: a block in bank 0 stays in its sector beside the tool, and one at the start of a bank has the base of its offsets below it
        for block in ('0x02381', '0xF0000'):
            rc, km, log = build(sys.argv[1], tmp, block)
            check(rc == 0, 'block at %s links: %s' % (block, log[-400:] if rc else 'ok'))
            for d in ('in', 'out') if rc == 0 else ():
                img = open(os.path.join(km, 'km-%s.bin' % d), 'rb').read()
                check(img[0x2000:MARKER_AT] == b'\xff' * (MARKER_AT - 0x2000), 'block at %s, %s: the tool leaves 0x2000 to 0x6FFF free' % (block, d))
        check(build(sys.argv[1], tmp, '0x01F00')[0] != 0, 'a block under the code of the tool does not build')
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    main()
    print('%s: test_keymove (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)
