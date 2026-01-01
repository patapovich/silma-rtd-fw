# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""The flash of a device, over the programming slave of its scaler (I2C 0x4A on the display cable). Rules: spec/flash/README.md
"The flash tool of a computer" (FT.*).

    f = Flash(LinuxBus(2))
    f.halt()                        the MCU stands, the screen is dark
    f.jedec(), f.size
    copy = f.copy(size, progress)   read twice, both reads equal
    f.write(plan, progress)         plan = Plan(...): what is there, what shall be there, what must never change
    f.restart() / f.go_on()         after a write / after reads only

A device whose write was cut does not start and answers on the cable all the same: the boot marker goes first and comes back last."""
import collections
import contextlib
import ctypes
import errno
import fcntl
import os
import signal
import time

SLAVE = 0x4A
SECTOR, PAGE = 0x1000, 0x100
BLANK = b'\xff' * SECTOR
QUIET_S = 0.02                  # FT.GAP
TRIES = 5                       # of one sector, with an erase each
SHORT = 3                       # data bytes of a write on a computer whose display bus repeats or tears long ones
HELD = 2                        # time-outs one after the other: somebody holds the bus

# registers of the slave in the halt: the low byte of the MCU's own FFxx
R_INST, R_OPCODE, R_WREN, R_EWSR = 0x60, 0x61, 0x62, 0x63
R_ADDR = (0x64, 0x65, 0x66)
R_ANSWER, R_READ_OP, R_PROG_OP, R_MODE, R_DATA, R_LENGTH = 0x67, 0x6A, 0x6D, 0x6F, 0x70, 0x71
R_CRC_END, R_CRC = (0x72, 0x73, 0x74), 0x75
R_CLOCK = 0xEE
PAGE_SELECT = 0x9F
MODE_HALT, MODE_PROGRAM, MODE_READY, MODE_CRC, MODE_CRC_DONE = 0x80, 0x20, 0x10, 0x04, 0x02
CLOCK_RESTART = 0x02
GO = 0x01
INST_PLAIN, INST_READ1, INST_READ3, INST_STATUS, INST_STATUS1, INST_ERASE = 0x20, 0x42, 0x46, 0x90, 0x88, 0xB8
OP_WREN, OP_WRDI, OP_EWSR, OP_PROGRAM, OP_READ, OP_ERASE = 0x06, 0x04, 0x50, 0x02, 0x03, 0x20
OP_ID, OP_SR1, OP_SR2, OP_SR_WRITE = 0x9F, 0x05, 0x35, 0x01
SR1_BUSY, SR1_WEL = 0x01, 0x02
PROOF = ((0x0E, 0x5A, 0xA5), (0x01, 0xA5, 0x5A))    # two patterns, so that no register passes by standing still


class FlashError(Exception):
    """the text is for the person; .started: a write had begun, so the device does not start until one is complete"""
    started = False


class Lost(FlashError):
    """the device does not answer any more: nothing more is sent"""


class Msg(ctypes.Structure):
    _fields_ = [('addr', ctypes.c_uint16), ('flags', ctypes.c_uint16), ('len', ctypes.c_uint16), ('buf', ctypes.POINTER(ctypes.c_uint8))]


class Msgs(ctypes.Structure):
    _fields_ = [('msgs', ctypes.POINTER(Msg)), ('n', ctypes.c_uint32)]


class LinuxBus:
    """one I2C bus of this computer"""
    RDWR, READ = 0x0707, 0x0001

    def __init__(self, number):
        self.fd = os.open('/dev/i2c-%d' % number, os.O_RDWR)

    def xfer(self, addr, data, n=0):
        """a write of DATA, a read of N bytes, or both with a repeated start"""
        msgs, keep = [], (ctypes.c_uint8 * max(n, 1))()
        if data:
            msgs.append(Msg(addr, 0, len(data), (ctypes.c_uint8 * len(data))(*data)))
        if n:
            msgs.append(Msg(addr, self.READ, n, keep))
        fcntl.ioctl(self.fd, self.RDWR, Msgs((Msg * len(msgs))(*msgs), len(msgs)))
        return bytes(keep[:n])


# now / new: the whole flash as it is and as it shall be. marker: (address, bytes) without which the chip does not start.
# never: [(start, size, what)] no write may touch. protect: Pin of the chip's write protect. part: Part
Plan = collections.namedtuple('Plan', 'now new marker never protect part')
Pin = collections.namedtuple('Pin', 'function value latch writable')
# open_clear: the bits of SR1 and SR2 that protect something; lock: SR1 of a protected device, for one that was found open, or None; trial: SR1 of
# the image's own write window (FT.TRIAL)
Part = collections.namedtuple('Part', 'open_clear lock trial')


def differing(now, new):
    return [a for a in range(0, len(new), SECTOR) if now[a:a + SECTOR] != new[a:a + SECTOR]]


def crc8(data, c=0):
    """what the chip's own check of a flash range gives (FT.CRC)"""
    for b in data:
        c = CRC_TABLE[c ^ b]
    return c


