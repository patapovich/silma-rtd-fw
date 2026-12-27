#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""ddc_host.py - the display outputs of this computer and raw DDC/CI over them (spec/update/hosts.md).

outputs() lists what this computer has a display on: Linux by /sys/class/drm and i2c-dev, Windows by the libraries that come with
the NVIDIA and AMD graphics drivers, a Mac with an Apple chip by IOKit. Output.open() gives a transport for silma_update.Client:
write(frame) sends one DDC/CI message, read(n) reads one reply, and both raise OSError when the bus or the driver says no.

A driver may send a refused message again by itself, and it may say "sent" for one that was lost: the update protocol takes both
(UP.T.IDEM, UP.T.VERIFY). Nothing here writes to an address other than DDC/CI's."""
import ctypes as C
import errno
import glob
import os
import platform
import re
import sys

DDC_W, DDC_R = 0x6E, 0x6F                       # the slave 0x37 as a write and a read put it on the bus
DDC_ADDR = DDC_W >> 1
SOURCE = 0x51                                   # DDC/CI: the first byte of every host message
MAKER = 'SMF'                                   # spec/board/*_edid.tsv: mfg
EDID_HEAD = b'\x00\xff\xff\xff\xff\xff\xff\x00'
EDID_BLOCK = 128


class HostError(OSError):
    """this computer cannot do it; the text is for the person"""


def failed(what, code):
    return OSError(errno.EIO, '%s failed (%s)' % (what, code))


def edid_names(edid):
    """(maker, name) of an EDID, or None when it is not a whole one"""
    if not edid or len(edid) < EDID_BLOCK or edid[:8] != EDID_HEAD or sum(edid[:EDID_BLOCK]) & 0xFF:
        return None
    v = edid[8] << 8 | edid[9]
    maker = ''.join(chr(64 + (v >> s & 31)) for s in (10, 5, 0))
    for at in range(54, 126, 18):
        if edid[at:at + 4] == b'\0\0\0\xfc':
            return maker, bytes(edid[at + 5:at + 18]).split(b'\n')[0].decode('ascii', 'replace').strip()
    return maker, ''


class Output:
    """a display output: number (what --bus takes), place (its name on this computer), edid (bytes or None), open()"""

    def __init__(self, number, place, edid, opener):
        self.number, self.place, self.edid, self.open = number, place, edid, opener

    def names(self):
        return edid_names(self.edid)

    def silma(self):
        n = self.names()
        return bool(n) and n[0] == MAKER

    def text(self):
        n = self.names()
        return '%3d  %-24s %s' % (self.number, self.place, ('%s %s' % n).strip() if n else 'its EDID cannot be read')


# ---------------------------------------------------------------- Linux
def linux_outputs(drm='/sys/class/drm'):
    from silma_update import I2cDev
    out = []
    for path in sorted(glob.glob(os.path.join(drm, 'card*-*'))):
        found = glob.glob(os.path.join(path, 'ddc', 'i2c-dev', 'i2c-*')) + glob.glob(os.path.join(path, 'i2c-*'))
        bus = [int(m.group(1)) for m in (re.search(r'i2c-(\d+)$', p) for p in found) if m]
        try:
            with open(os.path.join(path, 'edid'), 'rb') as fh:
                edid = fh.read()
        except OSError:
            continue
        if bus and edid:                         # an output without a display has an empty EDID
            out.append(Output(bus[0], os.path.basename(path), edid, lambda n=bus[0]: I2cDev(n)))
    return out


# ---------------------------------------------------------------- Windows, NVIDIA
class NvI2c(C.Structure):
    _fields_ = [('version', C.c_uint32), ('mask', C.c_uint32), ('ddc', C.c_uint8), ('addr', C.c_uint8), ('reg', C.c_void_p),
                ('reg_n', C.c_uint32), ('data', C.c_void_p), ('n', C.c_uint32), ('speed_old', C.c_uint32), ('speed', C.c_int32),
                ('port', C.c_uint8), ('port_set', C.c_uint32)]


