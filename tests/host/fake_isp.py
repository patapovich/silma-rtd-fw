# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""A made-up device on the display cable, for the host tests of ./silma's device commands: the programming slave of the scaler with
the MCU standing or running, the SPI flash behind it with its protection, and the registers of a recorded read. Written from the
facts of spec/flash/README.md, not from tools/silmalib/flash.py. What a test breaks:

    dev.at[n] = 'nak' / 'timeout' / 'cut'   what happens at transfer number n (dev.count)
    dev.bad_page[addr] = k                  the next k programs of that page leave a wrong byte
    dev.lazy_erase[addr] = k                the next k erases of that sector do nothing
    dev.stray = (addr, other)               an erase of ADDR empties OTHER too
    dev.long_tears = True                   a write of more than 8 bytes arrives with a byte twice, as on some computers
    dev.crc = 'dead' / 'stale'              the chip's own check of a range never ends / keeps the old result
    dev.stuck[reg] = value                  a register that does not read back"""
import errno
import functools

SIZE, SECTOR, PAGE = 0x100000, 0x1000, 0x100
MARKER, MARK = 0x7000, b'\x55\xaa'
WP_FN, WP_LATCH = 0x1012, 0xFE02


def crc_of(c):
    for _ in range(8):
        c = (c << 1 ^ (7 if c & 0x80 else 0)) & 0xFF
    return c


CRC = [crc_of(c) for c in range(256)]


@functools.lru_cache(maxsize=4096)
def crc(data):
    """the chip's own check of a range"""
    c = 0
    for b in data:
        c = CRC[c ^ b]
    return c


