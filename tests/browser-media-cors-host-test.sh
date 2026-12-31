#!/bin/sh
# Checks, on the Linux host, what a crossorigin attribute of a <video> does:
# the mode, the Origin line and the cookies of its requests, which answers of
# another origin it plays and lets a canvas read, the media error of those it
# does not, redirects, later range answers, sources of the page's own, and a
# change of the attribute.  The files are served by two servers of the test's
# own on 127.0.0.1.  Run without the loader and with --threads (the fetching by
# ranges; the later range answers only there).
# Last line: browser-media-cors-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-media-cors-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-media-cors-host-test
work=${1:-$root/build/tmp/browser-media-cors}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
command -v ffmpeg > /dev/null || { echo "$name: FAIL (ffmpeg)"; exit 1; }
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

# A short white video, and two large noisy ones: one with its index at the end, one with it at the front.
ffmpeg -v error -y -f lavfi -i color=white:size=320x240:rate=10 -t 2 -pix_fmt yuv420p -c:v libx264 "$work/v.mp4" < /dev/null || exit 1
ffmpeg -v error -y -f lavfi -i color=white:size=640x360:rate=10 -vf noise=alls=30:allf=t -t 6 -pix_fmt yuv420p -c:v libx264 -crf 14 \
    "$work/big.mp4" < /dev/null || exit 1
ffmpeg -v error -y -i "$work/big.mp4" -c copy -movflags +faststart "$work/front.mp4" < /dev/null || exit 1
size=$(wc -c < "$work/big.mp4")
[ "$size" -gt 1572864 ] || { echo "$name: FAIL (big.mp4 is $size bytes)"; exit 1; }

cat > "$work/server.py" <<'SERVER'
import base64
import http.server
import re
import sys
import threading
import time
import urllib.parse

port_file = sys.argv[1]
log_file = sys.argv[2]
folder = sys.argv[3]
lock = threading.Lock()
FILES = {}
for leaf in ("v.mp4", "big.mp4", "front.mp4"):
    with open(folder + "/" + leaf, "rb") as source:
        FILES["/" + leaf] = source.read()