class NvEdid(C.Structure):
    _fields_ = [('version', C.c_uint32), ('data', C.c_uint8 * 256), ('n', C.c_uint32), ('id', C.c_uint32), ('offset', C.c_uint32)]


class Nvidia:
    """NVAPI: one call of the library gives the others by number"""
    LIBS = ('nvapi64.dll',)
    GPUS = 64
    SPEED_OLD = 0xFFFF                          # "deprecated": the driver looks at the new field, 0 = its default speed
    CALLS = {'init': (0x0150E828, ()),
             'display': (0x9ABDD40D, (C.c_uint32, C.POINTER(C.c_void_p))),
             'gpus': (0x34EF9506, (C.c_void_p, C.POINTER(C.c_void_p), C.POINTER(C.c_uint32))),
             'output': (0xD995937E, (C.c_void_p, C.POINTER(C.c_uint32))),
             'edid': (0x37D32E69, (C.c_void_p, C.c_uint32, C.POINTER(NvEdid))),
             'read': (0x2FDE12C5, (C.c_void_p, C.POINTER(NvI2c))),
             'write': (0xE812EB07, (C.c_void_p, C.POINTER(NvI2c)))}

    def __init__(self, lib):
        query = lib.nvapi_QueryInterface
        query.restype, query.argtypes = C.c_void_p, [C.c_uint32]
        self.call = {}
        for name, (number, args) in self.CALLS.items():
            at = query(number)
            if not at:
                raise HostError('the NVIDIA driver of this computer has no I2C calls')
            self.call[name] = C.CFUNCTYPE(C.c_int32, *args)(at)
        if self.call['init']():
            raise HostError('the NVIDIA driver of this computer does not start')

    def outputs(self):
        for i in range(self.GPUS):
            display, gpus, n, mask = C.c_void_p(), (C.c_void_p * self.GPUS)(), C.c_uint32(), C.c_uint32()
            if self.call['display'](i, C.byref(display)):
                return
            if self.call['gpus'](display, gpus, C.byref(n)) or not n.value or self.call['output'](display, C.byref(mask)):
                continue
            yield 'NVIDIA output %d' % (i + 1), self.edid(gpus[0], mask.value), lambda g=gpus[0], m=mask.value: NvidiaBus(self, g, m)

    def edid(self, gpu, mask):
        e = NvEdid(version=C.sizeof(NvEdid) | 3 << 16)
        return None if self.call['edid'](gpu, mask, C.byref(e)) else bytes(e.data)


class NvidiaBus:
    def __init__(self, api, gpu, mask):
        self.api, self.gpu, self.mask = api, gpu, mask

    def _do(self, what, addr, reg, data):
        x = NvI2c(version=C.sizeof(NvI2c) | 3 << 16, mask=self.mask, ddc=1, addr=addr, reg=C.addressof(reg) if reg else None,
                  reg_n=len(reg) if reg else 0, data=C.addressof(data), n=len(data), speed_old=Nvidia.SPEED_OLD)
        r = self.api.call[what](self.gpu, C.byref(x))
        if r:
            raise failed('NVIDIA I2C ' + what, r)

    def write(self, frame):
        # the source byte as the "register": with one the driver takes 16 bytes of data, and a full message has just these
        self._do('write', DDC_W, (C.c_uint8 * 1)(frame[0]), (C.c_uint8 * (len(frame) - 1))(*frame[1:]))

    def read(self, n):
        data = (C.c_uint8 * n)()
        self._do('read', DDC_R, None, data)     # no register: nothing goes to the display before the read
        return bytes(data)


