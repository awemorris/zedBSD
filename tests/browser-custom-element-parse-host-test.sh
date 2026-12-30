#!/bin/sh
# Checks that the page's parser builds custom elements as it reads them: each
# page of tests/browser-custom-element-parse/ prints lines starting with "TT "
# that are compared with its .want file (the answers of a desktop browser),
# served on 127.0.0.1, with the styles computed on the main thread and on
# others.  It then times a page of many custom elements, defined and not, and
# reports the milliseconds (not a condition of passing).
# Last line: browser-custom-element-parse-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-custom-element-parse-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-custom-element-parse}
name=browser-custom-element-parse-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import functools, http.server, os, subprocess, sys, threading, time

browser, pages, work, names = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:]

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, request, client_address):
        pass

def serve(directory):
    server = Server(('127.0.0.1', 0), functools.partial(Handler, directory=directory))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return 'http://127.0.0.1:%d/' % server.server_address[1]

home = serve(pages)

def lines(text):
    out = []
    for line in text.splitlines():
        at = line.find('TT ')
        if at >= 0:
            out.append(line[at:].rstrip())
    return out

failed = 0
for page in names:
    with open('%s/%s.want' % (pages, page), encoding='utf-8') as f:
        want = [line.rstrip() for line in f.read().splitlines()]
    for mode, extra in [('sync', []), ('threads', ['--threads'])]:
        run = subprocess.run([browser, '--run', '--settle-ms=4000'] + extra + [home + page + '.html'], capture_output=True, text=True, errors='replace', timeout=90)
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

# Many custom elements, half of a defined name and half of none.
with open(work + '/time.html', 'w', encoding='utf-8') as f:
    f.write('<!DOCTYPE html><meta charset="utf-8"><title>time</title><script>'
            'customElements.define("x-a", class extends HTMLElement {});</script><body>'
            + '<x-a></x-a>' * 10000 + '<x-none></x-none>' * 10000
            + '<script>console.log("TT built " + (document.querySelector("x-a").constructor !== HTMLElement))</script>')
timed = serve(work)
start = time.monotonic()
run = subprocess.run([browser, '--run', timed + 'time.html'], capture_output=True, text=True, errors='replace', timeout=300)
print('time: %d' % ((time.monotonic() - start) * 1000))
if 'TT built true' not in run.stdout:
    print('note: the elements of the timed page are not built')
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$root/tests/browser-custom-element-parse" "$work" make bad ways watch move; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