PAGE = r"""<!doctype html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.join(' '));
var SELF = location.origin, OTHER = 'http://127.0.0.1:OTHERPORT';
var MP4 = 'MP4DATA';
var wait = ms => new Promise(r => setTimeout(r, ms));
function next(media, types) {
	return new Promise(function (r) {
		setTimeout(() => r('none'), 6000);
		types.forEach(type => media.addEventListener(type, () => r(type), { once: true }));
	});
}
function seen(video) {
	var context = document.createElement('canvas').getContext('2d');
	context.drawImage(video, 0, 0);
	try { return context.getImageData(9, 9, 1, 1).data[0] > 150 ? 'read' : 'blank'; } catch (e) { return e.name == 'SecurityError' ? 'tainted' : e.name; }
}
// What the canvas reads once the video has a picture to draw: after a seek, looking again while it stays blank.  Each
// look waits for an answer the server holds back, so that the decoder's threads get real time (the page's clock is
// virtual), and then for a timer, so that the page takes the picture.
async function pictured(video) {
	var sought = next(video, ['seeked', 'error']);
	video.currentTime = 1;
	await sought;
	for (var tries = 0; tries < 30 && seen(video) == 'blank'; tries++) {
		await (await fetch('/pause')).text();
		await wait(10);
	}
	return seen(video);
}
async function outcome(video) {
	var type = await next(video, ['loadeddata', 'error']);
	if (type == 'error') return 'error' + (video.error ? video.error.code : '?');
	if (type != 'loadeddata') return type;
	return 'ok ' + await pictured(video);
}
function make(attribute) {
	var v = document.createElement('video');
	v.muted = true;
	v.preload = 'auto';
	if (attribute !== null) v.setAttribute('crossorigin', attribute);
	return v;
}
async function load(name, attribute, url) {
	var v = make(attribute), result = outcome(v);
	v.src = url;
	L(name, await result);
	v.removeAttribute('src');
	v.load();
}
function file(origin, tag, more) { return origin + '/v.mp4?tag=' + tag + more; }
function redirect(origin, tag, to, more) { return origin + '/redirect?tag=' + tag + '&to=' + to + more; }
// Each page opens only a few videos: a page that opened many shows no picture of the later ones to a canvas.
async function values() {
	await load('plain-other', null, file(OTHER, 'plain-other', '&acao=star'));
	await load('plain-same', null, file(SELF, 'plain-same', ''));
	await load('anonymous-star', 'anonymous', file(OTHER, 'anonymous-star', '&acao=star'));
	await load('empty-origin', '', file(OTHER, 'empty-origin', '&acao=page'));
	await load('unknown-star', 'foo', file(OTHER, 'unknown-star', '&acao=star'));
	await load('anonymous-none', 'anonymous', file(OTHER, 'anonymous-none', ''));
	await load('anonymous-wrong', 'anonymous', file(OTHER, 'anonymous-wrong', '&acao=wrong'));
	await load('anonymous-missing', 'anonymous', OTHER + '/missing.mp4?tag=anonymous-missing');
}
async function credentials() {
	var bytes = Uint8Array.from(atob(MP4), c => c.charCodeAt(0));
	await load('credentials', 'use-credentials', file(OTHER, 'credentials', '&acao=page&acac=true'));
	await load('credentials-case', 'USE-Credentials', file(OTHER, 'credentials-case', '&acao=page&acac=true'));
	await load('credentials-star', 'use-credentials', file(OTHER, 'credentials-star', '&acao=star&acac=true'));
	await load('credentials-no-acac', 'use-credentials', file(OTHER, 'credentials-no-acac', '&acao=page'));
	await load('same-anonymous', 'anonymous', file(SELF, 'same-anonymous', ''));
	await load('same-credentials', 'use-credentials', file(SELF, 'same-credentials', ''));
	await load('data', 'anonymous', 'data:video/mp4;base64,' + MP4);
	await load('blob', 'anonymous', URL.createObjectURL(new Blob([bytes], { type: 'video/mp4' })));
}
async function redirects() {
	await load('redirect', 'anonymous', redirect(SELF, 'redirect', 'other', '&acao=page'));
	await load('redirect-none', 'anonymous', redirect(SELF, 'redirect-none', 'other', ''));
	await load('tainted-page', 'anonymous', redirect(OTHER, 'tainted-page', 'self', '&hop=star&acao=page'));
	await load('tainted-null', 'anonymous', redirect(OTHER, 'tainted-null', 'self', '&hop=star&acao=null'));
	await load('hop-refused', 'anonymous', redirect(OTHER, 'hop-refused', 'self', '&acao=star'));
}
async function change() {
	var v = make(null), result = outcome(v), emptied = 0;
	v.addEventListener('emptied', () => emptied++);
	v.src = file(OTHER, 'change', '&acao=star');
	L('change-plain', await result);
	result = outcome(v);
	v.crossOrigin = 'anonymous';
	L('change-anonymous', await result, v.crossOrigin);
	emptied = 0;
	v.setAttribute('crossorigin', 'anonymous');
	await wait(500);
	L('change-same', emptied, seen(v));
	result = outcome(v);
	v.crossOrigin = 'use-credentials';
	L('change-credentials', await result);
	result = outcome(v);
	v.removeAttribute('crossorigin');
	L('change-removed', await result, v.crossOrigin);
}
async function later() {
	await load('whole-blocks', 'anonymous', OTHER + '/big.mp4?tag=whole-blocks&acao=star');
	await load('index-refused', 'anonymous', OTHER + '/big.mp4?tag=index-refused&acao=star&later=none');
	var v = make('anonymous'), result = outcome(v);
	v.preload = 'metadata';
	v.src = OTHER + '/front.mp4?tag=block-refused&acao=star&later=none';
	var first = await next(v, ['loadedmetadata', 'error']);
	var failed = next(v, ['error']);
	v.currentTime = 5.5;
	var type = v.error ? 'error' : await failed;
	L('block-refused', first, type, v.error ? v.error.code : 0);
}
(async function () {
	var chosen = /case=(\w+)/.exec(location.search)[1];
	try {
		await { values, credentials, redirects, change, later }[chosen]();
	} catch (e) {
		L('threw', e.name, e.message);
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

    def note(self, tag):
        side = "self" if self.server is main else "other"
        origin = self.headers.get("Origin")
        if origin is None:
            origin = "-"
        elif origin == "http://127.0.0.1:%d" % main.server_port:
            origin = "page"
        line = "%s %s origin=%s cookie=%d mode=%s\n" % (
            tag, side, origin, "sid=1" in (self.headers.get("Cookie") or ""), self.headers.get("Sec-Fetch-Mode") or "-")
        with lock, open(log_file, "a") as out:
            out.write(line)

    # The CORS headers the query asks for.
    def cors_headers(self, query, key):
        allowed = {"star": "*", "page": "http://127.0.0.1:%d" % main.server_port,
                   "wrong": "http://example.invalid", "null": "null"}
        extra = []
        if key in query:
            extra.append(("Access-Control-Allow-Origin", allowed[query[key][0]]))
        if "acac" in query:
            extra.append(("Access-Control-Allow-Credentials", query["acac"][0]))
        return extra

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        query = urllib.parse.parse_qs(parsed.query)
        if parsed.path == "/index.html":
            text = PAGE.replace("OTHERPORT", str(other.server_port))
            text = text.replace("MP4DATA", base64.b64encode(FILES["/v.mp4"]).decode())
            self.answer(200, "text/html; charset=utf-8", text.encode(), [("Set-Cookie", "sid=1; Path=/")])
            return
        if parsed.path == "/pause":
            time.sleep(0.1)
            self.answer(200, "text/plain", b"", [])
            return
        tag = query.get("tag", ["-"])[0]
        self.note(tag)
        if parsed.path == "/redirect":
            base = "http://127.0.0.1:%d" % (other.server_port if query["to"][0] == "other" else main.server_port)
            rest = "tag=" + tag
            for key in ("acao", "acac"):
                if key in query:
                    rest += "&%s=%s" % (key, query[key][0])
            extra = [("Location", base + "/v.mp4?" + rest)]
            extra += self.cors_headers(query, "hop")
            self.answer(302, "text/plain", b"", extra)
            return
        data = FILES.get(parsed.path)
        if data is None:
            self.answer(404, "text/plain", b"", [])
            return
        wanted = re.match(r"bytes=(\d+)-(\d*)", self.headers.get("Range") or "")
        first = int(wanted.group(1)) if wanted else 0
        extra = [("Accept-Ranges", "bytes")]
        if not ("later" in query and first > 0):
            extra += self.cors_headers(query, "acao")
        if not wanted:
            self.answer(200, "video/mp4", data, extra)
            return
        last = min(len(data) - 1, int(wanted.group(2) or len(data) - 1))
        extra.append(("Content-Range", "bytes %d-%d/%d" % (first, last, len(data))))
        self.answer(206, "video/mp4", data[first:last + 1], extra)


main = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
other = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
main.daemon_threads = other.daemon_threads = True
threading.Thread(target=other.serve_forever, daemon=True).start()
with open(port_file, "w") as out:
    out.write("%d\n" % main.server_port)
main.serve_forever()
SERVER
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" "$work/requests" "$work" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
[ -s "$work/port" ] || { echo "$name: FAIL (server)"; exit 1; }
url="http://127.0.0.1:$(cat "$work/port")/index.html"

cat > "$work/values.expected" <<'EXPECTED'
CHK plain-other ok tainted
CHK plain-same ok read
CHK anonymous-star ok read
CHK empty-origin ok read
CHK unknown-star ok read
CHK anonymous-none error4
CHK anonymous-wrong error4
CHK anonymous-missing error4
CHK end
EXPECTED
cat > "$work/credentials.expected" <<'EXPECTED'
CHK credentials ok read
CHK credentials-case ok read
CHK credentials-star error4
CHK credentials-no-acac error4
CHK same-anonymous ok read
CHK same-credentials ok read
CHK data ok read
CHK blob ok read
CHK end
EXPECTED
cat > "$work/redirects.expected" <<'EXPECTED'
CHK redirect ok read
CHK redirect-none error4
CHK tainted-page error4
CHK tainted-null ok read
CHK hop-refused error4
CHK end
EXPECTED
cat > "$work/change.expected" <<'EXPECTED'
CHK change-plain ok tainted
CHK change-anonymous ok read anonymous
CHK change-same 0 read
CHK change-credentials error4
CHK change-removed ok tainted
CHK end
EXPECTED
cat > "$work/later.expected" <<'EXPECTED'
CHK whole-blocks ok read
CHK index-refused error4
CHK block-refused loadedmetadata error 2
CHK end
EXPECTED

# The requests of the values, credentials and redirects pages, each kind once: the server, the Origin line, the cookie and the mode.
cat > "$work/requests.expected" <<'EXPECTED'
anonymous-missing other origin=page cookie=0 mode=cors
anonymous-none other origin=page cookie=0 mode=cors
anonymous-star other origin=page cookie=0 mode=cors
anonymous-wrong other origin=page cookie=0 mode=cors
credentials other origin=page cookie=1 mode=cors
credentials-case other origin=page cookie=1 mode=cors
credentials-no-acac other origin=page cookie=1 mode=cors
credentials-star other origin=page cookie=1 mode=cors
empty-origin other origin=page cookie=0 mode=cors
hop-refused other origin=page cookie=0 mode=cors
plain-other other origin=- cookie=1 mode=no-cors
plain-same self origin=- cookie=1 mode=no-cors
redirect other origin=page cookie=0 mode=cors
redirect self origin=page cookie=1 mode=cors
redirect-none other origin=page cookie=0 mode=cors
redirect-none self origin=page cookie=1 mode=cors
same-anonymous self origin=page cookie=1 mode=cors
same-credentials self origin=page cookie=1 mode=cors
tainted-null other origin=page cookie=0 mode=cors
tainted-null self origin=null cookie=0 mode=cors
tainted-page other origin=page cookie=0 mode=cors
tainted-page self origin=null cookie=0 mode=cors
unknown-star other origin=page cookie=0 mode=cors
EXPECTED

# compare EXPECTED GOT LABEL: the lines must be the same.
compare() {
	if cmp -s "$1" "$2"; then
		echo "$3: PASS"
	else
		echo "$3: FAIL"
		diff "$1" "$2"
		failed=1
	fi
}

# run CASE [browser options]: one case's page, compared with its expected lines.
run() {
	case=$1
	shift
	out=$work/$case.$mode
	timeout 180 "$browser" --run --settle-ms=60000 --output="$out.ppm" "$@" "$url?case=$case" > "$out.out" 2>&1
	grep '^CHK ' "$out.out" | sed 's/ *$//' > "$out.lines"
	compare "$work/$case.expected" "$out.lines" "$mode $case"
}
for mode in plain threads; do
	options=
	[ "$mode" = threads ] && options=--threads
	: > "$work/requests"
	run values $options
	run credentials $options
	run redirects $options
	grep -v '^- ' "$work/requests" | LC_ALL=C sort -u > "$work/requests.$mode"
	compare "$work/requests.expected" "$work/requests.$mode" "$mode requests"
	run change $options
done
mode=threads
run later --threads

# A page of a local file reads a local video with the attribute as without it.
cat > "$work/local.html" <<'PAGE'
<!doctype html><video id=v muted crossorigin=anonymous src=v.mp4></video><script>
// Looks until the video has a picture the canvas shows, or it failed.
var tries = 0;
(function look() {
	var context = document.createElement('canvas').getContext('2d'), found = 'blank';
	if (v.error) { console.log('CHK local error' + v.error.code); return; }
	context.drawImage(v, 0, 0);
	try { if (context.getImageData(9, 9, 1, 1).data[0] > 150) found = 'read'; } catch (e) { found = e.name; }
	if (found == 'blank' && tries++ < 40) { setTimeout(look, 100); return; }
	console.log('CHK local ' + found);
})();
</script>
PAGE
echo 'CHK local read' > "$work/local.expected"
timeout 100 "$browser" --run --threads --settle-ms=9000 --output="$work/local.ppm" "$work/local.html" > "$work/local.out" 2>&1
grep '^CHK ' "$work/local.out" | sed 's/ *$//' > "$work/local.lines"
compare "$work/local.expected" "$work/local.lines" local

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
