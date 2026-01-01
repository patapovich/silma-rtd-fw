#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""silma_link.py - how the monitor sees this computer's cable, read over DDC/CI (spec/ddcci/README.md "Status codes").

It only reads: the input and the picture the monitor shows, and for its USB-C input the link (lanes and speed), the pixel format,
links that broke, and whether the computer has read the monitor's EDID. The USB-C lines are right over the HDMI cable too.

usage: silma_link.py [--bus N] [--raw] [--watch SECONDS]

--bus    the output, a number of the list that `silma_update.py` shows; without it the one Silma monitor there is
--raw    the codes as they came, for a report
--watch  read again and again, print what changed

On Windows tools/silma_link.ps1 shows the same with no Python and no driver library.
"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ddc_host as H  # noqa: E402
import fwupd_proto as U  # noqa: E402
import silma_update as S  # noqa: E402

INPUT, VERSION = 0x60, 1
FIRST, COUNT = 0xE0, 9
(E_VERSION, E_PICTURE, E_WIDTH, E_HEIGHT, E_REFRESH, E_FORMAT, E_LINK, E_COUNTS, E_SOURCE) = range(FIRST, FIRST + COUNT)
# the numbers of the codes; tools/silma_link.ps1 has the same lists (tests/host/test_silma_link.py compares them)
INPUTS = {0x01: 'VGA', 0x0F: 'USB-C', 0x11: 'HDMI', 0x12: 'Mini HDMI'}
REASONS = {0: 'no reason given', 1: 'its line rate is too low', 2: 'too many lines in all', 3: 'its lines are too long in all',
           4: 'the picture is too large', 5: 'it has no blanking', 6: 'its frames are too long', 7: 'its refresh rate is too low',
           8: 'its refresh rate is too high', 9: 'the picture does not fit the panel timing', 10: 'it is interlaced',
           11: 'the description of the stream makes no sense', 12: 'the link is too slow for it'}
RATES = {0x06: '1.62 Gb/s', 0x0A: '2.7 Gb/s', 0x14: '5.4 Gb/s', 0x1E: '8.1 Gb/s'}
STATES = {0: 'no link', 1: 'the link is being trained', 2: 'link up, no picture on it', 3: 'link up, a picture on it'}
COLOURS = {0: 'RGB', 1: 'YCbCr 4:2:2', 2: 'YCbCr 4:4:4', 3: 'grey only', 4: 'unknown'}
HDRS = {0: 'SDR', 1: 'HDR (PQ)', 2: 'HDR (HLG)'}
# from a request to its reply (DDC/CI: 40 ms), and tries of a request
REPLY_S, TRIES = 0.05, 6


class LinkError(Exception):
    pass


class Reader:
    """Get VCP over a transport of ddc_host / silma_update (write / read)"""

    def __init__(self, t, sleep=time.sleep):
        self.c, self.sleep = S.Client(t, retries=100, sleep=sleep, gap=REPLY_S), sleep

    def get(self, code):
        """the value of a code, None when the monitor does not have it"""
        for _ in range(TRIES):
            try:
                self.c.send(bytes([0x01, code]))         # Client waits its gap: the time of the reply
                r = U.parse_reply(self.c.t.read(11))
            except S.UpdateError as e:
                raise LinkError('the monitor does not answer (%s)' % e) from e
            except OSError:
                r = None
            self.sleep(REPLY_S)
            if r and len(r) == 8 and r[0] == 0x02 and r[2] == code:
                return None if r[1] else r[6] << 8 | r[7]
        raise LinkError('no right answer for code %02X' % code)

    def all(self):
        v = self.get(E_VERSION)
        if v is None:
            raise LinkError('this monitor has no status codes: its firmware is older, or it has no USB-C input')
        if v != VERSION:
            raise LinkError('its status codes are version %d, this program knows version %d' % (v, VERSION))
        out = {INPUT: self.get(INPUT), E_VERSION: v}
        out.update((c, self.get(c)) for c in range(E_PICTURE, FIRST + COUNT))
        return out


def name(table, n):
    return table.get(n, 'code %d' % n)


def lines(v):
    """(what, text) of the codes @v"""
    hi, lo = {c: x >> 8 for c, x in v.items()}, {c: x & 0xFF for c, x in v.items()}
    size = '%d x %d at %.2f Hz' % (v[E_WIDTH], v[E_HEIGHT], v[E_REFRESH] / 100.0) if v[E_WIDTH] else ''
    pic = {0: 'no signal', 1: size or 'a picture'}.get(lo[E_PICTURE])
    if pic is None:
        pic = 'refused: %s%s' % (name(REASONS, hi[E_PICTURE]), ' (%s)' % size if size else '')
    out = [('Input', name(INPUTS, v[INPUT])), ('Picture', pic)]
    link, state = lo[E_LINK], lo[E_LINK] >> 4 & 7
    if not link & 0x80:
        return out + [('USB-C', 'nothing is plugged in')]
    text = name(STATES, state)
    if state:
        text += ', %d lane%s of %s' % (link & 15, '' if link & 15 == 1 else 's', name(RATES, hi[E_LINK]))
    out.append(('USB-C', text))
    out.append(('Video mode', 'DisplayPort over USB-C is %s' % ('on' if v[E_SOURCE] & 2 else 'off')))
    if state == 3:
        f = lo[E_FORMAT]
        out.append(('Format', '%s, %s bits a colour, %s%s' % (name(COLOURS, f & 15), hi[E_FORMAT] or 'unknown', name(HDRS, f >> 4 & 3),
                                                            ', interlaced' if f & 0x40 else '')))
    out.append(('EDID', 'the computer has %sread it since it was plugged in' % ('' if v[E_SOURCE] & 1 else 'not ')))
    more = ['%d%s' % (n, ' or more' if n == 255 else '') for n in (hi[E_COUNTS], lo[E_COUNTS])]
    return out + [('Links', '%s trained, %s lost since the monitor started' % tuple(more))]


def raw(v):
    return ' '.join('%02X=%04X' % (c, v[c]) for c in sorted(v))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0], epilog='spec/ddcci/README.md "Status codes"')
    ap.add_argument('--bus', type=int)
    ap.add_argument('--raw', action='store_true')
    ap.add_argument('--watch', type=float, metavar='SECONDS')
    a = ap.parse_args()
    try:
        r, was = Reader(H.pick(H.outputs(), a.bus).open()), None
        while True:
            v = r.all()
            now = [('raw', raw(v))] if a.raw else lines(v)
            for what, text in now:
                if was is None or (what, text) not in was:
                    print('%s%-11s %s' % (time.strftime('%H:%M:%S  ') if a.watch else '', what, text), flush=True)
            if not a.watch:
                return 0
            was = now
            time.sleep(a.watch)
    except (LinkError, OSError) as e:
        print('silma_link: %s' % e, file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 0


if __name__ == '__main__':
    sys.exit(main())
