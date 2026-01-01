#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of the keys of a board on the way of ./silma install and restore (tools/silmalib/keymove.py, device.py; spec/update/keys.md
KM.PC*): the made-up device of test_device_cmds.py with a model of the tool that moves them, written from the table of keys.md. All keys here
are made up. KEY_CUTS=N: a wide run with other cuts of the power for every N."""
import functools
import multiprocessing
import os
import random
import shutil
import sys
import zlib

import test_device_cmds as T
from silmalib import copies as K
from silmalib import keymove as M
from test_device_cmds import (BANK0, BOARD, CHIP, CODE, Cable, FACTORY, HOME, IMAGE, KEYS, KEY_BLOCK, KEY_BYTES, KSV, LOADER, NEW_ID, NEW_KEYS, SECTOR,
                              TMP, check, content, do, image, key_sector, recorded)

T.C.F.crc8 = functools.lru_cache(maxsize=4096)(T.C.F.crc8)         # the same sectors over and over: half of the time of this test
TOOLS = {d: b'\x02' + content(seed, [0], False)[1:0x10000] for d, seed in (('up', 8), ('down', 9))}         # and ('in' / 'out', block, place)
BLOCK = KEY_BYTES[KEY_BLOCK]
OTHER = bytes([0x3C, 0xC3, 0x0F, 0xF0, 0x99]) + bytes(b & 0x7F for b in random.Random(77).randbytes(len(BLOCK) - 5))
ALONE = b'\xff' * KEY_BLOCK.start + BLOCK + b'\xff' * (SECTOR - KEY_BLOCK.stop)


def lcall(at):
    return bytes([0x12, at >> 8 & 255, at & 255])


def board_firmware(at, more=(), first=None, port=0x02C1):
    """the firmware a board came with: the key block among its constants at AT, code at the key place of Silma whose bytes there have the 20
    ones of a KSV by chance. Two routines read the block, a third one calls them and gives the keys to PORT. MORE: [(address, port, block)] of
    other sets; FIRST: a flash bank the two routines ask before they take the block"""
    out = bytearray(FACTORY)
    code = bytearray(random.Random(at).randbytes(SECTOR))
    code[KSV] = KEY_BYTES[KSV]
    out[KEYS:KEYS + SECTOR] = code
    for n, (a, to_port, data) in enumerate(((at, port, BLOCK), *more)):
        out[a:a + len(BLOCK)] = data
        ksv, keys, to = a & 0xFFFF, a + 5 & 0xFFFF, (a & ~0xFFFF) + 0x1000 + 0x100 * n
        ask = lcall(to + 0xB0) + b'\x50\x01\x22' if first else b''              # MOV R7,#bank before the read; no carry = not there
        for off, text in ((0x00, ask + bytes([0x74, ksv & 255, 0x2F, 0xF9, 0xE4, 0x34, ksv >> 8, 0xFA, 0x7B, 0xFF, 0x22])),
                          (0x40, ask + bytes([0x24, keys & 255, 0xF9, 0x74, keys >> 8, 0x3C, 0xFA, 0x7B, 0xFF, 0x22])),
                          (0x80, lcall(to) + lcall(to + 0x40) + (bytes([0x7F, to_port & 255, 0x7E, to_port >> 8]) if to_port else b'') + lcall(to + 0xA0) + b'\x22'),
                          (0xA0, b'\xAD\x07\x22'), (0xB0, bytes([0x7F, first or 0]) + lcall(to + 0xC0) + b'\x22'), (0xC0, b'\x90\xFF\x78\xEF\xF0\x22')):
            out[to + off:to + off + len(text)] = text
    return bytes(out)


class Keeper(Cable):
    """the device when the tool is in its bank 0. tool_cut: the power goes at this operation of the tool; tool_fault: what is wrong with it"""
    steps, tool_cut, tool_ops, tool_fault = None, None, 0, None

    def reset(self):
        Cable.reset(self)
        tool = [d for d, code in TOOLS.items() if self.flash[:0x1000] + self.flash[0x7000:0x8000] == code[:0x1000] + code[0x7000:0x8000]]
        self.steps = (self.tool_run(tool[0] == 'up') if isinstance(tool[0], str) else self.tool_block(*tool[0])) if tool and (
            self.tool_fault != 'silent') else None
        if tool:                                    # it sets no pin
            self.page_regs = {k: 0 if k >> 8 == 0x10 else v for k, v in self.page_regs.items()}

    def sleep(self, s):
        Cable.sleep(self, s)
        if s > 1:
            self.tool_go()

    def tool_step(self, at, data=None):
        """one flash operation of the tool: an erase, or a program of DATA. The power goes at operation number tool_cut, which stays half done"""
        self.tool_ops += 1
        torn = self.tool_ops == self.tool_cut
        if data is None:
            self.flash[at:at + SECTOR] = b'\xff' * SECTOR if not torn else self.flash[at:at + 0x800] + b'\xff' * 0x800
        else:
            data = data[:len(data) // 2] if torn else data
            self.flash[at:at + len(data)] = bytes(a & b for a, b in zip(self.flash[at:at + len(data)], data))
        if torn:
            self.cut()

    def tool_record(self, kind, way):
        r = bytes([kind, way, 0, 1]) + b'\xff' * 7
        at = next(a for a in range(0xF000, 0x10000, 16) if self.flash[a:a + 16] == b'\xff' * 16)
        yield at, r + zlib.crc32(r).to_bytes(4, 'big')
        yield at + 15, b'\x00'

    def tool_run(self, up):
        src, dst, way = (KEYS, NEW_KEYS, 0x55) if up else (NEW_KEYS, KEYS, 0x44)

        def ok(at):
            return sum(bin(b).count('1') for b in self.flash[at:at + SECTOR][KSV]) == 20

        def equal():
            return self.flash[src:src + SECTOR] == self.flash[dst:dst + SECTOR]
        last = [r[0] for r in (self.flash[a:a + 16] for a in range(0xF000, 0x10000, 16)) if r[15] == 0 and r[1] == way and r[0] in (1, 2)]
        if last and last[-1] == 2 and ok(dst):
            return
        if not (last and ok(dst) and (not ok(src) or equal())):
            if not ok(src):
                yield from self.tool_record(3 if ok(dst) else 5, way)
                return
            if not (ok(dst) and equal()):
                if ok(dst) and up:
                    yield from self.tool_record(6, way)
                    return
                yield dst, None
                whole = bytes(self.flash[src:src + SECTOR])
                yield dst, whole[:KSV.start]
                yield dst + KSV.stop, whole[KSV.stop:]
                yield dst + KSV.start, whole[KSV]
                if self.tool_fault == 'copy':
                    yield dst, None
                    yield from self.tool_record(4, way)
                    return
            yield from self.tool_record(1, way)
        yield src, None
        yield from self.tool_record(2, way)

    def tool_block(self, way, block, place):
        """KM.BLOCK: the block alone, its source is never written"""
        src, dst = (block, place + KEY_BLOCK.start) if way == 'in' else (place + KEY_BLOCK.start, block)
        kind, n = 0x49 if way == 'in' else 0x4F, len(BLOCK)

        def ok(at):
            return sum(bin(b).count('1') for b in self.flash[at:at + 5]) == 20
        last = [r[0] for r in (self.flash[a:a + 16] for a in range(0xF000, 0x10000, 16)) if r[15] == 0 and r[1] == kind and r[0] == 2]
        if not ok(src):
            yield from self.tool_record(5, kind)
            return
        if not ok(dst) or self.flash[src:src + n] != self.flash[dst:dst + n]:
            if way == 'in' and ok(dst) and place == NEW_KEYS:
                yield from self.tool_record(6, kind)
                return
            if way == 'in':
                yield place, None
            whole = bytes(self.flash[src:src + n])
            yield dst + 5, whole[5:]
            yield dst, whole[:5]
            if self.flash[src:src + n] != self.flash[dst:dst + n] or self.tool_fault == 'copy':
                yield from self.tool_record(4, kind)
                return
        if not last:
            yield from self.tool_record(2, kind)

    def tool_go(self):
        """as far as it comes until the MCU is stopped: every sleep of the computer is long enough for one more operation or for all"""
        if self.steps and self.power and not self.halted:
            for step in self.steps:
                self.tool_step(*step)
                if not self.power or self.tool_fault == 'slow':
                    return


def mover(board, *ends):
    """the folder of the tools, as make leaves it; ENDS: the block and the place, for the tools that move a block"""
    folder = os.path.join(TMP, '-'.join(['keymove', board] + ['%05X' % a for a in ends]))
    os.makedirs(folder, exist_ok=True)
    for n, d in enumerate(('in', 'out') if ends else ('up', 'down')):
        if ends:
            TOOLS[(d, *ends)] = b'\x02' + content(sum(ends) + n, [0], False)[1:0x10000]
        name = os.path.join(folder, 'km-%s.bin' % d)
        if not os.path.exists(name):
            with open('%s.%d' % (name, os.getpid()), 'wb') as fh:
                fh.write(TOOLS[(d, *ends) if ends else d])
            os.replace(fh.name, name)                   # another part of this test may read it
    return folder


def updater_flash(code, base=FACTORY, keys=KEY_BYTES):
    """what an install of image(code=CODE) over BASE leaves"""
    out = bytearray(LOADER + b'\xff' * 0x7000 + HOME + b'\xff' * 0x8000 + base[0x20000:])
    out[0x50000:0x60000] = b'\xff' * 0xF000 + code
    out[NEW_KEYS:NEW_KEYS + SECTOR] = keys
    return bytes(out)


def keys_move():
    """spec/update/keys.md KM.PC*: an image with the updater has the keys at the new place, everything else at the old one"""
    tool = mover(BOARD)
    for n, code in enumerate(CODE.values()):
        folder, copies = image(os.path.join(TMP, 'with-updater-%d' % n), code=code), 'moves%d' % n
        dev = Keeper(FACTORY, recorded('picture'))
        rc, text = do(dev, 'install', folder, None, mover, answers=['write'], copies=copies)
        check(rc == 0 and dev.flash == updater_flash(code), 'the first install moves the keys: ' + text)
        check('2. Move the keys' in text and '%08X answers' % NEW_ID in text and 'at their new place' in text, 'and says so: ' + text)
        first = K.listed(os.path.join(TMP, copies))[0][0]
        check(K.load(first)[0] == FACTORY, 'the copy from before is the way back')
        rc, text = do(dev, 'install', folder, None, mover, answers=['write'], copies=copies)
        check(rc == 0 and dev.flash == updater_flash(code) and 'Move' not in text, 'a second install moves nothing: ' + text)
        done = bytes(dev.flash)
        rc, text = do(dev, 'install', IMAGE, answers=['write'], copies=copies)
        check(rc == 1 and 'no tool here' in text and dev.flash == done, 'the way back needs the tool too: ' + text)
        rc, text = do(dev, 'install', IMAGE, None, mover, answers=['write'], copies=copies)
        check(rc == 0 and dev.flash[KEYS:KEYS + SECTOR] == KEY_BYTES and dev.flash[NEW_KEYS:NEW_KEYS + SECTOR] == b'\xff' * SECTOR and
              dev.flash[:0x10000] == BANK0, 'an image without the updater gets them back: ' + text)
        dev.flash = bytearray(done)
        dev.reset()
        rc, text = do(dev, 'restore', first, mover, answers=['write'], copies=copies)
        check(rc == 0 and dev.flash == FACTORY and 'moves them there first' in text and 'keeps its own' not in text, 'restore moves them back: ' + text)
        copy = K.save(os.path.join(TMP, copies), done, {'board': BOARD, 'chip': CHIP, 'flash': '5E6014', 'firmware': 'Silma', 'silma': 'yes'})
        rc, text = do(dev, 'restore', copy, mover, answers=['write'], copies=copies)
        check(rc == 0 and dev.flash == done, 'a copy of a Silma with the updater goes back the same way: ' + text)
        other = bytearray(done)
        other[NEW_KEYS + 9] ^= 0x10
        dev.flash = bytearray(other)
        dev.reset()
        rc, text = do(dev, 'restore', first, mover, answers=['write'], copies=copies)
        check(rc == 0 and dev.flash == FACTORY[:KEYS] + bytes(other[NEW_KEYS:NEW_KEYS + SECTOR]) + FACTORY[KEYS + SECTOR:] and
              'keeps its own' in text, 'restore: the keys of the device, not those of the copy: ' + text)
    for f in os.listdir(os.path.join(TMP, 'moves0')):
        if not f.endswith('.bin'):
            with open(os.path.join(TMP, 'moves0', f), encoding='utf-8') as fh:
                said = fh.read().lower().replace(' ', '')
            check(not any(KEY_BYTES[i:i + 4].hex() in said for i in range(0, SECTOR, 4)), 'no key bytes in %s' % f)
    both, none, junk = bytearray(FACTORY), bytearray(FACTORY), key_sector(12)
    both[NEW_KEYS:NEW_KEYS + SECTOR] = junk
    none[KEYS:KEYS + SECTOR] = b'\xff' * SECTOR
    folder = os.path.join(TMP, 'with-updater-0')
    bad = os.path.join(TMP, 'bad-tool')
    shutil.copytree(tool, bad)
    with open(os.path.join(bad, 'km-up.bin'), 'r+b') as fh:
        fh.truncate(0x8000)
    for what, flash, tools, words in (('something at the new place', both, mover, 'something else that looks like keys'), ('no keys', none, mover, 'neither'),
                                      ('no tool could be made', FACTORY, lambda *a: None, 'no tool here'),
                                      ('a file that is not the tool', FACTORY, lambda *a: bad, 'cannot be used')):
        dev = Keeper(flash, recorded('picture'))
        rc, text = do(dev, 'install', folder, None, tools, answers=['write'], copies='none')
        check(rc == 1 and words in text and dev.flash == flash and not dev.erased, 'install, %s: %s' % (what, text))
    dev = Keeper(both, recorded('picture'))
    rc, text = do(dev, 'install', IMAGE, None, mover, answers=['write'], copies='junk')
    check(rc == 0 and dev.flash[0x10000:] == both[0x10000:], 'an image without the updater leaves both places as they are: ' + text)
    # a tool that fails its copy, or is stopped by every look before its end, or says nothing
    for fault in ('copy', 'slow', 'silent'):
        dev = Keeper(FACTORY, recorded('picture'))
        dev.tool_fault = fault
        rc, text = do(dev, 'install', folder, None, mover, answers=['write'], copies='fault-' + fault)
        check(rc == 1 and 'The keys are in the device' in text and dev.flash[KEYS:KEYS + SECTOR] == KEY_BYTES, 'tool, %s: %s' % (fault, text))
        dev.tool_fault = None
        rc, text = do(dev, 'restore', K.listed(os.path.join(TMP, 'fault-' + fault))[0][0], mover, answers=[('printed', 'PCB800869'), 'write'])
        check(rc == 0 and dev.flash == FACTORY, 'tool, %s, and back: %s' % (fault, text))


def from_the_board():
    """KM.PCBLOCK, KM.PCOUT: the firmware the board came with has the keys among its code; both layouts, and the way back"""
    with_updater = image(os.path.join(TMP, 'for-blocks'), code=CODE[bytes([0xF0, 0x0F, 0xCC, 0x33, 0xA5])])
    more = [(0x15B9E, 0xBB32, OTHER)]                               # KM.PCPORT: the keys of the chip's output
    sector = bytearray(board_firmware(0x15A59, first=0x0D))         # KM.PCFIRST: the keys of this very unit in a sector of its own
    sector[0xD0000:0xD0000 + len(OTHER)] = OTHER
    blank = board_firmware(0x15A59, first=0x0D)
    for at, flash in ((0x15A59, board_firmware(0x15A59)), (0x15F80, board_firmware(0x15F80)), (0x14BD8, board_firmware(0x14BD8)), (0x20010, board_firmware(0x20010)),
                      (0x02381, board_firmware(0x02381)), (0x15A59, board_firmware(0x15A59, more)), (0xD0000, bytes(sector)), (0x15A59, blank)):
        block = flash[at:at + len(BLOCK)]
        alone = b'\xff' * KEY_BLOCK.start + block + b'\xff' * (SECTOR - KEY_BLOCK.stop)
        for folder, place, want in ((IMAGE, KEYS, BANK0 + flash[0x10000:KEYS] + alone + flash[KEYS + SECTOR:]),
                                    (with_updater, NEW_KEYS, updater_flash(CODE[bytes([0xF0, 0x0F, 0xCC, 0x33, 0xA5])], flash, alone))):
            name, copies = 'block at %05X to %05X' % (at, place), 'block-%05X-%08X-%05X' % (at, zlib.crc32(flash), place)
            dev = Keeper(flash, recorded('picture'))
            rc, text = do(dev, 'install', folder, None, mover, answers=['write'], copies=copies)
            check(rc == 0 and dev.flash == want and 'were found in the firmware' in text and '2. Move the keys' in text, name + ': ' + text)
            rc, text = do(dev, 'install', folder, None, mover, answers=['write'], copies=copies)
            check(rc == 0 and dev.flash == want and 'Move' not in text, name + ', again: ' + text)
            first = K.listed(os.path.join(TMP, copies))[0][0]
            own = bytearray(dev.flash)                              # the keys of the device, not those of the copy
            own[place + KSV.stop + 7] ^= 0x10
            for now in (dev.flash, own):
                dev.flash = bytearray(now)
                dev.reset()
                rc, text = do(dev, 'restore', first, mover, answers=['write'], copies=copies)
                back = flash[:at] + now[place + KEY_BLOCK.start:place + KEY_BLOCK.stop] + flash[at + len(BLOCK):]
                check(rc == 0 and dev.flash == back, name + ', back: ' + text)
            for f in os.listdir(os.path.join(TMP, copies)):
                if not f.endswith('.bin'):
                    with open(os.path.join(TMP, copies, f), encoding='utf-8') as fh:
                        said = fh.read().lower().replace(' ', '')
                    check(not any(block[i:i + 4].hex() in said for i in range(0, len(block) - 3, 4)), 'no key bytes in %s' % f)
    # no guess
    none, unnamed = bytearray(board_firmware(0x15A59)), bytearray(board_firmware(0x15A59))
    none[0x15A59 + 9] |= 0x80
    for q in (0x11080, 0x11040):
        unnamed[q:q + 0x20] = b'\xff' * 0x20
    torn = bytearray(sector)                                        # its KSV is right, so the firmware takes it, and its keys are none
    torn[0xD0000 + 9] |= 0x80
    beyond = bytearray(board_firmware(0x15A59, first=0x0D))
    beyond[0xD3000:0xD3000 + len(OTHER)] = OTHER
    for what, flash, folder, words in (
            ('two sets for the inputs', board_firmware(0x15A59, [(0x15B9E, 0x71C1, OTHER)]), IMAGE, '2 sets of keys'),
            ('the only set is for the output', board_firmware(0x15A59, port=0xBB32), IMAGE, 'for its output'),
            ('a port nobody knows', board_firmware(0x15A59, port=0x1234), IMAGE, 'does not show what they are for'),
            ('a set that no code names', unnamed, IMAGE, 'the code that reads it cannot be seen'),
            ('a sector of its own, torn', torn, IMAGE, 'cannot be seen for certain'), ('a sector of its own, elsewhere', beyond, IMAGE, 'cannot be seen for certain'),
            ('under the tool', board_firmware(0x07100), IMAGE, 'cannot move them'), ('at the mark of a whole firmware', board_firmware(0x08F80), IMAGE, 'cannot move them'),
            ('among the settings', board_firmware(0xBB100), IMAGE, 'cannot move them'), ('none found, updater', none, with_updater, 'neither')):
        dev = Keeper(flash, recorded('picture'))
        rc, text = do(dev, 'install', folder, None, mover, answers=['write'], copies='guess')
        check(rc == 1 and words in text and dev.flash == flash and not dev.erased, 'install, %s: %s' % (what, text))
    dev = Keeper(none, recorded('picture'))
    rc, text = do(dev, 'install', IMAGE, None, mover, answers=['write'], copies='nokeys')
    check(rc == 0 and 'No keys of the board were found' in text and dev.flash[0x10000:] == none[0x10000:], 'install, no keys found: ' + text)
    # the device lost them, the copy has them
    first = K.listed(os.path.join(TMP, 'block-15A59-%08X-%05X' % (zlib.crc32(board_firmware(0x15A59)), KEYS)))[0][0]
    dev.flash[KEYS:KEYS + SECTOR] = dev.flash[0x15000:0x16000] = b'\xff' * SECTOR
    dev.reset()
    rc, text = do(dev, 'restore', first, mover, answers=['write'], copies='nokeys')
    check(rc == 0 and 'goes back whole' in text and dev.flash == board_firmware(0x15A59), 'restore, no keys in the device: ' + text)
    for fault in ('copy', 'slow', 'silent'):
        dev = Keeper(board_firmware(0x15A59), recorded('picture'))
        dev.tool_fault = fault
        rc, text = do(dev, 'install', IMAGE, None, mover, answers=['write'], copies='bf-' + fault)
        check(rc == (fault != 'copy') and dev.flash[0x15A59:0x15A59 + len(BLOCK)] == BLOCK, 'block tool, %s: %s' % (fault, text))
        dev.tool_fault = None
        rc, text = do(dev, 'restore', K.listed(os.path.join(TMP, 'bf-' + fault))[0][0], mover, answers=[('printed', 'PCB800869'), 'write'])
        check(rc == 0 and dev.flash == board_firmware(0x15A59), 'block tool, %s, and back: %s' % (fault, text))


def code_reader():
    """tools/silmalib/keycode.py and the words for the board file of ./silma learn"""
    P = M.places(T.ROOT, BOARD)
    flash = bytearray(board_firmware(0x25A59))
    n = 0x21080                                                     # the caller goes to bank 4, and calls the two readers by their stubs
    flash[0x41000:0x41020], flash[n:n + 0x20] = flash[n:n + 0x20], b'\xff' * 0x20
    for bank in range(5):                                           # the area that every bank has: stubs, the switch of bank 2
        at = bank << 16
        flash[at + 0x300:at + 0x312] = bytes.fromhex('E54C540FC4C0E07404C0E0C082C083020420')
        flash[at + 0x420:at + 0x42B] = bytes.fromhex('F8740290FFFFF54CF0E822')
        for k, to in enumerate((0x1000, 0x1040)):
            flash[at + 0x200 + 6 * k:at + 0x206 + 6 * k] = b'\x90' + to.to_bytes(2, 'big') + b'\x02\x03\x00'
    flash[0x41000:0x41006] = lcall(0x200) + lcall(0x206)
    flash[0x410A0:0x410A3] = b'\xAD\x07\x22'
    check(M.block(P, flash) == 0x25A59, 'the reader is called from another bank')
    gone = b'\xff' * 0x10000 + bytes(flash[0x10000:])
    check(M.block(P, gone) == 0x25A59, 'and is found when bank 0 is gone')
    flash[0x40302] ^= 1                                             # not a switch any more
    try:
        check(M.block(P, flash) is None, 'a stub nobody understands')
    except M.Unclear as e:
        check('what they are for' in str(e), str(e))
    twice = board_firmware(0x15A59)
    check(M.block(P, twice + twice) == 0x15A59, 'an image that is there twice has one set')
    unnamed = bytearray(twice)
    unnamed[0x11040:0x11060] = b'\xff' * 0x20
    lines = [M.told(f) for f in (twice, bytes(FACTORY[:KEYS]), bytes(unnamed), board_firmware(0x15A59, port=0x1234))]
    for text, words in zip(lines, ('has them at 0x15A59', 'none were found', 'cannot be seen', 'does not show')):
        check(words in text and len(text) < 160 and not set(text) & set('"\\$<>|`'), text)
    # KM.PCCUT: two copies that name two sets in the same flash say nothing
    flash = bytearray(unnamed)
    flash[0x30000:0x30000 + len(OTHER)] = OTHER
    own = [(0x15A59, M.alone(P, BLOCK)), (0x30000, M.alone(P, OTHER))]
    check(M.where(P, flash, 'other', own[:1]) == 0x15A59 and M.where(P, flash, 'other', own[1:]) == 0x30000, 'a copy tells where the keys stood')
    try:
        check(M.where(P, flash, 'other', own) is None, 'two copies, two sets')
    except M.Unclear:
        pass


def part(job):
    T.fails = 0
    job[0](*job[1])
    return T.fails


def cut_cases():
    """(name, flash before, folder of the image, flash after, operations of the tool there and back)"""
    code = CODE[bytes([0xF0, 0x0F, 0xCC, 0x33, 0xA5])]              # the hard case: the code at the old place looks like keys
    folder, came, low = image(os.path.join(TMP, 'hard'), code=code), board_firmware(0x15A59), board_firmware(0x02381)
    return [('sector', FACTORY, folder, updater_flash(code), 9, 9),
            ('block, updater', came, folder, updater_flash(code, came, ALONE), 5, 4),
            ('block', came, IMAGE, BANK0 + came[0x10000:KEYS] + ALONE + came[KEYS + SECTOR:], 5, 4),
            ('block in bank 0', low, folder, updater_flash(code, low, ALONE), 5, 4)]


def key_cuts(case):
    """the power goes in every phase of a move, in both directions: the whole keys are always there, and the same command or the restore of
    the first copy ends right"""
    title, before, folder, after, up_ops, back_ops = case
    done, kept = 'kc-' + title.replace(', ', '-'), KEY_BYTES if title == 'sector' else BLOCK
    whole = Keeper(before, recorded('picture'))
    do(whole, 'install', folder, None, mover, answers=['write'], copies=done)
    check(whole.flash == after, title + ': the whole way')
    first = K.listed(os.path.join(TMP, done))[0][0]
    back = Keeper(after, recorded('picture'))
    do(back, 'restore', first, mover, answers=['write'])
    check(back.flash == before, title + ': the whole way back')
    wide = int(os.environ.get('KEY_CUTS', '0'))                     # the number of a wide run: every way for every cut, and more of them
    rnd = random.Random(wide)
    for up, total, ops, want in ((True, whole.count, whole.tool_ops, up_ops), (False, back.count, back.tool_ops, back_ops)):
        check(ops == want, title + ': the operations of the tool: %d' % ops)
        for what, n in [('tool', n + 1) for n in range(ops)] + [('cable', total - rnd.randrange(20, total * 2 // 5)) for _ in range(12 if wide else 2)]:
            ways = ('install', folder, None, mover), ('restore', first, mover)
            for way in ways if wide else ways[n % 2:n % 2 + 1]:
                dev = Keeper(before if up else after, recorded('picture'))
                if what == 'tool':
                    dev.tool_cut = n
                else:
                    dev.at[n] = 'cut'
                name = '%s: keys %s, cut at %s %d, then %s' % (title, 'up' if up else 'down', what, n, way[0])
                copies = '%s-%s-%d' % (done, what, n) if up and way[0] == 'install' else done        # with and without a copy from before
                rc, text = do(dev, *(('install', folder, None, mover) if up else ('restore', first, mover)), answers=['write'], copies=copies)
                check(rc == 1 and not dev.power, name + ': ' + text)
                dev.tool_cut = None
                again = wide or n % 3 == 0                          # one more cut, somewhere in the second try
                for more in [rnd.randrange(200, total // 2)] * bool(again) + [None]:
                    check(kept in dev.flash, name + ': no whole keys')
                    dev.power_up()
                    dev.at = {dev.count + more: 'cut'} if more else {}
                    rc, text = do(dev, *way, answers=[('printed', 'PCB800869'), 'write'], copies=copies)
                now = bytes(dev.flash)
                if title == 'block' and way[0] == 'install' and now[0x15A59:0x15B9E] == b'\xff' * len(BLOCK):        # a way back that was given up
                    now = now[:0x15A59] + BLOCK + now[0x15B9E:]
                check(rc == 0 and now == (after if way[0] == 'install' else before), name + ': ' + text)
    return T.fails


if __name__ == '__main__':
    parts = [(keys_move, ()), (from_the_board, ()), (code_reader, ())] + [(key_cuts, (case,)) for case in cut_cases()]
    mover(BOARD)
    with multiprocessing.get_context('fork').Pool(5) as pool:       # each on its own copies
        T.fails = sum(pool.map(part, parts, 1))
    shutil.rmtree(TMP)
    print('test_device_keys: %s' % ('%d FAILED' % T.fails if T.fails else 'PASS'))
    sys.exit(1 if T.fails else 0)
