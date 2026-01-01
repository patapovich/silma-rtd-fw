#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""silma_update.py - update Silma from a PC over DDC/CI (spec/update/protocol.md): Linux, Windows with an NVIDIA or AMD graphics
driver, a Mac with an Apple chip (spec/update/hosts.md says what was tried on which).

  list                       the display outputs of this computer and what is connected there
  info                       identity, running image, confirmed image, staging slots, session
  upload PKG [--previous P]  send a package into the free staging slot, check every sector by its CRC, commit;
                             the board installs it at the reset that follows (screen dark 20-50 s)
  abort                      close an open session

Every check that needs no flash cycle comes first (UP.P.HOST): a package for another board, chip, panel or variant, a newer
loader, a downgrade without the package flag and --downgrade are refused before a byte is sent. The first update
after an ISP flash has no fallback package on the board (decision D8): --previous gives the running image's package,
which is staged first; --no-fallback goes on without it. An interrupted upload resumes: run the same command again,
sectors whose CRC already matches are not sent again (UP.T.RESUME).

The bus: without --bus the only display whose EDID says it is a Silma. --bus N = output N of the command list; on Linux that is
/dev/i2c-N of the HDMI (or DP AUX) DDC.
The ISP slave 0x4A stays the rescue whatever happens here (spec/update/README.md path B).

usage: silma_update.py [--bus N] list | info | upload PKG [--previous PKG] [--stage-only] [--downgrade] | abort
"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fwpkg  # noqa: E402
import fwupd_proto as U  # noqa: E402
import target  # noqa: E402

P, F = U.P, fwpkg.F
I2C_SLAVE = 0x0703
# UP.T.GAP: the host's pause after every write. The slave takes one write per DDC/CI poll (5 ms timer, 5-6 ms
# apart) and its buffer holds one message: a write that comes before the poll took the last one makes both lost.
# emu2 2026-12-18 (L1b release, updater session): write start to the updater's call p50 6.4 ms, p99 9.6 ms; back to
# back the ARM after a status read never arrived, with 8 ms about 1 % of the writes were lost, with 12 ms only those
# inside a flash erase or the image's own confirmation (about 50 ms each; the sector check sends them again). The same
# pause follows a read: a write right after one was lost (protocol.md UP.T.POST)
GAP_S = 0.012
# UP.T.SLOWER: a sector that needs a third pass of its data says that messages get lost one after the other, not now and then: the pause
# grows by this much, for the rest of the upload, up to the longest one. Images before BL-775 lose 10 to 20 % of the messages over USB-C
# with 12 ms and none with 40 ms
GAP_STEP_S, GAP_LONGEST_S = 0.010, 0.042
# UP.T.STALE: reads of one status request while its reply is not ready
READS = 3
# UP.T.SLOW: a sector CRC takes longer than those reads (78-88 ms on the RTD2556T); a request sent again meanwhile
# takes its finished reply away, so the reads go on for this long first
SECTOR_S = 0.2
# UP.T.CONF: an image confirms itself some 10 s after its first start
CONFIRM_S = 15.0
# UP.T.LOST: an ARM, ABORT or COMMIT the board did not take is sent at most this often in all
COMMAND_TRIES = 3
# UP.T.FILL: tries of a sector until the upload stops, and from one erase to the next. A bus that loses 6 % of the
# messages leaves 30 holes in a sector, then 2, then none: an erase between them would start over each time
TRIES, FILLS = 8, 4
# after the COMMIT with install: looks for an answer. One look at a silent board takes some 18 s (40 requests, each sent 40 times), an
# install with its start about a minute: a board silent for 12 minutes does not come back by itself
LOOKS = 40


class UpdateError(Exception):
    pass


class I2cDev:
    """one slave on Linux i2c-dev, DDC/CI's 0x37 unless told: a write is one I2C write, a read one I2C read"""

    def __init__(self, bus, addr=P['ci_addr']):
        import fcntl                                     # Linux only; the other systems use ddc_host.py
        self.fd = os.open('/dev/i2c-%d' % bus, os.O_RDWR)
        fcntl.ioctl(self.fd, I2C_SLAVE, addr)

    def write(self, frame):
        os.write(self.fd, frame)

    def read(self, n):
        return os.read(self.fd, n)


