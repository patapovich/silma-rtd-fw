#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/silmalib/compiler.py: which compiler ./silma build takes, and how it fetches one.

A small made-up compiler and a lock file that names it stand in for the real ones, and a server on this computer for the
place in toolchain.lock: no test uses the network. Every way a fetch can go wrong has to end with a message, without a
compiler and without a leftover file. The last part holds the real toolchain.lock and the Makefile against the module.
"""
import contextlib
import hashlib
import http.server
import io
import os
import re
import sys
import tarfile
import tempfile
import threading
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from silmalib import compiler as K  # noqa: E402

NAME = 'sdcc-made-up.tar.bz2'
URL = 'https://silma.invalid/' + NAME
PROGRAM = '#!/bin/sh\necho "SDCC : mcs51 4.6.5 #17339 (Linux)"\n'
fails = 0


def check(name, ok, detail=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, '' if ok else '\n      ' + str(detail).strip()[-1500:]))
    fails += 0 if ok else 1


def fake_archive(program=PROGRAM):
    """a compiler of two files -> (the archive's bytes, the lines of a lock file for it); the same bytes every time"""
    files = {'bin/sdcc': program.encode(), 'share/sdcc/lib/mcs51-large/libsdcc.lib': b'a library\n'}
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w:bz2') as t:
        for rel, data in files.items():
            ti = tarfile.TarInfo('sdcc/' + rel)
            ti.size, ti.mode = len(data), 0o755 if rel.startswith('bin/') else 0o644
            t.addfile(ti, io.BytesIO(data))
    blob = buf.getvalue()
    lines = ['sdcc 4.6.5 #17339'] + ['sha256 %s %s' % (hashlib.sha256(d).hexdigest(), rel) for rel, d in files.items()]
    return blob, '\n'.join(lines + ['archive %d %s %s' % (len(blob), hashlib.sha256(blob).hexdigest(), URL)]) + '\n'


class Place:
    """the server: gives `body` with `status`, or says that it is longer than it is"""

    def __init__(self):
        self.body, self.status, self.claim, self.asked = b'', 200, None, 0
        place = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                place.asked += 1
                self.send_response(place.status)
                self.send_header('Content-Length', str(place.claim or len(place.body)))
                self.end_headers()
                self.wfile.write(place.body)

            def log_message(self, *args):
                pass

        self.httpd = http.server.HTTPServer(('127.0.0.1', 0), Handler)
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def open(self, url):
        assert url == URL, url
        no_proxy = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        return no_proxy.open('http://127.0.0.1:%d/' % self.httpd.server_port, timeout=10)


def run(d):
    """ready() -> (the folder or None, everything it said)"""
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        try:
            got = K.ready(d, print_plain)
        except K.Stop as e:
            got = None
            print(e)
    return got, out.getvalue()


def print_plain(text='', indent=0, hang=0):
    print(' ' * indent + text)


def fetching():
    place = Place()
    K.open_url = place.open
    K.SYSTEM = '/nonexistent/sdcc'
    blob, lock = fake_archive()
    with tempfile.TemporaryDirectory() as d:
        os.environ['HOME'] = d
        os.environ.pop('SDCC_BIN', None)
        own = os.path.join(d, '.cache', 'silma-compiler')
        final = os.path.join(own, 'sdcc-4.6.5-17339', 'sdcc', 'bin')

        def lockfile(text):
            with open(os.path.join(d, 'toolchain.lock'), 'w', encoding='utf-8') as f:
                f.write(text)

        def refused(name, words, asked=1):
            """no compiler, the words in the message, nothing left in Silma's folder"""
            n = place.asked
            got, text = run(d)
            left = [x for x in os.listdir(own) if x != NAME] if os.path.isdir(own) else []
            check(name, got is None and words in text and not left and place.asked == n + asked, (got, text, left, place.asked - n))

        lockfile(lock)
        place.body = blob[:-1] + bytes([blob[-1] ^ 1])
        refused('one bit of the archive is another one', 'is not the file that toolchain.lock names')
        place.body = b'<html>a login page</html>' + blob
        refused('the answer is longer than the archive', 'is not the file that toolchain.lock names')
        place.body = blob[:100]
        refused('the answer is shorter than the archive', 'broke off')
        place.claim = len(blob)
        refused('the connection breaks off', 'broke off')
        place.claim, place.status = None, 404
        refused('the place does not have the file', 'could not be fetched: Not Found')
        place.status = 200

        def no_network(url):
            raise urllib.error.URLError('no route to the host')
        K.open_url = no_network
        refused('no network', 'could not be fetched: no route to the host', 0)
        check('no network: how to do it by hand', 'put it into ~/.cache/silma-compiler' in run(d)[1])
        K.open_url = place.open

        other = fake_archive('#!/bin/sh\necho "SDCC : mcs51 4.4.0 #14620"\n')
        place.body = other[0]
        lockfile(other[1])
        refused('a compiler that says another version', 'does not start on this computer (SDCC : mcs51 4.4.0')
        place.body = blob
        lockfile(re.sub('sha256 .{64} bin', 'sha256 ' + '0' * 64 + ' bin', lock))
        refused('a program with another hash in the right archive', 'bin/sdcc is another file')
        lockfile(lock.replace('archive ', 'archives '))
        refused('a lock file without the archive', 'does not name the compiler', 0)
        lockfile(lock.replace('https:', 'http:'))
        refused('a lock file with a place without https', 'does not name the compiler', 0)
        lockfile(lock)
        system = K.platform.system
        K.platform.system = lambda: 'Darwin'
        refused('a computer the compiler does not run on', 'runs on a PC with Linux', 0)
        K.platform.system = system

        os.makedirs(own, exist_ok=True)
        by_hand = os.path.join(own, NAME)
        with open(by_hand, 'wb') as f:
            f.write(blob + b'x')
        refused('a wrong file put there by hand', 'Remove %s from' % NAME, 0)
        check('that file is left alone', os.path.exists(by_hand))
        with open(by_hand, 'wb') as f:
            f.write(blob)
        n = place.asked
        got, text = run(d)
        check('the right file put there by hand', got == final and place.asked == n, (got, text))
        os.remove(by_hand)

        os.remove(os.path.join(final, 'sdcc'))
        got, text = run(d)
        check('a damaged one is made anew', got == final and 'damaged: bin/sdcc is not there' in text and place.asked == n + 1, text)
        check('nothing else is left there', os.listdir(own) == ['sdcc-4.6.5-17339'], os.listdir(own))
        got, text = run(d)
        check('the second time it is there, and nothing is said', (got, text, place.asked) == (final, '', n + 1), text)

        os.environ['SDCC_BIN'] = os.path.join(d, 'nowhere', 'bin')
        refused_text = run(d)
        check('SDCC_BIN names no compiler', refused_text[0] is None and 'SDCC_BIN is set to' in refused_text[1], refused_text)
        os.environ['SDCC_BIN'] = final + '/'
        check('SDCC_BIN names the right one', run(d) == (final, ''), run(d))
        del os.environ['SDCC_BIN']
        K.SYSTEM = os.path.dirname(final)
        with tempfile.TemporaryDirectory() as empty:
            os.environ['HOME'] = empty
            check('the one of the build host is taken first', run(d) == (final, '') and not os.listdir(empty), run(d))
    place.httpd.shutdown()


def redirects():
    req = urllib.request.Request('https://silma.invalid/a')
    for to, ok in (('https://files.invalid/a', True), ('http://files.invalid/a', False), ('file:///etc/passwd', False)):
        try:
            K.HttpsOnly().redirect_request(req, None, 302, 'Found', {}, to)
            got = True
        except urllib.error.URLError:
            got = False
        check('sent on to %s: %s' % (to, 'followed' if ok else 'refused'), got == ok)


def real_files():
    lock = K.read_lock(ROOT)
    check('toolchain.lock: five files and an archive of the same revision', len(lock.files) == 5 and
          '-%s-' % lock.build in lock.url and '%s-%s/' % (lock.version, lock.build) in lock.url, lock)
    with open(os.path.join(ROOT, 'Makefile'), encoding='utf-8') as f:
        make = f.read()
    for place in (SYSTEM + '/bin', '$(HOME)%s/sdcc-%s-%s/sdcc/bin' % (OWN[1:], lock.version, lock.build)):
        check('the Makefile looks at ' + place, place in make)


SYSTEM, OWN = K.SYSTEM, K.OWN
if __name__ == '__main__':
    real_files()
    redirects()
    fetching()
    print('test_silma_compiler: %s' % ('%d FAILED' % fails if fails else 'all passed'))
    sys.exit(1 if fails else 0)
