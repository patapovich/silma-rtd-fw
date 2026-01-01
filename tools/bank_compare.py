#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""bank_compare.py IMAGE_1MB: code-banking facts of a flash image (spec/image.md BK2): per-bank identical prefix vs bank 0,
sites that write XDATA FFFF (90 FF FF ... F0) in bank 0."""
import sys
img = open(sys.argv[1], 'rb').read()
B = 0x10000
b0 = img[:B]
for k in range(1, 16):
    bk = img[k * B:(k + 1) * B]
    n = 0
    while n < B and bk[n] == b0[n]:
        n += 1
    ff = bk.count(0xFF)
    print('bank %2d: identical prefix 0x%04X, 0xFF bytes %d' % (k, n, ff))
for i in range(B - 3):
    if b0[i] == 0x90 and b0[i + 1] == 0xFF and b0[i + 2] == 0xFF:
        print('bank0 mov dptr,#FFFF at 0x%04X: %s' % (i, b0[i:i + 12].hex(' ')))
