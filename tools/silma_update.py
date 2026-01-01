#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""silma_update.py - update Silma from a PC over DDC/CI (spec/update/protocol.md). Prototype: Linux i2c-dev.

  info                       identity, running image, confirmed image, staging slots, session
  upload PKG [--previous P]  send a package into the free staging slot, check every sector by its CRC, commit;
                             the board installs it at the reset that follows (screen dark 20-50 s)
  abort                      close an open session

Every check that needs no flash cycle comes first (UP.P.HOST): a package for another board, chip or variant, a newer
loader, a downgrade without the package flag and --downgrade are refused before a byte is sent. The first update
after an ISP flash has no fallback package on the board (decision D8): --previous gives the running image's package,
which is staged first; --no-fallback goes on without it. An interrupted upload resumes: run the same command again,
sectors whose CRC already matches are not sent again (UP.T.RESUME).

The bus: /dev/i2c-N of the HDMI (or DP AUX) DDC; find it with `ddcutil detect` (address 0x37 answers).
The ISP slave 0x4A stays the rescue whatever happens here (spec/update/README.md path B).

usage: silma_update.py --bus N info | upload PKG [--previous PKG] [--stage-only] [--downgrade] | abort
"""
import argparse
import fcntl
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fwpkg  # noqa: E402
import fwupd_proto as U  # noqa: E402

P, F = U.P, fwpkg.F
I2C_SLAVE = 0x0703


class UpdateError(Exception):
    pass


class I2cDev:
    """DDC/CI on Linux i2c-dev: a write is one I2C write to 0x37, a read one I2C read"""

    def __init__(self, bus):
        self.fd = os.open('/dev/i2c-%d' % bus, os.O_RDWR)
        fcntl.ioctl(self.fd, I2C_SLAVE, P['ci_addr'])

    def write(self, frame):
        os.write(self.fd, frame)

    def read(self, n):
        return os.read(self.fd, n)


class Client:
    """the host side of the protocol over a transport (write / read); retries every transfer"""

    def __init__(self, t, wait=0.0, retries=40, sleep=time.sleep, say=None):
        self.t, self.wait, self.retries, self.sleep = t, wait, retries, sleep
        self.say = say or (lambda msg: None)
        self.sent = 0
        self.failed = 0

    def send(self, payload):
        frame = U.request(payload)
        for _ in range(self.retries):
            try:
                self.t.write(frame)
                self.sent += 1
                return
            except OSError:
                self.failed += 1
                self.sleep(0.01)
        raise UpdateError('no acknowledge after %d tries' % self.retries)

    def status(self, off, n=None):
        """data of a status read (a resent request until a reply with a good checksum and this offset)"""
        req = U.status(off)
        for _ in range(self.retries):
            try:
                self.send(req)
                self.sleep(self.wait)
                r = U.parse_reply(self.t.read(3 + 3 + P['reply_max'] + 1))
            except (OSError, UpdateError):
                self.failed += 1
                self.sleep(0.01)
                continue
            if r and len(r) >= 3 and r[0] == P['op_table_reply'] and (r[1] << 8 | r[2]) == off and \
                    (n is None or len(r) - 3 == n):
                return r[3:]
            self.failed += 1
        raise UpdateError('no status reply at offset 0x%04X' % off)

    # ------------------------------------------------------------------ status
    def identity(self):
        d = self.status(P['st_identity'], 8)
        return {'proto': d[0], 'board': d[1], 'chip': d[2], 'variant': d[3], 'loader': d[4], 'data_max': d[5],
                'reply_max': d[6]}

    def image(self):
        d = self.status(P['st_image'], 8)
        return {'version': tuple(d[0:4]), 'build_id': bytes(d[4:8])}

    def ids(self):
        d = self.status(P['st_ids'], 8)
        return int.from_bytes(d[0:4], 'big'), int.from_bytes(d[4:8], 'big')

    def session(self):
        d = self.status(P['st_session'], 8)
        return {'state': d[0], 'slot': d[1], 'err': d[2], 'free': d[3], 'length': int.from_bytes(d[4:7], 'big')}

    def staged(self):
        d = self.status(P['st_staged'], 8)
        return [int.from_bytes(d[0:4], 'big'), int.from_bytes(d[4:8], 'big')]

    def sector_crc(self, n):
        return int.from_bytes(self.status(P['st_sector'] + n, 4), 'big')

    def settle(self, want=None, tries=200):
        """poll the session until it is not busy (and in state @want)"""
        for _ in range(tries):
            try:
                s = self.session()
            except UpdateError:
                self.sleep(0.05)
                continue
            if s['state'] != P['ss_busy'] and (want is None or s['state'] == want):
                return s
            self.sleep(0.05)
        raise UpdateError('session stays busy')

    # ------------------------------------------------------------------ upload
    def send_package(self, pkg, install):
        """ARM, sectors (erase + data only where the CRC differs), COMMIT; the image id of the package"""
        lay = fwpkg.layout()
        sec = lay['sector']
        s = self.settle()
        if s['state'] == P['ss_armed'] and s['length'] != len(pkg):
            self.send(U.abort())
            s = self.settle(P['ss_idle'])
        slot = s['free'] if s['state'] != P['ss_armed'] else s['slot']
        self.send(U.arm(slot, len(pkg)))
        s = self.settle()
        if s['state'] != P['ss_armed']:
            raise UpdateError('ARM refused: %s' % U.ERRORS.get(s['err'], s['err']))
        blank = fwpkg.crc32(b'\xff' * sec)
        nsec = (len(pkg) + sec - 1) // sec
        for n in range(nsec):
            part = pkg[n * sec:(n + 1) * sec]
            want = fwpkg.crc32(part.ljust(sec, b'\xff'))
            for attempt in range(4):
                got = self.sector_crc(n)
                if got == want:
                    break
                if got != blank:
                    self.send(U.erase(n))
                    self.settle()
                for i in range(0, len(part), P['data_max']):
                    chunk = part[i:i + P['data_max']]
                    chunk += b'\xff' * (-len(chunk) % P['data_unit'])
                    if chunk.strip(b'\xff'):
                        self.send(U.data_write((n * sec + i) // P['data_unit'], chunk))
            else:
                raise UpdateError('sector %d does not verify' % n)
            self.say('sector %d/%d' % (n + 1, nsec))
        info = fwpkg.parse(pkg, lay)
        self.send(U.commit(info['crc'], install))
        return info['image']['id']


def check_package(pkg, ident, img, downgrade=False, any_variant=False):
    """the refusals before the first byte (UP.P.HOST); the parsed package"""
    lay = fwpkg.layout()
    try:
        info = fwpkg.parse(pkg, lay)
    except ValueError as e:
        raise UpdateError('package broken: %s' % e)
    h = info['image']
    if ident['proto'] != P['proto_version']:
        raise UpdateError('board speaks protocol %d, this tool %d' % (ident['proto'], P['proto_version']))
    if (h['board'], h['chip']) != (ident['board'], ident['chip']):
        raise UpdateError('package for board %d chip %d, the board is %d / %d' % (
            h['board'], h['chip'], ident['board'], ident['chip']))
    if h['variant'] != ident['variant'] and not any_variant:
        raise UpdateError('package variant %d, the board runs variant %d' % (h['variant'], ident['variant']))
    if info['min_loader'] > ident['loader']:
        raise UpdateError('package needs loader %d, the board has %d' % (info['min_loader'], ident['loader']))
    if h['version'] < img['version']:
        if not info['flags'] & F['pk_flag_downgrade']:
            raise UpdateError('downgrade %s -> %s: the package does not allow it' % (img['version'], h['version']))
        if not downgrade:
            raise UpdateError('downgrade %s -> %s: give --downgrade' % (img['version'], h['version']))
    return info


def upload(c, pkg, previous=None, no_fallback=False, stage_only=False, downgrade=False, any_variant=False):
    """the whole user step; returns the running image id at the end"""
    ident, img = c.identity(), c.image()
    info = check_package(pkg, ident, img, downgrade, any_variant)
    running, confirmed = c.ids()
    staged = c.staged()
    if confirmed and confirmed not in staged:
        # D8: no package of the confirmed image on the board, so no fallback
        if previous is not None:
            pinfo = check_package(previous, ident, img, True, any_variant)
            if pinfo['image']['id'] != confirmed:
                raise UpdateError('--previous is image %08X, the board confirmed %08X' % (pinfo['image']['id'],
                                                                                         confirmed))
            c.say('staging the running image first (fallback)')
            c.send_package(previous, False)
            s = c.settle(P['ss_done'])
            if s['err']:
                raise UpdateError('staging the previous image failed: %s' % U.ERRORS.get(s['err']))
        elif not no_fallback:
            raise UpdateError('the board holds no package of its running image: give --previous PKG (the running '
                              "image's package) or --no-fallback")
    want = c.send_package(pkg, not stage_only)
    if stage_only:
        s = c.settle(P['ss_done'])
        if s['err']:
            raise UpdateError('commit refused: %s' % U.ERRORS.get(s['err']))
        return running
    # the board resets and installs: no answer for a while, then the new image (or the old one after a fallback)
    for _ in range(600):
        try:
            running, _conf = c.ids()
            s = c.session()
            break
        except UpdateError:
            c.sleep(0.1)
    else:
        raise UpdateError('the board does not answer after the commit')
    if s['state'] == P['ss_armed'] or s['err'] not in (P['err_none'], P['err_state']):
        raise UpdateError('commit refused: %s' % U.ERRORS.get(s['err'], s['err']))
    if running != want:
        raise UpdateError('the board runs %08X, not the new image %08X' % (running, want))
    return running


def main():
    ap = argparse.ArgumentParser(epilog='The whole text: the head of %s.' % os.path.relpath(__file__))
    ap.add_argument('--bus', type=int, required=True, help='/dev/i2c-N of the display DDC')
    ap.add_argument('--wait', type=float, default=0.01, help='seconds between a status request and its read '
                    '(0.04 = the DDC/CI host wait)')
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('info')
    u = sub.add_parser('upload')
    u.add_argument('pkg')
    u.add_argument('--previous')
    u.add_argument('--no-fallback', action='store_true')
    u.add_argument('--stage-only', action='store_true')
    u.add_argument('--downgrade', action='store_true')
    u.add_argument('--any-variant', action='store_true')
    sub.add_parser('abort')
    a = ap.parse_args()
    c = Client(I2cDev(a.bus), wait=a.wait, say=lambda m: print(m, flush=True))
    try:
        if a.cmd == 'info':
            print('identity', c.identity())
            print('image', c.image())
            print('running %08X confirmed %08X' % c.ids())
            print('staged A %08X B %08X' % tuple(c.staged()))
            print('session', c.session())
        elif a.cmd == 'abort':
            c.send(U.abort())
            print('session', c.settle())
        else:
            prev = open(a.previous, 'rb').read() if a.previous else None
            t0 = time.time()
            iid = upload(c, open(a.pkg, 'rb').read(), prev, a.no_fallback, a.stage_only, a.downgrade, a.any_variant)
            print('done in %.0f s: running %08X (%d messages, %d retried)' % (time.time() - t0, iid, c.sent, c.failed))
    except UpdateError as e:
        sys.exit('silma_update: %s' % e)


if __name__ == '__main__':
    main()