def _crc_table():
    out = []
    for c in range(256):
        for _ in range(8):
            c = (c << 1 ^ (0x07 if c & 0x80 else 0)) & 0xFF
        out.append(c)
    return out


CRC_TABLE = _crc_table()


@contextlib.contextmanager
def undisturbed(note):
    """Ctrl-C, a closed terminal and a stop request wait until the write is over"""
    old = {}
    for name in ('SIGINT', 'SIGTERM', 'SIGHUP', 'SIGQUIT'):
        with contextlib.suppress(ValueError, OSError):          # not in the main thread: nothing to hold off
            sig = getattr(signal, name)
            old[sig] = signal.signal(sig, lambda *_: note())
    try:
        yield
    finally:
        for sig, h in old.items():
            signal.signal(sig, h)


class Flash:
    def __init__(self, bus, sleep=time.sleep, clock=time.monotonic, log=None):
        self.bus, self.sleep, self.clock, self.log = bus, sleep, clock, log or (lambda text: None)
        self.halted, self.lost, self.timeouts, self.piece = False, None, 0, PAGE
        self.leaves = False                     # FT.USBC: the cable is USB-C, and a start of the MCU takes it away before the answer

    # ---- the slave
    def _xfer(self, data, n=0):
        if self.lost:
            raise Lost(self.lost)
        try:
            got = self.bus.xfer(SLAVE, data, n)
        except OSError as e:
            self.timeouts = self.timeouts + 1 if e.errno == errno.ETIMEDOUT else 0
            if self.timeouts >= HELD and not self.leaves:       # a USB-C cable has no line that could be held
                self.lost = 'the cable is blocked: something holds its data line. Take the power of the device away and give it back'
                raise Lost(self.lost) from e
            raise
        self.timeouts = 0
        return got

    def _again(self, data, n=0, tries=5):
        for left in range(tries - 1, -1, -1):
            try:
                return self._xfer(data, n)
            except OSError as e:
                if not left:
                    raise FlashError('the device does not answer (%s)' % e) from e
                self.sleep(0.01)
        raise AssertionError

    def rd(self, reg):
        return self._again([reg], 1)[0]

    def wr(self, reg, value):
        self._again([reg, value])

    def _until(self, reg, mask, want, seconds, what):
        end = self.clock() + seconds
        while True:
            v = self.rd(reg)
            if reg == R_MODE and not v & MODE_HALT:
                self.halted, self.lost = False, 'the device started again by itself (was its power cut?)'
                raise Lost(self.lost)
            if v & mask == want:
                return v
            if self.clock() > end:
                raise FlashError('the device did not finish: %s' % what)

    # ---- the MCU
    def halt(self):
        self.sleep(QUIET_S)
        self._again([R_MODE, MODE_HALT], tries=20)
        self.halted = True
        for _ in range(50):
            if self.rd(R_MODE) & MODE_HALT:
                return
            self.sleep(0.002)
        self.go_on()
        raise FlashError('the device answers, but it cannot be stopped for a look')

    def go_on(self):
        """after reads only: the firmware goes on, or starts again (the chip decides)"""
        self.rd(R_WREN)                         # FT.HELD: the slave repeats the last byte; this one has bit 7 clear
        self._let_go(R_MODE, 0)

    def restart(self):
        """after a write. The firmware's own status writes take their opening command from this register: never the lasting one"""
        self.wr(R_EWSR, OP_EWSR)
        self._let_go(R_CLOCK, CLOCK_RESTART)
        self.sleep(0.5)

    def _let_go(self, reg, value):
        """the write that ends the halt. Over USB-C its answer may be lost with the link, which is no fault: stands() tells"""
        if self.leaves:
            with contextlib.suppress(OSError):
                self._xfer([reg, value])
        else:
            self.wr(reg, value)
        self.halted = False

    def stands(self):
        """does the device answer, with its MCU standing?"""
        try:
            return bool(self._xfer([R_MODE], 1)[0] & MODE_HALT)
        except (OSError, Lost):
            return False

    # ---- the flash: reads
    def _command(self, inst, op, data=()):
        self.wr(R_INST, inst)
        self.wr(R_OPCODE, op)
        for reg, v in zip(R_ADDR, data):
            self.wr(reg, v)
        self.wr(R_INST, inst | GO)
        self._until(R_INST, GO, 0, 1.0, 'a command of the flash')

    def jedec(self):
        """the three ID bytes as text; None when no flash answers"""
        self._command(INST_READ3, OP_ID)
        got = '%02X%02X%02X' % tuple(self.rd(R_ANSWER + i) for i in range(3))
        return None if got in ('000000', 'FFFFFF') else got

    def status(self, op=OP_SR1):
        self._command(INST_READ1, op)
        return self.rd(R_ANSWER)

    def _address(self, regs, addr):
        for reg, v in zip(regs, (addr >> 16 & 0xFF, addr >> 8 & 0xFF, addr & 0xFF)):
            self.wr(reg, v)

    def _read_once(self, addr, n):
        self._address(R_ADDR, addr - 1 & 0xFFFFFF)              # the port counts up before it reads
        self.wr(R_READ_OP, OP_READ)
        self._xfer([R_DATA], 1)                                 # the first byte is left over from before
        out = bytearray()
        while len(out) < n:
            out += self._xfer([R_DATA], min(PAGE, n - len(out)))
        return bytes(out)

    def read(self, addr, n):
        """an error inside the stream starts the range again: a repeated piece would shift the rest"""
        for left in (2, 1, 0):
            try:
                return self._read_once(addr, n)
            except OSError as e:
                if not left:
                    raise FlashError('the flash could not be read (%s)' % e) from e
                self.sleep(0.05)
        raise AssertionError

    def once(self, size, progress=lambda done, of: None):
        """the whole flash, read once: to find what differs. A wrong byte is found again by the check at the end of a write"""
        out = b''
        for a in range(0, size, SECTOR):
            out += self.read(a, SECTOR)
            progress(a + SECTOR, size)
        return out

    def copy(self, size, progress=lambda done, of: None):
        """the whole flash, read twice; a sector that differs is read until two reads in a row are equal"""
        first = self.once(size, lambda done, of: progress(done, 2 * of))
        out = bytearray()
        for a in range(0, size, SECTOR):
            before, now = first[a:a + SECTOR], self.read(a, SECTOR)
            for _ in range(4):
                if before == now:
                    break
                self.log('sector %05X: two reads differ, reading it again' % a)
                before, now = now, self.read(a, SECTOR)
            if before != now:
                raise FlashError('the flash does not read the same twice. Is the cable good?')
            out += now
            progress(size + a + SECTOR, 2 * size)
        return bytes(out)

    def chip_crc(self, first, last):
        self._address(R_ADDR, first)
        self._address(R_CRC_END, last)
        self._until(R_MODE, MODE_HALT, MODE_HALT, 0, 'the halt')
        self.wr(R_MODE, MODE_HALT | MODE_CRC)
        self._until(R_MODE, MODE_CRC_DONE, MODE_CRC_DONE, 2.0, 'the check of a sector')
        return self.rd(R_CRC)

    # ---- the flash: writes
    def settle(self):
        """the firmware may have been stopped in the middle of an erase or a program of its own"""
        self._idle(2.0)

    def _idle(self, seconds):
        end = self.clock() + seconds
        while True:
            sr = self.status()
            if not sr & SR1_BUSY:
                break
            if self.clock() > end:
                raise FlashError('the flash stays busy')
        if sr & SR1_WEL:                                        # FT.WEL: an enable nothing used up
            self._command(INST_PLAIN, OP_WRDI)

    def _same(self, want, what):
        """FT.PROOF: the registers hold what was written, else no go bit"""
        for reg, v in want.items():
            got = self.rd(reg)
            if (got ^ v) & (0xFF & ~GO if reg == R_INST else 0xFF):
                raise FlashError('%s: register %02X holds %02X, not %02X' % (what, reg, got, v))

    def _prove(self):
        """before the first erase: every register the checks before a go bit rely on can be read back"""
        for pattern in PROOF:
            want = dict(zip(R_ADDR, pattern))
            for reg, v in want.items():
                self.wr(reg, v)
            self._same(want, 'the proof of the address registers')
        for want in ({R_INST: INST_READ1, R_OPCODE: OP_SR1}, {R_INST: INST_ERASE, R_OPCODE: OP_SR2},
                     {R_WREN: OP_WREN, R_PROG_OP: OP_PROGRAM}):
            for reg, v in want.items():
                self.wr(reg, v)
            self._same(want, 'the proof of the command registers')

    def _port(self, index, value=None):
        """one access to the register port: its index counts up by itself after each one (FT.PORT), so it is set every time"""
        self.wr(0xF4, index)
        return self.rd(0xF5) if value is None else self.wr(0xF5, value)

    def _reg(self, reg, value=None):
        """a register of a page, through the slave's register port -> what it held; the page is put back. A value is read back"""
        page = self._port(PAGE_SELECT)
        self._port(PAGE_SELECT, reg >> 8)
        found = self._port(reg & 0xFF)
        if value is not None:
            self._port(reg & 0xFF, value)
            now = self._port(reg & 0xFF)
        self._port(PAGE_SELECT, page)
        if value is not None and now != value:
            raise FlashError('the pin that protects the flash (register %04X) reads %02X after a write of %02X' % (reg, now, value))
        return found

    def _status_write(self, sr1, sr2):
        """FT.SR: only the copy that a power cut forgets, never the lasting one -> does the part hold it now? One that did not take the two bytes
        gets SR1 alone (FL.SR2)"""
        keep = ~(SR1_BUSY | SR1_WEL) & 0xFF
        for inst, data in ((INST_STATUS, (sr1, sr2)), (INST_STATUS1, (sr1,))):
            self.wr(R_EWSR, OP_EWSR)
            self._command(inst, OP_SR_WRITE, data)
            self._idle(1.0)
            if (self.status(OP_SR1) ^ sr1) & keep == 0:
                break
        else:
            return False
        return self.status(OP_SR2) == sr2

    def _open(self, plan):
        found = (self.status(OP_SR1), self.status(OP_SR2), self._reg(plan.protect.function), self._reg(plan.protect.latch))
        self._reg(plan.protect.function, plan.protect.value)    # first: only then the latch drives the pin, and its level can be read back
        self._reg(plan.protect.latch, plan.protect.writable)
        clear = plan.part.open_clear
        rest = found[0] & ~clear[0] & ~(SR1_BUSY | SR1_WEL) & 0xFF, found[1] & ~clear[1] & 0xFF
        if not self._status_write(rest[0] | plan.part.trial, rest[1]) or not self._status_write(*rest):
            self._close(plan, found)
            raise FlashError('the flash does not take a change of its write protection')
        return found

    def _close(self, plan, found):
        """protected again. Not certain is no harm: the flash loads its lasting protection at the next power-up"""
        clear, lock = plan.part.open_clear, plan.part.lock
        want = (found[0] if found[0] & clear[0] or found[1] & clear[1] or lock is None else lock, found[1])
        try:
            for _ in range(TRIES):
                if self._status_write(*want):
                    break
            else:
                self.log('the protection was not confirmed; the next power-up brings it back')
            self._reg(plan.protect.latch, plan.protect.writable ^ 1)
        except (OSError, FlashError) as e:
            self.log('the protection was not put back (%s); the next power-up does it' % e)

    def _erase(self, addr):
        self._command(INST_PLAIN, OP_WREN)
        try:
            self._address(R_ADDR, addr)
            self.wr(R_INST, INST_ERASE)
            self.wr(R_OPCODE, OP_ERASE)
            self._same(dict(zip(R_ADDR, (addr >> 16, addr >> 8 & 0xFF, 0))), 'erase %05X' % addr)
            self._same({R_INST: INST_ERASE, R_OPCODE: OP_ERASE}, 'erase %05X' % addr)
        except (OSError, FlashError):
            with contextlib.suppress(OSError, FlashError):
                self._command(INST_PLAIN, OP_WRDI)
            raise
        self.wr(R_INST, INST_ERASE | GO)
        self._until(R_INST, GO, 0, 2.0, 'an erase')
        self._idle(2.0)

    def _program(self, addr, page):
        self.wr(R_WREN, OP_WREN)
        self.wr(R_PROG_OP, OP_PROGRAM)
        self.wr(R_LENGTH, PAGE - 1)
        self._address(R_ADDR, addr)
        self._until(R_MODE, MODE_READY, MODE_READY, 1.0, 'the page before')
        for i in range(0, PAGE, self.piece):
            self._xfer([R_DATA, *page[i:i + self.piece]])       # never repeated: a second time would shift the page
        self._same(dict(zip(R_ADDR, (addr >> 16, addr >> 8 & 0xFF, 0))), 'page %05X' % addr)
        self._same({R_WREN: OP_WREN, R_PROG_OP: OP_PROGRAM, R_LENGTH: PAGE - 1}, 'page %05X' % addr)
        v = self._until(R_MODE, MODE_HALT, MODE_HALT, 0, 'the halt')
        self.wr(R_MODE, v | MODE_PROGRAM)
        self._until(R_MODE, MODE_PROGRAM, 0, 1.0, 'a page')
        self._idle(0.5)

    def _sector(self, addr, data, blank):
        """erased, written and read back; blank = there is nothing to erase"""
        why = None
        for attempt in range(TRIES):
            try:
                if attempt or not blank:
                    self._erase(addr)
                for off in range(0, SECTOR, PAGE):
                    page = data[off:off + PAGE]
                    if page != BLANK[:PAGE]:
                        self._program(addr + off, page)
                if self.read(addr, SECTOR) == data:
                    return
                why = 'it reads back other than it was written'
                self.piece = SHORT                              # FT.SHORT, for the rest of this write
            except Lost:
                raise
            except (OSError, FlashError) as e:
                why = str(e)
            self.log('sector %05X, try %d: %s' % (addr, attempt + 1, why))
            self.sleep(0.05)
        raise FlashError('the piece at %05X could not be written: %s' % (addr, why))

    def _whole(self, want):
        """FT.WHOLE: every sector of the flash holds what it should, those that were not written too"""
        trusted = self._crc_works(want)
        self.log('the chip checks its sectors itself' if trusted else "the chip's own check does not work: every sector is read")
        for a in range(0, len(want), SECTOR):
            data = want[a:a + SECTOR]
            if trusted and self._decoy(a, data) and self.chip_crc(a, a + SECTOR - 1) == crc8(data):
                continue
            if self.read(a, SECTOR) != data:
                raise FlashError('the piece at %05X changed, although it had been written right or not at all' % a)

    def _decoy(self, addr, data):
        """the result register holds something else than the right answer, so a check that never ran cannot pass"""
        want, last = crc8(data), self.rd(R_CRC)
        for n in range(1, 9):
            if last != want:
                return True
            last = self.chip_crc(addr, addr + n - 1)
        return last != want

    def _crc_works(self, want):
        """on sectors that were just read or written: some with data, in banks that differ in every address bit"""
        full = [a for a in range(0, len(want), SECTOR) if want[a:a + SECTOR] != BLANK]
        try:
            seen = set()
            for a in [full[i * (len(full) - 1) // 7] for i in range(8)] if full else ():
                data = want[a + 0x10:a + 0x90]
                if not self._decoy(a + 0x10, data) or self.chip_crc(a + 0x10, a + 0x8F) != crc8(data):
                    return False
                seen.add(crc8(data))
            return len(seen) > 2
        except Lost:
            raise
        except (OSError, FlashError):
            return False

    def write(self, plan, progress=lambda done, of: None):
        """makes the flash hold PLAN.new -> how many sectors were written. Nothing is sent when the plan breaks a rule"""
        now, new = plan.now, plan.new
        todo = differing(now, new)
        for start, size, what in plan.never:                    # FT.NEVER
            hit = [a for a in todo if a < start + size and start < a + SECTOR]
            if hit:
                raise FlashError('the write would change %s at %05X' % (what, hit[0]))
        if len(now) != len(new) or len(new) % SECTOR:
            raise FlashError('the copy and the flash differ in size')
        if not todo:
            return 0
        at, mark = plan.marker
        gate = at - at % SECTOR
        bare = new[:at] + b'\xff' * len(mark) + new[at + len(mark):]     # FT.ORDER: all but the marker
        order = [gate] * (now[gate:gate + SECTOR] != bare[gate:gate + SECTOR]) + [a for a in todo if a != gate]
        with undisturbed(lambda: self.log('asked to stop: not before the write is complete')):
            self._write(plan, order, bare, progress)
        return len(order)

    def _write(self, plan, order, bare, progress):
        now, new, (at, mark) = plan.now, plan.new, plan.marker
        self.piece, started = PAGE, False
        found = self._open(plan)
        try:
            self._prove()
            self._idle(1.0)
            started = True
            for n, a in enumerate(order):
                self._sector(a, bare[a:a + SECTOR], now[a:a + SECTOR] == BLANK)
                self.log('sector %05X written and read back' % a)
                progress(n + 1, len(order))
            self._whole(bare)
            if new[at:at + len(mark)] != bare[at:at + len(mark)]:
                self._mark(at, len(mark), new)
        except (OSError, FlashError) as e:
            if not isinstance(e, Lost):
                self._close(plan, found)
            if not isinstance(e, FlashError):
                e = FlashError('the cable failed (%s)' % e)
            e.started = started
            raise e
        self._close(plan, found)

    def _mark(self, at, n, new):
        """the last step: only the bits of the marker are programmed, nothing is erased"""
        page, gate = at - at % PAGE, at - at % SECTOR
        why = None
        for _ in range(TRIES):
            try:
                self._program(page, b'\xff' * (at - page) + new[at:at + n] + b'\xff' * (page + PAGE - at - n))
                if self.read(gate, SECTOR) == new[gate:gate + SECTOR]:
                    return
                why = 'it reads back other than it was written'
                self.piece = SHORT
            except Lost:
                raise
            except (OSError, FlashError) as e:
                why = str(e)
        raise FlashError('the mark that lets the device start could not be written: %s' % why)
