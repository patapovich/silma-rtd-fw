#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""ucsim runs of a linked image, with its code and data banks 1..N (docs/banking.md) when the image has them.

ucsim loads an Intel HEX record above 0xFFFF into the 64 KB program space modulo 64 KB, so the bank N bytes of a
banked image would overwrite bank 0. run() therefore splits the linked image: bank 0 is loaded as the program, every
bank N >= 1 (with the common area 0x0000-0x6FFF copied from bank 0, as tools/pack.py does) into a memory chip of its
own, and a ucsim banker maps one of them by the low bits of MCU.FFFF.PBANK_SWITCH in XDATA, over the whole 64 KB
(spec/image.md BK1, BK5). Flash address N * 0x10000 + a is address a of bank N.
"""
import os, subprocess, tempfile

BANK = 0x10000
COMMON_END = 0x6FFF     # Makefile MAIN_END: the common area, the same bytes in both banks (BK5)
PBANK_SWITCH = 0xFFFF   # MCU.FFFF.PBANK_SWITCH; reset value 0 = bank 0 (BK1)
# per bank N >= 1: the chip and its loader address space
BANK_CHIP = ('memory create chip bank%(n)d_chip 0x10000 8\n'
             'memory create addressspace bank%(n)d 0 0x10000\n'
             'memory create addressdecoder bank%(n)d 0 0xffff bank%(n)d_chip 0\n'
             'file "%(path)s@bank%(n)d"\n')
# the banker on the program space (mask = the low bits of PBANK_SWITCH that hold the bank number) and bank 0
BANKER = ('set memory xram 0x%(sw)04x 0x00\n'
          'memory create banker xram 0x%(sw)04x 0x%(mask)02x rom 0 0xffff\n'
          'memory create bank rom 0 0 rom_chip 0\n')
BANK_MAP = 'memory create bank rom 0 %(n)d bank%(n)d_chip 0\n'


def read_ihx(path):
    """the bytes of an Intel HEX file: address -> value (extended segment and linear address records followed)"""
    mem, base = {}, 0
    for ln in open(path):
        if not ln.startswith(':'):
            continue
        rec = bytes.fromhex(ln[1:].strip())
        n, addr, kind, data = rec[0], rec[1] << 8 | rec[2], rec[3], rec[4:-1]
        if kind == 0:
            mem.update((base + addr + k, data[k]) for k in range(n))
        elif kind in (2, 4):
            base = int.from_bytes(data, 'big') << (4 if kind == 2 else 16)
    return mem


def write_ihx(path, mem):
    with open(path, 'w') as fh:
        for row in sorted({a & ~0xF for a in mem}):
            run = []
            for a in range(row, row + 17):
                if a < row + 16 and a in mem:
                    run.append(a)
                elif run:
                    rec = bytes([len(run), run[0] >> 8, run[0] & 0xFF, 0]) + bytes(mem[x] for x in run)
                    fh.write(':%s%02X\n' % (rec.hex().upper(), -sum(rec) & 0xFF))
                    run = []
        fh.write(':00000001FF\n')


def split_banks(mem, tmp):
    """write bank0.ihx .. bankN.ihx of a banked image into tmp; the ucsim commands that load and map banks 1..N"""
    banks = sorted({a // BANK for a in mem} - {0})
    bank0 = {a: v for a, v in mem.items() if a < BANK}
    write_ihx(os.path.join(tmp, 'bank0.ihx'), bank0)
    common = {a: v for a, v in bank0.items() if a <= COMMON_END}
    mask = 1
    while mask < banks[-1]:
        mask = mask << 1 | 1
    out = ''
    for n in banks:
        bank = dict(common)
        bank.update((a - n * BANK, v) for a, v in mem.items() if a // BANK == n)
        path = os.path.join(tmp, 'bank%d.ihx' % n)
        write_ihx(path, bank)
        out += BANK_CHIP % {'n': n, 'path': path}
    out += BANKER % {'sw': PBANK_SWITCH, 'mask': mask}
    return out + ''.join(BANK_MAP % {'n': n} for n in banks)


def run(ucsim, ihx, cmds, xtal='14.318M', timeout=900):
    """the output of ucsim (CPU type DS320) on the image with these commands.

    The commands come from a file, not a pipe: ucsim then echoes them all first and the dumps come out in order, one
    per line (with a pipe the echo of later commands can land inside dump lines)."""
    with tempfile.TemporaryDirectory() as tmp:
        mem = read_ihx(ihx)
        if max(mem) >= BANK:
            cmds = split_banks(mem, tmp) + cmds
            ihx = os.path.join(tmp, 'bank0.ihx')
        path = os.path.join(tmp, 'run.cmd')
        with open(path, 'w') as fh:
            fh.write(cmds)
        with open(path) as cin:
            r = subprocess.run([ucsim, '-t', 'DS320', '-X', xtal, '-q', ihx], stdin=cin, capture_output=True,
                               text=True, timeout=timeout)
    return r.stdout
