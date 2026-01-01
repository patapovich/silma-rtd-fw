#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: the update host tool (tools/silma_update.py) against the fake board of tools/fwupd_target.py, whose
updater and loader run the C update core (lib/upd*.c in build/host/libupd_sim.so).

  * framing: request / reply checksums, the null message, CRC-16 of a data write, the 16-byte buffer limit
  * the first update after an ISP flash: refused without --previous; with it the running image's package is
    staged first, then the new one, the board installs it and runs it; staging slots and confirmed ids after
  * a clean bus and a bad one (NACKed writes, writes delivered twice, replies with a broken byte, erase stalls)
  * a power cut at chosen flash operations of the upload: the old image keeps running; the same command again
    resumes (sectors whose CRC matches are not sent again) and ends with the new image
  * a new image that never confirms: the board falls back to the old one by itself
  * refusals before any write: another board, a newer loader, a broken package, a downgrade
  * protocol refusals of the target: ARM on the confirmed image's slot, a data write with a bad CRC-16, a data
    write over programmed bytes (UP.T.IDEM), COMMIT with the wrong CRC

usage: test_silma_update.py LIBUPD_SIM_SO VECTOR_DIR
"""
import os
import random
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import fwpkg  # noqa: E402
import fwupd_proto as U  # noqa: E402
import fwupd_target as T  # noqa: E402
import silma_update as S  # noqa: E402

P, F = U.P, fwpkg.F
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def refused(call):
    try:
        call()
    except S.UpdateError as e:
        return str(e)
    return None


def board(sim, vec, name='old'):
    """1 MB as an ISP flash leaves it on a board after the key move: data outside the update ranges, a made-up key
    sector at the layout L1b place (random bytes, a KSV of 20 ones: the installer's key guard lets it erase the old
    place 0x5F000 in bank 5), the image in the live slot, the rest erased"""
    lay = fwpkg.layout()
    img = bytearray(random.Random(3).randbytes(T.SIZE))
    for _n, (s, z) in fwpkg.ranges(lay).items():
        if _n != 'loader':
            img[s:s + z] = b'\xff' * z
    ksv = lay['keys_start'] + lay['ksv_at']
    img[ksv:ksv + lay['ksv_len']] = b'\x55' * lay['ksv_len']
    live = open(os.path.join(vec, name + '.live'), 'rb').read()
    for at in range(0, len(live), 1 + lay['bank']):
        bank = live[at]
        img[bank * lay['bank']:(bank + 1) * lay['bank']] = live[at + 1:at + 1 + lay['bank']]
    sim.load(img)
    return bytes(img)


def outside_same(before, after):
    lay = fwpkg.layout()
    r = fwpkg.ranges(lay)
    keep = [(s, z) for n, (s, z) in r.items() if n != 'loader']
    for a in range(0, T.SIZE, 0x1000):
        if not any(s <= a < s + z for s, z in keep) and before[a:a + 0x1000] != after[a:a + 0x1000]:
            return False
    return True


def main():
    so, vec = sys.argv[1], sys.argv[2]
    pk = {n: open(os.path.join(vec, n + '.slmp'), 'rb').read() for n in ('old', 'new', 'board2', 'loader2', 'corrupt')}
    old_id = fwpkg.parse(pk['old'])['image']['id']
    new_id = fwpkg.parse(pk['new'])['image']['id']
    sim = T.Sim(so)

    # ---- framing
    f = U.request(U.status(P['st_identity']))
    check(f == bytes([0x51, 0x84, 0xE2, 0xF2, 0x00, 0x00, 0x6E ^ 0x51 ^ 0x84 ^ 0xE2 ^ 0xF2]), 'request frame %s' % f.hex())
    check(U.parse_request(f) == U.status(0) and U.parse_request(f[:-1] + b'\0') is None, 'request parse')
    r = U.reply(U.status_reply(1, b'\x01\x02'))
    check(U.parse_reply(r) == bytes([0xE4, 0, 1, 1, 2]) and U.parse_reply(U.NULL_MSG) == b'', 'reply parse')
    check(U.NULL_MSG == bytes([0x6E, 0x80, 0xBE]), 'null message 6E 80 BE')
    check(U.crc16(b'123456789') == 0x29B1, 'CRC-16/CCITT-FALSE check value')
    # the buffer holds what follows the source byte 0x51 (the slave latches it as the sub-address)
    check(len(U.request(U.data_write(0, b'\0' * P['data_max']))) - 1 == P['ci_buf'], 'a full data write fills the buffer')
    check(len(U.request(U.arm(1, 99999))) - 1 <= P['ci_buf'], 'ARM fits the buffer')
    try:
        U.request(b'\0' * (P['ci_buf'] - 1))
        check(False, 'an oversize request is built')
    except ValueError:
        pass

    def fresh(**kw):
        before = board(sim, vec)
        t = T.FakeTarget(sim, **kw)
        check(t.boot_up() == old_id, 'fresh board runs old')
        return t, S.Client(t, sleep=lambda s: None), before

    # ---- first update: --previous needed (D8)
    t, c, before = fresh()
    check(refused(lambda: S.upload(c, pk['new'])) and 'previous' in refused(lambda: S.upload(c, pk['new'])),
          'first update without --previous refused')
    check(not any(p[1] == P['vcp_ctrl'] for p in t.log if len(p) > 1), 'nothing armed before the refusal')
    check(S.upload(c, pk['new'], previous=pk['old']) == new_id, 'first update runs new')
    lg = sim.scan()
    check(lg['staged'] == [old_id, new_id] and lg['confirmed'] == new_id, 'slots after the update: %s' % lg)
    check(outside_same(before, sim.dump()), 'nothing outside the update ranges changed')
    check(t.boots == [old_id, new_id], 'boots %s' % t.boots)
    # old is a lower version without the downgrade flag: refused before a byte is sent, even with --downgrade
    n0 = len(t.log)
    check(refused(lambda: S.upload(c, pk['old'], downgrade=True)), 'downgrade without the package flag refused')
    check(all(p[0] == P['op_table_read'] for p in t.log[n0:]), 'downgrade: only status reads')
    msgs = c.sent
    print('test_silma_update: clean first update: %d messages' % msgs)

    # ---- a bad bus
    t, c, before = fresh(nack=0.05, dup=0.03, garble=0.03, seed=11)
    check(S.upload(c, pk['new'], previous=pk['old']) == new_id, 'bad bus: update runs new')
    check(outside_same(before, sim.dump()), 'bad bus: nothing outside changed')
    print('test_silma_update: bad bus: %d messages, %d retried' % (c.sent, c.failed))

    # ---- power cuts during the upload of the new package, then the same command again
    for k in (1, 3, 40, 400, 900, 1550, 1561, 1562, 1563):
        t, c, before = fresh()
        t.cut_at_op(k)
        try:
            S.upload(c, pk['new'], previous=pk['old'])
            cut = False
        except S.UpdateError:
            cut = True
        run = t.boot_up()
        if cut:
            check(run in (old_id, new_id), 'cut %d: runs %08X' % (k, run))
        c = S.Client(t, sleep=lambda s: None)
        try:
            end = S.upload(c, pk['new'], previous=pk['old']) if run == old_id else run
        except S.UpdateError as e:
            end = None
            check(False, 'cut %d: resume failed: %s' % (k, e))
        check(end == new_id, 'cut %d: resume ends with new (%s)' % (k, end))
        check(outside_same(before, sim.dump()), 'cut %d: nothing outside changed' % k)

    # ---- a new image that never confirms: the board falls back by itself
    t, c, before = fresh(crash_ids=[new_id])
    check(S.upload(c, pk['new'], previous=pk['old']) == new_id, 'crash: the new image starts once')
    for _ in range(F['tries'] + 1):
        t.boot_up()
    check(t.running == old_id and sim.scan()['bad'] == new_id, 'fallback to old, new BAD (%s)' % t.boots)

    # ---- refusals before any write
    t, c, before = fresh()
    for name in ('board2', 'loader2', 'corrupt'):
        n0 = len(t.log)
        check(refused(lambda: S.upload(c, pk[name], previous=pk['old'])), '%s refused' % name)
        check(all(p[0] == P['op_table_read'] for p in t.log[n0:]), '%s: only status reads before the refusal' % name)

    # ---- protocol refusals of the target
    t, c, before = fresh()
    S.upload(c, pk['old'], stage_only=True, no_fallback=True)    # A now holds the confirmed image's package
    check(sim.scan()['staged'][0] == old_id, 'old staged in A')
    c.send(U.arm(0, len(pk['new'])))
    check(c.settle()['err'] == P['err_slot'], 'ARM on the confirmed slot refused')
    c.send(U.arm(1, len(pk['new'])))
    check(c.settle()['state'] == P['ss_armed'], 'ARM on B')
    bad = bytearray(U.data_write(0, b'ABCDEFGH'))
    bad[-1] ^= 1
    c.send(bytes(bad))
    check(c.session()['err'] == P['err_crc'] and c.sector_crc(0) == fwpkg.crc32(b'\xff' * 4096),
          'bad CRC-16 refused, nothing written')
    c.send(U.data_write(0, b'ABCDEFGH'))
    c.send(U.data_write(0, b'ABCDEFGH'))                         # the same again: fine (UP.T.IDEM)
    check(c.session()['err'] == P['err_crc'], 'a repeated write sets no new error')
    c.send(U.data_write(0, b'ABCDEFGX'))
    check(c.session()['err'] == P['err_not_erased'], 'a write over other programmed bytes refused')
    c.send(U.commit(0x12345678, True))
    check(c.settle()['err'] == P['err_package'], 'COMMIT of a slot without a package refused')
    check(t.running == old_id, 'still old after the refusals')

    print('%s: test_silma_update (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
