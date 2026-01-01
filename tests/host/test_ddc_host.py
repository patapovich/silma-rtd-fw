#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: tools/ddc_host.py (raw DDC/CI on Windows and macOS) against made-up driver libraries. They are real C function pointers
with the argument lists of spec/update/hosts.md, so every call goes through ctypes as it would to a driver; behind them is the
fake board of tools/fwupd_target.py. No real driver, Windows or macOS is in this test.

  * the C structures: size and offsets as the vendors' own headers give them
  * the list of outputs: names, displays that do not answer, which one is picked without --bus
  * a whole first update over each library: on a clean bus, and with refused, lost, doubled and torn messages, an error for a
    message that arrived, and broken replies
  * what goes to the bus: DDC/CI's address only (and EDID reads), at most 16 bytes behind the source byte
  * the refusals, and tools/silma_update.py loads without Linux's fcntl

usage: test_ddc_host.py LIBUPD_SIM_SO VECTOR_DIR"""
import ctypes as C
import os
import random
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.dirname(os.path.abspath(__file__))]
import ddc_host as H  # noqa: E402
import fwpkg  # noqa: E402
import fwupd_target as T  # noqa: E402
import silma_update as S  # noqa: E402
from test_silma_update import board, outside_same  # noqa: E402

fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def refused(call, *a):
    try:
        call(*a)
    except OSError as e:
        return str(e)
    return ''


def edid(maker='SMF', name='Silma'):
    e = bytearray(H.EDID_HEAD + bytes(120))
    v = sum((ord(c) - 64) << s for c, s in zip(maker, (10, 5, 0)))
    e[8:10] = v.to_bytes(2, 'big')
    e[54:72] = b'\0\0\0\xfc\0' + (name + '\n').encode().ljust(13)
    e[127] = -sum(e) & 0xFF
    return bytes(e)


class Wire:
    """the cable to one display: what a driver puts on it, and what goes wrong there. True = the driver says it went well"""

    def __init__(self, target=None, edid=None, bad=0.0, seed=1):
        self.target, self.edid, self.bad, self.rng = target, edid, bad, random.Random(seed)
        self.seen, self.longest = {}, 0

    def hit(self, what):
        yes = self.rng.random() < self.bad
        if yes:
            self.seen[what] = self.seen.get(what, 0) + 1
        return yes

    def write(self, frame):
        self.longest = max(self.longest, len(frame))
        if self.target is None:
            return False
        if self.hit('lost'):
            return True
        try:
            if self.hit('torn'):
                self.target.write(frame[:self.rng.randrange(1, len(frame))])
                return self.rng.random() < 0.5
            self.target.write(frame)
            if self.hit('doubled'):
                self.target.write(frame)
        except OSError:
            return False
        return not self.hit('error for a good one')

    def read(self, n):
        try:
            r = self.target.read(n) if self.target else None
        except OSError:
            r = None
        if r is None or self.hit('read refused'):
            return None
        r = bytearray(r.ljust(n, b'\xff'))
        if self.hit('reply broken'):
            r[self.rng.randrange(3)] ^= 0x10
        return bytes(r)


# ---------------------------------------------------------------- the made-up libraries
class FakeNvidia:
    """nvapi64.dll with one card and an output for each wire"""

    def __init__(self, wires, calls=True):
        self.wires, self.addrs, self.keep = wires, set(), {}
        table = {'init': lambda: 0, 'display': self.display, 'gpus': self.gpus, 'output': self.output, 'edid': self.edid,
                 'read': self.read, 'write': self.write}
        for name, (number, args) in H.Nvidia.CALLS.items():
            self.keep[number] = C.CFUNCTYPE(C.c_int32, *args)(table[name])
        self.nvapi_QueryInterface = C.CFUNCTYPE(C.c_void_p, C.c_uint32)(
            lambda n: C.cast(self.keep[n], C.c_void_p).value if calls and n in self.keep else None)

    def display(self, i, out):
        if i >= len(self.wires):
            return -7
        out[0] = 0x1000 + i
        return 0

    def gpus(self, display, out, n):
        out[0], n[0] = 0x77, 1
        return 0

    def output(self, display, out):
        out[0] = 1 << (display - 0x1000)
        return 0

    def wire(self, gpu, mask):
        assert gpu == 0x77 and mask & (mask - 1) == 0
        return self.wires[mask.bit_length() - 1]

    def edid(self, gpu, mask, e):
        w = self.wire(gpu, mask)
        if e[0].version != 0x30110 or w.edid is None:
            return -1
        e[0].n = len(w.edid)
        C.memmove(e[0].data, w.edid, len(w.edid))
        return 0

    def write(self, gpu, x):
        x = x[0]
        if x.version != 0x30040 or x.ddc != 1 or x.reg_n != 1 or x.speed_old != 0xFFFF or x.n > 16:
            return -5
        self.addrs.add(x.addr)
        return 0 if self.wire(gpu, x.mask).write(C.string_at(x.reg, 1) + C.string_at(x.data, x.n)) else -1

    def read(self, gpu, x):
        x = x[0]
        if x.version != 0x30040 or x.ddc != 1 or x.reg_n or x.reg:
            return -5
        self.addrs.add(x.addr)
        r = self.wire(gpu, x.mask).read(x.n)
        if r is None:
            return -1
        C.memmove(x.data, r, x.n)
        return 0


class FakeAmd:
    """atiadlxx.dll with two entries for one card: both list every display, each display belongs to the second one"""

    def __init__(self, wires):
        self.wires, self.addrs = wires, set()
        for name, args in H.Amd.CALLS.items():
            setattr(self, name, C.CFUNCTYPE(C.c_int, *args)(getattr(self, name[4:])))

    def Main_Control_Create(self, alloc, connected):
        self.alloc = C.CFUNCTYPE(C.c_void_p, C.c_int)(C.cast(alloc, C.c_void_p).value)
        return 0

    def Adapter_NumberOfAdapters_Get(self, n):
        n[0] = 3
        return 0

    def Adapter_AdapterInfo_Get(self, cards, size):
        if size != 3 * 1572:
            return -4
        for i in range(3):
            cards[i].index, cards[i].present = i + 4, i < 2
        return 0

    def Display_DisplayInfo_Get(self, card, n, out, force):
        size = C.sizeof(H.AdlDisplay)
        at = self.alloc(size * (len(self.wires) + 1))
        shows = (H.AdlDisplay * (len(self.wires) + 1)).from_address(at)
        for i, d in enumerate(shows):
            d.logical, d.adapter, d.value = i, 5, 1 if i < len(self.wires) else 0     # the last one: a socket without a display
        n[0], out[0] = len(shows), C.cast(at, C.POINTER(H.AdlDisplay))
        return 0

    def Display_EdidData_Get(self, card, i, e):
        if card != 5 or e[0].size != 288 or self.wires[i].edid is None:
            return -1
        C.memmove(e[0].data, self.wires[i].edid, len(self.wires[i].edid))
        return 0

    def Display_DDCBlockAccess_Get(self, card, i, option, command, n, out, back_n, back):
        out, w = C.string_at(out, n), self.wires[i]
        assert card == 5 and option == 0 and command == 0
        self.addrs.add(out[0])
        if not back:
            return 0 if back_n[0] == 0 and w.write(out[1:]) else -1
        r = w.read(back_n[0]) if n == 1 else None
        if r is None:
            return -1
        C.memmove(back, r, len(r))
        return 1                                        # ADL_OK_WARNING: not an error


class FakeMac:
    """IOKit and CoreFoundation: a proxy for each wire (the second one behind the HDMI converter) and one of the built-in screen"""

    def __init__(self, wires):
        self.wires, self.addrs, self.live, self.next = wires, set(), {}, 0x5000
        self.todo = [('proxy', None)] + [('proxy', i) for i in range(len(wires))]
        for name, (back, *args) in list(H.Mac.CALLS['io'].items()) + list(H.Mac.CALLS['cf'].items()):
            setattr(self, name, C.CFUNCTYPE(back, *args)(getattr(self, '_' + name)))

    def new(self, thing):
        self.next += 1
        self.live[self.next] = thing
        return self.next

    def _IOServiceMatching(self, name):
        return self.new(name)

    def _IOServiceGetMatchingServices(self, port, match, it):
        if self.live.pop(match) != b'DCPAVServiceProxy':
            return 5
        it[0] = self.new('iterator')
        return 0

    def _IOIteratorNext(self, it):
        return self.new(self.todo.pop(0)) if self.todo else 0

    def _IOObjectRelease(self, x):
        del self.live[x]
        return 0

    def _IORegistryEntryGetParentEntry(self, x, plane, up):
        assert plane == b'IOService'
        up[0] = self.new(('parent', self.live[x][1]))
        return 0

    def _IORegistryEntryCreateCFProperty(self, x, key, alloc, options):
        (kind, i), key = self.live[x], self.live[key]
        v = {('proxy', b'Location'): b'Embedded' if i is None else b'External',
             ('parent', b'EPICProviderClass'): b'AppleDCPMCDP29XX' if i == 1 else 7}.get((kind, key))
        return None if v is None else self.new(v)

    def _IOAVServiceCreateWithService(self, alloc, x):
        return 0x9000 + self.live[x][1]

    def _IOAVServiceReadI2C(self, service, addr, offset, buf, n):
        w = self.wires[service - 0x9000]
        self.addrs.add(addr)
        r = (w.edid if offset == 0 and n == 128 else None) if addr == 0x50 else w.read(n)
        if r is None:
            return 0xE00002BC - (1 << 32)
        C.memmove(buf, r, n)
        return 0

    def _IOAVServiceWriteI2C(self, service, addr, offset, buf, n):
        self.addrs.add(addr)
        return 0 if self.wires[service - 0x9000].write(bytes([offset]) + C.string_at(buf, n)) else 0xE00002BC - (1 << 32)

    def _CFStringCreateWithCString(self, alloc, text, encoding):
        return self.new(text)

    def _CFStringGetCString(self, x, buf, n, encoding):
        C.memmove(buf, self.live[x] + b'\0', len(self.live[x]) + 1)
        return 1

    def _CFRelease(self, x):
        del self.live[x]

    def _CFGetTypeID(self, x):
        return 7 if isinstance(self.live[x], bytes) else 8

    def _CFStringGetTypeID(self):
        return 7


def windows(lib, only):
    """load() of a Windows that has one of the two drivers"""
    def load(name):
        if name != only:
            raise FileNotFoundError(name)
        return lib
    return H.windows_apis(load)


MAKE = {'NVIDIA': (FakeNvidia, lambda lib: windows(lib, 'nvapi64.dll')), 'AMD': (FakeAmd, lambda lib: windows(lib, 'atiadlxx.dll')),
        'Mac': (FakeMac, lambda lib: H.mac_apis('arm64', lambda path: lib))}


def layouts():
    """sizes and offsets that gcc gives for the vendors' headers (spec/update/hosts.md)"""
    for t, size, places in ((H.NvI2c, 64, {'addr': 9, 'reg': 16, 'reg_n': 24, 'data': 32, 'n': 40, 'speed_old': 44, 'speed': 48, 'port': 52,
                                           'port_set': 56}),
                            (H.NvEdid, 272, {'n': 260, 'offset': 268}),
                            (H.AdlAdapter, 1572, {'bus': 264, 'name': 280, 'present': 792, 'exist': 796, 'os_index': 1568}),
                            (H.AdlDisplay, 552, {'name': 20, 'value': 548}), (H.AdlEdid, 288, {'data': 16})):
        check(C.sizeof(t) == size, '%s: %d bytes, the header has %d' % (t.__name__, C.sizeof(t), size))
        for field, at in places.items():
            check(getattr(t, field).offset == at, '%s.%s at %d, the header has it at %d' % (t.__name__, field, getattr(t, field).offset, at))


