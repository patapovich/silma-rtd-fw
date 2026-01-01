# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""The copies of a device's flash on this computer: silma-backup-<board>-<day>-<time>.bin and beside it a small text of the same
name that says what the copy holds. A copy is never written over, nobody but its owner can read it, and it never leaves this
computer: it holds the keys of one board.

    save(folder, flash, facts)  -> path of the copy; FACTS are the lines of the text (LINES)
    load(path)                  -> (flash, facts); CopyError when the two files do not belong together
    listed(folder)              -> [(path, facts)], oldest first"""
import hashlib
import os
import re
import time

NAME = re.compile(r'silma-backup-.*\.bin')
LINES = ('made', 'board', 'chip', 'flash', 'firmware', 'silma')     # silma: yes = it does not hold the firmware the device came with
HEAD = '# Silma: what the copy %s holds. Keep the two files together.\n# Do not give the copy to anyone: it holds keys that belong to one board alone.\n'


class CopyError(Exception):
    """the text is for the person"""


def _create(path, data):
    """a new file for its owner alone, on the disk before this returns"""
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, 'wb') as fh:
        fh.write(data)
        fh.flush()
        os.fsync(fh.fileno())


def save(folder, flash, facts, now=None):
    now = now or time.localtime()
    facts = dict(facts, made=time.strftime('%Y-%m-%d %H:%M', now))
    word = re.sub(r'[^a-z0-9]+', '-', (facts.get('board') or 'board').lower()).strip('-') or 'board'
    base = os.path.join(folder, 'silma-backup-%s-%s' % (word, time.strftime('%Y-%m-%d-%H%M', now)))
    os.makedirs(folder, exist_ok=True)
    for n in range(1, 1000):
        path = base + ('-%d' % n if n > 1 else '')
        if os.path.exists(path + '.txt'):
            continue
        try:
            _create(path + '.bin', flash)
        except FileExistsError:
            continue
        text = HEAD % os.path.basename(path + '.bin') + '\n[copy]\n'
        text += ''.join('%-8s = %s\n' % (k, facts.get(k) or 'not known') for k in LINES)
        _create(path + '.txt', (text + 'sha256   = %s\n' % hashlib.sha256(flash).hexdigest()).encode())
        return path + '.bin'
    raise CopyError('%s holds too many copies of this minute' % folder)


def _facts(path):
    out = {}
    with open(path, encoding='utf-8') as fh:
        for line in fh:
            key, eq, value = line.partition('=')
            if eq and line[0] != '#':
                out[key.strip()] = value.strip()
    return out


def load(path):
    path = path[:-4] + '.bin' if path.endswith('.txt') else path
    text = path[:-4] + '.txt'
    if not NAME.fullmatch(os.path.basename(path)) or not os.path.exists(path):
        raise CopyError('%s is not a copy that Silma saved (they are named silma-backup-...bin).' % path)
    if not os.path.exists(text):
        raise CopyError('%s has lost its text file %s, so nobody can say what it holds.' % (path, os.path.basename(text)))
    facts = _facts(text)
    with open(path, 'rb') as fh:
        flash = fh.read()
    if hashlib.sha256(flash).hexdigest() != facts.get('sha256'):
        raise CopyError('%s is damaged: it is not what was saved.' % path)
    return flash, facts


def listed(folder):
    out = []
    for name in os.listdir(folder) if os.path.isdir(folder) else ():
        text = os.path.join(folder, name[:-4] + '.txt')
        if NAME.fullmatch(name) and os.path.exists(text):
            out.append((os.path.join(folder, name), _facts(text)))
    return sorted(out, key=lambda x: (x[1].get('made', ''), len(x[0]), x[0]))
