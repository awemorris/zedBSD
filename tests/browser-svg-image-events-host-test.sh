#!/bin/sh
# Verifies that SVG <image> elements dispatch load and error events for markup
# attributes, addEventListener, dynamic insertion, href and xlink:href changes,
# cached images (asynchronously, once), and lifetime transitions (detached
# element, dropped reference, mid-flight href replacement, iframe navigation,
# iframe removal) without changing HTML <img> event count or order
# (SVG 2 section 12.2, HTML Standard section 4.8.4.3).
# Last line: browser-svg-image-events-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-image-events-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-image-events-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-image-events.XXXXXX") || exit 1
fi

/usr/bin/python3 - "$work" <<'PY' || { echo "$name: FAIL (fixture)"; exit 1; }
import os, struct, sys, zlib

work = sys.argv[1]
def write_png(path, rgb):
    def chunk(t, data):
        return struct.pack(">I", len(data)) + t + data + struct.pack(">I", zlib.crc32(t + data) & 0xffffffff)
    r, g, b = rgb
    row = b"\x00" + bytes([r, g, b]) * 2
    ihdr = struct.pack(">IIBBBBB", 2, 2, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(row * 2)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)

write_png(os.path.join(work, "red.png"), (255, 0, 0))
write_png(os.path.join(work, "blue.png"), (0, 0, 255))
PY

# Start a local HTTP server that delays /slow-*.png responses so lifetime tests
# exercise fetches completing after element removal, href change, navigation,
# and iframe removal.
/usr/bin/python3 - "$work" <<'PY' > "$work/server.port" &
import http.server, os, socketserver, sys, threading, time

work = sys.argv[1]
req_lock = threading.Lock()
req_counts = {}
with open(os.path.join(work, "red.png"), "rb") as f:
    RED = f.read()
