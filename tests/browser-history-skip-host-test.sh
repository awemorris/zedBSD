#!/bin/sh
# Checks which entries Back and Forward of the program pass over: those a page left without the user having touched it
# (pushState, a fragment, a frame's move, another page), which history.back() still goes to.  Each line of
# tests/browser-history-skip/cases is NAME|PAGE|STEPS: from start.html a key goes to PAGE, then the steps are carried out;
# the lines starting with "TT " are compared with NAME.want (the answers of a desktop browser), served on 127.0.0.1.
# Last line: browser-history-skip-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-history-skip-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-history-skip}
name=browser-history-skip-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, pages = sys.argv[1:3]
KEYS = {'back': 'key:alt+ArrowLeft', 'forward': 'key:alt+ArrowRight'}

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, request, client_address):
        pass

server = Server(('127.0.0.1', 0), functools.partial(Handler, directory=pages))
threading.Thread(target=server.serve_forever, daemon=True).start()
home = 'http://127.0.0.1:%d/' % server.server_address[1]
failed = 0
with open(pages + '/cases', encoding='utf-8') as f:
    cases = [line.strip().split('|') for line in f if line.strip()]
for name, page, steps in cases:
    with open('%s/%s.want' % (pages, name), encoding='utf-8') as f:
        want = [line.rstrip() for line in f]
    steps = ';'.join(KEYS.get(step, step.replace('at:', 'click:')) for step in steps.split())
    # A page of its own threads, whose timers go on between the steps.
    for extra in [['--threads']]:
        run = subprocess.run([browser, '--run', '--follow=9', '--settle-ms=3000', '--width=1024', '--height=768'] + extra + ['--steps=' + steps, home + 'start.html?' + page],
            capture_output=True, text=True, errors='replace', timeout=90)
        got = [line[line.find('TT '):].rstrip() for line in run.stdout.splitlines() if 'TT ' in line]
        if got == want:
            print('ok:', name, *extra)
            continue
        failed += 1
        print('NOT ok:', name, *extra)
        for index in range(max(len(got), len(want))):
            a = got[index] if index < len(got) else None
            b = want[index] if index < len(want) else None
            print('   %s want %r got %r' % (' ' if a == b else '*', b, a))
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$root/tests/browser-history-skip"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
