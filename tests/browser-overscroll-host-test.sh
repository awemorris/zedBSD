#!/bin/sh
# Checks overscroll-behavior: where the scrollers of a page are after turns of the wheel and keys at their ends.
# Each page of tests/browser-overscroll/ is driven by the steps of its .steps file and prints lines starting with "TT "
# that are compared with its .want file (the answers of a desktop browser), served on 127.0.0.1, with the page's
# script on the main thread and on others.
# Last line: browser-overscroll-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-overscroll-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-overscroll}
name=browser-overscroll-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, pages, names = sys.argv[1], sys.argv[2], sys.argv[3:]

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=pages))
threading.Thread(target=server.serve_forever, daemon=True).start()
home = 'http://127.0.0.1:%d/' % server.server_address[1]
failed = 0
for page in names:
    with open('%s/%s.want' % (pages, page), encoding='utf-8') as f:
        want = f.read().splitlines()
    with open('%s/%s.steps' % (pages, page), encoding='utf-8') as f:
        steps = f.read().strip()
    for mode, extra in [('sync', []), ('threads', ['--threads'])]:
        run = subprocess.run([browser, '--run', '--settle-ms=1500'] + extra + ['--steps=' + steps, home + page + '.html'],
                             capture_output=True, text=True, errors='replace', timeout=240)
        got = [line[line.find('TT '):] for line in run.stdout.splitlines() if 'TT ' in line]
        wrong = 0
        for at in range(max(len(got), len(want))):
            a = got[at] if at < len(got) else None
            b = want[at] if at < len(want) else None
            if a != b:
                wrong += 1
                print('%s (%s) line %d: want %r got %r' % (page, mode, at + 1, b, a))
        print('%s (%s): %d lines, %d wrong' % (page, mode, len(want), wrong))
        failed += wrong
sys.exit(1 if failed else 0)
PY

/usr/bin/python3 -I "$work/run.py" "$browser" "$root/tests/browser-overscroll" wheel across page
status=$?
[ $status -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit $status
