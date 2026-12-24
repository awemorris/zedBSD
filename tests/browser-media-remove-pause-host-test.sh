#!/bin/sh
# Checks, on the Linux host, what a media element does when it leaves its
# document (HTML's removing steps): one removed while it plays is paused
# after the task, also with its parent, its shadow host or its iframe; one
# put back in the same task or microtask plays on; one put back later stays
# paused; an autoplay element that gets its source in the document and is
# taken out by the same task does not start, also one made outside the
# document and put in by that task; one playing outside the document that is
# put in and taken out by one task is paused; and an element never in a
# document, or taken out of a parent that is in none, is not stopped.  The
# media is a WAVE file of silence the test writes.
# Last line: browser-media-remove-pause-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-media-remove-pause-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-media-remove-pause}
[ -x "$browser" ] || { echo "browser-media-remove-pause-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Ten seconds of silence: 8000 Hz, one channel, 8 bits.
/usr/bin/python3 -I - "$work/silence.wav" <<'GEN' || exit 1
import sys
import wave

with wave.open(sys.argv[1], "wb") as out:
    out.setnchannels(1)
    out.setsampwidth(1)
    out.setframerate(8000)
    out.writeframes(b"\x80" * 80000)
GEN

cat > "$work/remove.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>remove</title><body><div id="host"></div>
<script>
var ticker = setInterval(function () {}, 100);
function sleep(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
function make(tag) {
	var v = document.createElement(tag);
	v.pauses = 0;
	v.starts = 0;
	v.addEventListener('pause', function () { v.pauses++; });
	v.addEventListener('playing', function () { v.starts++; });
	v.loop = true;
	return v;
}
// Waits for an event, but not for ever.
function wait(v, name) {
	return new Promise(function (r) {
		v.addEventListener(name, r, { once: true });
		setTimeout(r, 5000);
	});
}
// Loads the sound and starts it; resolved once it plays.
async function start(v) {
	var played = wait(v, 'playing');
	v.src = 'silence.wav';
	v.play().catch(function (e) { console.log('play refused ' + e.name); });
	await played;
	await sleep(200);
}
function told(name, v, extra) {
	console.log(name + ': paused=' + v.paused + ' pause=' + v.pauses + (extra ? ' ' + extra : ''));
}
// The position does not move while the element is paused.
async function still(v) {
	var at = v.currentTime;
	await sleep(400);
	return v.currentTime === at;
}
// The position moves while the element plays.
async function moving(v) {
	var at = v.currentTime;
	await sleep(400);
	return v.currentTime > at;
}
async function removed() {
	var v = make('video');
	host.appendChild(v);
	await start(v);
	v.remove();
	told('removed, same task', v);
	await sleep(100);
	told('removed', v, 'still=' + await still(v));
}
async function sameTask() {
	var v = make('video');
	host.appendChild(v);
	await start(v);
	v.remove();
	host.appendChild(v);
	await sleep(100);
	told('back in the same task', v, 'moving=' + await moving(v));
	v.pause();
}
async function sameMicrotask() {
	var v = make('video');
	host.appendChild(v);
	await start(v);
	await new Promise(function (r) {
		setTimeout(function () {
			v.remove();
			queueMicrotask(function () {
				host.appendChild(v);
				r();
			});
		}, 0);
	});
	await sleep(100);
	told('back in a microtask', v, 'moving=' + await moving(v));
	v.pause();
}
async function later() {
	var v = make('video');
	host.appendChild(v);
	await start(v);
	v.remove();
	await sleep(100);
	host.appendChild(v);
	await sleep(100);
	told('back later', v, 'still=' + await still(v) + ' readyState=' + v.readyState);
	v.remove();
}
async function autoplayInAndOut() {
	var v = make('video');
	host.appendChild(v);
	v.muted = true;
	v.autoplay = true;
	v.src = 'silence.wav';
	v.remove();
	await sleep(1500);
	console.log('autoplay put in and taken out: paused=' + v.paused + ' playing=' + v.starts);
}
async function autoplayStays() {
	var v = make('video');
	v.muted = true;
	v.autoplay = true;
	v.src = 'silence.wav';
	host.appendChild(v);
	await sleep(1500);
	console.log('autoplay left in: paused=' + v.paused + ' playing=' + v.starts);
	v.remove();
}
// An autoplay element made outside the document, put in and taken out by one task: before it loaded, and after.
async function autoplayOutside() {
	var v = make('video');
	v.muted = true;
	v.autoplay = true;
	v.src = 'silence.wav';
	host.appendChild(v);
	v.remove();
	await sleep(1500);
	console.log('autoplay made outside, put in and taken out: paused=' + v.paused + ' playing=' + v.starts);
}
async function autoplayLoadedOutside() {
	var v = make('video'), loaded;
	v.muted = true;
	v.preload = 'auto';
	loaded = wait(v, 'canplaythrough');
	v.src = 'silence.wav';
	await loaded;
	v.autoplay = true;
	host.appendChild(v);
	v.remove();
	await sleep(500);
	console.log('autoplay loaded outside, put in and taken out: paused=' + v.paused + ' playing=' + v.starts);
}
async function detachedThenIn() {
	var v = make('audio');
	await start(v);
	host.appendChild(v);
	await sleep(100);
	v.remove();
	await sleep(100);
	told('started outside, put in, removed', v, 'still=' + await still(v));
}
async function playingInAndOut() {
	var v = make('video');
	v.muted = true;
	await start(v);
	host.appendChild(v);
	v.remove();
	await sleep(100);
	told('playing outside, put in and taken out by one task', v, 'still=' + await still(v));
}
async function outsideParent() {
	var d = document.createElement('div'), v = make('video');
	d.appendChild(v);
	v.muted = true;
	await start(v);
	v.remove();
	await sleep(100);
	told('removed from a parent outside the document', v, 'moving=' + await moving(v));
	v.pause();
}
async function parent() {
	var d = document.createElement('div'), v = make('video');
	d.appendChild(v);
	host.appendChild(d);
	await start(v);
	d.remove();
	await sleep(100);
	told('parent removed', v, 'still=' + await still(v));
}
async function shadow() {
	var d = document.createElement('div'), s = d.attachShadow({ mode: 'open' }), v = make('video');
	s.appendChild(v);
	host.appendChild(d);
	await start(v);
	d.remove();
	await sleep(100);
	told('shadow host removed', v, 'still=' + await still(v));
}
async function never() {
	var v = make('audio');
	await start(v);
	await sleep(200);
	told('never in the document', v, 'moving=' + await moving(v));
	v.pause();
}
async function frame() {
	var f = document.createElement('iframe'), v;
	f.srcdoc = '<video src="silence.wav" muted loop autoplay></video>';
	await new Promise(function (r) {
		f.onload = r;
		host.appendChild(f);
	});
	v = f.contentDocument.querySelector('video');
	await sleep(600);
	console.log('iframe before: paused=' + v.paused);
	f.remove();
	await sleep(100);
	console.log('iframe removed: paused=' + v.paused + ' still=' + await still(v));
}
async function run() {
	var rows = [removed, sameTask, sameMicrotask, later, autoplayInAndOut, autoplayStays, autoplayOutside, autoplayLoadedOutside,
		detachedThenIn, playingInAndOut, outsideParent, parent, shadow, never, frame];
	for (var i = 0; i < rows.length; i++) {
		try {
			await rows[i]();
		} catch (e) {
			console.log('exception ' + e);
		}
	}
	console.log('end');
	clearInterval(ticker);
}
run();
</script>
PAGE
cat > "$work/remove.expected" <<'LINES'
removed, same task: paused=false pause=0
removed: paused=true pause=1 still=true
back in the same task: paused=false pause=0 moving=true
back in a microtask: paused=false pause=0 moving=true
back later: paused=true pause=1 still=true readyState=4
autoplay put in and taken out: paused=true playing=0
autoplay left in: paused=false playing=1
autoplay made outside, put in and taken out: paused=true playing=0
autoplay loaded outside, put in and taken out: paused=true playing=0
started outside, put in, removed: paused=true pause=1 still=true
playing outside, put in and taken out by one task: paused=true pause=1 still=true
removed from a parent outside the document: paused=false pause=0 moving=true
parent removed: paused=true pause=1 still=true
shadow host removed: paused=true pause=1 still=true
never in the document: paused=false pause=0 moving=true
iframe before: paused=false
iframe removed: paused=true still=true
end
LINES
timeout 100 "$browser" --render --output="$work/remove.ppm" --settle-ms=60000 --threads "$work/remove.html" > "$work/remove.out" 2>&1
status=$?
sed -n 's/^console: //p' "$work/remove.out" > "$work/remove.lines"

if [ "$status" -ne 0 ] || ! diff "$work/remove.expected" "$work/remove.lines"; then
	echo "rc=$status"
	echo "browser-media-remove-pause-host-test: FAIL"
	exit 1
fi
echo "browser-media-remove-pause-host-test: PASS"
