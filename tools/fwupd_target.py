#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""fwupd_target.py - a fake Silma board on DDC/CI for the update host tool: the image's updater (the protocol of
spec/update/protocol.md) over the C update core (lib/upd*.c built with the fake NOR part of tests/host/upd_sim.c as a
shared library), and the loader that installs at the next boot. FakeTarget serves the protocol in Python (the
reference model); CTarget hands every host write to the image's own updater (lib/upd_ci.c behind lib/mccs's framing
check, as svc/svc_ddcci.c does) and keeps only the bus faults here.

Bus faults the tests inject: a NACKed write (the message is not taken), a write the bus delivers twice, a reply
with a broken byte, the erase stall and the install time (transfers NACKed meanwhile), a power cut at program
or erase number N (every transfer fails until boot_up()), the first message of one command or of one data unit lost, a read that comes
before the board loaded the reply (stale: the slave memory still holds the reply before it, UP.T.STALE), and the slave's
poll (poll > 0: a write is taken only once the host has slept poll seconds after it; a second write before that
makes both lost, as two writes in one slave buffer: UP.T.GAP; a write sooner than poll after a read is lost, its
end taken from the read's STOP: UP.T.POST; the host's sleep must be the target's sleep()).
"""
import ctypes
import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fwpkg  # noqa: E402
import fwupd_proto as U  # noqa: E402

P, F = U.P, fwpkg.F
SIZE = 0x100000
ACT_START = 1


class Sim:
    """ctypes view of tests/host/upd_sim.c"""

    def __init__(self, so):
        lib = ctypes.CDLL(so)
        u32, i32, cp = ctypes.c_uint32, ctypes.c_int, ctypes.c_char_p
        lib.sim_flash.restype = ctypes.c_void_p
        lib.sim_power_on.argtypes = [ctypes.c_long]
        lib.sim_state.argtypes = [ctypes.POINTER(ctypes.c_long)]
        lib.sim_state.restype = ctypes.c_long
        lib.sim_boot.argtypes = [ctypes.POINTER(u32)]
        lib.sim_scan.argtypes = [ctypes.POINTER(u32)]
        lib.sim_confirm.argtypes = [u32]
        lib.sim_check.argtypes = [i32, ctypes.POINTER(u32), ctypes.POINTER(u32)]
        lib.sim_commit.argtypes = [i32, u32, i32]
        lib.sim_erase.argtypes = [u32]
        lib.sim_prog.argtypes = [u32, cp, i32]
        lib.sim_crc.argtypes = [u32, u32]
        lib.sim_crc.restype = u32
        lib.sim_slot_base.argtypes = [i32]
        lib.sim_slot_base.restype = u32
        lib.sim_ci_write.argtypes = [cp, i32]
        lib.sim_ci_reply.argtypes = [ctypes.POINTER(ctypes.c_uint8)]
        self.lib = lib
        self.flash = (ctypes.c_uint8 * SIZE).from_address(lib.sim_flash())

    def load(self, image):
        ctypes.memmove(self.flash, bytes(image), SIZE)

    def dump(self):
        return bytes(self.flash)

    def boot(self):
        i = ctypes.c_uint32()
        return self.lib.sim_boot(ctypes.byref(i)), i.value

    def scan(self):
        a = (ctypes.c_uint32 * 6)()
        self.lib.sim_scan(a)
        return {'staged': [a[0], a[1]], 'confirmed': a[2], 'installed': a[3], 'free': a[4], 'bad': a[5]}

    def check(self, slot):
        i, t = ctypes.c_uint32(), ctypes.c_uint32()
        r = self.lib.sim_check(slot, ctypes.byref(i), ctypes.byref(t))
        return r, i.value, t.value

    def dead(self):
        o = ctypes.c_long()
        return self.lib.sim_state(ctypes.byref(o)) < 0, o.value


class FakeTarget:
    """transport (write / read) of a fake board; boot_up() boots it"""

    def __init__(self, sim, nack=0.0, dup=0.0, garble=0.0, seed=1, crash_ids=(), stall=2, install_nacks=5, poll=0.0,
                 drop_cmd=None, stale=0.0, drop_unit=None, crc_s=0.0):
        self.sim, self.rng = sim, random.Random(seed)
        self.poll, self.clock, self.unread, self.lost = poll, 0.0, None, 0
        self.t_read = None                                       # clock at the last read (poll model)
        self.drop_cmd = drop_cmd
        self.drop_unit = drop_unit                               # the first data write at this unit offset is lost
        self.stale, self.mem, self.mem_old = stale, None, None
        self.crc_s, self.crc_end, self.later = crc_s, 0.0, None  # a sector CRC takes so long; its end; its reply until then
        self.nack, self.dup, self.garble = nack, dup, garble
        self.crash_ids = set(crash_ids)
        self.stall, self.install_nacks = stall, install_nacks
        self.busy = 0
        self.dead = True
        self.running = None
        self.boots = []
        self.log = []                    # payloads taken, for the tests
        self.writes = 0
        self.reset_session()

    # ------------------------------------------------------------------ board
    def reset_session(self):
        self.state, self.slot, self.length, self.err = P['ss_idle'], 0xFF, 0, P['err_none']
        self.pending = None

    def boot_up(self, cut_at=0):
        """a boot: the loader (it may install), then the image it starts, which confirms unless it crashes"""
        self.unread = None                                       # the slave buffer does not survive a reset
        self.sim.lib.sim_power_on(cut_at)
        act, iid = self.sim.boot()
        self.running = iid if act == ACT_START else None
        self.boots.append(self.running)
        self.reset_session()
        self.busy = 0
        self.dead = self.sim.dead()[0]
        if self.running and not self.dead and self.running not in self.crash_ids:
            self.sim.lib.sim_confirm(self.running)
            self.dead = self.sim.dead()[0]
        return self.running

    def cut_at_op(self, ops):
        """a power cut at the ops-th program or erase from now"""
        self.sim.lib.sim_power_on(ops)

    def header(self):
        base = fwpkg.layout()['home_bank'] * fwpkg.layout()['bank'] + F['hdr_at']
        return fwpkg.parse_header(bytes(self.sim.flash[base:base + 128]))

    # ------------------------------------------------------------------ transport
    def write(self, frame):
        if self.dead or self.running is None:
            raise IOError('no answer (board without power or no image running)')
        if self.busy:
            self.busy -= 1
            raise IOError('NACK (flash busy)')
        if self.rng.random() < self.nack:
            raise IOError('NACK')
        self.writes += 1
        if self.drop_cmd is not None and frame[2:7] == bytes([P['op_table_write'], P['vcp_ctrl'], 0, 0,
                                                              self.drop_cmd]):
            self.drop_cmd = None                                 # lost on the bus once
            self.lost += 1
            return
        if self.drop_unit is not None and frame[2:4] == bytes([P['op_table_write'], P['vcp_data']]) and \
                (frame[4] << 8 | frame[5]) == self.drop_unit:
            self.drop_unit = None
            self.lost += 1
            return
        if self.pending is not None:
            self.mem = self.pending                              # the last reply the slave memory holds
        self.mem_old = self.mem
        if self.poll:
            self.due()
            if self.unread is not None:                          # two writes in the buffer: neither is taken
                self.unread = None
                self.lost += 2
            elif self.t_read is not None and self.clock - self.t_read < self.poll:
                self.lost += 1                                   # the read's STOP taken as this write's end
            else:
                self.unread = (frame, self.clock)
            return
        self.take(frame)
        if self.rng.random() < self.dup:
            self.take(frame)
        self.dead = self.dead or self.sim.dead()[0]

    def sleep(self, s):
        """the host's sleep: the slave's polls go on"""
        self.clock += s

    def due(self):
        """the poll takes a write the host left alone for poll seconds"""
        if self.unread is not None and self.clock - self.unread[1] >= self.poll:
            frame, self.unread = self.unread[0], None
            self.take(frame)
            self.dead = self.dead or self.sim.dead()[0]

    def take(self, frame):
        """one host write the slave took"""
        payload = U.parse_request(frame)
        if payload is None:
            self.pending = None
            return
        self.handle(payload)

    def read(self, n):
        if self.poll:
            self.due()
            self.t_read = self.clock
        if self.dead or self.running is None:
            raise IOError('no answer')
        if self.busy:
            self.busy -= 1
            raise IOError('NACK (flash busy)')
        if self.later and self.clock >= self.crc_end:
            self.pending, self.later = self.later, None
        if self.stale and self.mem_old is not None and self.rng.random() < self.stale:
            r = bytearray(self.mem_old)                          # read before the board loaded this reply
        else:
            r = bytearray(self.pending or U.NULL_MSG)
        if self.rng.random() < self.garble:
            r[self.rng.randrange(len(r))] ^= 0x20
        return bytes(r[:n])

    # ------------------------------------------------------------------ the updater (protocol.md)
    def handle(self, p):
        self.log.append(p)
        self.later = None                                        # the null message is loaded before the work
        if len(p) == 4 and p[0] == P['op_table_read'] and p[1] == P['vcp_status']:
            off = p[2] << 8 | p[3]
            data = self.status(off)
            self.pending = U.reply(U.status_reply(off, data)) if data is not None else U.NULL_MSG
            if self.crc_s and off >= P['st_sector']:             # one after the other: a request that waited starts then
                self.crc_end = max(self.clock, self.crc_end) + self.crc_s
                self.pending, self.later = None, self.pending
            return
        self.pending = None
        if len(p) >= 5 and p[0] == P['op_table_write'] and p[1] == P['vcp_data']:
            self.data(p)
        elif len(p) >= 5 and p[0] == P['op_table_write'] and p[1] == P['vcp_ctrl'] and p[2:4] == b'\0\0':
            self.command(p[4], p[5:])

    def status(self, off):
        lg = self.sim.scan()
        if off == P['st_identity']:
            h = self.header()
            return bytes([P['proto_version'], h['board'], h['chip'], h['variant'], F['loader_version'], P['data_max'],
                          P['reply_max'], 0xFF])
        if off == P['st_image']:
            h = self.header()
            return bytes(h['version']) + h['build_id']
        if off == P['st_ids']:
            return self.running.to_bytes(4, 'big') + lg['confirmed'].to_bytes(4, 'big')
        if off == P['st_session']:
            return bytes([self.state, self.slot, self.err, lg['free']]) + self.length.to_bytes(3, 'big') + b'\xff'
        if off == P['st_staged']:
            return lg['staged'][0].to_bytes(4, 'big') + lg['staged'][1].to_bytes(4, 'big')
        n = off - P['st_sector']
        sec = fwpkg.layout()['sector']
        if self.state == P['ss_armed'] and 0 <= n and n * sec < self.length:
            return self.sim.lib.sim_crc(self.base() + n * sec, sec).to_bytes(4, 'big')
        return None

    def base(self):
        return self.sim.lib.sim_slot_base(self.slot)

    def data(self, p):
        if self.state != P['ss_armed']:
            self.err = P['err_state']
            return
        body, c = p[2:-2], p[-2] << 8 | p[-1]
        if U.crc16(body) != c or (len(body) - 2) % P['data_unit'] or len(body) < 2 + P['data_unit']:
            self.err = P['err_crc']
            return
        off = (body[0] << 8 | body[1]) * P['data_unit']
        data = body[2:]
        unit = P['data_unit']
        if off + len(data) > (self.length + unit - 1) // unit * unit:     # the last write is padded with 0xFF
            self.err = P['err_range']
            return
        a = self.base() + off
        old = bytes(self.sim.flash[a:a + len(data)])
        if any(o != 0xFF and o != d for o, d in zip(old, data)):
            self.err = P['err_not_erased']                       # UP.T.IDEM: nothing written
            return
        if old == data:
            return
        page = fwpkg.layout()['page']
        i = 0
        while i < len(data):
            n = min(len(data) - i, page - (a + i) % page)
            if self.sim.lib.sim_prog(a + i, data[i:i + n], n) != 0:
                self.err = P['err_flash']
                return
            i += n

    def command(self, cmd, a):
        lg = self.sim.scan()
        if cmd == P['cmd_arm']:
            if len(a) != 8 or a[:4] != bytes([P['arm_magic0'], P['arm_magic1'], P['arm_magic2'], P['arm_magic3']]):
                self.err = P['err_magic']
                return
            slot, length = a[4], int.from_bytes(a[5:8], 'big')
            lay = fwpkg.layout()
            size = {0: lay['stage_a_size'], 1: lay['stage_b_size']}.get(slot, 0)
            if self.state == P['ss_armed'] and slot == self.slot and length == self.length:
                return                                           # the same ARM again (a resent message)
            if slot != lg['free'] or not 0 < length <= size:
                self.err = P['err_slot']                         # UP.T.ALLOW
                return
            self.state, self.slot, self.length, self.err = P['ss_armed'], slot, length, P['err_none']
        elif cmd == P['cmd_erase']:
            sec = fwpkg.layout()['sector']
            if self.state != P['ss_armed'] or len(a) != 1 or a[0] * sec >= self.length:
                self.err = P['err_range'] if self.state == P['ss_armed'] else P['err_state']
                return
            if self.sim.lib.sim_erase(self.base() + a[0] * sec) != 0:
                self.err = P['err_flash']
            self.busy = self.stall                               # FL.STALL: the slave NACKs meanwhile
        elif cmd == P['cmd_commit']:
            if self.state == P['ss_done']:
                return                                           # a resent COMMIT
            if self.state != P['ss_armed'] or len(a) != 5:
                self.err = P['err_state']
                return
            r, iid, total = self.sim.check(self.slot)
            trailer = bytes(self.sim.flash[self.base() + total - 4:self.base() + total]) if total else b''
            if r != 0 or total != self.length or trailer != a[1:5]:
                self.err = P['err_id'] if r == 0x31 else P['err_package']
                return
            if self.sim.lib.sim_commit(self.slot, iid, a[0] & P['commit_install']) != 0:
                self.err = P['err_flash']
                return
            self.state, self.err = P['ss_done'], P['err_none']
            if a[0] & P['commit_install']:
                # the image resets into the loader; the slave is silent while it installs (panel dark)
                self.boot_up()
                self.busy = self.install_nacks
        elif cmd == P['cmd_abort']:
            self.reset_session()


class CTarget(FakeTarget):
    """the same board with the image's updater in C (lib/upd_ci.c): host writes go to sim_ci_write()"""
    NOT_MINE, TAKEN, REPLY, INSTALL = 0, 1, 2, 3

    def boot_up(self, cut_at=0):
        """the image starts its updater (upd_ci_start(): no session, the log read, its own id)"""
        run = super().boot_up(cut_at)
        if run is not None and not self.dead:
            self.sim.lib.sim_ci_start()
        return run

    def take(self, frame):
        payload = U.parse_request(frame)
        if payload is not None:
            self.log.append(payload)
        r = self.sim.lib.sim_ci_write(bytes(frame), len(frame))
        self.pending = None
        if r == self.REPLY:
            out = (ctypes.c_uint8 * P['ci_buf'])()
            self.pending = bytes(out[:self.sim.lib.sim_ci_reply(out)])
        elif r == self.INSTALL:
            self.boot_up()
            self.busy = self.install_nacks
        elif payload is not None and payload[:5] == bytes([P['op_table_write'], P['vcp_ctrl'], 0, 0,
                                                           P['cmd_erase']]):
            self.busy = self.stall                               # FL.STALL: the slave NACKs meanwhile