# ---------------------------------------------------------------- Windows, AMD
class AdlAdapter(C.Structure):
    _fields_ = [('size', C.c_int), ('index', C.c_int), ('udid', C.c_char * 256), ('bus', C.c_int), ('device', C.c_int),
                ('function', C.c_int), ('vendor', C.c_int), ('name', C.c_char * 256), ('display', C.c_char * 256),
                ('present', C.c_int), ('exist', C.c_int), ('driver', C.c_char * 256), ('driver_ext', C.c_char * 256),
                ('pnp', C.c_char * 256), ('os_index', C.c_int)]


class AdlDisplay(C.Structure):
    _fields_ = [('logical', C.c_int), ('physical', C.c_int), ('adapter', C.c_int), ('physical_adapter', C.c_int),
                ('controller', C.c_int), ('name', C.c_char * 256), ('maker', C.c_char * 256), ('type', C.c_int),
                ('output', C.c_int), ('connector', C.c_int), ('mask', C.c_int), ('value', C.c_int)]


class AdlEdid(C.Structure):
    _fields_ = [('size', C.c_int), ('flag', C.c_int), ('n', C.c_int), ('block', C.c_int), ('data', C.c_uint8 * 256),
                ('reserved', C.c_int * 4)]


ADL_ALLOC = C.CFUNCTYPE(C.c_void_p, C.c_int)


class Amd:
    """ADL: its lists come in memory that we give; a result below 0 is an error"""
    LIBS = ('atiadlxx.dll',)
    CONNECTED = 1
    CALLS = {'ADL_Main_Control_Create': (ADL_ALLOC, C.c_int),
             'ADL_Adapter_NumberOfAdapters_Get': (C.POINTER(C.c_int),),
             'ADL_Adapter_AdapterInfo_Get': (C.POINTER(AdlAdapter), C.c_int),
             'ADL_Display_DisplayInfo_Get': (C.c_int, C.POINTER(C.c_int), C.POINTER(C.POINTER(AdlDisplay)), C.c_int),
             'ADL_Display_EdidData_Get': (C.c_int, C.c_int, C.POINTER(AdlEdid)),
             'ADL_Display_DDCBlockAccess_Get': (C.c_int, C.c_int, C.c_int, C.c_int, C.c_int, C.c_void_p, C.POINTER(C.c_int), C.c_void_p)}

    def __init__(self, lib):
        self.call, self.memory = {}, []
        for name, args in self.CALLS.items():
            fn = getattr(lib, name, None)
            if fn is None:
                raise HostError('the AMD driver of this computer has no DDC calls')
            fn.restype, fn.argtypes = C.c_int, list(args)
            self.call[name] = fn
        self.alloc = ADL_ALLOC(self._alloc)     # kept: the library calls it later too
        if self.call['ADL_Main_Control_Create'](self.alloc, 1) < 0:
            raise HostError('the AMD driver of this computer does not start')

    def _alloc(self, n):
        self.memory.append(C.create_string_buffer(max(n, 1)))
        return C.addressof(self.memory[-1])

    def outputs(self):
        n = C.c_int()
        if self.call['ADL_Adapter_NumberOfAdapters_Get'](C.byref(n)) < 0 or n.value <= 0:
            return
        cards = (AdlAdapter * n.value)()
        if self.call['ADL_Adapter_AdapterInfo_Get'](cards, C.sizeof(cards)) < 0:
            return
        for card in cards:
            count, shows = C.c_int(), C.POINTER(AdlDisplay)()
            if not card.present or self.call['ADL_Display_DisplayInfo_Get'](card.index, C.byref(count), C.byref(shows), 0) < 0:
                continue
            for k in range(count.value):
                d = shows[k]
                # every adapter entry lists the displays of the whole card: each one counts at the entry it belongs to
                if d.value & self.CONNECTED and d.adapter == card.index:
                    yield 'AMD output %d.%d' % (card.index, d.logical), self.edid(card.index, d.logical), \
                        lambda a=card.index, i=d.logical: AmdBus(self, a, i)

    def edid(self, card, display):
        e = AdlEdid(size=C.sizeof(AdlEdid))
        return None if self.call['ADL_Display_EdidData_Get'](card, display, C.byref(e)) < 0 else bytes(e.data)


