#!/bin/sh
# Checks on the Linux host the events of rejections nothing handles
# (unhandledrejection, rejectionhandled and PromiseRejectionEvent): the pages
# of tests/browser-unhandled-rejection/ are served on a loopback port, with
# the headers of headers.json, in a view of its own threads; a page of
# cross.html loads scripts of another origin (the same server under the name
# localhost).  The console lines that begin with "TT " are compared one by one
# with the page's .want file (spaces at the end of a line aside), and the
# console lines of an unhandled rejection are counted.
# Last line: browser-unhandled-rejection-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-unhandled-rejection-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-unhandled-rejection}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-unhandled-rejection-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
cp "$root"/tests/browser-unhandled-rejection/* "$work"/ || exit 1

"$python" -I - "$work" "$browser" <<'PY'
import functools, http.server, json, os, subprocess, sys, threading

work, browser = sys.argv[1], sys.argv[2]

# The pages, each with the number of console lines of a rejection nothing handles.
PAGES = [('main', 1), ('ctor', 0), ('cross', 5), ('frame', 0), ('worker', 1)]

with open(os.path.join(work, 'headers.json'), encoding='utf-8') as source:
    HEADERS = json.load(source)


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format, *args):
        pass

    def end_headers(self):
        for name, value in HEADERS.get(os.path.basename(self.path.split('?')[0]), []):
            self.send_header(name, value)
        super().end_headers()


def run(server, name, lines):
    url = 'http://127.0.0.1:%d/%s.html' % (server.server_port, name)
    environment = dict(os.environ, BROWSER_WORKER='1')
    try:
        result = subprocess.run([browser, '--run', '--async', '--threads', '--follow=1', '--settle-ms=10000', url],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=environment, timeout=120)
        output = result.stdout.decode('utf-8', 'replace')
        status = result.returncode
    except subprocess.TimeoutExpired as error:
        output = (error.stdout or b'').decode('utf-8', 'replace')
        status = 'timeout'

    with open(os.path.join(work, name + '.want'), encoding='utf-8') as source:
        expected = [line.rstrip() for line in source.read().splitlines()]
    got = [line[line.index('TT '):].rstrip() for line in output.splitlines() if 'TT ' in line]
    failures = 0
    if status != 0:
        print('FAIL: %s: the browser ends with %s' % (name, status))
        failures += 1
    for index in range(max(len(expected), len(got))):
        want = expected[index] if index < len(expected) else '(nothing)'
        have = got[index] if index < len(got) else '(nothing)'
        if want != have:
            print('FAIL: %s: line %d: expected %s\n      got      %s' % (name, index + 1, want, have))
            failures += 1
    reported = len([line for line in output.splitlines() if 'Uncaught (in promise)' in line])
    if reported != lines:
        print('FAIL: %s: %d console lines of an unhandled rejection, expected %d' % (name, reported, lines))
        failures += 1
    if failures:
        print('FAIL: %s' % name)
        print(output[-3000:])
    else:
        print('ok: %s' % name)
    return failures


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    failed = 0
    for name, lines in PAGES:
        failed += run(server, name, lines)
finally:
    server.shutdown()
    server.server_close()

print('browser-unhandled-rejection-host-test: %s' % ('PASS' if failed == 0 else 'FAIL'))
sys.exit(0 if failed == 0 else 1)
PY
