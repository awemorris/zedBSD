#!/bin/sh
# Checks when a form's submission navigates, and what takes its place meanwhile: each page of
# tests/browser-form-submit-order/ prints lines starting with "TT " that are
# compared with its .want file (the answers of a desktop browser), served on
# 127.0.0.1.
# A line of the PAGE.known file (PAGE.sync.known or PAGE.threads.known for one
# way only) is one of the .want lines that the browser is known not to give yet:
# it is only reported, and fails once it matches.
# Last line: browser-form-submit-order-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-form-submit-order-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-form-submit-order}
name=browser-form-submit-order-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import base64, functools, http.server, os, subprocess, sys, threading, time

browser, pages, names = sys.argv[1], sys.argv[2], sys.argv[3:]

PIXEL = base64.b64decode('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4z8AAAAMBAQDJ/pLvAAAAAElFTkSuQmCC')

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    # The responses that bring no document, and an image that comes late.
    def do_GET(self):
        path = self.path.split('?')[0]
        if path == '/no-content':
            self.send_response(204)
            self.end_headers()
        elif path == '/attached':
            self.answer('text/plain', b'z', {'Content-Disposition': 'attachment'})
        elif path == '/late.png':
            time.sleep(0.5)
            self.answer('image/png', PIXEL, {})
        else:
            super().do_GET()

    def answer(self, kind, body, more):
        self.send_response(200)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        for name, value in more.items():
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)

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
    for mode, extra in [('threads', ['--threads'])]:
        known = []
        for file in ('%s/%s.known' % (pages, page), '%s/%s.%s.known' % (pages, page, mode)):
            if os.path.exists(file):
                with open(file, encoding='utf-8') as f:
                    known += f.read().splitlines()
        run = subprocess.run([browser, '--run', '--settle-ms=20000'] + extra + [home + page + '.html'], capture_output=True, text=True, errors='replace', timeout=90)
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

if /usr/bin/python3 -I "$work/run.py" "$browser" "$root/tests/browser-form-submit-order" plan empty; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
