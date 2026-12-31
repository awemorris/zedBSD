#!/bin/sh
# Checks the scrolls that move by themselves: each page of tests/browser-scroll-behavior/ prints lines
# starting with "TT " that are compared with its .want file (the answers of a desktop browser, but for a
# scroll stopped by one made at once, which stays where that one put it), served on 127.0.0.1, with the
# styles computed on the main thread and on others.  A name may carry the fragment its page is opened at.
# Last line: browser-scroll-behavior-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-behavior-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-behavior}
name=browser-scroll-behavior-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, pages, names = sys.argv[1], sys.argv[2], sys.argv[3:]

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

def lines(text):
    out = []
    for line in text.splitlines():
        at = line.find('TT ')
        if at >= 0:
            out.append(line[at:])
    return out

failed = 0
for name in names:
    page, _, fragment = name.partition('#')
    with open('%s/%s.want' % (pages, page), encoding='utf-8') as f:
        want = f.read().splitlines()
    for mode, extra in [('sync', []), ('threads', ['--threads'])]:
        run = subprocess.run([browser, '--run', '--settle-ms=60000'] + extra + [home + page + '.html' + ('#' + fragment if fragment else '')], capture_output=True, text=True, errors='replace', timeout=90)
        got = lines(run.stdout)
        wrong = []
        for i in range(max(len(got), len(want))):
            have = got[i] if i < len(got) else None
            need = want[i] if i < len(want) else None
            if have != need:
                wrong.append('line %d: got %r want %r' % (i + 1, have, need))
        if wrong:
            failed += 1
            print('FAIL: %s %s (%d wrong of %d)%s' % (page, mode, len(wrong), len(want), ''.join('\n    ' + w for w in wrong[:12])))
        else:
            print('ok: %s (%d) %s' % (page, len(want), mode))
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$root/tests/browser-scroll-behavior" window page more 'load#t'; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
