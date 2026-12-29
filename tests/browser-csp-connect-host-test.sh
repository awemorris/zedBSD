#!/bin/sh
# Checks, on the Linux host, that a page's connect-src decides what its
# scripts' requests reach: fetch(), XMLHttpRequest (also synchronous),
# sendBeacon and keepalive to the page's own origin, to another, through a
# redirect, to data: and blob: URLs, with one violation for a call; that a
# refused request sends nothing to the other server; that a report-only
# policy lets them through and tells of them; that a frame is judged by its
# own policy; and that a page with no policy is as before.  Two servers of
# the test's own on 127.0.0.1.  Run without the loader and with --threads.
# Last line: browser-csp-connect-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-csp-connect-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-csp-connect-host-test
work=${1:-$root/build/tmp/browser-csp-connect}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0
server=0

# Ends the server this script started.
stop() {
	if [ "$server" -gt 0 ] && kill -0 "$server" 2>/dev/null; then
		kill "$server"
	fi
}
trap stop EXIT

cat > "$work/server.py" <<'SERVER'
import http.server
import sys
import threading
import urllib.parse

port_file, other_log = sys.argv[1], sys.argv[2]

PAGE = r"""<!doctype html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.join(' '));
var SELF = location.origin, OTHER = 'http://127.0.0.1:OTHERPORT';
var told = [];
var strip = u => u.replace(SELF, '').replace(OTHER, 'O').split('?')[0];
document.addEventListener('securitypolicyviolation', e => told.push('viol ' + e.effectiveDirective + ' ' + strip(e.blockedURI)));
var wait = ms => new Promise(r => setTimeout(r, ms));
async function step(name, action) {
	var result;
	try { result = await action(); } catch (e) { result = e.name; }
	await wait(300);
	L(name, result, told.join(' '));
	told.length = 0;
}
function fetched(url, init) {
	return async function () {
		var r = await fetch(url, init);
		return r.type === 'opaqueredirect' ? r.type : 'ok ' + r.status;
	};
}
function xhr(url) {
	return function () {
		return new Promise(function (r) {
			var x = new XMLHttpRequest();
			x.open('GET', url);
			x.onload = () => r('load ' + x.status);
			x.onerror = () => r('error ' + x.status);
			x.send();
		});
	};
}
function sync(url) {
	return function () {
		var x = new XMLHttpRequest();
		x.open('GET', url, false);
		x.send();
		return 'load ' + x.status;
	};
}
(async function () {
	var data = 'data:text/plain,hi';
	var blob = URL.createObjectURL(new Blob(['hi']));
	await step('fetch-same', fetched('/data'));
	await step('fetch-other', fetched(OTHER + '/data?fetch'));
	await step('fetch-redirect', fetched('/to-other'));
	await step('fetch-redirect-same', fetched('/to-same'));
	await step('fetch-data', fetched(data));
	await step('fetch-blob', fetched(blob));
	await step('fetch-manual', fetched('/to-other', { redirect: 'manual' }));
	await step('fetch-keepalive', fetched('/to-other?keep', { keepalive: true }));
	await step('xhr-same', xhr('/data'));
	await step('xhr-other', xhr(OTHER + '/data?xhr'));
	await step('sync-same', sync('/data'));
	await step('sync-other', sync(OTHER + '/data?sync'));
	await step('sync-redirect', sync('/to-other?sync'));
	await step('sync-data', sync(data));
	await step('beacon', () => String(navigator.sendBeacon(OTHER + '/data?beacon', 'x')));
	await step('frame', function () {
		return new Promise(function (r) {
			addEventListener('message', e => r(e.data), { once: true });
			var f = document.createElement('iframe');
			f.srcdoc = '<meta http-equiv=Content-Security-Policy content="connect-src \'none\'"><script>' +
				'var x = new XMLHttpRequest(), s = "sync ";' +
				'try { x.open("GET", "data:text/plain,hi", false); x.send(); s += "load" } catch (e) { s += e.name }' +
				'fetch("/data").then(() => "ok", e => e.name).then(f => parent.postMessage(s + " fetch " + f, "*"));<\/script>';
			document.body.append(f);
		});
	});
	L('end');
})();
</script>
"""


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def answer(self, code, kind, data, extra):
        try:
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("Access-Control-Allow-Origin", "*")
            for key, value in extra:
                self.send_header(key, value)
            self.end_headers()
            self.wfile.write(data)
        except OSError:
            pass

    def handle_any(self):
        length = int(self.headers.get("Content-Length") or 0)
        if length:
            self.rfile.read(length)
        parsed = urllib.parse.urlparse(self.path)
        query = urllib.parse.parse_qs(parsed.query)
        if self.server is other:
            with open(other_log, "a") as out:
                out.write("%s %s\n" % (self.command, self.path))
        if parsed.path == "/index.html":
            text = PAGE.replace("OTHERPORT", str(other.server_port))
            extra = []
            for value in query.get("csp", []):
                extra.append(("Content-Security-Policy", value))
            for value in query.get("ro", []):
                extra.append(("Content-Security-Policy-Report-Only", value))
            self.answer(200, "text/html; charset=utf-8", text.encode(), extra)
            return
        if parsed.path in ("/to-other", "/to-same"):
            base = "http://127.0.0.1:%d" % (other.server_port if parsed.path == "/to-other" else main.server_port)
            self.answer(302, "text/plain", b"", [("Location", base + "/data?" + (parsed.query or "redirect"))])
            return
        if parsed.path == "/data":
            self.answer(200, "text/plain", b"hi", [])
            return
        self.answer(404, "text/plain", b"", [])

    do_GET = handle_any
    do_POST = handle_any


main = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
other = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
main.daemon_threads = other.daemon_threads = True
threading.Thread(target=other.serve_forever, daemon=True).start()
with open(port_file, "w") as out:
    out.write("%d\n" % main.server_port)
main.serve_forever()
SERVER
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" "$work/other.log" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
[ -s "$work/port" ] || { echo "$name: FAIL (server)"; exit 1; }
url="http://127.0.0.1:$(cat "$work/port")/index.html"

cat > "$work/self.expected" <<'EXPECTED'
CHK fetch-same ok 200
CHK fetch-other TypeError viol connect-src O/data
CHK fetch-redirect TypeError viol connect-src /to-other
CHK fetch-redirect-same ok 200
CHK fetch-data TypeError viol connect-src data
CHK fetch-blob TypeError viol connect-src blob
CHK fetch-manual opaqueredirect
CHK fetch-keepalive TypeError viol connect-src /to-other
CHK xhr-same load 200
CHK xhr-other error 0 viol connect-src O/data
CHK sync-same load 200
CHK sync-other NetworkError viol connect-src O/data
CHK sync-redirect NetworkError viol connect-src /to-other
CHK sync-data NetworkError viol connect-src data
CHK beacon true viol connect-src O/data
CHK frame sync NetworkError fetch TypeError
CHK end
EXPECTED
cat > "$work/ro.expected" <<'EXPECTED'
CHK fetch-same ok 200 viol connect-src /data
CHK fetch-other ok 200 viol connect-src O/data
CHK fetch-redirect ok 200 viol connect-src /to-other viol connect-src /to-other
CHK fetch-redirect-same ok 200 viol connect-src /to-same viol connect-src /to-same
CHK fetch-data ok 200 viol connect-src data
CHK fetch-blob ok 200 viol connect-src blob
CHK fetch-manual opaqueredirect viol connect-src /to-other
CHK fetch-keepalive ok 200 viol connect-src /to-other viol connect-src /to-other
CHK xhr-same load 200 viol connect-src /data
CHK xhr-other load 200 viol connect-src O/data
CHK sync-same load 200 viol connect-src /data
CHK sync-other load 200 viol connect-src O/data
CHK sync-redirect load 200 viol connect-src /to-other viol connect-src /to-other
CHK sync-data load 200 viol connect-src data
CHK beacon true viol connect-src O/data
CHK frame sync NetworkError fetch TypeError
CHK end
EXPECTED
cat > "$work/plain.expected" <<'EXPECTED'
CHK fetch-same ok 200
CHK fetch-other ok 200
CHK fetch-redirect ok 200
CHK fetch-redirect-same ok 200
CHK fetch-data ok 200
CHK fetch-blob ok 200
CHK fetch-manual opaqueredirect
CHK fetch-keepalive ok 200
CHK xhr-same load 200
CHK xhr-other load 200
CHK sync-same load 200
CHK sync-other load 200
CHK sync-redirect load 200
CHK sync-data load 200
CHK beacon true
CHK frame sync NetworkError fetch TypeError
CHK end
EXPECTED

# run CASE QUERY [browser options]: the page under one policy, compared with its expected lines; under an
# enforced 'self' the other server is asked for nothing.
run() {
	case=$1
	query=$2
	shift 2
	out=$work/$case.$mode
	: > "$work/other.log"
	timeout 90 "$browser" --run --settle-ms=40000 "$@" "$url?case=$case$query" > "$out.out" 2>&1
	grep '^CHK ' "$out.out" | sed 's/ *$//' > "$out.lines"
	if cmp -s "$work/$case.expected" "$out.lines"; then
		echo "$mode $case: PASS"
	else
		echo "$mode $case: FAIL"
		diff "$work/$case.expected" "$out.lines"
		failed=1
	fi
	if [ "$case" = self ] && [ -s "$work/other.log" ]; then
		echo "$mode $case: FAIL (the other server was asked)"
		cat "$work/other.log"
		failed=1
	fi
}
for mode in plain threads; do
	options=
	[ "$mode" = threads ] && options=--threads
	run self "&csp=connect-src%20%27self%27" $options
	run ro "&ro=connect-src%20%27none%27" $options
	run plain "" $options
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
