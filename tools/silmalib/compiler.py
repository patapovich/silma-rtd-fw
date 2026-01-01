# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""The pinned compiler for ./silma build: found on this computer, or fetched once.

toolchain.lock names the compiler: its version, the SHA-256 of its programs and library, and the archive that holds
them (one place, its size and its SHA-256). ready(root, say) gives the folder of its programs:
  - SDCC_BIN, when the person has set it;
  - /opt/sdcc/..., where the build host has it;
  - ~/.cache/silma-compiler/, Silma's own folder. An empty one is filled from the archive.
Each is used only when the files in it have the hashes of toolchain.lock. The archive comes from the place in
toolchain.lock and from no other; it is unpacked only after its hash was right, into a folder of its own that gets
its name at the end, so a fetch that broke off leaves nothing that looks finished. On a computer without a network
the archive can be put into Silma's folder by hand; its hash is checked the same way.
"""
import collections
import hashlib
import http.client
import os
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.error
import urllib.request

SYSTEM = '/opt/sdcc/snap17339/sdcc'                             # the Makefile looks at the same two places
OWN = os.path.join('~', '.cache', 'silma-compiler')
TIMEOUT = 60                                                    # seconds without a byte
Lock = collections.namedtuple('Lock', 'version build files size sha256 url')


class Stop(Exception):
    """no compiler; the text says why and what to do"""


def read_lock(root):
    version, files, archive = None, [], None
    with open(os.path.join(root, 'toolchain.lock'), encoding='utf-8') as f:
        for line in f:
            m = re.match(r'sdcc (\S+) #(\d+)$', line)
            version = m.groups() if m else version
            m = re.match(r'sha256 ([0-9a-f]{64}) ((?:bin|share)/\S+)$', line)
            files += [m.groups()] if m else []
            m = re.match(r'archive (\d+) ([0-9a-f]{64}) (https://\S+)$', line)
            archive = m.groups() if m else archive
    if not (version and files and archive):
        raise Stop('toolchain.lock does not name the compiler, its files and its archive. Take the file as it came with Silma.')
    return Lock(version[0], version[1], files, int(archive[0]), archive[1], archive[2])


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for part in iter(lambda: f.read(1 << 20), b''):
            h.update(part)
    return h.hexdigest()


def fault(folder, lock):
    """what is wrong with the compiler in a folder, or None: every file of toolchain.lock with its hash, and it starts"""
    for want, rel in lock.files:
        path = os.path.join(folder, rel)
        if not os.path.isfile(path):
            return '%s is not there' % rel
        if sha256(path) != want:
            return '%s is another file than the one toolchain.lock names' % rel
    try:
        r = subprocess.run([os.path.join(folder, 'bin', 'sdcc'), '--version'], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, errors='replace')
    except OSError as e:
        return 'it does not start on this computer (%s)' % e.strerror
    if r.returncode or '%s #%s' % (lock.version, lock.build) not in r.stdout:
        return 'it does not start on this computer (%s)' % (r.stdout.strip().split('\n')[0] or 'exit %d' % r.returncode)
    return None


class HttpsOnly(urllib.request.HTTPRedirectHandler):
    """the release page sends the reader on to its file store: followed, but never out of https"""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not newurl.startswith('https://'):
            raise urllib.error.URLError('sent on to a place without https')
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def open_url(url):
    return urllib.request.build_opener(HttpsOnly).open(urllib.request.Request(url, headers={'User-Agent': 'silma'}), timeout=TIMEOUT)


def mb(size):
    return '%d MB' % round(size / 1e6)


def download(lock, path):
    """the archive into a file, never more than its pinned size"""
    got, shown = 0, sys.stdout.isatty()
    try:
        with open_url(lock.url) as r, open(path, 'wb') as f:
            while got <= lock.size:
                part = r.read(1 << 16)
                if not part:
                    break
                f.write(part)
                got += len(part)
                if shown:
                    print('\r  %3d %%' % min(100, 100 * got // lock.size), end='', flush=True)
    except (urllib.error.URLError, http.client.HTTPException, OSError) as e:
        raise Stop('The compiler could not be fetched: %s.' % (getattr(e, 'reason', None) or e))
    finally:
        if shown:
            print('\r       \r', end='')
    if got < lock.size:
        raise Stop('The connection broke off after %s of %s.' % (mb(got), mb(lock.size)))


def unpack(archive, folder):
    with tarfile.open(archive, 'r:bz2') as t:
        # Python before 3.12 may not know the filter; the hash has already said whose archive this is
        t.extractall(folder, **({'filter': 'data'} if hasattr(tarfile, 'data_filter') else {}))


def fetch(lock, own, final, say):
    """fill Silma's own folder: final/sdcc/ is the compiler afterwards"""
    where = platform.system(), platform.machine()
    if where not in (('Linux', 'x86_64'), ('Linux', 'amd64')):
        raise Stop('Silma\'s compiler, SDCC %s #%s, runs on a PC with Linux (x86_64); this computer is %s %s. On Windows the '
                   'Linux of WSL will do.' % (lock.version, lock.build, *where))
    folder = os.path.expanduser(own)
    name = lock.url.rsplit('/', 1)[1]
    by_hand = os.path.join(folder, name)
    again = 'Run ./silma build again. Without a network here: fetch the file on another computer, put it into %s and run ' \
            './silma build again.' % own
    os.makedirs(folder, exist_ok=True)
    work = tempfile.mkdtemp(prefix='fetch-', dir=folder)
    try:
        if os.path.exists(by_hand):
            archive = by_hand
            say('Taking the compiler, SDCC %s #%s, from the file %s in %s.' % (lock.version, lock.build, name, own))
        else:
            archive = os.path.join(work, name)
            say('Silma needs its compiler, SDCC %s #%s, and it is not on this computer yet. Fetching it once, %s, into %s; '
                'nothing else on this computer is changed. It comes from' % (lock.version, lock.build, mb(lock.size), own))
            say(lock.url, 2)
            try:
                download(lock, archive)
            except Stop as e:
                raise Stop('%s\n%s' % (e, again))
        if os.path.getsize(archive) != lock.size or sha256(archive) != lock.sha256:
            raise Stop('This is not the file that toolchain.lock names (its SHA-256 is another one), so it was not used. ' + (
                'Remove %s from %s and run ./silma build again.' % (name, own) if archive == by_hand else again))
        say('The file is the right one (SHA-256). Unpacking it, which takes up to a minute.')
        new = os.path.join(work, 'new')
        unpack(archive, new)
        bad = fault(os.path.join(new, 'sdcc'), lock)
        if bad:
            raise Stop('The compiler was fetched, but it cannot be used: %s.' % bad)
        if os.path.exists(final):
            os.rename(final, os.path.join(work, 'old'))
        os.rename(new, final)
    except (tarfile.TarError, EOFError, OSError) as e:
        raise Stop('The compiler could not be put into %s: %s. It needs about 300 MB there.' % (own, getattr(e, 'strerror', None) or e))
    finally:
        shutil.rmtree(work, ignore_errors=True)


def ready(root, say):
    """the folder of the compiler's programs, for SDCC_BIN of the Makefile"""
    lock = read_lock(root)
    given = os.environ.get('SDCC_BIN')
    if given:
        bad = fault(os.path.dirname(os.path.abspath(given)), lock)
        if bad:
            raise Stop('SDCC_BIN is set to %s, and the compiler there cannot be used: %s. Without SDCC_BIN, ./silma build finds or '
                       'fetches the right one.' % (given, bad))
        return os.path.abspath(given)
    if fault(SYSTEM, lock) is None:
        return os.path.join(SYSTEM, 'bin')
    final = os.path.join(os.path.expanduser(OWN), 'sdcc-%s-%s' % (lock.version, lock.build))
    mine = os.path.join(final, 'sdcc')
    if os.path.exists(final):
        bad = fault(mine, lock)
        if bad is None:
            return os.path.join(mine, 'bin')
        say('The compiler in %s is damaged: %s. It is made anew.' % (OWN, bad))
    fetch(lock, OWN, final, say)
    print()
    return os.path.join(mine, 'bin')