class Device:
    def __init__(self, image, read=None, jedec='5E6014', lasting=(0xFC, 0x18), marker=True, form='01x2'):
        self.flash, self.jedec, self.lasting, self.needs_marker = bytearray(image), bytes.fromhex(jedec), lasting, marker
        self.read_of = read or {'regs': {}, 'latches': {}}
        self.form = form                # the status write after 50h: '01x2', '01' (two bytes are not taken) or None (50h is no command)
        self.at, self.bad_page, self.lazy_erase, self.stuck = {}, {}, {}, {}
        self.stray, self.long_tears, self.crc, self.no_slave = None, False, 'good', False
        self.count, self.now, self.power, self.wrong, self.starts, self.erased, self.programmed = 0, 0.0, True, [], 0, [], []
        self.lowest_open = None
        self.power_up()

    # ---- power and the MCU
    def power_up(self):
        self.power, self.sr, self.wel, self.volatile = True, list(self.lasting), False, False
        self.reset()

    def reset(self):
        self.halted = False
        self.regs = {0x62: 0x06, 0x63: 0x50, 0x6D: 0xFF, 0x71: 0xFF}
        self.runs = not self.needs_marker or bytes(self.flash[MARKER:MARKER + 2]) == MARK
        self.starts += self.runs
        self.buffer, self.port, self.first, self.held = [], 0, False, 0
        regs = self.read_of['regs'] if self.runs else {k: v for k, v in self.read_of['regs'].items() if k in ('0x0000', '0x000F')}
        self.page_regs = {int(k, 16): int(v, 16) for k, v in regs.items()}
        self.latches = {int(k, 16): int(v, 16) for k, v in self.read_of['latches'].items()} if self.runs else {}
        self.index, self.page = 0x77, 0x3A

    def cut(self):
        self.power = False

    def sleep(self, s):
        self.now += s

    def clock(self):
        return self.now

    # ---- the bus
    def xfer(self, addr, data, n=0):
        self.count += 1
        self.now += 0.0004
        what = self.at.pop(self.count, None)
        if what == 'cut':
            self.cut()
        if what == 'timeout':
            raise OSError(errno.ETIMEDOUT, 'Connection timed out')
        if addr != 0x4A or not self.power or self.no_slave or what == 'nak':
            raise OSError(errno.EREMOTEIO, 'Remote I/O error')
        data = list(data)
        if len(data) > 9 and self.long_tears:
            data.insert(5, data[5])
        reg, values = data[0], data[1:]
        for v in values:
            self.put(reg, v & 0xFF)
        if n:
            out = self.stream(n) if reg == 0x70 and self.halted else bytes(self.get(reg) for _ in range(n))
            self.held = out[-1]
            return out
        return b''

    def put(self, reg, v):
        if reg == 0x6F:
            if v & 0x80 and not self.halted:
                self.halted, self.regs[0x6F] = True, 0x92
                return
        if not self.halted:
            self.wrong.append('write of %02X with the MCU running' % reg)
            return
        if reg == 0x6F:
            self.mode(v)
        elif reg == 0x70:
            self.buffer.append(v)
        elif reg == 0x60 and v & 1:
            self.regs[reg] = v & 0xFE
            self.command(v)
        elif reg == 0xEE and v == 2:
            if self.regs.get(0x63) != 0x50:
                self.wrong.append('a restart with a lasting status write prepared')
            self.reset()
        elif reg == 0xF4:
            self.index = v
        elif reg == 0xF5:
            if self.index == 0x9F:
                self.page = v
            else:
                self.page_regs[self.page << 8 | self.index] = v
                self.latches[self.page << 8 | self.index] = v
            self.index = self.index + 1 & 0xFF          # the port counts up after every access
        else:
            self.regs[reg] = v
            if reg in (0x64, 0x65, 0x66):
                self.port, self.first = self.address(), True

    def get(self, reg):
        if not self.halted:
            return self.held
        if reg in self.stuck:
            return self.stuck[reg]
        if reg == 0xF4:
            return self.index
        if reg == 0xF5:
            at, index = self.page << 8 | self.index, self.index
            self.index = self.index + 1 & 0xFF
            return self.page if index == 0x9F else self.shown(at)
        return self.regs.get(reg, self.shown(0xFF00 | reg))

    def stream(self, n):
        """the read port counts up before each byte; the first byte after a new address is left over"""
        out, n = (b'\xa7', n - 1) if self.first else (b'', n)
        self.first, at = False, self.port + 1 & 0xFFFFFF
        self.port += n
        return out + bytes(self.flash[at:at + n])

    def shown(self, at):
        source = self.page_regs.get(0xFE60, 0xFF)
        return self.latches.get(at, 0) if source == 0 and at in self.latches else self.page_regs.get(at, 0)

    # ---- the flash
    def address(self):
        return self.regs.get(0x64, 0) << 16 | self.regs.get(0x65, 0) << 8 | self.regs.get(0x66, 0)

    def mode(self, v):
        if not v & 0x80:
            self.reset()                        # the chip starts its MCU again at the release
            return
        if v & 0x04 and self.crc != 'dead':
            first, last = self.address(), self.regs[0x72] << 16 | self.regs[0x73] << 8 | self.regs[0x74]
            if self.crc == 'good':
                self.regs[0x75] = crc(bytes(self.flash[first:last + 1]))
        if v & 0x20:
            self.program()
        self.regs[0x6F] = 0x90 if self.crc == 'dead' and v & 0x04 else 0x92

    def protected(self):
        return bool(self.sr[0] & 0x1C or self.sr[1] & 0x40)

    def program(self):
        addr, op = self.address(), self.regs[0x6D]
        if self.regs[0x62] != 6 or op != 2 or self.regs[0x60] >> 5 == 4:
            self.wrong.append('a page program without its enable')
            return
        data, self.buffer = self.buffer, []
        if self.protected():
            return
        self.programmed.append(addr)
        for i, v in enumerate(data[-PAGE:]):
            self.flash[addr & ~0xFF | (addr + i) & 0xFF] &= v
        if self.bad_page.get(addr):
            self.bad_page[addr] -= 1
            self.flash[addr + 9] &= 0x5A

    def command(self, v):
        kind, op = v >> 5, self.regs[0x61]
        data = [self.regs.get(0x64 + i, 0) for i in range(v >> 3 & 3)]
        if kind == 2:
            out = {0x9F: self.jedec, 0x05: bytes([self.sr[0] & 0xFC | self.wel << 1]), 0x35: bytes([self.sr[1]])}[op]
            for i in range(v >> 1 & 3):
                self.regs[0x67 + i] = out[i]
        elif kind == 1:
            self.wel = {6: True, 4: False}.get(op, self.wel)
        elif kind == 4:
            pin = self.page_regs.get(WP_FN) == 1 and self.page_regs.get(WP_LATCH) == 1
            if self.regs[0x63] != 0x50 or op != 1:
                self.wrong.append('a lasting status write')
            elif (pin or not self.sr[0] & 0x80) and self.form and len(data) in ((1, 2) if self.form == '01x2' else (1,)):
                if len(data) == 2 and data[1] & 0x38 != self.lasting[1] & 0x38:
                    self.wrong.append('one-time bits of the status changed')
                self.sr = (data + [0 if self.form == '01x2' else self.sr[1]])[:2]
        elif kind == 5:
            addr = self.address()
            if op != 0x20 or addr % SECTOR:
                self.wrong.append('erase %02X at %05X' % (op, addr))
            elif self.wel and not self.protected():
                self.erased.append(addr)
                if self.lazy_erase.get(addr):
                    self.lazy_erase[addr] -= 1
                else:
                    self.flash[addr:addr + SECTOR] = b'\xff' * SECTOR
                if self.stray and self.stray[0] == addr:
                    self.flash[self.stray[1]:self.stray[1] + SECTOR] = b'\xff' * SECTOR
            self.wel = False
        else:
            self.wrong.append('a command of type %d' % kind)
