#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_build_id.py [--tag TEXT]... FILE...

Prints the build id as a C constant (0xXXXXXXXXu): the first 4 bytes of the SHA-256 over the build variant tags
and the contents of the given source files (sorted by path). Deterministic: the same sources and options give
the same id, so the boot record treats a reflash of a different image as a cold boot (spec/debug_slave.md)."""
import hashlib, sys

tags, files = [], []
a = sys.argv[1:]
while a:
    if a[0] == '--tag':
        tags.append(a[1]); a = a[2:]
    else:
        files.append(a[0]); a = a[1:]
h = hashlib.sha256()
for t in tags:
    h.update(b'tag\0' + t.encode() + b'\0')
for f in sorted(set(files)):
    h.update(b'file\0' + f.encode() + b'\0')
    h.update(open(f, 'rb').read())
print('0x%su' % h.hexdigest()[:8].upper())
