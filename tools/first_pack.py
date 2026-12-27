#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""first_pack.py FIRST_DIR BOARD CHIP BUILD_ID [CORE | look | link | input | show | show-light | learn ...] - the files of a first image from its link (spec/first.md)

FIRST_DIR/first.ihx -> first-bank0.bin (64 KB, FF where nothing is linked), first-sectors.tsv (flash address, length,
sha256 of every sector, in the order they are to be written) and manifest.json. The boot layout comes from
spec/chip/<chip>/boot.tsv. The last sector of the order is the one that lets the image start:
  - a chip with a boot marker: the marker is written here, its sector goes last (spec/image.md BM5);
  - a chip without one: sector 0 with the reset vector goes last.
CORE = 1: the core image. first-banks.bin holds the banks 1 to 7: each the first COPY_END bytes of bank 0 with its own mark
(loader/first_bank.s), and nothing else. Their sectors come first in the order. look: the core image with the panel look.
link: the panel look that also trains the link. show: the input look with panel and link, whose code and copies go up to END_SHOW.
Refused: a linked byte outside bank 0 or in the marker's sector or above it, no jump at the reset vector, a build id in the image that is not BUILD_ID.
"""
import hashlib
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import board_spec  # noqa: E402
import ldr_pack  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CODE_END = 0x7000            # every first image ends below the marker sector of the RL6492, on any chip
OP_LJMP = 0x02
COPY_END = 0x6000            # the core image ends below it; loader/first_core.c FC_CODE_PAGES are these pages
COPY_END_INPUT = 0x7000      # the same for the input look, which has more code and no core test
END_SHOW = 0xA000            # the show look ends below it, code and copies: only for a chip without a boot marker
BANKS = 8                    # loader/first_core.c FC_BANKS
MARK = 0xB0                  # the mark of bank N is MARK + N and its complement, so every copy has the same sum


def sha(b):
    return hashlib.sha256(bytes(b)).hexdigest()


def code_end(show):
    """where the code of bank 0 has to end; the Makefile links with the same number (FIRST_END)"""
    return END_SHOW if show else CODE_END


def pack(ihx, boot, limit=CODE_END):
    """-> (the bank, the sector addresses in write order, the number of linked bytes, the highest linked address)"""
    img, used = ldr_pack.read_ihx(ihx)
    top = max((a for a in range(len(used)) if used[a]), default=-1)
    if boot['bank_size'] != len(img) or boot['boot_bank'] != 0:
        raise SystemExit('first_pack: the chip does not start from one 64 KB bank 0')
    if top >= limit:
        raise SystemExit('first_pack: a linked byte at 0x%04X, the image ends below 0x%04X' % (top, limit))
    if not used[0] or img[0] != OP_LJMP:
        raise SystemExit('first_pack: no jump at the reset vector')
    size = boot['sector_size']
    last = 0
    if boot['marker_addr'] is not None:
        at, mark = boot['marker_addr'], boot['marker_bytes']
        if at < limit:
            raise SystemExit('first_pack: the boot marker at 0x%04X is inside the code area' % at)
        img[at:at + len(mark)] = mark
        last = at - at % size
    order = [s for s in range(0, len(img), size) if s != last] + [last]
    return img, order, sum(used), top


def symbol(noi, name):
    with open(noi) as fh:
        m = re.search(r'^DEF %s 0x([0-9A-Fa-f]+)$' % name, fh.read(), re.M)
    if not m:
        raise SystemExit('first_pack: no %s in %s' % (name[1:], noi))
    return int(m.group(1), 16)


def id_in(img, noi):
    """the build id that the image holds (kernel/bootrec.c silma_build_id, four bytes, high byte first)"""
    at = symbol(noi, '_silma_build_id')
    return int.from_bytes(bytes(img[at:at + 4]), 'big')


def copy_end(inp, show=False):
    return END_SHOW if show else COPY_END_INPUT if inp else COPY_END


def copies(img, top, at, boot, end=COPY_END):
    """the banks 1 to BANKS - 1 of the core image as one block; AT = the place of the mark, END = where the copies end"""
    if boot['marker_addr'] is not None:
        raise SystemExit('first_pack: a core image is only for a chip without a boot marker')
    if top >= end or not at + 1 < end:
        raise SystemExit('first_pack: a linked byte at 0x%04X, the core image ends below 0x%04X' % (top, end))
    if bytes(img[at:at + 2]) != bytes([MARK, MARK ^ 0xFF]):
        raise SystemExit('first_pack: no mark of bank 0 at 0x%04X' % at)
    out = bytearray(b'\xff' * ((BANKS - 1) * len(img)))
    for n in range(1, BANKS):
        one = bytearray(img[:end])
        one[at:at + 2] = bytes([MARK + n, (MARK + n) ^ 0xFF])
        base = (n - 1) * len(img)
        out[base:base + end] = one
    return out


def main(argv):
    if len(argv) not in (5, 6):
        print(__doc__)
        return 2
    d, board, chip, build_id = argv[1:5]
    hold = argv[5:] == ['hold']
    lit = argv[5:] == ['show-light']
    light = argv[5:] == ['light']
    colour = hold or light or argv[5:] == ['colour']
    show = lit or argv[5:] == ['show']
    link = colour or show or argv[5:] == ['link']
    look = link or argv[5:] == ['look']
    inp = show or argv[5:] == ['input']
    learn = argv[5:] == ['learn']
    core = look or inp or argv[5:] == ['1']
    boot = board_spec.boot(ROOT, chip)
    size = boot['sector_size']
    end = copy_end(inp, show)
    img, order, n, top = pack(os.path.join(d, 'first.ihx'), boot, code_end(show))
    noi = os.path.join(d, 'first.noi')
    held = id_in(img, noi)
    if held != int(build_id.rstrip('uU'), 16):
        raise SystemExit('first_pack: the image holds build id 0x%08X, not %s' % (held, build_id))
    flash = bytearray(img)
    if core:
        more = copies(img, top, symbol(noi, '_first_bank_mark'), boot, end)
        flash += more
        order = [n * len(img) + s for n in range(1, BANKS) for s in range(0, end, size)] + order
        with open(os.path.join(d, 'first-banks.bin'), 'wb') as fh:
            fh.write(more)
    with open(os.path.join(d, 'first-bank0.bin'), 'wb') as fh:
        fh.write(img)
    with open(os.path.join(d, 'first-sectors.tsv'), 'w') as fh:
        fh.write('# flash_addr\tlength\tsha256 (%s; nothing else is written)\n'
                 '# in write order: the last sector is the one that lets the image start (tools/first_pack.py)\n' % (
                     'core image' if core else 'first image, bank 0'))
        for s in order:
            fh.write('0x%05X\t0x%04X\t%s\n' % (s, size, sha(flash[s:s + size])))
    man = {
        'name': 'first-' + board,
        'kind': 'first image (spec/first.md): start-up, watchdog, EDID, debug slave 0x35; no picture, no flash writes',
        'board': board, 'chip': chip, 'build_id': build_id.rstrip('uU'),
        'linked_bytes': n, 'code_top': '0x%04X' % top,
        'bank0': {'file': 'first-bank0.bin', 'sha256': sha(img)},
        'boot_marker': None if boot['marker_addr'] is None else '0x%04X' % boot['marker_addr'],
        'sectors': {'file': 'first-sectors.tsv', 'count': len(order), 'size': size, 'last': '0x%05X' % order[-1]},
    }
    if learn:
        man['name'] = 'first-learn-' + board
        man['kind'] = ('learner (spec/learn/README.md): the first image on the RUN clock that puts pins into the states a host sends; '
                       'it holds no pin of a board, no picture, no flash writes')
        man['learn'] = True
    if core:
        man['name'] = 'first-core-' + board
        man['kind'] = 'core image (spec/first.md): the first image with the core test, eight code banks and the RUN clock'
        man['banks'] = {'file': 'first-banks.bin', 'sha256': sha(more), 'first': '0x%05X' % len(img), 'copy_end': '0x%04X' % end}
        man['code_sum'] = '0x%04X' % (sum(img[:end]) & 0xFFFF)
        man['log'] = '0x%04X' % symbol(noi, '_first_core_log')
    if look:
        man['name'] = 'first-look-' + board
        man['kind'] += '; switches the panel supply on for a moment, backlight off'
        man['look'] = True
    if link:
        man['name'] = 'first-link-' + board
        man['kind'] += '; trains the main link and switches it off again, no picture'
        man['link'] = True
    if colour:
        man['name'] = 'first-colour-' + board
        man['kind'] = man['kind'].replace('no picture', 'plain colours, no input')
        man['colour'] = True
    if hold:
        man['name'] = 'first-hold-' + board
        man['kind'] += ', then white for minutes at every start'
        man['hold'] = True
    if light:
        man['name'] = 'first-light-' + board
        man['kind'] = man['kind'].replace(', backlight off', '') + '; then the backlight on for minutes at every start'
        man['light'] = True
    if inp:
        man['name'] = 'first-input-' + board
        man['kind'] += '; terminates the HDMI input, counts its clock, locks its PHY and measures the picture, panel off'
        man['input'] = True
    if show:
        man['name'] = 'first-show-' + board
        man['kind'] = ('core image (spec/first.md): the show look, eight code banks and the RUN clock; the picture of the HDMI input on '
                       'the panel, panel supply and link on, backlight off')
        man['show'] = True
    if lit:
        man['name'] = 'first-show-light-' + board
        man['kind'] = man['kind'].replace(', backlight off', ', the backlight on for minutes from every new picture on')
        man['light'] = True
    with open(os.path.join(d, 'manifest.json'), 'w') as fh:
        json.dump(man, fh, indent=1)
        fh.write('\n')
    print('first_pack: %s: %d bytes linked, top 0x%04X, bank0 %s, last sector 0x%05X' % (
        man['name'], n, top, man['bank0']['sha256'][:12], order[-1]))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
