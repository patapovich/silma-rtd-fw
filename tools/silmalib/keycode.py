# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""What the firmware a board came with does with a table among its constants (spec/update/keys.md KM.PCPORT, KM.PCFIRST): its 8051 code is
followed from the routine that names the table, never run. A firmware may have two sets of keys, one for its inputs and one for its
output, and may read a sector of its own before it takes the set in the code.

    c = Code(flash)
    c.ports(pointer)        the key ports of the chip that what is read at POINTER goes into: a set of 'in', 'out'; empty: not seen
    c.first(pointer)        what the routine asks before it comes to POINTER: None nothing, else a set of the flash banks it reads there
                            (None in it: a bank that was not seen; empty: it asks something that is not the flash)

POINTER is the address of the code that makes the pointer to the table. Banks as the compiler of those firmwares switches them: a stub in the
area that every bank has loads DPTR and jumps to the switch of the bank."""
import re

# KM.PCPORT: the key download ports of the receivers (HDMI, DisplayPort) and of the DisplayPort output, of both dies
PORTS = {0x02C1: 'in', 0x71C1: 'in', 0x72C1: 'in', 0x0B18: 'in', 0xB018: 'in', 0xBB32: 'out'}
FLASH_BANK = 0xFF78                     # the high address byte of the port through which code reads the flash
NEAR = 0x60                             # a reader makes its pointer within so many bytes of its first one
DEEP = 4                                # calls inside calls
STEPS = 4000                            # instructions of one question
RET = (0x22, 0x32, 0x73)
UNKNOWN = None, None, None


def _length(op):
    hi, lo = op >> 4, op & 15
    if lo == 0:
        return (1, 3, 3, 3, 2, 2, 2, 2, 2, 3, 2, 2, 2, 2, 1, 1)[hi]
    if lo == 1:
        return 2
    if lo == 2:
        return (3, 3, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1)[hi]
    if lo == 3:
        return 3 if hi in (4, 5, 6) else 1
    if lo == 4:
        return 3 if hi == 11 else 2 if hi in (2, 3, 4, 5, 6, 7, 9) else 1
    if lo == 5:
        return 3 if hi in (7, 8, 11, 13) else 1 if hi == 10 else 2
    return 3 if hi == 11 else 2 if hi in (7, 8, 10) or hi == 13 and lo > 7 else 1


LENGTH = [_length(op) for op in range(256)]


def _branch(op):
    """where the offset byte of a conditional jump stands, or None"""
    if op in (0x40, 0x50, 0x60, 0x70) or 0xD8 <= op <= 0xDF:
        return 1
    return 2 if op in (0x10, 0x20, 0x30, 0xD5) or 0xB4 <= op <= 0xBF else None


class Code:
    def __init__(self, flash):
        self.f = bytes(flash)

    def _step(self, at):
        """(length, opcode, jumps, call, goes on) of the instruction at a flash address; addresses stay in its bank"""
        f, bank = self.f, at & ~0xFFFF
        op, n = f[at], LENGTH[f[at]]
        near = lambda k: bank | (at + n + (f[at + k] ^ 0x80) - 0x80) & 0xFFFF        # noqa: E731
        if op in (0x02, 0x12) or op & 0x0F == 1:
            to = bank | (f[at + 1] << 8 | f[at + 2] if op in (0x02, 0x12) else (at + 2) & 0xF800 | (op >> 5) << 8 | f[at + 1])
            call = op == 0x12 or op & 0x1F == 0x11
            return n, op, [] if call else [to], to if call else None, call
        if op == 0x80:
            return n, op, [near(1)], None, False
        k = _branch(op)
        return n, op, [near(k)] if k else [], None, op not in RET

    def far(self, at):
        """the routine behind a stub of the area that every bank has, or the address itself"""
        f = self.f
        if f[at] == 0x90 and f[at + 3] == 0x02:
            switch = at & ~0xFFFF | f[at + 4] << 8 | f[at + 5]
            m = re.match(rb'\xe5.\x54\x0f\xc4\xc0\xe0\x74.\xc0\xe0\xc0\x82\xc0\x83\x02(..)', f[switch:switch + 18], re.S)
            if m:
                bank = at & ~0xFFFF | int.from_bytes(m[1], 'big')
                if f[bank:bank + 2] == b'\xf8\x74' and f[bank + 3:bank + 6] == b'\x90\xff\xff' and f[bank + 2] << 16 < len(f):
                    return f[bank + 2] << 16 | f[at + 1] << 8 | f[at + 2]
        return at

    def _starts(self, pointer):
        """{first address of the routine that comes to POINTER: [where it is called]}"""
        f, bank, out = self.f, pointer & ~0xFFFF, {}
        stubs = {}                                      # each bank has its own copy: bank 0 may be gone after a cut
        for m in re.finditer(rb'\x90(..)\x02', f, re.S):
            to = bank | int.from_bytes(m[1], 'big')
            if pointer - NEAR < to <= pointer and self.far(m.start()) == to:
                stubs[m.start()] = to
        for m in re.finditer(rb'[\x12\x02](?=(..))', f, re.S):
            to = m.start() & ~0xFFFF | int.from_bytes(m[1], 'big')
            here = to if pointer - NEAR < to <= pointer else stubs.get(to)
            if here is not None:
                out.setdefault(here, []).append(m.start())
        return {to: calls for to, calls in out.items() if self._reaches(to, pointer)}

    def _reaches(self, at, goal):
        todo, seen = [at], set()
        while todo:
            at = todo.pop()
            while at not in seen and at + 3 < len(self.f):
                if at == goal:
                    return True
                seen.add(at)
                if len(seen) > 2 * NEAR:
                    return False
                n, _, jumps, _, on = self._step(at)
                todo += jumps
                if not on:
                    break
                at += n
        return False

    def _walk(self, start, regs, seen, deep, note, stop=None):
        """follows the code from START, into calls too. REGS: what is known of R6 and R7, and the last known R7 that a call or a long jump on the
        way here was given. NOTE(at, op, regs) sees each instruction"""
        todo = [(start, regs)]
        while todo:
            at, regs = todo.pop()
            while (at, regs) not in seen and at + 3 < len(self.f) and len(seen) < STEPS and at != stop:
                seen.add((at, regs))
                n, op, jumps, call, on = self._step(at)
                note(at, op, regs)
                r6, r7, given = regs
                if op == 0x7E:
                    r6 = self.f[at + 1]
                elif op == 0x7F:
                    r7 = self.f[at + 1]
                elif op & 0x0F in (0x0E, 0x0F) and (op >> 4) in (0x0, 0x1, 0xA, 0xC, 0xD, 0xF):
                    r6, r7 = (None, r7) if op & 1 == 0 else (r6, None)
                passed = r6, r7, given if r7 is None else r7
                todo += [(self.far(to), passed if op == 0x02 else (r6, r7, given)) for to in jumps]
                regs = r6, r7, given
                if call is not None:
                    if deep:
                        self._walk(self.far(call), passed, seen, deep - 1, note)
                    regs = None, None, given
                if not on:
                    break
                at += n

    def _named(self, at, op):
        return self.f[at + 1] << 8 | self.f[at + 2] if op == 0x90 else None

    def ports(self, pointer):
        out = set()

        def note(at, op, regs):
            named = self._named(at, op) or (regs[0] << 8 | regs[1] if None not in regs[:2] else None)
            if named in PORTS:
                out.add(PORTS[named])
        for calls in self._starts(pointer).values():
            for at in calls:
                if self.f[at] == 0x12:
                    self._walk(at + 3, UNKNOWN, set(), DEEP, note)
        return out

    def first(self, pointer):
        banks, asks = set(), False
        for start in self._starts(pointer):
            branches = []
            self._walk(start, UNKNOWN, set(), 0, lambda at, op, regs: _branch(op) and branches.append(at), stop=pointer)
            if branches:
                asks = True
                self._walk(start, UNKNOWN, set(), DEEP, lambda at, op, regs: self._named(at, op) == FLASH_BANK and banks.add(regs[2]), stop=pointer)
        return banks if asks else None
