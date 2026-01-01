#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: the update host tool (tools/silma_update.py) against the fake board of tools/fwupd_target.py, whose
updater and loader run the C update core (lib/upd*.c in build/host/libupd_sim.so). Every scenario below runs twice:
with the updater's Python reference model (FakeTarget) and with the image's updater module lib/upd_ci.c behind
lib/mccs's framing check (CTarget); then a differential run feeds both the same random message stream and compares
every reply and the flash (spec/update/protocol.md UP.T.MODEL).

  * framing: request / reply checksums, the null message, CRC-16 of a data write, the 16-byte buffer limit
  * the first update after an ISP flash: refused without --previous; with it the running image's package is
    staged first, then the new one, the board installs it and runs it; staging slots and confirmed ids after
  * a clean bus and a bad one (NACKed writes, writes delivered twice, replies with a broken byte, erase stalls)
  * a power cut at chosen flash operations of the upload: the old image keeps running; the same command again
    resumes (sectors whose CRC matches are not sent again) and ends with the new image
  * a new image that never confirms: the board falls back to the old one by itself
  * refusals before any write: another board, a newer loader, a broken package, a downgrade
  * a slot written over since its STAGED record: reported empty, --previous asked again, the slot free for it,
    the fallback works afterwards (UP.T.HOLD)
  * ./silma update (tools/silmalib/device.py): without a spare in the device it says so before the person is asked; with --previous
    both packages go in; a wrong one, or an image that has not confirmed itself, stops before anything is armed
  * protocol refusals of the target: ARM on the confirmed image's slot, a data write with a bad CRC-16, a data
    write over programmed bytes (UP.T.IDEM), COMMIT with the wrong CRC

