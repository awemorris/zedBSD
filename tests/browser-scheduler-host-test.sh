#!/bin/sh
# Checks on the Linux host prioritized task scheduling (window.scheduler) in a
# view of its own threads: the pages of tests/browser-scheduler/ are served and
# their console lines that begin with "TT " are compared one by one with the
# page's .want file (spaces at the end of a line aside).  A line of post.want
# tells what the engine does without the unhandledrejection event, which it
# does not dispatch: a task's error that nothing handles goes to the console.
# Last line: browser-scheduler-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scheduler-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scheduler}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-scheduler-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
cp "$root"/tests/browser-scheduler/*.html "$root"/tests/browser-scheduler/*.want "$work"/ || exit 1

"$python" -I - "$work" "$browser" <<'PY'
import functools, http.server, os, subprocess, sys, threading

work, browser = sys.argv[1], sys.argv[2]

PAGES = ['post', 'control', 'yield']


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format, *args):
        pass


def run(server, name):
    url = 'http://127.0.0.1:%d/%s.html' % (server.server_port, name)
    try:
        result = subprocess.run([browser, '--run', '--threads', '--settle-ms=5000', url],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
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
    for name in PAGES:
        failed += run(server, name)
finally:
    server.shutdown()
    server.server_close()

print('browser-scheduler-host-test: %s' % ('PASS' if failed == 0 else 'FAIL'))
sys.exit(0 if failed == 0 else 1)
PY