def main():
    so, vec = sys.argv[1], sys.argv[2]
    pk = {n: open(os.path.join(vec, n + '.slmp'), 'rb').read() for n in ('old', 'new')}
    old, new = (fwpkg.parse(pk[n])['image']['id'] for n in ('old', 'new'))
    layouts()
    sim = T.Sim(so)
    hdr = {'NVIDIA': {0x6E, 0x6F}, 'AMD': {0x6E, 0x6F}, 'Mac': {0x37, 0x50}}
    for name, (fake, start) in MAKE.items():
        for bad in (0.0, 0.03):
            before = board(sim, vec)
            t = T.CTarget(sim)
            t.boot_up()
            wire = Wire(t, edid(), bad, seed=7)
            others = [Wire(None, edid('DEL', 'Other')), None, Wire(None, None)]
            others[1] = wire
            lib = fake([others[0], wire, others[2]] if name != 'Mac' else [wire, others[0], others[2]])
            outs = H.number(start(lib))
            check([o.names() for o in outs].count(('SMF', 'Silma')) == 1 and len(outs) == 3 and [o.number for o in outs] == [1, 2, 3],
                  '%s: outputs %s' % (name, [o.text() for o in outs]))
            check('cannot be read' in outs[2].text(), '%s: an output without an EDID is listed' % name)
            if name == 'Mac':
                check(not {k: v for k, v in lib.live.items()}, 'Mac: everything released: %s' % lib.live)
            out = H.pick(outs)
            c = S.Client(out.open(), sleep=lambda s: None)
            got = S.upload(c, pk['new'], previous=pk['old'])
            check(got == new and outside_same(before, sim.dump()), '%s, bad %.2f: the update ends with %08X' % (name, bad, got))
            check(lib.addrs == hdr[name], '%s: addresses %s' % (name, sorted(map(hex, lib.addrs))))
            check(wire.longest == 17, '%s: the longest message has %d bytes' % (name, wire.longest))
            check(not bad or len(wire.seen) == 6, '%s: every fault was there: %s' % (name, wire.seen))
            print('test_ddc_host [%s]: update runs, %d messages, %d asked again, faults %s' % (name, c.sent, c.failed, wire.seen))
            check('failed' in refused(H.pick(outs, 3).open().write, b'\x51\x81\x07\x00'), '%s: no answer is an OSError' % name)
            check('failed' in refused(H.pick(outs, 3).open().read, 12), '%s: a refused read is an OSError' % name)
    # the converter of a Mac's HDMI socket has its own address
    lib = FakeMac([Wire(), Wire(None, edid())])
    outs = H.number(H.mac_apis('arm64', lambda path: lib))
    refused(H.pick(outs).open().write, b'\x51\x81\x07\x00')
    check(0xB7 in lib.addrs and 0x37 not in lib.addrs, 'Mac: the converter answers at B7: %s' % lib.addrs)

    # ---- which output
    outs = H.number([H.Nvidia(FakeNvidia([Wire(None, edid()), Wire(None, edid('DEL')), Wire(None, edid())]))])
    check('more than one' in refused(H.pick, outs) and H.pick(outs, 3) is outs[2] and 'no output 4' in refused(H.pick, outs, 4),
          'two Silmas: the person says which')
    check('no display here' in refused(H.pick, outs[1:2]), 'no Silma: refused')
    broken = bytearray(edid())
    broken[20] ^= 1
    check(H.edid_names(bytes(broken)) is None and H.edid_names(b'') is None, 'a broken EDID has no name')

    # ---- a computer that cannot
    check('no NVIDIA or AMD' in refused(H.windows_apis, windows_none), 'Windows without either driver')
    check('no I2C calls' in refused(windows, FakeNvidia([], calls=False), 'nvapi64.dll'), 'a driver without the calls')
    check('Apple chip' in refused(H.mac_apis, 'x86_64'), 'a Mac with an Intel chip')
    check('does not know' in refused(H.outputs, 'plan9'), 'another system')
    run = subprocess.run([sys.executable, '-c', 'import sys; sys.modules["fcntl"] = None; sys.path.insert(0, %r); import silma_update, ddc_host'
                          % os.path.join(ROOT, 'tools')], capture_output=True, text=True)
    check(run.returncode == 0, 'silma_update.py loads without fcntl: %s' % run.stderr[-300:])
    check(old != new, 'two images')
    print('test_ddc_host: %s' % ('%d FAILED' % fails if fails else 'all passed'))
    return 1 if fails else 0


def windows_none(name):
    raise FileNotFoundError(name)


if __name__ == '__main__':
    sys.exit(main())
