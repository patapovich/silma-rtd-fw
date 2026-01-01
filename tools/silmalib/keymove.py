# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Where the keys of a board lie in its flash, and the tool that moves them inside the device (spec/update/keys.md; the rules of
this file: "From the computer of a person", KM.PC*). A Silma of layout l0 reads them at the OLD place, a Silma with its updater
(layout l1b) at the NEW one. The firmware a board came with has them as one block among the constants of its code, at another address
in every build, or in a sector of its own that its maker filled: block() finds it by the code that reads it (keycode.py follows that code).

    p = places(root, board)             Places(old, new, ...); None: the board has one place for every firmware, or no keys to keep
    where(p, flash, holds, own)         the place that holds them now (OLD, NEW or the address of a block), or None; Unclear when that would
                                        be a guess. OWN: [(place, key sector)] of the copies made from this device before
    tool(folder, direction)             the 64 KB of bank 0 that move them: 'up' = OLD to NEW, 'down' = the way back, 'in' = a block to a
                                        place, 'out' = from a place into the bytes left empty for the block
    result(records, direction)          what the tool wrote about its work: 'done', 'stop' or None (not yet)

Nothing here says, writes or returns a byte of a key: only where a key sector is, and whether two are equal."""
import collections
import os
import re
import zlib

import fwpkg
from silmalib import keycode

SECTOR = 0x1000
BANK = 0x10000
RECORDS_AT = 0x0F000                    # KM.ALLOW: the tool's own sector
CODE_AT = 0x08000                       # no program of bank 0 alone (the tool, the loader) reaches it, every whole firmware does
RECORD, CHECKED = 16, 11                # KM.REC
VERIFIED, DONE, ALREADY, FAIL, LOST, BOTH = 1, 2, 3, 4, 5, 6
DIRECTION = {'up': 0x55, 'down': 0x44, 'in': 0x49, 'out': 0x4F}
BLANK = b'\xff' * SECTOR

HDCP_TSV = 'spec/board/%s_hdcp.tsv'
MIXED = 40                              # KM.PCBLOCK: a table of a code or a picture has long runs and few values
MANY = 100                              # KM.PCSEEN: 320 port bytes of any key set have about 117 different values of 128
# KM.PCBLOCK: the pointer (R3 = FF, R2, R1) to a constant table plus an index, as the compiler of those firmwares writes it: the low byte of
# the table, then the high byte
POINTERS = [re.compile(p, re.S) for p in (rb'\x24(.)\xf9\x74(.)[\x34-\x3f].?\xfa\x7b\xff', rb'\x24(.)\xf9[\xe4\xe8-\xef]\x34(.)\xfa\x7b\xff',
                                          rb'\x74(.)[\x24-\x2f].?\xf9[\xe4\xe8-\xef]\x34(.)\xfa\x7b\xff')]

Places = collections.namedtuple('Places', 'old new ksv_at ksv_len ksv_ones size')           # size: of the block, KSV and keys
NOWHERE = Places(None, None, 0, 5, 20, 325)              # a board without places: a KSV of the standard, then the port bytes (spec/hdcp/README.md H12, H14)


class Unclear(Exception):
    """two places could be the one with the keys; the text is for the person"""


def places(root, board):
    if not os.path.exists(os.path.join(root, fwpkg.LAYOUT_TSV % board)):
        return None
    lay = fwpkg.layout(board, root)
    if 'keys_start' not in lay:
        return None
    with open(os.path.join(root, HDCP_TSV % board), encoding='utf-8') as fh:
        keys = {row[0]: row[1] for row in (line.split('\t') for line in fh) if len(row) > 1}
    return Places(lay['old_keys_start'], lay['keys_start'], lay['ksv_at'], lay['ksv_len'], lay['ksv_ones'], lay['ksv_len'] + int(keys['keys_len']))


def sector(flash, at):
    return bytes(flash[at:at + SECTOR])


def ones(p, data, at=None):
    """the ones of the KSV of a key sector, or of the one at AT: all that the tool itself looks at (KM.VALID)"""
    at = p.ksv_at if at is None else at
    return sum(bin(b).count('1') for b in data[at:at + p.ksv_len])


def shaped(p, data):
    """KM.PCSHAPE: public properties of every key block: the ones of the KSV, no key byte with its top bit, many values"""
    keys = data[p.ksv_len:p.size]
    return len(data) >= p.size and sum(bin(b).count('1') for b in data[:p.ksv_len]) == p.ksv_ones and max(keys) < 0x80 and len(set(keys)) > MIXED


def valid(p, data):
    return shaped(p, data[p.ksv_at:p.ksv_at + p.size])


def named(flash):
    """{address of a constant table: [where the code makes the pointer to it]}"""
    out = {}
    for form in POINTERS:
        for m in form.finditer(flash):
            out.setdefault((m.start() & ~0xFFFF) + (m[2][0] << 8 | m[1][0]), []).append(m.start())
    return out


def blocks(p, flash, names=None):
    """KM.PCBLOCK: the addresses where the code of a firmware reads a KSV and, by another routine, the keys right after it"""
    names = named(flash) if names is None else names
    return sorted(at for at in names if at + p.ksv_len in names and shaped(p, flash[at:at + p.size]))


def seen(p, flash):
    """KM.PCSEEN: the first place where bytes stand that only a key set looks like, whoever reads them, or None. Not good enough to move them:
    it fits at several addresses in most firmwares, a few bytes apart"""
    n = p.size - p.ksv_len
    for m in re.finditer(rb'[\x00-\x7f]{%d,}' % n, flash):
        for at in range(m.start(), m.end() - n + 1, 16):
            if len(set(flash[at:at + n])) >= MANY:
                return at
    return None


def block(p, flash):
    """where the keys that the firmware in FLASH gives to its inputs stand, or None"""
    names = named(flash)
    found = blocks(p, flash, names)
    if not found:
        return None
    code = keycode.Code(flash)
    inputs = {}                                         # KM.PCPORT; the same keys twice (an image that is there twice) are one set
    for at in found:
        ports = set().union(*(code.ports(q) for q in names[at + p.ksv_len]))
        if not ports:
            raise Unclear('The firmware has keys, and its code does not show what they are for.')
        if 'in' in ports:
            inputs.setdefault(bytes(flash[at:at + p.size]), at)
    if not inputs:
        raise Unclear('The keys in the code of the firmware are for its output, and none for its inputs were seen.')
    if len(inputs) != 1:
        raise Unclear('The firmware has %d sets of keys, and nothing tells which one its inputs use.' % len(found))
    at = min(inputs.values())
    asked = [code.first(q) for q in names[at] + names[at + p.ksv_len]]
    if all(a is None for a in asked):
        return at
    return sector_first(p, flash, at, set().union(*(a or () for a in asked)))


def told(flash):
    """KM.PCBOARD: where the firmware a board came with has its keys, in words for the board file that ./silma learn writes. No place for a
    Silma follows from it"""
    try:
        at = block(NOWHERE, flash)
    except Unclear as e:
        return 'your copy of the flash holds them. ' + str(e)
    if at is None:
        at = seen(NOWHERE, flash)
        return 'none were found in your copy of the flash' if at is None else (
            'something that looks like keys stands near 0x%05X of your copy of the flash, and the code that reads it cannot be seen' % at)
    return 'the firmware it came with has them at 0x%05X, see your copy of the flash. Where a Silma would have them is not decided' % at


def sector_first(p, flash, at, banks):
    """KM.PCFIRST: the code takes the keys at AT only when a sector of its own, in one of BANKS, has none"""
    bank = min(banks, default=None, key=str)
    if len(banks) == 1 and bank and (bank + 1) * BANK <= len(flash):
        starts = [a for a in range(bank * BANK, (bank + 1) * BANK, SECTOR) if ones(p, flash[a:a + p.ksv_len], 0) == p.ksv_ones]
        if not starts:
            return at
        if starts == [bank * BANK] and shaped(p, flash[starts[0]:starts[0] + p.size]):
            return starts[0]
    raise Unclear('The firmware looks for keys at another place before it takes those in its code, and that place cannot be seen for certain.')


def in_place(p, at):
    """does a block at AT touch one of the two key places"""
    return any(q < at + p.size and at < q + SECTOR for q in (p.old, p.new))


def movable(p, at, kept=()):
    """can the tool reach a block at AT, and the way back leave its place empty for it? KEPT: [(start, length)] that no write touches. In bank 0
    beside the tool, see tool_fits()"""
    return at % BANK + p.size <= BANK and not in_place(p, at) and not any(s < at + p.size and at < s + n for s, n in kept)


def stays(p, at):
    """the sectors of bank 0 with a block in them: they stay beside the tool"""
    return range(at - at % SECTOR, at + p.size, SECTOR) if at < BANK else ()


def tool_fits(p, tool_data, move):
    """the tool, its records and the sector that tells a whole firmware are not where the block stays"""
    return all(q not in (RECORDS_AT, CODE_AT) and sector(tool_data, q) == BLANK for at in move[1:] if at not in (p.old, p.new) for q in stays(p, at))


def with_tool(p, flash, tool_data, move):
    """FLASH with the tool in bank 0"""
    out = bytearray(tool_data + flash[BANK:])
    for at in move[1:]:
        for q in stays(p, at) if at not in (p.old, p.new) else ():
            out[q:q + SECTOR] = flash[q:q + SECTOR]
    return bytes(out)


def alone(p, data):
    """the key sector that the tool makes of a block"""
    return b'\xff' * p.ksv_at + bytes(data) + b'\xff' * (SECTOR - p.ksv_at - p.size)


def keys_at(p, flash, at):
    """the key sector as it is at a place, or as the tool would make it of the block at AT"""
    return sector(flash, at) if at in (p.old, p.new) else alone(p, flash[at:at + p.size])


def foreign(flash, holds):
    """no whole Silma: the code of another firmware, or what a cut left of it, may name a block"""
    return holds != 'l1b' and not (holds == 'silma' and sector(flash, CODE_AT) != BLANK)


def after_a_cut(p, flash, found, own):
    """the keys in a flash whose code does not name them: a sector that only the tool makes, else the one set that a copy of this device has at
    the same address. FOUND: {place: its sector}"""
    made = [at for at, data in found.items() if valid(p, data) and data == alone(p, data[p.ksv_at:p.ksv_at + p.size])]
    if made:
        return made[0] if len(made) == 1 else None
    stood = {data: at for at, data in own if at not in (p.old, p.new) and keys_at(p, flash, at) == data}
    return stood.popitem()[1] if len(stood) == 1 else None


def where(p, flash, holds, own=()):
    """the place of the keys in FLASH, by its content alone. HOLDS: what starts there (device.py what_starts). OWN: [(place, key sector)]
    of the copies made from this device before, for the few cases the content does not settle"""
    found = {at: sector(flash, at) for at in (p.old, p.new)}
    if foreign(flash, holds):
        try:
            at, trouble = block(p, flash), None
        except Unclear as e:
            at, trouble = None, e
        if at is None:                                  # KM.PCCUT: the code that named it may be gone
            at = after_a_cut(p, flash, found, own)
        if at is None and trouble:
            raise trouble
        if at is not None:
            made = keys_at(p, flash, at)
            return next((q for q in (p.new, p.old) if found[q] == made), at)            # the tool was there already
    fits = [at for at, data in found.items() if valid(p, data)]
    if len(fits) < 2:
        if not fits and foreign(flash, holds) and seen(p, flash) is not None:
            raise Unclear('Something that looks like keys stands in the flash, and the code that reads it cannot be seen.')
        return fits[0] if fits else None
    if found[p.old] == found[p.new]:                    # a move was cut after its copy
        return p.old
    if holds == 'l1b':                                  # KM.CODE: this layout has code at the old place
        return p.new
    known = [at for at, data in found.items() if any(data == d for _, d in own)]
    if known:
        return known[0]
    if holds in ('silma', 'other') and sector(flash, CODE_AT) != BLANK:         # a whole firmware that reads them at the old place
        return p.old
    raise Unclear('Two places in the flash look like the keys of the board, and nothing tells which one is right.')


def whole_at(p, flash, at):
    """does the place AT hold the keys already? True also for a move that was cut between its copy and the end: both are equal then"""
    data = sector(flash, at)
    return valid(p, data) and data == sector(flash, p.old + p.new - at)


# ---------------------------------------------------------------- the tool
def tool(folder, direction):
    """the tool as `make keymove` leaves it; ValueError when the file is not one"""
    with open(os.path.join(folder, 'km-%s.bin' % direction), 'rb') as fh:
        data = fh.read()
    if len(data) != BANK or data[0] != 0x02 or sector(data, RECORDS_AT) != BLANK:
        raise ValueError('km-%s.bin is not the tool that moves the keys' % direction)
    return data


def records(data):
    """[(kind, direction, step)] of the tool's sector, oldest first: whole records only"""
    out = []
    for at in range(0, len(data), RECORD):
        r = data[at:at + RECORD]
        if r[15] == 0 and r[3] == 1 and zlib.crc32(r[:CHECKED]).to_bytes(4, 'big') == r[CHECKED:CHECKED + 4]:
            out.append((r[0], r[1], r[2]))
    return out


def after(p, flash, move):
    """FLASH as a move leaves it, but for the tool's records"""
    direction, source, place = move
    out = bytearray(flash)
    if direction == 'out':
        out[place:place + p.size] = flash[source + p.ksv_at:source + p.ksv_at + p.size]
    else:
        out[place:place + SECTOR] = keys_at(p, flash, source)
    if direction in ('up', 'down'):
        out[source:source + SECTOR] = BLANK
    return bytes(out)


def touched(p, move):
    """the sectors of both ends of a move"""
    size = {at: SECTOR if at in (p.old, p.new) else p.size for at in move[1:]}
    return sorted({a for at, n in size.items() for a in range(at - at % SECTOR, at + n, SECTOR)})


def result(recs, direction):
    """of the newest record of this direction. A failed copy is tried again by the next start of the tool, so it is no end"""
    kinds = [k for k, d, _ in recs if d == DIRECTION[direction]]
    last = kinds[-1] if kinds else None
    return 'done' if last in (DONE, ALREADY) else 'stop' if last in (LOST, BOTH) else None
