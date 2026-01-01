#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""the boot verdicts of tests/sim/ucsim_smoke.py on made-up looks: a state, its tick bounds, a missing look"""
import os, sys, unittest

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'sim'))
import ucsim_smoke as u

RUN = {'w_mode': 1, 'w_led': 2, 'w_ps1': 0, 'w_ps0': 51, 'w_pnl': 1, 'w_fl2': 0x12}
HELD, MAX = u.HOLDOFF_MS, u.BOOT_TICKS_MAX


def ok(state, tick, held=0, **w):
    return u.boot_verdict(state, 'boot', dict(RUN, **w), tick, held)[0]


class BootVerdict(unittest.TestCase):
    def test_run(self):
        self.assertTrue(ok('RUN', 100))
        self.assertTrue(ok('RUN', 100, w_ps1=1, w_ps0=0))
        self.assertFalse(ok('RUN', 100, w_ps0=50))      # the loop has not run enough
        self.assertFalse(ok('RUN', 100, w_led=0))       # RUN, but the LED service not told yet
        self.assertFalse(ok('RUN', 100, w_mode=0))      # still in the boot: the old look at 400 ms
        self.assertFalse(ok('RUN', 100, w_mode=3))      # still held back

    def test_fault(self):
        self.assertTrue(ok('FAULT', 100, w_pnl=10))
        self.assertFalse(ok('FAULT', 100))

    def test_safe(self):
        self.assertTrue(ok('SAFE', 100, w_mode=2))
        self.assertFalse(ok('SAFE', 100))
        self.assertFalse(ok('SAFE', 100, w_mode=2, w_fl2=0x10))

    def test_bounds(self):
        self.assertTrue(ok('RUN', MAX))
        self.assertFalse(ok('RUN', MAX + 1))
        self.assertTrue(ok('RUN', HELD + MAX, HELD))
        self.assertFalse(ok('RUN', HELD + MAX + 1, HELD))
        self.assertFalse(ok('RUN', HELD - 1, HELD))     # a DEBUG cold boot that skipped its hold-off

    def test_no_look(self):
        self.assertFalse(ok('RUN', None))
        self.assertFalse(ok('RUN', 100, w_fl2=None))


if __name__ == '__main__':
    unittest.main()
