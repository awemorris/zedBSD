#!/bin/sh
# Checks, on the Linux host, that a page's media-src decides which sources its
# <audio> and <video> take, and their <track> reads: the page's own origin, another origin, a redirect,
# data:, a MediaSource's blob: URL and <source> children, with the violation
# told once per source; a report-only policy lets the source in and tells of
# it, and a page with no policy takes everything.  The files are served by two
# servers of the test's own on 127.0.0.1.  Run without the loader and with
# --threads (the fetching by ranges).
# Last line: browser-csp-media-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-csp-media-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-csp-media-host-test
work=${1:-$root/build/tmp/browser-csp-media}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/www" || exit 1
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
import base64
import http.server
import io
import re
import sys
import threading
import urllib.parse
import wave

port_file = sys.argv[1]
sound = io.BytesIO()
with wave.open(sound, "wb") as out:
    out.setnchannels(1)
    out.setsampwidth(1)
    out.setframerate(8000)
    out.writeframes(b"\x80" * 8000)
WAV = sound.getvalue()

PAGE = r"""<!doctype html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.join(' '));
var SELF = location.origin, OTHER = 'http://127.0.0.1:OTHERPORT';
var told = [];
document.addEventListener('securitypolicyviolation', e => told.push(
	'viol ' + e.effectiveDirective + ' ' + e.blockedURI.replace(SELF, '').replace(OTHER, 'O').split('?')[0]));
var wait = ms => new Promise(r => setTimeout(r, ms));
function outcome(media) {
	return new Promise(function (r) {
		setTimeout(() => r('none'), 8000);
		media.addEventListener('loadedmetadata', () => r('ok'), { once: true });
		media.addEventListener('error', () => r('error' + (media.error ? media.error.code : '?')), { once: true });
	});
}
async function report(name, result) {
	await wait(400);
	L(name, result, told.join(' '));
	told.length = 0;
}
async function load(name, url) {
	var a = document.createElement('audio');
	a.preload = 'auto';
	var result = outcome(a);
	a.src = url;
	document.body.append(a);
	await report(name, await result);
	a.remove();
}
async function sources(name, urls) {
	var a = document.createElement('audio'), seen = [];
	a.preload = 'auto';
	for (var url of urls) {
		var s = document.createElement('source');
		s.addEventListener('error', () => seen.push('source-error'));
		s.src = url;
		a.append(s);
	}
	var result = outcome(a);
	document.body.append(a);
	var got = await result;
	seen.push(got);
	await report(name, seen.join(','));
	a.remove();
}
async function track(name, url) {
	var v = document.createElement('video'), k = document.createElement('track');
	k.default = true;
	k.src = url;
	var result = new Promise(function (r) {
		setTimeout(() => r('none'), 8000);
		k.addEventListener('load', () => r('load'));
		k.addEventListener('error', () => r('error' + k.readyState));
	});
	v.append(k);
	document.body.append(v);
	await report(name, await result);
	v.remove();
}
async function mse(name) {
	var v = document.createElement('video'), ms = new MediaSource();
	var result = new Promise(function (r) {
		setTimeout(() => r('none'), 8000);
		ms.addEventListener('sourceopen', () => r('open'), { once: true });
		v.addEventListener('error', () => r('error' + (v.error ? v.error.code : '?')), { once: true });
	});
	v.src = URL.createObjectURL(ms);
	document.body.append(v);
	await report(name, await result);
	v.remove();
}
(async function () {
	var data = 'data:audio/wav;base64,WAVDATA';
	if (location.search.indexOf('case=self') >= 0) {
		await load('same', '/short.wav');
		await load('other', OTHER + '/short.wav');
		await load('redirect', '/to-other');
		await load('redirect-same', '/to-same');
		await load('data', data);
		await sources('source', [OTHER + '/short.wav', '/short.wav']);
		await mse('mse');
	} else if (location.search.indexOf('case=none') >= 0) {
		await load('none-same', '/short.wav');
		await track('none-track', '/short.vtt');
	} else if (location.search.indexOf('case=ro') >= 0) {
		await load('report-only', '/short.wav');
		await load('report-only-redirect', '/to-other');
	} else {
		await load('plain', OTHER + '/short.wav');
		await load('plain-data', data);
		await mse('plain-mse');
	}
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
            for key, value in extra:
                self.send_header(key, value)
            self.end_headers()
            self.wfile.write(data)
        except OSError:
            pass

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        query = urllib.parse.parse_qs(parsed.query)
        if parsed.path == "/index.html":
            text = PAGE.replace("OTHERPORT", str(other.server_port))
            text = text.replace("WAVDATA", base64.b64encode(WAV[:44] + WAV[44:844]).decode())
            extra = []
            for value in query.get("csp", []):
                extra.append(("Content-Security-Policy", value))
            for value in query.get("ro", []):
                extra.append(("Content-Security-Policy-Report-Only", value))
            self.answer(200, "text/html; charset=utf-8", text.encode(), extra)
            return
        if parsed.path in ("/to-other", "/to-same"):
            base = "http://127.0.0.1:%d" % (other.server_port if parsed.path == "/to-other" else main.server_port)
            self.answer(302, "text/plain", b"", [("Location", base + "/short.wav")])
            return
        if parsed.path != "/short.wav":
            self.answer(404, "text/plain", b"", [])
            return
        wanted = re.match(r"bytes=(\d+)-(\d*)", self.headers.get("Range") or "")
        if not wanted:
            self.answer(200, "audio/wav", WAV, [("Accept-Ranges", "bytes")])
            return
        first = int(wanted.group(1))
        last = min(len(WAV) - 1, int(wanted.group(2) or len(WAV) - 1))
        self.answer(206, "audio/wav", WAV[first:last + 1],
                    [("Accept-Ranges", "bytes"), ("Content-Range", "bytes %d-%d/%d" % (first, last, len(WAV)))])


main = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
other = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
main.daemon_threads = other.daemon_threads = True
threading.Thread(target=other.serve_forever, daemon=True).start()
with open(port_file, "w") as out:
    out.write("%d\n" % main.server_port)
main.serve_forever()
SERVER
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
[ -s "$work/port" ] || { echo "$name: FAIL (server)"; exit 1; }
url="http://127.0.0.1:$(cat "$work/port")/index.html"

cat > "$work/self.expected" <<'EXPECTED'
CHK same ok
CHK other error4 viol media-src O/short.wav
CHK redirect error4 viol media-src /to-other
CHK redirect-same ok
CHK data error4 viol media-src data
CHK source source-error,ok viol media-src O/short.wav
CHK mse error4 viol media-src blob
CHK end
EXPECTED
cat > "$work/none.expected" <<'EXPECTED'
CHK none-same error4 viol media-src /short.wav
CHK none-track error3 viol media-src /short.vtt
CHK end
EXPECTED
cat > "$work/ro.expected" <<'EXPECTED'
CHK report-only ok viol media-src /short.wav
CHK report-only-redirect ok viol media-src /to-other viol media-src /to-other
CHK end
EXPECTED
cat > "$work/plain.expected" <<'EXPECTED'
CHK plain ok
CHK plain-data ok
CHK plain-mse open
CHK end
EXPECTED

# run CASE QUERY [browser options]: one page under one policy, compared with its expected lines.
run() {
	case=$1
	query=$2
	shift 2
	out=$work/$case.$mode
	timeout 90 "$browser" --run --settle-ms=40000 "$@" "$url?case=$case$query" > "$out.out" 2>&1
	grep '^CHK ' "$out.out" | sed 's/ *$//' > "$out.lines"
	if cmp -s "$work/$case.expected" "$out.lines"; then
		echo "$mode $case: PASS"
	else
		echo "$mode $case: FAIL"
		diff "$work/$case.expected" "$out.lines"
		failed=1
	fi
}
for mode in plain threads; do
	options=
	[ "$mode" = threads ] && options=--threads
	run self "&csp=media-src%20%27self%27" $options
	run none "&csp=media-src%20%27none%27" $options
	run ro "&ro=media-src%20%27none%27" $options
	run plain "" $options
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