class Client:
    """the host side of the protocol over a transport (write / read); retries every transfer"""

    def __init__(self, t, wait=0.0, retries=40, sleep=time.sleep, say=None, gap=GAP_S):
        self.t, self.wait, self.retries, self.sleep, self.gap = t, wait, retries, sleep, gap
        self.say = say or (lambda msg: None)
        self.sent = 0
        self.failed = 0
        self.commit_msg = None
        self.commits = 0

    def send(self, payload):
        frame = U.request(payload)
        for _ in range(self.retries):
            try:
                self.t.write(frame)
                self.sent += 1
                self.sleep(self.gap)                     # UP.T.GAP: the slave takes one write per poll
                return
            except OSError:
                self.failed += 1
                self.sleep(0.01)
        raise UpdateError('no acknowledge after %d tries' % self.retries)

    def status(self, off, n=None):
        """data of a status read (a resent request until a reply with a good checksum and this offset). A reply
        not ready yet (the null message, or bytes without a frame: the board still works on the request, e.g. a
        sector CRC) is read again up to READS times before the request is sent again (UP.T.STALE)"""
        req = U.status(off)
        reads = READS
        if off >= P['st_sector']:
            reads = max(READS, round(SECTOR_S / max(self.wait, 0.01)))
        for _ in range(self.retries):
            try:
                self.send(req)
                for _k in range(reads):
                    self.sleep(self.wait)
                    r = U.parse_reply(self.t.read(3 + 3 + P['reply_max'] + 1))
                    if r:
                        break
                self.sleep(self.gap)                     # UP.T.POST: the next write not right after a read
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
        return {'proto': d[0], 'board': d[1], 'chip': d[2], **fwpkg.split_variant(d[3]), 'loader': d[4], 'data_max': d[5],
                'reply_max': d[6]}

    def image(self):
        d = self.status(P['st_image'], 8)
        return {'version': tuple(d[0:4]), 'build_id': bytes(d[4:8])}

    def ids(self):
        d = self.status(P['st_ids'], 8)
        return int.from_bytes(d[0:4], 'big'), int.from_bytes(d[4:8], 'big')

    def confirmed(self):
        """running, confirmed; an image that has just started gets the time to confirm itself"""
        for _ in range(int(CONFIRM_S / 0.5)):
            running, confirmed = self.ids()
            if confirmed:
                break
            self.sleep(0.5)
        return running, confirmed

    def session(self):
        d = self.status(P['st_session'], 8)
        return {'state': d[0], 'slot': d[1], 'err': d[2], 'free': d[3], 'length': int.from_bytes(d[4:7], 'big')}

    def staged(self):
        d = self.status(P['st_staged'], 8)
        return [int.from_bytes(d[0:4], 'big'), int.from_bytes(d[4:8], 'big')]

    def sector_crc(self, n):
        return int.from_bytes(self.status(P['st_sector'] + n, 4), 'big')

    def fence(self):
        """UP.T.STALE: a status read of another offset first, so the session reply that follows was made after
        the last command (the board serves requests in order; a read can still meet the reply before)"""
        self.status(P['st_identity'], 8)

    def settle(self, want=None, tries=200):
        """poll the session until it is not busy (and in state @want), behind a fence"""
        fenced = False
        for _ in range(tries):
            try:
                if not fenced:
                    self.fence()
                    fenced = True
                s = self.session()
            except UpdateError:
                self.sleep(0.05)
                continue
            if s['state'] != P['ss_busy'] and (want is None or s['state'] == want):
                return s
            self.sleep(0.05)
        raise UpdateError('session stays busy')

    def command(self, msg, want):
        """send a command that brings the session to state @want, again when it did not (UP.T.LOST: it was lost, or refused, and a
        refused one is refused again); the session after it"""
        for _ in range(COMMAND_TRIES):
            self.send(msg)
            s = self.settle()
            if s['state'] == want:
                break
        return s

    # ------------------------------------------------------------------ upload
    def send_package(self, pkg, install):
        """ARM, sectors (erase + data only where the CRC differs), COMMIT; the image id of the package"""
        lay = fwpkg.layout_of(self.identity()['board'])
        sec = lay['sector']
        s = self.settle()
        if s['state'] == P['ss_armed'] and s['length'] != len(pkg):
            s = self.command(U.abort(), P['ss_idle'])
        slot = s['free'] if s['state'] != P['ss_armed'] else s['slot']
        s = self.command(U.arm(slot, len(pkg)), P['ss_armed'])
        if s['state'] != P['ss_armed']:
            raise UpdateError('ARM refused: %s' % U.ERRORS.get(s['err'], s['err']))
        blank = fwpkg.crc32(b'\xff' * sec)
        nsec = (len(pkg) + sec - 1) // sec
        for n in range(nsec):
            part = pkg[n * sec:(n + 1) * sec]
            want = fwpkg.crc32(part.ljust(sec, b'\xff'))
            for attempt in range(TRIES):
                if attempt:
                    # UP.T.STALE: the slave still holds this sector's last CRC reply; a reply of another offset
                    # in between, so an early read of the next one can never pass for it
                    self.fence()
                got = self.sector_crc(n)
                if got == want:
                    break
                if attempt >= 2 and self.gap < GAP_LONGEST_S:
                    self.gap = min(self.gap + GAP_STEP_S, GAP_LONGEST_S)
                    self.say('messages get lost: the pause between them is %.0f ms from here on' % (self.gap * 1000))
                # UP.T.FILL: a try after an erase only fills what lost writes left erased (UP.T.IDEM); the first and
                # every FILLS-th one erase first when the sector holds anything (another package, or fills that did
                # not verify)
                if got != blank and attempt % FILLS == 0:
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
        self.commit_msg = U.commit(info['crc'], install)
        self.commits = 1
        self.send(self.commit_msg)
        return info['image']['id']

    def commit_again(self, s):
        """True after sending the COMMIT once more: the session is still armed, so the board did not take it (a
        write lost on the bus; the error field may still hold an older data write's error) or refused it (it refuses
        again, and the last answer is reported); a resent COMMIT is the same one (protocol.md)"""
        if s['state'] != P['ss_armed'] or self.commits >= COMMAND_TRIES:
            return False
        self.commits += 1
        self.send(self.commit_msg)
        return True

    def committed(self):
        """the session after a COMMIT without install (done, or the refusal)"""
        while True:
            s = self.settle()
            if not self.commit_again(s):
                return s


