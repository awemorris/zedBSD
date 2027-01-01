#!/bin/sh
# Checks on the Linux host whose origin the document of an iframe at an about: URL has: a page's own frame has the
# page's, a frame that a document of another origin navigated has that origin and not the page's, and a sandboxed one
# has none, for about:blank and for another word alike.
# Last line: browser-frame-about-origin-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-about-origin-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-about-origin}
name=browser-frame-about-origin-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
server=

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# The server: the page on its first port; on its second, another origin, documents that navigate themselves.
: > "$work/port"
/usr/bin/python3 -I - "$work/port" 2> "$work/server.log" <<'PY' &
import http.server
import sys
import threading

PAGE = """<!DOCTYPE html><title>whose origin</title><body><script>
function reach(frame) { try { return frame.contentDocument === null ? 'closed' : 'open'; } catch (e) { return 'closed'; } }
var checks = [];
var gone = [];
addEventListener('message', function (event) { gone.push(event.data); });
function add(label, expected, set) {
	var frame = document.createElement('iframe');
	set(frame);
	document.body.appendChild(frame);
	checks.push(function () {
		var got = reach(frame);
		console.log((got === expected ? 'PASS ' : 'FAIL ') + label + ' ' + got);
	});
}
['about:blank', 'about:blank?q', 'about:foo'].forEach(function (url) {
	add('own ' + url, 'open', function (f) { f.src = url; });
	add('sandbox ' + url, 'closed', function (f) { f.setAttribute('sandbox', 'allow-scripts'); f.src = url; });
	add('sandbox same-origin ' + url, 'open', function (f) { f.setAttribute('sandbox', 'allow-same-origin'); f.src = url; });
	add('other ' + url, 'closed', function (f) { f.src = 'OTHER/go?' + encodeURIComponent(url); });
});
setTimeout(function () { checks.forEach(function (check) { check(); }); console.log('DONE ' + gone.length); }, 2500);
</script>"""
GO = """<!DOCTYPE html><script>
parent.postMessage('going', '*');
setTimeout(function () { location.href = decodeURIComponent(location.search.slice(1)); }, 300);
</script>"""


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = GO if self.path.startswith("/go") else PAGE.replace("OTHER", "http://127.0.0.1:%d" % other.server_port)
        body = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


page = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
other = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=other.serve_forever, daemon=True).start()
with open(sys.argv[1], "w") as file:
    file.write("%d\n" % page.server_port)
page.serve_forever()
PY
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

timeout 120 "$browser" --run --threads --settle-ms=4000 "http://127.0.0.1:$port/" > "$work/log" 2>&1
passes=$(grep -c '^PASS ' "$work/log")
echo "$passes of 12"
if [ "$passes" -ne 12 ] || ! grep -q '^DONE 3$' "$work/log"; then
	grep -E '^(FAIL|DONE)' "$work/log"
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
