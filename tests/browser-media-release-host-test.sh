#!/bin/sh
# Checks, on the Linux host, that the media of <video> and <audio> elements
# nothing refers to any more are given up, and that the ones still heard or
# loading are not: elements dropped with their sound loaded, without a source
# or laid out leave no record; a sound that plays or loads, and a MediaSource
# waiting for data, keep theirs and go on telling events; the media of an
# iframe taken away go with it, also while an answer of the loader is on its
# way; giving many media up does not hold the page; and dropping
# videos that are drawn does not disturb the drawing.  The records are the
# counter media.elements of --stats.  The media are served by a server of the
# test's own on 127.0.0.1; the videos are made with the host's ffmpeg.
# The collector keeps what a stale word of the C stack names, so a count may
# be a few above the one expected.
# Last line: browser-media-release-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-media-release-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-media-release}
[ -x "$browser" ] || { echo "browser-media-release-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work/www" || exit 1
failed=0
slack=3
server=0

# Ends the server this script started.
stop() {
	if [ "$server" -gt 0 ] && kill -0 "$server" 2>/dev/null; then
		kill "$server"
	fi
}
trap stop EXIT

# Silence (8000 Hz, one channel, 8 bits): one second, thirty, and one long enough to be read by several ranges.
/usr/bin/python3 -I - "$work/www" <<'GEN' || exit 1
import sys
import wave

for name, seconds in (("short.wav", 1), ("silence.wav", 30), ("big.wav", 500)):
    with wave.open(sys.argv[1] + "/" + name, "wb") as out:
        out.setnchannels(1)
        out.setsampwidth(1)
        out.setframerate(8000)
        out.writeframes(b"\x80" * (8000 * seconds))
with open(sys.argv[1] + "/bad.mp4", "wb") as out:
    out.write(b"this is no movie" * 64)
GEN

# Two seconds of a small picture, as a file and as the fragments of a MediaSource.
ffmpeg -hide_banner -loglevel error -nostdin -y -f lavfi -i color=c=red:s=64x48:r=10:d=2 -c:v libx264 -profile:v baseline \
	-pix_fmt yuv420p -g 10 -movflags +faststart "$work/www/small.mp4" || { echo "browser-media-release-host-test: FAIL (ffmpeg)"; exit 1; }
ffmpeg -hide_banner -loglevel error -nostdin -y -f lavfi -i color=c=red:s=64x48:r=10:d=2 -c:v libx264 -profile:v baseline \
	-pix_fmt yuv420p -g 10 -movflags frag_keyframe+empty_moov+default_base_moof "$work/www/frag.mp4" \
	|| { echo "browser-media-release-host-test: FAIL (ffmpeg)"; exit 1; }

# The server: NAME gives the file, slow-NAME gives it late, lag-NAME gives only the ranges after the first one late.
cat > "$work/server.py" <<'SERVER'
import http.server
import os
import re
import sys
import time

www, port_file = sys.argv[1], sys.argv[2]
TYPES = {"html": "text/html; charset=utf-8", "js": "text/javascript", "mp4": "video/mp4", "wav": "audio/wav"}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_GET(self):
        name = self.path.split("?")[0].lstrip("/")
        match = re.fullmatch(r"(?:(slow|lag)-)?([\w.-]+)", name)
        path = os.path.join(www, match.group(2)) if match else ""
        if not os.path.isfile(path):
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        with open(path, "rb") as source:
            data = source.read()
        first, last, code = 0, len(data) - 1, 200
        wanted = re.match(r"bytes=(\d+)-(\d*)", self.headers.get("Range") or "")
        if wanted:
            first = int(wanted.group(1))
            last = min(last, int(wanted.group(2) or last))
            code = 206
        if match.group(1) == "slow":
            time.sleep(1.5)
        if match.group(1) == "lag" and first > 0:
            time.sleep(3)
        try:
            self.send_response(code)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Type", TYPES.get(name.rsplit(".", 1)[-1], "application/octet-stream"))
            if code == 206:
                self.send_header("Content-Range", "bytes %d-%d/%d" % (first, last, len(data)))
            self.send_header("Content-Length", str(last - first + 1))
            self.end_headers()
            self.wfile.write(data[first:last + 1])
        except OSError:
            pass


httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
httpd.daemon_threads = True
with open(port_file, "w") as out:
    out.write("%d\n" % httpd.server_address[1])
httpd.serve_forever()
SERVER
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/www" "$work/port" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
[ -s "$work/port" ] || { echo "browser-media-release-host-test: FAIL (server)"; exit 1; }
url="http://127.0.0.1:$(cat "$work/port")"

cat > "$work/www/common.js" <<'COMMON'
function sleep(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
// Waits for an event, but not for ever; neither the event nor a timer left pending keeps the target.
function event(target, name) {
	return new Promise(function (r) {
		var timer = setTimeout(done, 15000);
		function done() {
			clearTimeout(timer);
			r();
		}
		target.addEventListener(name, done, { once: true });
	});
}
// Allocates until the collector has run several times; the rounds that follow give the media up.
function collected() {
	return new Promise(function (done) {
		var rounds = 0;
		function one() {
			var keep = [], i;
			for (i = 0; i < 20000; i++) keep.push(new Array(100).join('x' + i));
			if (++rounds < 12) setTimeout(one, 20);
			else setTimeout(done, 300);
		}
		setTimeout(one, 0);
	});
}
function frame(html) {
	return new Promise(function (r) {
		var f = document.createElement('iframe');
		f.srcdoc = html;
		f.onload = function () { r(f); };
		document.body.appendChild(f);
	});
}
// A MediaSource's video (of the view's document, not in it) with the fragments appended; its object URL is revoked, so only the
// video holds it.
function mediaSource(view) {
	return new Promise(function (r) {
		var doc = view.document, v = doc.createElement('video'), ms = new view.MediaSource(), url;
		v.muted = true;
		ms.addEventListener('sourceopen', function () {
			view.URL.revokeObjectURL(url);
			var sb = ms.addSourceBuffer('video/mp4; codecs="avc1.42c00a"');
			fetch('frag.mp4').then(function (a) { return a.arrayBuffer(); }).then(function (data) {
				sb.addEventListener('updateend', function () { r({ video: v, source: ms, buffer: sb }); }, { once: true });
				sb.appendBuffer(data);
			});
		}, { once: true });
		url = view.URL.createObjectURL(ms);
		v.src = url;
	});
}
COMMON

# Writes the page $1: the body's markup $2 and the script on standard input.
page() {
	{
		printf '<!DOCTYPE html><meta charset="utf-8"><title>%s</title><body>%s<script src="common.js"></script>\n<script>\n' "$1" "$2"
		cat
		printf '</script>\n'
	} > "$work/www/$1.html"
}

# Runs the page $1 (the other arguments are options of the browser); elements is the records left, or none after a failure.
run() {
	name=$1
	shift
	elements=none
	timeout 200 "$browser" --run --threads --stats --settle-ms=60000 "$@" "$url/$name.html" > "$work/$name.out" 2> "$work/$name.err"
	status=$?
	if [ "$status" -ne 0 ] || grep -q 'AddressSanitizer\|runtime error' "$work/$name.err" || ! grep -q '^end$' "$work/$name.out"; then
		echo "FAIL: $name did not finish (rc=$status, $work/$name.err)"
		failed=1
		return
	fi
	elements=$(tr ' ' '\n' < "$work/$name.err" | sed -n 's/^media\.elements=//p' | tail -1)
	elements=${elements:-0}
}

# Checks that the records left by the page just run are $1, or at most $slack above.
records() {
	[ "$elements" = none ] && return
	echo "$name: $elements records, $1 expected"
	if [ "$elements" -lt "$1" ] || [ "$elements" -gt $(($1 + slack)) ]; then
		echo "FAIL: $name: the records differ"
		failed=1
	fi
}

# Checks that the page just run told the line $1.
told() {
	[ "$elements" = none ] && return
	grep -q "^$1\$" "$work/$name.out" || { echo "FAIL: $name: no line \"$1\""; failed=1; }
}

# Elements with a loaded sound and elements without a source, dropped: one in the document is left.
for n in 20 60; do
	page "dropped-$n" '<div id="host"></div>' <<PAGE
var kept = document.createElement('audio');
kept.src = 'short.wav';
document.body.appendChild(kept);
function make() {
	var loads = [], i, a, v;
	for (i = 0; i < $n; i++) {
		a = document.createElement('audio');
		a.src = 'short.wav';
		host.appendChild(a);
		loads.push(event(a, 'canplaythrough'));
		v = document.createElement('video');
		host.appendChild(v);
		v.load();
	}
	return Promise.all(loads);
}
make().then(function () {
	host.innerHTML = '';
	return collected();
}).then(function () { console.log('end'); });
PAGE
	run "dropped-$n"
	records 1
done

# Videos that were laid out: their pictures go once a later layout no longer draws them.
for n in 20 60; do
	page "laid-out-$n" '<div id="host"></div>' <<PAGE
function make() {
	var loads = [], i, v;
	for (i = 0; i < $n; i++) {
		v = document.createElement('video');
		v.muted = true;
		v.preload = 'auto';
		v.src = 'small.mp4';
		host.appendChild(v);
		loads.push(event(v, 'canplay'));
	}
	return Promise.all(loads);
}
async function run() {
	await make();
	console.log('height ' + (host.offsetHeight > 0));
	await sleep(500);
	host.offsetHeight;
	host.innerHTML = '';
	await collected();
	for (var i = 0; i < 3; i++) {
		host.appendChild(document.createElement('p'));
		host.offsetHeight;
		await sleep(100);
	}
	console.log('end');
}
run();
PAGE
	run "laid-out-$n"
	records 0
	told 'height true'
done

# What is still heard or loading keeps its record; a sound that ended and a loaded one then lose theirs.
page heard '' <<'PAGE'
function loops() {
	var a = new Audio('silence.wav');
	a.loop = true;
	a.play();
}
function once() {
	var a = new Audio('short.wav');
	a.muted = true;
	a.autoplay = true;
	a.onended = function () { console.log('ended'); };
}
function loading() {
	var a = new Audio();
	a.oncanplay = function () { console.log('canplay'); };
	a.src = 'slow-short.wav';
}
function waiting() {
	mediaSource(window).then(function (m) { m.video.play(); });
}
function paused() {
	mediaSource(window).then(function () {});
}
async function run() {
	loops();
	once();
	loading();
	waiting();
	paused();
	await collected();
	await sleep(4000);
	await collected();
	console.log('end');
}
run();
PAGE
run heard
records 2
told ended
told canplay

# A MediaSource whose last buffer goes while it seeks, and a video drawn into a canvas alone.
page unseen '<canvas id="board" width="64" height="48"></canvas>' <<'PAGE'
async function seeking() {
	var m = await mediaSource(window);
	await event(m.video, 'canplay');
	m.video.currentTime = 1.5;
	m.source.removeSourceBuffer(m.buffer);
}
async function drawn() {
	var v = document.createElement('video');
	v.muted = true;
	v.preload = 'auto';
	v.src = 'small.mp4';
	await event(v, 'canplay');
	board.getContext('2d').drawImage(v, 0, 0);
}
async function run() {
	await seeking();
	await drawn();
	await collected();
	console.log('end');
}
run();
PAGE
run unseen
records 0

# A MediaSource whose video seeks to a time no buffer holds: dropped whole, it goes; while a script keeps the buffer, the data it
# gives ends the seek; and one that seeks to data it has tells seeked, though it waited for data before.
page seeks '' <<'PAGE'
async function apart(to) {
	var m = await mediaSource(window);
	await event(m.video, 'canplay');
	m.source.duration = 100;
	m.video.currentTime = to;
	await sleep(500);
	console.log('seeking ' + m.video.seeking);
	return m;
}
async function dropped() {
	for (var i = 0; i < 8; i++) await apart(50);
}
async function fed() {
	var m = await apart(50);
	m.video.addEventListener('seeked', function () { console.log('seeked by data'); }, { once: true });
	return m.buffer;
}
async function returned() {
	var m = await apart(50);
	m.video.addEventListener('seeked', function () { console.log('seeked back'); }, { once: true });
	m.video.currentTime = 1;
	m = null;
	// The page's thread is kept from its next round while the collector runs.
	for (var i = 0, keep = []; i < 400000; i++) keep.push(new Array(50).join('x' + i));
}
async function feed(buffer) {
	var data = await (await fetch('frag.mp4')).arrayBuffer();
	buffer.timestampOffset = 49;
	buffer.appendBuffer(data);
	await event(buffer, 'updateend');
}
async function run() {
	await dropped();
	var buffer = await fed();
	await collected();
	await feed(buffer);
	await sleep(500);
	buffer = null;
	await returned();
	await collected();
	console.log('end');
}
run();
PAGE
run seeks
records 0
told 'seeking true'
told 'seeked by data'
told 'seeked back'

# A sound held by the page, looked at by the collector while it is paused, while it plays, and paused again.
page again '' <<'PAGE'
var a = new Audio('silence.wav');
a.muted = true;
async function run() {
	await event(a, 'canplaythrough');
	await collected();
	console.log('paused ' + a.paused);
	await a.play();
	await collected();
	console.log('paused ' + a.paused);
	a.pause();
	await collected();
	console.log('end');
}
run();
PAGE
run again
records 1
told 'paused true'
told 'paused false'

# The media of an iframe taken away: held and played by the page, its MediaSource used by the page, and one removed inside.
page frames '' <<'PAGE'
var held = [];
async function playedAfter() {
	var f = await frame('<video src="silence.wav" muted loop autoplay></video>');
	var v = f.contentDocument.querySelector('video');
	await sleep(600);
	held.push(v);
	f.remove();
	for (var i = 0; i < 100; i++) v.play().catch(function () {});
	console.log('played');
}
async function sourceAfter() {
	var f = await frame('<body></body>');
	var m = await mediaSource(f.contentWindow);
	held.push(m);
	f.remove();
	await sleep(100);
	try { m.source.addSourceBuffer('video/mp4; codecs="avc1.42c00a"'); } catch (e) { console.log('add refused'); }
	try { m.source.endOfStream(); } catch (e) { console.log('end refused'); }
	try { m.buffer.appendBuffer(new Uint8Array(4)); } catch (e) { console.log('append refused'); }
	console.log('source done');
}
async function removedInside() {
	var f = await frame('<video src="silence.wav" muted></video>');
	await sleep(600);
	f.contentDocument.querySelector('video').remove();
}
async function run() {
	await playedAfter();
	await sourceAfter();
	await removedInside();
	await collected();
	console.log('end');
}
run();
PAGE
run frames
records 0
told played
told 'source done'

# An iframe taken away while answers are on their way: a first answer, and the answer of a later range of a media whose
# engine is given up after those of the others.
page answers '' <<'PAGE'
async function first() {
	var f = await frame('<video src="slow-small.mp4" muted autoplay></video>');
	await sleep(200);
	f.remove();
}
async function later() {
	var html = '', i;
	for (i = 0; i < 16; i++) html += '<video src="small.mp4" muted loop autoplay></video>';
	html += '<audio src="lag-big.wav" preload="auto" muted loop autoplay></audio>';
	var f = await frame(html);
	await sleep(1000);
	// The seek asks for a later range of the file, whose answer the server holds back.
	f.contentDocument.querySelector('audio').currentTime = 200;
	await sleep(200);
	// The answer comes while the page is busy, and the iframe goes before it is handed over.
	var started = Date.now();
	while (Date.now() - started < 3000) {}
	f.remove();
}
async function run() {
	await first();
	await later();
	await fetch('slow-short.wav');
	await fetch('slow-short.wav');
	await collected();
	console.log('end');
}
run();
PAGE
run answers
records 0

# A page that plays in a taken-away iframe and then waits does not spin: the processor time stays under the waiting.
page idle '' <<'PAGE'
async function run() {
	var f = await frame('<video src="silence.wav" muted loop autoplay></video>');
	var v = f.contentDocument.querySelector('video');
	await sleep(600);
	f.remove();
	for (var i = 0; i < 100; i++) v.play().catch(function () {});
	await sleep(8000);
	console.log('end');
}
run();
PAGE
elements=none
/usr/bin/time -o "$work/idle.time" -f '%U %S' timeout 200 "$browser" --run --threads --stats --settle-ms=60000 "$url/idle.html" > "$work/idle.out" 2> "$work/idle.err"
status=$?
busy=$(awk 'END { printf "%d\n", ($1 + $2) * 1000 }' "$work/idle.time")
echo "idle: processor ${busy} ms over 8000 ms of waiting"
if [ "$status" -ne 0 ] || ! grep -q '^end$' "$work/idle.out"; then
	echo "FAIL: idle did not finish (rc=$status)"
	failed=1
elif [ "${BROWSER_SANITIZED:-0}" = 0 ] && [ "$busy" -gt 5000 ]; then
	echo "FAIL: idle: the page spins"
	failed=1
fi

# Many media given up, failed ones and ones with an engine open: the time between two tasks, where they are given up, stays short.
for kind in bad small; do
	page "many-$kind" '<div id="host"></div>' <<PAGE
function make() {
	var loads = [], i, v;
	for (i = 0; i < 50; i++) {
		v = document.createElement('video');
		v.preload = 'auto';
		v.src = '$kind.mp4';
		host.appendChild(v);
		loads.push(event(v, '$kind' === 'bad' ? 'error' : 'canplay'));
	}
	return Promise.all(loads);
}
function pieces() {
	return new Promise(function (done) {
		var count = 0, worst = 0, before = performance.now();
		function one() {
			var keep = [], i, start = performance.now();
			if (start - before > worst) worst = start - before;
			for (i = 0; i < 2000; i++) keep.push(new Array(100).join('x' + i));
			before = performance.now();
			if (++count < 150) setTimeout(one, 0);
			else done(worst);
		}
		setTimeout(one, 0);
	});
}
async function run() {
	await make();
	host.innerHTML = '';
	var worst = await pieces();
	console.log('between ' + Math.round(worst));
	console.log('end');
}
run();
PAGE
	run "many-$kind"
	records 0
	if [ "$elements" != none ]; then
		between=$(sed -n 's/^between //p' "$work/many-$kind.out")
		echo "many-$kind: ${between:-none} ms at most between two tasks"
		if [ -z "$between" ] || { [ "${BROWSER_SANITIZED:-0}" = 0 ] && [ "$between" -gt 100 ]; }; then
			echo "FAIL: many-$kind: giving the media up held the page"
			failed=1
		fi
	fi
done

# Videos that the drawing thread is drawing, dropped, with a collection before the next layout: nothing is read after it was
# freed, no record is left.
page drawn '<div id="host"></div>' <<'PAGE'
var i, v;
for (i = 0; i < 6; i++) {
	v = document.createElement('video');
	v.muted = true;
	v.loop = true;
	v.autoplay = true;
	v.src = 'small.mp4';
	host.appendChild(v);
}
v = null;
async function run() {
	await sleep(1500);
	console.log('drawn ' + (host.offsetHeight > 0));
	host.innerHTML = '';
	var keep = [], k;
	for (k = 0; k < 200000; k++) keep.push(new Array(50).join('x' + k));
	keep = null;
	await collected();
	for (k = 0; k < 5; k++) {
		var p = document.createElement('p');
		p.textContent = 'line ' + k;
		host.appendChild(p);
		host.offsetHeight;
		await sleep(100);
	}
	console.log('end');
}
run();
PAGE
run drawn
records 0
told 'drawn true'

if [ "$failed" -ne 0 ]; then
	echo "browser-media-release-host-test: FAIL"
	exit 1
fi
echo "browser-media-release-host-test: PASS"