def check_package(pkg, ident, img, downgrade=False, any_variant=False, own_panel=False):
    """the refusals before the first byte (UP.P.HOST); the parsed package"""
    try:
        info = fwpkg.parse(pkg, fwpkg.layout_of(ident['board']))
    except ValueError as e:
        raise UpdateError('package broken: %s' % e)
    h = info['image']
    if ident['proto'] != P['proto_version']:
        raise UpdateError('board speaks protocol %d, this tool %d' % (ident['proto'], P['proto_version']))
    if (h['board'], h['chip']) != (ident['board'], ident['chip']):
        raise UpdateError('package for board %d chip %d, the board is %d / %d' % (
            h['board'], h['chip'], ident['board'], ident['chip']))
    if h['panel'] != ident['panel']:
        raise UpdateError('package for another panel: number %d, the board runs an image for number %d (spec/panel/panels.tsv)' % (
            h['panel'], ident['panel']))
    if h['panel'] == target.OWN_FILE and not own_panel:
        raise UpdateError('the panel of this package has no number of its own (spec/panel/panels.tsv), so nothing shows that it is the '
                          'panel of this board: give --own-panel when both were made from the same file in hw/panels/')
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


def upload(c, pkg, previous=None, no_fallback=False, stage_only=False, downgrade=False, any_variant=False,
           own_panel=False):
    """the whole user step; returns the running image id at the end"""
    ident, img = c.identity(), c.image()
    info = check_package(pkg, ident, img, downgrade, any_variant, own_panel)
    running, confirmed = c.ids() if no_fallback else c.confirmed()
    if not confirmed and not no_fallback:
        # without a confirmed image the board has nothing to fall back to, and it does not say which package would be one
        raise UpdateError('the running image has not confirmed itself, so there would be no way back: switch the display off and on, '
                          'wait 15 s and try again, or give --no-fallback')
    staged = c.staged()
    if confirmed and confirmed not in staged:
        # D8: no package of the confirmed image on the board, so no fallback
        if previous is not None:
            pinfo = check_package(previous, ident, img, True, any_variant, own_panel)
            if pinfo['image']['id'] != confirmed:
                raise UpdateError('--previous is image %08X, the board confirmed %08X' % (pinfo['image']['id'],
                                                                                         confirmed))
            c.say('staging the running image first (fallback)')
            c.send_package(previous, False)
            s = c.committed()
            if s['err'] or s['state'] != P['ss_done']:
                raise UpdateError('staging the previous image failed: %s' % U.ERRORS.get(s['err'], s['err']))
        elif not no_fallback:
            raise UpdateError('the board holds no package of its running image: give --previous PKG (the running '
                              "image's package) or --no-fallback")
    want = c.send_package(pkg, not stage_only)
    if stage_only:
        s = c.committed()
        if s['err'] or s['state'] != P['ss_done']:
            raise UpdateError('commit refused: %s' % U.ERRORS.get(s['err']))
        return running
    # the board resets and installs: no answer for a while, then the new image (or the old one after a fallback)
    for _ in range(LOOKS):
        try:
            c.fence()
            running, _conf = c.ids()
            s = c.session()
        except UpdateError:
            c.sleep(0.1)
            continue
        if not c.commit_again(s):
            break
    else:
        raise UpdateError('the board does not answer after the commit')
    if s['state'] == P['ss_armed'] or s['err'] not in (P['err_none'], P['err_state']):
        raise UpdateError('commit refused: %s' % U.ERRORS.get(s['err'], s['err']))
    if running != want:
        raise UpdateError('the board runs %08X, not the new image %08X' % (running, want))
    return running


