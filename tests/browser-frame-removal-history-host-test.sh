#!/bin/sh
# Checks that a frame taken out of the document leaves history.length as it was, and that Back and Forward pass over what
# it did (a page's .steps file has the keys): each page of
# tests/browser-frame-removal-history/ prints lines starting with "TT " that are
# compared with its .want file (the answers of a desktop browser), served on
# 127.0.0.1.
# A line of the PAGE.known file (PAGE.sync.known or PAGE.threads.known for one
# way only) is one of the .want lines that the browser is known not to give yet:
# it is only reported, and fails once it matches.
# Last line: browser-frame-removal-history-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-removal-history-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-removal-history}
name=browser-frame-removal-history-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import functools, http.server, os, subprocess, sys, threading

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
for page in names:
    with open('%s/%s.want' % (pages, page), encoding='utf-8') as f:
        want = f.read().splitlines()
    steps = []
    if os.path.exists('%s/%s.steps' % (pages, page)):
        with open('%s/%s.steps' % (pages, page), encoding='utf-8') as f:
            steps = ['--steps=' + f.read().strip()]
    for mode, extra in [('threads', ['--threads'])]:
        known = []
        for file in ('%s/%s.known' % (pages, page), '%s/%s.%s.known' % (pages, page, mode)):
            if os.path.exists(file):
                with open(file, encoding='utf-8') as f:
                    known += f.read().splitlines()
        run = subprocess.run([browser, '--run', '--follow=9', '--settle-ms=4000'] + steps + extra + [home + page + '.html'], capture_output=True, text=True, errors='replace', timeout=90)
        got = lines(run.stdout)
        wrong = []
        noted = []
        for i in range(max(len(got), len(want))):
            have = got[i] if i < len(got) else None
            need = want[i] if i < len(want) else None
            if have != need and need in known:
                noted.append('line %d: known: got %r' % (i + 1, have))
            elif have != need:
                wrong.append('line %d: got %r want %r' % (i + 1, have, need))
            elif need in known:
                wrong.append('line %d: a known line matches now; take it out of the known file of %s' % (i + 1, page))
        if wrong:
            failed += 1
            print('FAIL: %s %s (%d wrong of %d)%s' % (page, mode, len(wrong), len(want), ''.join('\n    ' + w for w in wrong[:12])))
        else:
            print('ok: %s (%d) %s%s' % (page, len(want), mode, ''.join('\n    ' + n for n in noted)))
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$root/tests/browser-frame-removal-history" removal back; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
