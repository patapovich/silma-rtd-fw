#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/silmalib/flash.py against the made-up device of fake_isp.py: what a write leaves behind when it goes well and
when a page, an erase, the cable or the power fails. The device starts only from a flash that is complete."""
import os
import random
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.join(ROOT, 'tests', 'host')]
from fake_isp import Device, MARK, MARKER, SECTOR, SIZE, WP_FN, WP_LATCH  # noqa: E402
from silmalib import flash as F  # noqa: E402

fails = 0
PART = F.Part((0xFC, 0x41), 0xFC, 0x30)
PIN = F.Pin(WP_FN, 0x01, WP_LATCH, 1)
KEYS = 0x5F000


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print('FAIL: ' + what)


def image(seed, sectors, size=SIZE):
    """a flash with data in SECTORS, the marker in its place and code beside it"""
    rnd, out = random.Random(seed), bytearray(b'\xff' * size)
    for a in sectors:
        out[a:a + SECTOR] = rnd.randbytes(SECTOR - 0x300) + b'\xff' * 0x300
    out[MARKER:MARKER + 2] = MARK
    return out


OLD = image(1, [*range(0, 0x12000, SECTOR), KEYS, 0xBB000])
NEW = image(2, [*range(0, 0x9000, SECTOR), 0x20000])
SMALL = (image(3, range(0, 0xA000, SECTOR), 0x10000), image(4, range(0, 0xC000, SECTOR), 0x10000))      # for the runs with many cuts
NEW[KEYS:KEYS + SECTOR], NEW[0xBB000:0xBC000] = OLD[KEYS:KEYS + SECTOR], OLD[0xBB000:0xBC000]


def plan(now, new, never=((KEYS, SECTOR, 'the keys of the board'),)):
    return F.Plan(bytes(now), bytes(new), (MARKER, MARK), never, PIN, PART)


def tool(dev):
    f = F.Flash(dev, dev.sleep, dev.clock)
    f.log_lines = []
    f.log = f.log_lines.append
    return f


def write(dev, new=NEW, now=None, never=((KEYS, SECTOR, 'the keys of the board'),)):
    """one session as a command makes it -> (sectors written or None, the error or None, tool)"""
    f = tool(dev)
    try:
        f.halt()
        n = f.write(plan(now or f.copy(SIZE), new, never))
        f.restart()
        return n, None, f
    except F.FlashError as e:
        return None, e, f


def good():
    dev = Device(OLD)
    f = tool(dev)
    f.halt()
    check(f.jedec() == '5E6014', 'the flash tells its ID')
    seen = []
    check(f.copy(SIZE, lambda a, b: seen.append((a, b))) == OLD and seen[-1] == (2 * SIZE, 2 * SIZE), 'a copy is the flash')
    f.go_on()
    check(dev.runs and dev.starts == 2 and not dev.erased and dev.flash == OLD, 'reads change nothing and the device goes on')
    n, e, f = write(dev)
    todo = F.differing(OLD, NEW)
    check(e is None and n == len(todo) and dev.flash == NEW, 'a write leaves the new flash (%s)' % e)
    check(sorted(set(dev.erased)) == [a for a in todo if OLD[a:a + SECTOR] != F.BLANK], 'only what differs and holds data is erased')
    check(dev.erased[0] == MARKER and dev.programmed[-1] == MARKER, 'the marker goes first and comes last')
    check(dev.runs and dev.sr == [0xFC, 0x18] and not dev.wrong, 'started and protected again: %s' % dev.wrong)
    check(dev.page_regs[WP_LATCH] == 0 if WP_LATCH in dev.page_regs else True, 'the protect pin is low')
    before = len(dev.erased)
    check(write(dev)[0] == 0 and len(dev.erased) == before, 'the same again writes nothing')


def refusals():
    keys = bytearray(NEW)
    keys[KEYS + 5] ^= 1
    for what, new, never in (('the keys', keys, ((KEYS, SECTOR, 'the keys of the board'),)),
                             ('a range inside a sector', NEW, ((0x8010, 4, 'four bytes'),))):
        dev = Device(OLD)
        n, e, _ = write(dev, new, OLD, never)
        check(e is not None and not e.started and not dev.erased and dev.sr == [0xFC, 0x18], '%s: refused before anything is sent' % what)
    check('%02X' % keys[KEYS + 5] not in str(e), 'no byte of the keys in the text')
    for reg in (0x60, 0x61, 0x62, 0x64, 0x65, 0x66, 0x6D):
        dev = Device(OLD)
        dev.stuck[reg] = 0x00
        n, e, _ = write(dev, now=OLD)
        check(e is not None and not dev.erased and dev.flash == OLD, 'register %02X does not read back: nothing is erased' % reg)
    dev = Device(OLD)
    dev.lasting = (0xFC, 0x18)
    f = tool(dev)
    f.halt()
    try:
        f.write(plan(OLD, NEW)._replace(protect=PIN._replace(latch=0xFE03)))
        check(False, 'a wrong protect pin: refused')
    except F.FlashError as e:
        check(not e.started and dev.flash == OLD, 'a protected flash is not written')


def parts():
    """FL.SR2, FT.TRIAL: parts that take the change of their protection in another form, or not at all"""
    for what, kw in (('status 1 alone', dict(form='01', lasting=(0xFC, 0x08))), ('no one-time bit set', dict(lasting=(0xFC, 0x00))),
                     ('every one-time bit and the four data lines', dict(lasting=(0x9C, 0x3A))),
                     ('the range turned round, everything protected', dict(lasting=(0x00, 0x40)))):
        dev = Device(OLD, **kw)
        n, e, _ = write(dev)
        check(e is None and dev.flash == NEW and dev.runs and not dev.wrong and dev.sr == list(kw['lasting']), '%s: written, protected again (%s %s)' % (
            what, e, dev.sr))
    for what, kw in (('no volatile write, protected', dict(form=None)), ('no volatile write, found open', dict(form=None, lasting=(0x00, 0x00))),
                     ('status 1 alone and the range turned round', dict(form='01', lasting=(0xFC, 0x40)))):
        dev = Device(OLD, **kw)
        n, e, _ = write(dev)
        check(e is not None and 'write protection' in str(e) and not e.started and not dev.erased and dev.flash == OLD and not dev.wrong,
              '%s: refused before anything is erased (%s)' % (what, e))
    dev = Device(OLD, lasting=(0x00, 0x00))
    check(write(dev)[1] is None and dev.flash == NEW and dev.sr == [0xFC, 0x00], 'a part found open is protected afterwards')
    big = OLD + OLD
    dev = Device(big)
    n, e, f = write(dev, NEW + OLD, big)
    check(e is None and dev.flash == NEW + OLD, 'a part of 2 MB (%s)' % e)


def faults():
    dev = Device(OLD)
    dev.bad_page[0x3200], dev.lazy_erase[0x5000] = 1, 1
    n, e, f = write(dev)
    check(e is None and dev.flash == NEW and dev.erased.count(0x3000) == 2 and dev.erased.count(0x5000) == 2, 'one bad page, one lazy erase: mended')
    dev = Device(OLD)
    dev.bad_page[0x3200] = 99
    n, e, f = write(dev)
    check(e is not None and e.started and '03000' in str(e) and dev.flash[MARKER:MARKER + 2] == b'\xff\xff', 'a page that stays bad stops it')
    f.restart()
    check(not dev.runs and dev.sr[0] == 0xFC, 'then the device does not start, and it is protected')
    dev.bad_page.clear()
    n, e, f = write(dev)
    check(e is None and dev.flash == NEW and dev.runs, 'the same command again completes it')
    dev = Device(OLD)
    dev.stray = (0x20000, 0x30000)
    dev.flash[0x20000:0x21000] = b'\x00' * SECTOR
    was = image(1, [0x30000])
    dev.flash[0x30000:0x31000] = was[0x30000:0x31000]
    new = bytearray(NEW)
    new[0x30000:0x31000] = was[0x30000:0x31000]
    n, e, f = write(dev, new)
    check(e is not None and '30000' in str(e) and dev.flash[MARKER] == 0xFF, 'an erase that hits another sector too is found, no marker is set')
    for how in ('dead', 'stale'):
        dev = Device(OLD)
        dev.crc = how
        n, e, f = write(dev)
        check(e is None and dev.flash == NEW and any('every sector is read' in t for t in f.log_lines), "the chip's check is %s: read instead" % how)
    dev = Device(OLD)
    f = tool(dev)
    f.halt()
    dev.stuck[0x65] = 0x00
    try:
        f._erase(0x3000)
        check(False, 'an address that reads back wrong sends no erase')
    except F.FlashError:
        check(not dev.wel and not dev.erased, 'an erase that was called off leaves no write enable')
    dev = Device(OLD)
    dev.long_tears = True
    n, e, f = write(dev)
    check(e is None and dev.flash == NEW and f.piece == F.SHORT, 'a computer that tears long writes: short ones (%s)' % e)


def cable():
    # about one draw in 1000 puts a lost transfer into all five tries of one sector: the tool then stops, as it should. The seed has none
    rnd, (old, new) = random.Random(8), SMALL
    dev = Device(old)
    write(dev, new, old, ())
    total = dev.count
    for _ in range(12):
        dev = Device(old)
        for n in rnd.sample(range(1, total), 60):
            dev.at[n] = 'nak'
        n, e, f = write(dev, new, old, ())
        check(e is None and dev.flash == new and dev.runs and not dev.wrong, 'lost transfers: written all the same (%s, %s)' % (e, dev.wrong))
    for n in [*range(total - 40, total), *(rnd.randrange(total) for _ in range(60))]:
        dev = Device(old)
        dev.at[n] = 'cut'
        _, e, f = write(dev, new, old, ())
        check(e is None or isinstance(e, (F.FlashError, OSError)), 'a power cut ends in words')
        dev.power_up()
        check(bytes(dev.flash) in (bytes(old), bytes(new)) or not dev.runs, 'power cut at %d: a flash that is not complete does not start' % n)
        _, e, f = write(dev, new, bytes(dev.flash), ())
        check(e is None and dev.flash == new and dev.runs, 'after the cut at %d the same command completes it (%s)' % (n, e))
    dev = Device(old)
    dev.at.update({300: 'timeout', 301: 'timeout'})
    _, e, f = write(dev, new, old, ())
    check(isinstance(e, F.Lost) and dev.count == 301, 'a blocked cable: nothing more is sent (%s, %d)' % (e, dev.count))


good()
refusals()
parts()
faults()
cable()
print('test_flash_tool: %s' % ('%d FAILED' % fails if fails else 'PASS'))
sys.exit(1 if fails else 0)