class AmdBus:
    def __init__(self, api, card, display):
        self.api, self.card, self.display = api, card, display

    def _do(self, what, out, back):
        send, n = (C.c_uint8 * len(out))(*out), C.c_int(len(back) if back else 0)
        r = self.api.call['ADL_Display_DDCBlockAccess_Get'](self.card, self.display, 0, 0, len(out), send, C.byref(n), back)
        if r < 0:
            raise failed('AMD DDC ' + what, r)

    def write(self, frame):
        self._do('write', bytes([DDC_W]) + bytes(frame), None)

    def read(self, n):
        back = (C.c_uint8 * n)()
        self._do('read', bytes([DDC_R]), back)
        return bytes(back)


# ---------------------------------------------------------------- macOS on an Apple chip
class Mac:
    """IOKit's IOAVService calls: not in Apple's documentation, used by every open DDC tool for these Macs"""
    PROXY, OUTSIDE = b'DCPAVServiceProxy', b'External'
    BRIDGE, BRIDGE_ADDR = b'AppleDCPMCDP29XX', 0xB7                 # the built-in HDMI socket of some Macs: a converter answers there
    EDID_ADDR = 0x50
    UTF8 = 0x08000100
    PLANE = b'IOService'
    U, P, S = C.c_uint32, C.c_void_p, C.c_char_p
    CALLS = {'io': {'IOServiceMatching': (P, S), 'IOServiceGetMatchingServices': (C.c_int, U, P, C.POINTER(U)), 'IOIteratorNext': (U, U),
                    'IOObjectRelease': (C.c_int, U), 'IORegistryEntryGetParentEntry': (C.c_int, U, S, C.POINTER(U)),
                    'IORegistryEntryCreateCFProperty': (P, U, P, P, U), 'IOAVServiceCreateWithService': (P, P, U),
                    'IOAVServiceReadI2C': (C.c_int, P, U, U, P, U), 'IOAVServiceWriteI2C': (C.c_int, P, U, U, P, U)},
             'cf': {'CFStringCreateWithCString': (P, P, S, U), 'CFStringGetCString': (C.c_ubyte, P, P, C.c_long, U), 'CFRelease': (None, P),
                    'CFGetTypeID': (C.c_ulong, P), 'CFStringGetTypeID': (C.c_ulong,)}}

    def __init__(self, io, cf):
        self.call = {}
        for lib, calls in ((io, self.CALLS['io']), (cf, self.CALLS['cf'])):
            for name, (back, *args) in calls.items():
                fn = getattr(lib, name, None)
                if fn is None:
                    raise HostError('this macOS has no %s: its DDC calls are gone or have another name' % name)
                fn.restype, fn.argtypes = back, args
                self.call[name] = fn

    def word(self, entry, key):
        """a property of a registry entry when it is a text, else None"""
        c = self.call
        k = c['CFStringCreateWithCString'](None, key, self.UTF8)
        v = c['IORegistryEntryCreateCFProperty'](entry, k, None, 0)
        c['CFRelease'](k)
        if not v:
            return None
        buf = C.create_string_buffer(256)
        ok = c['CFGetTypeID'](v) == c['CFStringGetTypeID']() and c['CFStringGetCString'](v, buf, len(buf), self.UTF8)
        c['CFRelease'](v)
        return buf.value if ok else None

    def bridge(self, entry):
        up = C.c_uint32()
        if self.call['IORegistryEntryGetParentEntry'](entry, self.PLANE, C.byref(up)):
            return False
        yes = self.word(up.value, b'EPICProviderClass') == self.BRIDGE
        self.call['IOObjectRelease'](up.value)
        return yes

    def outputs(self):
        c, it = self.call, C.c_uint32()
        if c['IOServiceGetMatchingServices'](0, c['IOServiceMatching'](self.PROXY), C.byref(it)):
            return
        n = 0
        while True:
            entry = c['IOIteratorNext'](it.value)
            if not entry:
                break
            service = c['IOAVServiceCreateWithService'](None, entry) if self.word(entry, b'Location') == self.OUTSIDE else None
            if service:
                n += 1
                bus = MacBus(self, service, self.BRIDGE_ADDR if self.bridge(entry) else DDC_ADDR)
                yield 'Mac output %d' % n, self.edid(service), lambda b=bus: b
            c['IOObjectRelease'](entry)
        c['IOObjectRelease'](it.value)

    def edid(self, service):
        buf = (C.c_uint8 * EDID_BLOCK)()
        return None if self.call['IOAVServiceReadI2C'](service, self.EDID_ADDR, 0, buf, len(buf)) else bytes(buf)