with open(os.path.join(work, "blue.png"), "rb") as f:
    BLUE = f.read()

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.split("?")[0]
        if path == "/frame-detached.html":
            with req_lock:
                req_counts.clear()
        if path == "/frame-detached-inner.png":
            with req_lock:
                req_counts[path] = req_counts.get(path, 0) + 1
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(RED)
            return
        if path == "/frame-detached-inner.html":
            body = (
                b"<!DOCTYPE html><meta charset=utf-8><script>"
                b"var d = document.createElement('div');"
                b"d.innerHTML = '<svg><image href=\"/frame-detached-inner.png\" width=\"10\" height=\"10\"></image></svg>';"
                b"var img = d.querySelector('image');"
                b"img.addEventListener('load', function(){ parent.frameDetInnerEvents.push('load'); });"
                b"img.addEventListener('error', function(){ parent.frameDetInnerEvents.push('error'); });"
                b"window.keepDetInner = d;"
                b"</script>"
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.end_headers()
            self.wfile.write(body)
            return
        if path == "/req-count":
            target = self.path.split("?", 1)[1] if "?" in self.path else ""
            with req_lock:
                count = req_counts.get(target, 0)
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(str(count).encode("ascii"))
            return
        if path.startswith("/slow-"):
            time.sleep(0.35)
            if "fail" in path:
                self.send_response(404)
                self.end_headers()
                return
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(BLUE)
            return
        if path.startswith("/fast-"):
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.end_headers()
            self.wfile.write(RED)
            return
        if path == "/sub.html":
            body = (
                b"<!DOCTYPE html><meta charset=utf-8>"
                b"<svg><image id=subimg href='/slow-sub.png' width=10 height=10></image></svg>"
                b"<script>"
                b"document.getElementById('subimg').addEventListener('load', function(){ parent.subEvents.push('sub:load'); });"
                b"document.getElementById('subimg').addEventListener('error', function(){ parent.subEvents.push('sub:error'); });"
                b"</script>"
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.end_headers()
            self.wfile.write(body)
            return
        if path == "/nav.html":
            body = (
                b"<!DOCTYPE html><meta charset=utf-8>"
                b"<svg><image id=navimg href='/slow-nav.png' width=10 height=10></image></svg>"
                b"<script>"
                b"document.getElementById('navimg').addEventListener('load', function(){ parent.navEvents.push('nav:load'); });"
                b"document.getElementById('navimg').addEventListener('error', function(){ parent.navEvents.push('nav:error'); });"
                b"</script>"
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.end_headers()
            self.wfile.write(body)
            return
        if path == "/blank.html":
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.end_headers()
            self.wfile.write(b"<!DOCTYPE html><meta charset=utf-8><p>done</p>")
            return
        full = os.path.join(work, path.lstrip("/"))
        if os.path.isfile(full):
            ctype = "text/html" if full.endswith(".html") else "image/png"
            with open(full, "rb") as f:
                data = f.read()
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.end_headers()
            self.wfile.write(data)
            return
        self.send_response(404)
        self.end_headers()
    def log_message(self, *args):
        pass

class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True

srv = Server(("127.0.0.1", 0), Handler)
print(srv.server_address[1], flush=True)
srv.serve_forever()
PY
server_pid=$!
trap 'kill "$server_pid" 2>/dev/null || true' EXIT

port=""
i=0
while [ "$i" -lt 40 ]; do
	if [ -s "$work/server.port" ]; then
		port=$(head -n 1 "$work/server.port")
		break
	fi
	sleep 0.05
	i=$((i + 1))
done
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<body>
<script>
var failed = 0;
var log = [];
window.subEvents = [];
window.navEvents = [];
function note(s) { log.push(s); }
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}
</script>
<svg id="s" width="120" height="120">
  <image id="attrOk" href="red.png" width="10" height="10" onload="note('attrOk:load')" onerror="note('attrOk:error')"></image>
  <image id="attrErr" href="missing.png" width="10" height="10" onload="note('attrErr:load')" onerror="note('attrErr:error')"></image>
  <image id="aelOk" href="red.png" width="10" height="10"></image>
  <image id="aelErr" href="missing2.png" width="10" height="10"></image>
  <image id="xlOk" xlink:href="blue.png" width="10" height="10" onload="note('xlOk:load')" onerror="note('xlOk:error')"></image>
  <image id="emptyErr" href="" width="10" height="10" onload="note('empty:load')" onerror="note('empty:error')"></image>
</svg>
<img id="h1" src="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==" onload="note('html1:load')" onerror="note('html1:error')">
<img id="h2" src="data:image/png;base64,AAAA" onload="note('html2:load')" onerror="note('html2:error')">
<iframe id="frRemove" src="/sub.html"></iframe>
<iframe id="frNav" src="/nav.html"></iframe>
<script>
var NS = 'http://www.w3.org/2000/svg';
var XLINK = 'http://www.w3.org/1999/xlink';
var svg = document.getElementById('s');

document.getElementById('aelOk').addEventListener('load', function () { note('aelOk:load'); });
document.getElementById('aelOk').addEventListener('error', function () { note('aelOk:error'); });
document.getElementById('aelErr').addEventListener('load', function () { note('aelErr:load'); });
document.getElementById('aelErr').addEventListener('error', function () { note('aelErr:error'); });

// Dynamic SVG <image> insertion (valid + broken + xlink:href).
var d1 = document.createElementNS(NS, 'image');
d1.addEventListener('load', function () { note('dynOk:load'); });
d1.setAttribute('href', 'blue.png');
svg.appendChild(d1);

var d2 = document.createElementNS(NS, 'image');
d2.addEventListener('error', function () { note('dynErr:error'); });
d2.setAttribute('href', 'missing-dyn.png');
svg.appendChild(d2);

var d3 = document.createElementNS(NS, 'image');
d3.addEventListener('load', function () { note('dynXl:load'); });
d3.setAttributeNS(XLINK, 'xlink:href', 'red.png');
svg.appendChild(d3);

// Mid-flight href replacement: microtask starts /slow-fail-1.png and installs
// its watch, then the chained microtask replaces href with /fast-ok-1.png
// before the checkpoint fires; old slow-fail must not fire, only fast-ok fires.
var repEvents = [];
var rep = document.createElementNS(NS, 'image');
rep.addEventListener('load', function () { repEvents.push('load'); });
rep.addEventListener('error', function () { repEvents.push('error'); });
rep.setAttribute('href', '/slow-fail-1.png');
svg.appendChild(rep);
Promise.resolve().then(function () {
	return Promise.resolve();
}).then(function () {
	rep.setAttribute('href', '/fast-ok-1.png');
});

// Detached while referenced: load still fires.
var detRefEvents = [];
var detRef = document.createElementNS(NS, 'image');
detRef.addEventListener('load', function () { detRefEvents.push('load'); });
detRef.setAttribute('href', '/slow-detref.png');
svg.appendChild(detRef);
detRef.remove();
window.keepDetRef = detRef;

// Detached and reference dropped: must not crash (and allocate pressure for GC).
(function () {
	var drop = document.createElementNS(NS, 'image');
	drop.setAttribute('href', '/slow-drop.png');
	svg.appendChild(drop);
	drop.remove();
})();
var trash = [];
for (var k = 0; k < 200; k++) trash.push({ a: k, b: 'x' + k });
trash = null;

// Remove frRemove and navigate frNav while their SVG <image> loads are in flight.
setTimeout(function () {
	var f1 = document.getElementById('frRemove');
	if (f1 && f1.parentNode) f1.parentNode.removeChild(f1);
	var f2 = document.getElementById('frNav');
	if (f2) f2.src = '/blank.html';
}, 40);

// Already-cached image and dynamic href change after first load, followed by
// final verification chained after those mutations so slow GC/ASan runs never
// fire the final check in the same timer turn.
var cachedCount = 0;
var cachedAsync = false;
var chgEvents = [];
var chg = document.createElementNS(NS, 'image');
chg.addEventListener('load', function () { chgEvents.push('load'); });
chg.addEventListener('error', function () { chgEvents.push('error'); });
chg.setAttribute('href', 'red.png');
svg.appendChild(chg);

setTimeout(function () {
	var c = document.createElementNS(NS, 'image');
	var firedNow = false;
	c.addEventListener('load', function () {
		firedNow = true;
		cachedCount++;
	});
	c.setAttribute('href', 'red.png');
	svg.appendChild(c);
	cachedAsync = !firedNow;

	chg.setAttribute('href', 'missing-after-load.png');

	setTimeout(function () {
		function count(ev) { return log.filter(function (x) { return x === ev; }).length; }
		check('attr-onload', String(count('attrOk:load')), '1');
		check('attr-onerror', String(count('attrErr:error')), '1');
		check('ael-load', String(count('aelOk:load')), '1');
		check('ael-error', String(count('aelErr:error')), '1');
		check('xlink-attr-load', String(count('xlOk:load')), '1');
		check('empty-href-error', String(count('empty:error')), '1');
		check('dyn-load', String(count('dynOk:load')), '1');
		check('dyn-error', String(count('dynErr:error')), '1');
		check('dyn-xlink-load', String(count('dynXl:load')), '1');
		check('cached-async-once', cachedAsync + ':' + cachedCount, 'true:1');
		check('href-change-after-load', chgEvents.join(','), 'load,error');
		check('midflight-replace', repEvents.join(','), 'load');
		check('detached-ref-load', detRefEvents.join(','), 'load');
		check('iframe-removed-no-event', window.subEvents.join(','), '');
		check('iframe-navigated-no-event', window.navEvents.join(','), '');
		var htmlEvents = log.filter(function (x) { return x.indexOf('html') === 0; });
		check('html-img-count-order', htmlEvents.join(','), 'html1:load,html2:error');
		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
	}, 350);
}, 100);
</script>
</body>
HTML

cat > "$work/frame-detached.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<body>
<script>
var failed = 0;
window.frameDetInnerEvents = [];
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}
</script>
<iframe id="frDetInner" src="/frame-detached-inner.html"></iframe>
<script>
setTimeout(function () {
	check('iframe-detached-innerhtml-load', window.frameDetInnerEvents.join(','), 'load');
	fetch('/req-count?/frame-detached-inner.png').then(function (r) {
		return r.text();
	}).then(function (reqCount) {
		check('iframe-detached-innerhtml-requests', reqCount, '1');
		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
	});
}, 400);
</script>
</body>
HTML

failed=0
run_mode() {
	label=$1
	page=$2
	shift 2
	timeout 60 "$browser" "$@" --run --settle-ms=5000 --width=400 --height=300 "http://127.0.0.1:$port/$page" > "$work/$label.out" 2>&1
	grep -E '^(PASS|FAIL|DONE) ' "$work/$label.out" | sed "s/^/[$label] /"
	if ! grep -q '^DONE PASS$' "$work/$label.out"; then
		failed=1
	fi
}

run_mode single test.html
run_mode threads test.html --threads
run_mode threads-frame-detached frame-detached.html --threads

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