def transport(bus):
    """(transport, name of the output or None)"""
    if bus is not None and sys.platform.startswith('linux'):
        return I2cDev(bus), None
    import ddc_host
    out = ddc_host.pick(ddc_host.outputs(), bus)
    return out.open(), out.text().strip()


def show_outputs():
    import ddc_host
    outs = ddc_host.outputs()
    for o in outs:
        print(o.text() + ('   <- Silma' if o.silma() else ''))
    if not outs:
        print('no display output of this computer has a display')


def main():
    ap = argparse.ArgumentParser(epilog='The whole text: the head of %s.' % os.path.relpath(__file__))
    ap.add_argument('--bus', type=int, help='number of the output (command list); Linux: /dev/i2c-N')
    ap.add_argument('--wait', type=float, default=0.01, help='seconds between a status request and its read '
                    '(0.04 = the DDC/CI host wait)')
    ap.add_argument('--gap', type=float, default=GAP_S, help='seconds of pause after every write (UP.T.GAP)')
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('list')
    sub.add_parser('info')
    u = sub.add_parser('upload')
    u.add_argument('pkg')
    u.add_argument('--previous')
    u.add_argument('--no-fallback', action='store_true')
    u.add_argument('--stage-only', action='store_true')
    u.add_argument('--downgrade', action='store_true')
    u.add_argument('--any-variant', action='store_true')
    u.add_argument('--own-panel', action='store_true', help='the package was made from the panel file of this board (a panel without a number)')
    sub.add_parser('abort')
    a = ap.parse_args()
    try:
        if a.cmd == 'list':
            show_outputs()
            return
        bus, name = transport(a.bus)
        if name:
            print('output', name)
        c = Client(bus, wait=a.wait, say=lambda m: print(m, flush=True), gap=a.gap)
        if a.cmd == 'info':
            print('identity', c.identity())
            print('image', c.image())
            print('running %08X confirmed %08X' % c.ids())
            print('staged A %08X B %08X' % tuple(c.staged()))
            print('session', c.session())
        elif a.cmd == 'abort':
            print('session', c.command(U.abort(), P['ss_idle']))
        else:
            prev = open(a.previous, 'rb').read() if a.previous else None
            t0 = time.time()
            iid = upload(c, open(a.pkg, 'rb').read(), prev, a.no_fallback, a.stage_only, a.downgrade, a.any_variant, a.own_panel)
            print('done in %.0f s: running %08X (%d messages, %d retried)' % (time.time() - t0, iid, c.sent, c.failed))
    except (UpdateError, OSError) as e:
        sys.exit('silma_update: %s' % e)


if __name__ == '__main__':
    main()
