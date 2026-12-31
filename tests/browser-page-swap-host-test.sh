#!/bin/sh
# Checks the events a navigation fires around a change of document: pageswap at the page left, with the activation of where
# it goes (none across origins), before its pagehide; and pagereveal once at the new document's first rendering update, after
# pageshow, again after the back/forward cache, and in an iframe.  Uses a local server on two ports.
# Last line: browser-page-swap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-page-swap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-page-swap}
name=browser-page-swap-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# /a.. are pages that say what they hear; /redirect answers 302 to /b; /frames holds an iframe of /a, which it sends to /b
# itself (f, q replacing) or asks to go itself (s).
cat > "$work/server.py" <<'PY'
import http.server, sys, threading

PAGE = b"""<!DOCTYPE html><meta charset="utf-8"><title>swap</title><script>
var here = (self === top ? '' : 'frame') + location.pathname;
function say(what) { console.log(here + ' ' + what); }
function path(url) { return url === null ? 'null' : new URL(url).pathname; }
addEventListener('pageswap', function (e) {
	var a = e.activation;
	say('pageswap ' + (a ? a.navigationType + ' ' + path(a.entry.url) + ' from ' + path(a.from.url) : 'none') +
	    ' ' + e.viewTransition + ' ' + e.isTrusted + ' ' + e.bubbles + ' ' + e.cancelable);
	sessionStorage.setItem('key', a ? a.entry.key : '');
});
addEventListener('pagehide', function (e) { say('pagehide ' + e.persisted); });
addEventListener('pageshow', function (e) { say('pageshow ' + e.persisted); });
addEventListener('pagereveal', function (e) {
	say('pagereveal ' + e.viewTransition + ' ' + e.isTrusted + ' key ' + (navigation.currentEntry.key === sessionStorage.getItem('key')));
});
addEventListener('keydown', function (e) {
	if (e.ctrlKey) return;
	if (e.key === 'n') location.href = '/b';
	if (e.key === 'r') location.href = '/redirect';
	if (e.key === 'o') location.href = 'OTHER';
	if (e.key === 'p') location.replace('/b');
	if (e.key === 'b') history.back();
});
addEventListener('message', function () { location.href = '/b'; });
</script>"""
FRAMES = b"""<!DOCTYPE html><meta charset="utf-8"><title>frames</title><iframe src="/a"></iframe><script>
addEventListener('keydown', function (e) {
	if (e.key === 'f') frames[0].location.href = '/b';
	if (e.key === 'q') frames[0].location.replace('/b');
	if (e.key === 's') frames[0].postMessage('go', '*');
});
</script>"""

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        status, headers, body = 200, [], PAGE.replace(b'OTHER', b'http://127.0.0.1:%d/c' % second.server_port)
        if self.path == '/redirect':
            status, headers, body = 302, [('Location', '/b')], b''
        elif self.path == '/frames':
            body = FRAMES
        self.send_response(status)
        for header in headers:
            self.send_header(*header)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass

first = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
second = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=second.serve_forever, daemon=True).start()
with open(sys.argv[1], 'w') as out:
    out.write('%d\n' % first.server_port)
first.serve_forever()
PY

# The server, stopped however the test ends.
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null; wait "$server" 2>/dev/null' EXIT
trap 'exit 1' HUP INT TERM
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do tries=$((tries + 1)); sleep 0.1; done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

# Opens a page, gives it keys, and compares what the pages say of the events with the lines expected.  A page loads while the
# one before is still shown, so its pageshow comes before that one's pageswap; its pagereveal waits until it is shown.  The
# unload of the page shown as the run ends is left out.
failed=0
check() {
	for mode in --async --threads; do
		timeout 60 "$browser" --run $mode --follow=9 --settle-ms=500 --width=480 --height=360 --key="$3" "http://127.0.0.1:$port$2" > "$work/$1$mode.out" 2>&1 ||
			{ echo "FAIL $1 $mode (exit)"; failed=1; }
		printf '%s\n' "$4" | tr ',' '\n' > "$work/$1.expected"
		sed -i '${/ pagehide false$/d;}' "$work/$1$mode.out"
		if diff "$work/$1.expected" "$work/$1$mode.out"; then echo "PASS $1 $mode"; else echo "FAIL $1 $mode"; failed=1; fi
	done
}
start='/a pageshow false,/a pagereveal null true key false'
swap='null true false false'
shown='pagereveal null true key true'
check push /a n "$start,/b pageshow false,/a pageswap push /b from /a $swap,/a pagehide true,/b $shown"
check replace /a p "$start,/b pageshow false,/a pageswap replace /b from /a $swap,/a pagehide false,/b $shown"
check redirect /a r "$start,/b pageshow false,/a pageswap push /b from /a $swap,/a pagehide true,/b $shown"
check other /a o "$start,/c pageshow false,/a pageswap none $swap,/a pagehide true,/c pagereveal null true key false"
check back /a n,b,z "$start,/b pageshow false,/a pageswap push /b from /a $swap,/a pagehide true,/b $shown,/b pageswap traverse /a from /b $swap,/b pagehide true,/a pageshow true,/a $shown"
frame='frame/a pageshow false,frame/a pagereveal null true key false'
check frame /frames f "$frame,frame/a pageswap push /b from /a $swap,frame/a pagehide false,frame/b pageshow false,frame/b $shown"
check frame-replace /frames q "$frame,frame/a pageswap replace /b from /a $swap,frame/a pagehide false,frame/b pageshow false,frame/b $shown"
check frame-own /frames s "$frame,frame/a pageswap push /b from /a $swap,frame/a pagehide false,frame/b pageshow false,frame/b $shown"

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