usage: test_silma_update.py LIBUPD_SIM_SO VECTOR_DIR
"""
import ctypes
import os
import random
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import fwpkg  # noqa: E402
import fwupd_proto as U  # noqa: E402
import fwupd_target as T  # noqa: E402
import silma_update as S  # noqa: E402
from silmalib import device as D  # noqa: E402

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


def silma_update(t, packages, answer='write'):
    """./silma update PACKAGE [--previous OLD_PACKAGE] on the fake board @t, packages = their bytes -> (exit status, what it said)"""
    said = []

    class Cable:
        usb_c = False
        sleep = staticmethod(t.sleep)
        clock = staticmethod(lambda: t.clock)

        def xfer(self, addr, data, n=0):
            check(addr == P['ci_addr'], './silma update talks to 0x%02X' % addr)
            return t.read(n) if n else t.write(bytes(data))

    class Person:
        @staticmethod
        def say(text='', indent=0):
            said.append(text)

        @staticmethod
        def line(prompt, idle=None):
            said.append(prompt)
            return answer
    with tempfile.TemporaryDirectory() as d:
        names = []
        for i, pkg in enumerate(packages):
            names.append(os.path.join(d, '%d.slmp' % i))
            with open(names[-1], 'wb') as fh:
                fh.write(pkg)
        return D.run(D.Commands(Cable(), Person(), os.path.join(d, 'copies'), ROOT), 'update', names), '\n'.join(said)


def outside_same(before, after):
    lay = fwpkg.layout()
    r = fwpkg.ranges(lay)
    keep = [(s, z) for n, (s, z) in r.items() if n != 'loader']
    for a in range(0, T.SIZE, 0x1000):
        if not any(s <= a < s + z for s, z in keep) and before[a:a + 0x1000] != after[a:a + 0x1000]:
            return False
    return True


def differential(so, vec, pk, tmp, seeds=8, steps=3000):
    """the image's updater in C against the Python reference model, message by message: two fake boards (two
    copies of the core library, so two flash parts) take the same random stream of host writes (status reads of
    every kind, ARM / ERASE / COMMIT / ABORT with good and bad arguments, data writes of a package, of random bytes,
    out of range, with a bad CRC-16, resent; whole package uploads; frames the framing check drops; other MCCS
    requests); after every message both replies must be the same bytes, and the running image and the flash the
    same at the checkpoints and the end"""
    import hashlib
    import shutil
    so2 = os.path.join(tmp, 'libupd_sim_ref.so')
    shutil.copyfile(so, so2)
    ref_sim, c_sim = T.Sim(so2), T.Sim(so)
    lay = fwpkg.layout()
    sec, unit = lay['sector'], P['data_unit']
    sizes = {0: lay['stage_a_size'], 1: lay['stage_b_size']}
    pkgs = [pk['old'], pk['new'], pk['corrupt']]
    total = {'msgs': 0, 'replies': 0, 'commits': 0, 'installs': 0, 'done': 0}
    for seed in range(seeds):
        rng = random.Random(1000 + seed)
        board(ref_sim, vec)
        board(c_sim, vec)
        ref, cee = T.FakeTarget(ref_sim), T.CTarget(c_sim)
        ref.boot_up()
        cee.boot_up()
        cur = rng.choice(pkgs)

        def send(frame, what):
            ref.take(frame)
            cee.take(frame)
            total['msgs'] += 1
            if ref.pending is not None:
                total['replies'] += 1
            if ref.pending != cee.pending or ref.running != cee.running:
                check(False, 'differential seed %d (%s, %s): reply %s / %s, running %s / %s' % (
                    seed, what, frame.hex(), ref.pending and ref.pending.hex(), cee.pending and cee.pending.hex(),
                    ref.running, cee.running))
                return False
            return True

        def data(off, chunk, bad=False):
            m = bytearray(U.data_write(off // unit, chunk))
            if bad:
                m[rng.randrange(2, len(m))] ^= 1 << rng.randrange(8)
            return send(U.request(bytes(m)), 'data')

        def upload():
            """a whole package into the free slot as the host tool sends it (some pieces twice)"""
            slot = c_sim.scan()['free']
            ok = send(U.request(U.arm(slot, len(cur))), 'arm')
            for n in range((len(cur) + sec - 1) // sec):
                ok = ok and send(U.request(U.erase(n)), 'erase')
            for off in range(0, len(cur), P['data_max']):
                chunk = cur[off:off + P['data_max']]
                chunk += b'\xff' * (-len(chunk) % unit)
                ok = ok and data(off, chunk)
                if rng.random() < 0.01:
                    ok = ok and data(off, chunk)
            if rng.random() < 0.8:
                commit = U.request(U.commit(int.from_bytes(cur[-4:], 'big'), rng.random() < 0.5))
                ok = ok and send(commit, 'commit')
                total['done'] += ref.state == P['ss_done'] or len(ref.boots) > 1 and ref.boots[-1] != ref.boots[-2]
                if rng.random() < 0.5:
                    ok = ok and send(commit, 'commit again')     # a resent COMMIT changes nothing
                ok = ok and send(U.request(U.status(P['st_session'])), 'status')
            return ok

        for step in range(steps):
            r = rng.random()
            if r < 0.25:
                edge = P['st_sector'] + max(0, (ref.length + sec - 1) // sec + rng.choice([-1, 0, 1]))
                off = rng.choice([0, 1, 2, 3, 4, 5, rng.randrange(0x10000), 0xFF, 0x100 + rng.randrange(80), edge])
                ok = send(U.request(U.status(off)), 'status')
            elif r < 0.30:
                slot = rng.choice([0, 1, 1, 0, 2, 0xFF])
                ln = rng.choice([len(cur), len(cur), 0, sizes.get(slot, 0x10000), sizes.get(slot, 0x10000) + 1,
                                 rng.randrange(1 << 24)])
                m = bytearray(U.arm(slot, ln))
                if rng.random() < 0.1:
                    m[5 + rng.randrange(4)] ^= 0x20
                ok = send(U.request(bytes(m)), 'arm')
            elif r < 0.36:
                ok = send(U.request(U.erase(rng.choice([0, 1, 2, rng.randrange(256)]))), 'erase')
            elif r < 0.66:
                off = rng.randrange(0, len(cur) + 64) // unit * unit
                n = rng.choice([4, 8, 8])
                chunk = cur[off:off + n] if rng.random() < 0.8 else bytes(rng.randrange(256) for _ in range(n))
                chunk = (chunk + b'\xff' * n)[:n]
                ok = data(off, chunk, bad=rng.random() < 0.05)
            elif r < 0.72:
                crc = cur[-4:] if rng.random() < 0.7 else rng.randbytes(4)
                install = rng.random() < 0.3
                total['commits'] += 1
                ok = send(U.request(U.commit(int.from_bytes(crc, 'big'), install)), 'commit')
            elif r < 0.74:
                ok = send(U.request(U.abort()), 'abort')
            elif r < 0.7425:
                cur = rng.choice(pkgs)
                ok = upload()
            elif r < 0.77:
                ok = send(U.request(U.commit(int.from_bytes(cur[-4:], 'big'), rng.random() < 0.5)), 'commit')
            else:
                kind = rng.randrange(6)
                if kind == 0:                                    # random bytes
                    frame = bytes(rng.randrange(256) for _ in range(rng.randrange(1, 17)))
                elif kind == 1:                                  # a broken checksum
                    frame = bytearray(U.request(U.status(rng.randrange(6))))
                    frame[-1] ^= 1
                    frame = bytes(frame)
                elif kind == 2:                                  # Get VCP brightness, Set VCP contrast
                    frame = U.request(rng.choice([bytes([0x01, 0x10]), bytes([0x03, 0x12, 0x00, 0x20])]))
                elif kind == 3:                                  # a table write of another VCP, or not at offset 0
                    frame = U.request(bytes([0xE7, rng.choice([0xF1, 0xF3, 0xE0]), rng.randrange(2), 1, 4]))
                elif kind == 4:                                  # a short or long table request
                    frame = U.request(bytes([rng.choice([0xE7, 0xE2]), rng.choice([0xF0, 0xF1, 0xF2])]) +
                                      rng.randbytes(rng.randrange(0, 12)))
                else:                                            # an unknown command, a command with extra bytes
                    frame = U.request(U.command(rng.choice([0, 5, 0xFF, P['cmd_abort'], P['cmd_erase']]),
                                                rng.randbytes(rng.randrange(0, 9))))
                ok = send(frame, 'other')
            if ref.boots and len(ref.boots) != len(cee.boots):
                check(False, 'differential seed %d: boots %s / %s' % (seed, ref.boots, cee.boots))
                ok = False
            if ok and (step % 250 == 249 or step == steps - 1):
                if hashlib.sha256(ref_sim.dump()).digest() != hashlib.sha256(c_sim.dump()).digest():
                    check(False, 'differential seed %d step %d: the flash differs' % (seed, step))
                    ok = False
            if not ok:
                break
        total['installs'] += len(ref.boots) - 1
    print('test_silma_update: differential C / python: %d seeds, %d messages (%d replies, %d commits, %d uploads '
          'committed, %d boots after an install): same replies and flash' % (
              seeds, total['msgs'], total['replies'], total['commits'], total['done'], total['installs']))
    return total


def main():
    so, vec = sys.argv[1], sys.argv[2]
    pk = {n: open(os.path.join(vec, n + '.slmp'), 'rb').read() for n in ('old', 'new', 'board2', 'newldr', 'corrupt')}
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

    # every scenario against the Python reference model and against the image's updater in C (lib/upd_ci.c)
    for model, cls in (('python', T.FakeTarget), ('C', T.CTarget)):
        f0 = fails

        def fresh(**kw):
            before = board(sim, vec)
            t = cls(sim, **kw)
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
        clean_data = sum(1 for p in t.log if len(p) > 1 and p[1] == P['vcp_data'])
        print('test_silma_update [%s]: clean first update: %d messages' % (model, msgs))

        # ---- a package for another panel (spec/panel/panels.tsv): refused before a byte is sent, whatever is allowed
        t, c, before = fresh()
        ident, img = c.identity(), c.image()
        check(ident['panel'] == 0, 'the board runs an image for panel 0')
        n0 = len(t.log)
        for name, change, any_variant, want in (('panel', {'panel': 1}, False, 'another panel'), ('panel', {'panel': 1}, True, 'another panel'),
                                                ('variant', {'variant': 1}, False, 'variant'), ('variant', {'variant': 1}, True, None)):
            said = refused(lambda: S.check_package(pk['new'], dict(ident, **change), img, any_variant=any_variant))
            check((said is None) if want is None else want in (said or ''), 'another %s, any variant %s: %s' % (name, any_variant, said))
        # a panel file without a number of its own: equal numbers do not show that it is the same panel
        parse, own = S.fwpkg.parse, S.target.OWN_FILE
        S.fwpkg.parse = lambda *a: (lambda i: dict(i, image=dict(i['image'], panel=own)))(parse(*a))
        try:
            for own_panel, at, want in ((False, own, 'no number of its own'), (True, own, None), (True, 0, 'another panel')):
                said = refused(lambda: S.check_package(pk['new'], dict(ident, panel=at), img, own_panel=own_panel))
                check((said is None) if want is None else want in (said or ''), 'a panel without a number, own_panel %s, the board has %d: %s' % (
                    own_panel, at, said))
        finally:
            S.fwpkg.parse = parse
        check(len(t.log) == n0, 'another panel: nothing sent')

        # ---- a bad bus
        t, c, before = fresh(nack=0.05, dup=0.03, garble=0.03, seed=11)
        check(S.upload(c, pk['new'], previous=pk['old']) == new_id, 'bad bus: update runs new')
        check(outside_same(before, sim.dump()), 'bad bus: nothing outside changed')
        print('test_silma_update [%s]: bad bus: %d messages, %d retried' % (model, c.sent, c.failed))

        # ---- the slave's poll (UP.T.GAP): back-to-back writes are lost, the tool's pause keeps every one
        t, c, before = fresh(poll=0.006)
        c = S.Client(t, sleep=t.sleep, gap=0.0)
        check(refused(lambda: S.upload(c, pk['new'], previous=pk['old'])) and t.lost > 0,
              'no pause between writes: messages lost (%d), the upload stops' % t.lost)
        check(t.running == old_id, 'no pause: still old')
        t, c, before = fresh(poll=0.006)
        c = S.Client(t, sleep=t.sleep)
        check(S.upload(c, pk['new'], previous=pk['old']) == new_id and t.lost == 0,
              'pause %.3f s after every write: update runs new, %d lost' % (S.GAP_S, t.lost))
        check(outside_same(before, sim.dump()), 'pause: nothing outside changed')

        # ---- reads before the reply is loaded (UP.T.STALE): the slave still holds the reply before it
        t, c, before = fresh(stale=0.6, seed=5)
        check(S.upload(c, pk['new'], previous=pk['old']) == new_id, 'stale replies: update runs new (%d messages, '
              '%d retried)' % (c.sent, c.failed))
        n_data = sum(1 for p in t.log if len(p) > 1 and p[1] == P['vcp_data'])
        check(n_data == clean_data, 'stale replies: no sector sent twice (%d data writes, clean %d)' % (
            n_data, clean_data))

        # ---- a sector CRC slower than the usual reads (UP.T.SLOW): a request sent again would take the finished reply away
        t, c, before = fresh(crc_s=0.088)
        c = S.Client(t, wait=0.01, sleep=t.sleep)
        check(S.upload(c, pk['new'], previous=pk['old']) == new_id and c.failed <= t.install_nacks, 'slow sector CRC: update runs new (%d retried)' % c.failed)

        # ---- a running image that has not confirmed itself yet, and one that never does (UP.T.CONF)
        t, c, before = fresh(crash_ids=(old_id,))
        c = S.Client(t, sleep=t.sleep)
        check('confirmed itself' in (refused(lambda: S.upload(c, pk['new'], previous=pk['old'])) or '') and t.clock >= 14
              and not any(p[1] == P['vcp_ctrl'] for p in t.log if len(p) > 1), 'never confirmed: refused before anything is armed')

        def late(s, t=t):
            t.sleep(s)
            if 5 < t.clock and not sim.scan()['confirmed']:
                sim.lib.sim_confirm(old_id)
        t.clock, c.sleep = 0.0, late
        check('previous' in (refused(lambda: S.upload(c, pk['new'])) or ''), 'confirmed late: then the usual rule for a way back')
        check(S.upload(c, pk['new'], previous=pk['old']) == new_id, 'confirmed late: update runs new')

        # ---- one data write lost (UP.T.FILL): the second try fills the sector without an erase
        t, c, before = fresh(drop_unit=(3 * 4096 + 1000) // P['data_unit'])
        check(S.upload(c, pk['new'], no_fallback=True) == new_id and t.lost == 1, 'one data write lost: update runs new')
        erases = [p for p in t.log if len(p) > 4 and p[1] == P['vcp_ctrl'] and p[4] == P['cmd_erase']]
        check(not erases, 'one data write lost: filled without an erase (%d erases)' % len(erases))

        # ---- an ARM lost on the bus, and the ABORT of a session somebody left open (UP.T.LOST)
        t, c, before = fresh(drop_cmd=P['cmd_arm'])
        check(S.upload(c, pk['new'], no_fallback=True) == new_id and t.lost == 1, 'first ARM lost: sent again, update runs new')
        t, c, before = fresh(drop_cmd=P['cmd_abort'])
        c.send(U.arm(c.session()['free'], len(pk['new']) + 4096))
        check(S.upload(c, pk['new'], no_fallback=True) == new_id and t.lost == 1, 'an old session, its ABORT lost: sent again, update runs new')

        # ---- a bus that loses one write in twenty (UP.T.FILL: holes are filled, not started over)
        t, c, before = fresh()
        rng, take = random.Random(5), t.take
        t.take = lambda frame: None if rng.random() < 0.05 else take(frame)
        check(S.upload(c, pk['new'], no_fallback=True) == new_id, 'one write in twenty lost: update runs new')
        erases = [p for p in t.log if len(p) > 4 and p[1] == P['vcp_ctrl'] and p[4] == P['cmd_erase']]
        check(not erases, 'one write in twenty lost: no erase (%d)' % len(erases))
        t.take = take

        # ---- a slave that loses one message in six when the next one comes too soon (UP.T.SLOWER: USB-C before BL-775): the pause grows until
        # the sectors pass at once, and stays; it does not grow for a bus that loses less than that now and then
        for need, chance, most in ((0.020, 0.17, 0.022), (0.030, 0.17, 0.032), (0.040, 0.17, S.GAP_LONGEST_S), (0.060, 0.002, S.GAP_S)):
            t, c, before = fresh()
            rng, take, said, last = random.Random(7), t.take, [], [-1.0]

            def hurried(frame):
                soon, last[0] = t.clock - last[0] < need, t.clock
                if soon and rng.random() < chance:
                    t.lost += 1
                else:
                    take(frame)
            t.take = hurried
            c = S.Client(t, sleep=t.sleep, say=said.append)
            check(S.upload(c, pk['new'], no_fallback=True) == new_id and round(c.gap, 3) == most and t.lost > 0,
                  'loses %.1f %% under %.0f ms: update runs new, pause %.0f ms, %d lost' % (chance * 100, need * 1000, c.gap * 1000, t.lost))
            check(sum('get lost' in m for m in said) == round((most - S.GAP_S) / S.GAP_STEP_S), 'each longer pause is said once: %s' % said)
            check(outside_same(before, sim.dump()), 'a longer pause: nothing outside changed')

        # ---- a COMMIT lost on the bus: the session stays armed without an error, the tool sends it again
        t, c, before = fresh(drop_cmd=P['cmd_commit'])
        check(S.upload(c, pk['new'], no_fallback=True) == new_id and c.commits == 2 and t.lost == 1,
              'first COMMIT (install) lost: sent again, update runs new (%d COMMITs)' % c.commits)
        t, c, before = fresh(drop_cmd=P['cmd_commit'])
        S.upload(c, pk['old'], stage_only=True, no_fallback=True)
        check(sim.scan()['staged'][0] == old_id and c.commits == 2, 'stage only, first COMMIT lost: staged (%d '
              'COMMITs)' % c.commits)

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

        # ---- a slot written over since its STAGED record (UP.T.HOLD: a restore of the whole flash keeps the log):
        # the board reports no package there, the tool asks for --previous, the slot is free for it, and the
        # fallback works afterwards
        t, c, before = fresh(crash_ids=[new_id])
        S.upload(c, pk['old'], stage_only=True, no_fallback=True)
        check(c.staged() == [old_id, 0], 'hold: old staged in A (%s)' % c.staged())
        a = sim.lib.sim_slot_base(0)
        junk = random.Random(7).randbytes(len(pk['old']))
        ctypes.memmove(ctypes.addressof(sim.flash) + a, junk, len(junk))
        check(c.staged() == [0, 0] and c.session()['free'] == 0, 'hold: A written over: holds nothing, A free')
        check('previous' in (refused(lambda: S.upload(c, pk['new'])) or ''), 'hold: --previous asked again')
        check(S.upload(c, pk['new'], previous=pk['old']) == new_id, 'hold: old into A again, new starts once')
        check(c.staged() == [old_id, new_id], 'hold: staged after (%s)' % c.staged())
        for _ in range(F['tries'] + 1):
            t.boot_up()
        check(t.running == old_id and sim.scan()['bad'] == new_id, 'hold: fallback to old (%s)' % t.boots)

        # ---- the same through ./silma update
        def armed(t):
            return any(len(p) > 1 and p[1] == P['vcp_ctrl'] for p in t.log)
        t, c, before = fresh()
        rc, said = silma_update(t, [pk['new']], 'no')
        check(rc == 1 and 'NO SPARE' in said and '--previous' in said and not armed(t), './silma update, no spare, no: %s' % said)
        rc, said = silma_update(t, [pk['new'], pk['new']])
        check(rc == 1 and 'not the one of the Silma' in said and not armed(t), './silma update, a wrong old package: %s' % said)
        rc, said = silma_update(t, [pk['new'], pk['old']])
        check(rc == 0 and 'NO SPARE' not in said and 'stays as the spare' in said and t.running == new_id, './silma update --previous: %s' % said)
        check(c.staged() == [old_id, new_id] and outside_same(before, sim.dump()), './silma update --previous: both packages in')
        rc, said = silma_update(t, [pk['new']])
        check(rc == 0 and 'nothing to do' in said, './silma update, the same image again: %s' % said)
        t, c, before = fresh()
        rc, said = silma_update(t, [pk['new']])
        check(rc == 0 and 'NO SPARE' in said and 'stays as the spare' not in said and t.running == new_id, './silma update without a spare: %s' % said)
        t, c, before = fresh()
        S.upload(c, pk['old'], stage_only=True, no_fallback=True)
        rc, said = silma_update(t, [pk['new']])
        check(rc == 0 and 'NO SPARE' not in said and t.running == new_id, './silma update, the spare is in the device: %s' % said)
        t, c, before = fresh(crash_ids=(old_id,))
        rc, said = silma_update(t, [pk['new'], pk['old']])
        check(rc == 1 and 'runs well' in said and not armed(t), './silma update, never confirmed: %s' % said)

        # a board that never answers again: an end, and words that fit a device without a spare
        for pkgs, want in (([pk['new']], 'If the screen stays dark'), ([pk['new'], pk['old']], 'keeps a Silma that works')):
            t, c, before = fresh()
            boot_up = t.boot_up

            def gone(*a, boot_up=boot_up, t=t, **kw):
                boot_up(*a, **kw)
                t.dead = True
            t.boot_up = gone
            rc, said = silma_update(t, pkgs)
            check(rc == 1 and 'does not answer after the commit' in said and want in said, './silma update, silent after the commit: %s' % said)

        # ---- refusals before any write
        t, c, before = fresh()
        for name in ('board2', 'newldr', 'corrupt'):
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
        print('test_silma_update [%s]: scenarios %s' % (model, 'PASS' if fails == f0 else 'FAIL'))

    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        f0 = fails
        tot = differential(so, vec, pk, tmp)
        check(tot['installs'] > 0 and tot['done'] > 0 and tot['replies'] > 0, 'the differential stream reached commits '
              'and installs')
        print('test_silma_update: differential %s' % ('PASS' if fails == f0 else 'FAIL'))

    print('%s: test_silma_update (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