class MacBus:
    def __init__(self, api, service, addr):
        self.api, self.service, self.addr = api, service, addr

    def write(self, frame):
        data = (C.c_uint8 * (len(frame) - 1))(*frame[1:])
        r = self.api.call['IOAVServiceWriteI2C'](self.service, self.addr, frame[0], data, len(data))
        if r:
            raise failed('IOAVServiceWriteI2C', '%08X' % (r & 0xFFFFFFFF))

    def read(self, n):
        data = (C.c_uint8 * n)()
        r = self.api.call['IOAVServiceReadI2C'](self.service, self.addr, 0, data, n)
        if r:
            raise failed('IOAVServiceReadI2C', '%08X' % (r & 0xFFFFFFFF))
        return bytes(data)


# ---------------------------------------------------------------- this computer
def windows_apis(load=None):
    if C.sizeof(C.c_void_p) != 8:
        raise HostError('this needs a 64-bit Python')
    load = load or C.CDLL                           # there is one calling convention in 64-bit Windows
    out, why = [], []
    for api in (Nvidia, Amd):
        for name in api.LIBS:
            try:
                out.append(api(load(name)))
            except HostError as e:
                why.append(str(e))
            except OSError:
                continue                            # no such driver here
    if not out:
        raise HostError('; '.join(why) or 'there is no NVIDIA or AMD graphics driver on this computer. The tool cannot use the display '
                        'outputs of an Intel graphics chip under Windows yet')
    return out


def mac_apis(machine=None, load=C.CDLL):
    if (machine or platform.machine()) != 'arm64':
        raise HostError('on a Mac this needs an Apple chip (and a Python for it, not one for Intel)')
    path = '/System/Library/Frameworks/%s.framework/%s'
    return [Mac(load(path % ('IOKit', 'IOKit')), load(path % ('CoreFoundation', 'CoreFoundation')))]


def outputs(system=sys.platform):
    """the outputs of this computer that have a display"""
    if system.startswith('linux'):
        return linux_outputs()
    if system not in ('win32', 'darwin'):
        raise HostError('this tool does not know the display outputs of this system (%s)' % system)
    return number(windows_apis() if system == 'win32' else mac_apis())


def number(apis):
    found = [x for api in apis for x in api.outputs()]
    return [Output(i + 1, *x) for i, x in enumerate(found)]


def pick(outs, bus=None):
    """the output to talk over: number @bus, else the only one whose display says it is a Silma"""
    if bus is not None:
        for o in outs:
            if o.number == bus:
                return o
        raise HostError('there is no output %d here; the command list shows them' % bus)
    hits = [o for o in outs if o.silma()]
    if len(hits) == 1:
        return hits[0]
    if hits:
        raise HostError('more than one display says it is a Silma (outputs %s): say which one with --bus N' % ', '.join(str(o.number) for o in hits))
    raise HostError('no display here says it is a Silma. The command list shows the outputs; another one: --bus N')
