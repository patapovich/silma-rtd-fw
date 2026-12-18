#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""fwupd_proto.py - the firmware update protocol on DDC/CI (spec/update/protocol.md, spec/update/protocol.tsv):
message framing, CRC-16 of the data writes and the request / reply builders the host tool (tools/silma_update.py)
and its fake target (tools/fwupd_target.py) share. The constants come from spec/update/protocol.tsv, the same rows
lib/upd_proto.h is generated from.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fwpkg  # noqa: E402

P = fwpkg.consts(os.path.join('spec', 'update', 'protocol.tsv'))
NULL_MSG = bytes([P['ci_dest'], P['ci_len'], P['ci_dest'] ^ P['ci_len'] ^ P['ci_seed']])   # 6E 80 BE


def xor(seed, data):
    for b in data:
        seed ^= b
    return seed


def _crc16_table():
    tab = []
    for n in range(256):
        c = n << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
        tab.append(c)
    return tab


CRC16_TAB = _crc16_table()


def crc16(data, c=0xFFFF):
    """CRC-16/CCITT-FALSE (polynomial 0x1021, init 0xFFFF, no reflection, no final XOR)"""
    for v in data:
        c = ((c << 8) & 0xFFFF) ^ CRC16_TAB[(c >> 8) ^ v]
    return c


# ------------------------------------------------------------------ framing (DDC/CI 1.1)
def request(payload):
    """bytes a host writes after the address byte 0x6E: source, length, payload, checksum"""
    if len(payload) > P['ci_buf'] - 2:
        raise ValueError('request of %d payload bytes does not fit the %d-byte buffer' % (len(payload), P['ci_buf']))
    frame = bytes([P['ci_src'], P['ci_len'] | len(payload)]) + bytes(payload)
    return frame + bytes([xor(P['ci_dest'], frame)])


def parse_request(frame):
    """payload of a host write, None when the source, length or checksum is wrong"""
    if len(frame) < 3 or frame[0] != P['ci_src'] or not frame[1] & P['ci_len']:
        return None
    n = frame[1] & 0x7F
    if len(frame) < n + 3 or xor(P['ci_dest'], frame[:n + 2]) != frame[n + 2]:
        return None
    return bytes(frame[2:n + 2])


def reply(payload):
    """bytes the display returns to a read: 0x6E, length, payload, checksum (seed 0x50)"""
    frame = bytes([P['ci_dest'], P['ci_len'] | len(payload)]) + bytes(payload)
    return frame + bytes([xor(P['ci_seed'], frame)])


def parse_reply(data):
    """payload of a reply, b'' for the null message, None when broken"""
    if len(data) < 3 or data[0] != P['ci_dest'] or not data[1] & P['ci_len']:
        return None
    n = data[1] & 0x7F
    if len(data) < n + 3 or xor(P['ci_seed'], data[:n + 2]) != data[n + 2]:
        return None
    return bytes(data[2:n + 2])


# ------------------------------------------------------------------ messages
def data_write(unit_offset, data):
    """VCP F0 table write: offset in data units, data, CRC-16 over the offset bytes and the data"""
    if not 0 < len(data) <= P['data_max'] or len(data) % P['data_unit']:
        raise ValueError('data write of %d bytes' % len(data))
    body = bytes([unit_offset >> 8, unit_offset & 0xFF]) + bytes(data)
    c = crc16(body)
    return bytes([P['op_table_write'], P['vcp_data']]) + body + bytes([c >> 8, c & 0xFF])


def command(cmd, args=b''):
    """VCP F1 table write at offset 0: command byte and its arguments"""
    return bytes([P['op_table_write'], P['vcp_ctrl'], 0, 0, cmd]) + bytes(args)


def arm(slot, length):
    return command(P['cmd_arm'], bytes([P['arm_magic0'], P['arm_magic1'], P['arm_magic2'], P['arm_magic3'], slot,
                                        length >> 16 & 0xFF, length >> 8 & 0xFF, length & 0xFF]))


def erase(sector):
    return command(P['cmd_erase'], bytes([sector]))


def commit(crc, install):
    return command(P['cmd_commit'], bytes([P['commit_install'] if install else 0]) + crc.to_bytes(4, 'big'))


def abort():
    return command(P['cmd_abort'])


def status(offset):
    """VCP F2 table read request"""
    return bytes([P['op_table_read'], P['vcp_status'], offset >> 8, offset & 0xFF])


def status_reply(offset, data):
    if len(data) > P['reply_max']:
        raise ValueError('status reply of %d bytes' % len(data))
    return bytes([P['op_table_reply'], offset >> 8, offset & 0xFF]) + bytes(data)


ERRORS = {P[k]: k[4:] for k in P if k.startswith('err_')}
STATES = {P[k]: k[3:] for k in P if k.startswith('ss_')}
