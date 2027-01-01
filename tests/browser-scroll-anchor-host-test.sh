#!/bin/sh
# Checks scroll anchoring: what is added, taken out or sized otherwise above what
# is seen moves the scroll with it, a page at its top and a change the page made
# to the anchor or around it do not, and overflow-anchor: none turns it off.
# Last line: browser-scroll-anchor-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-anchor-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-anchor}
name=browser-scroll-anchor-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}p{height:100px;margin:0}</style>
<div id="pad"></div><div id="list"></div><details open id="det"><summary style="height:20px">s</summary><div style="height:200px"></div></details>
<script>
function R(n, v) { console.log('RES ' + n + ' ' + v); }
for (var i = 0; i < 40; i++) document.write('<p id="p' + i + '">' + i + '</p>');
onload = async function () {
	var wait = function () { return new Promise(function (r) { requestAnimationFrame(function () { setTimeout(r, 150); }); }); };
	var S = function (n) { R(n, scrollY + ' ' + p5.getBoundingClientRect().top); };
	scrollTo(0, 740); await wait(); S('start');
	var a = document.createElement('div'); a.style.height = '500px'; list.append(a); await wait(); S('insert');
	a.style.height = '100px'; await wait(); S('shrink');
	a.style.display = 'none'; await wait(); S('hide');
	var im = new Image(); im.style.display = 'block'; list.append(im);
	im.src = 'data:image/svg+xml,<svg xmlns="http://www.w3.org/2000/svg" width="90" height="90"/>';
	await new Promise(function (r) { im.onload = r; }); await wait(); S('image');
	det.open = false; await wait(); S('close'); det.open = true; await wait(); S('open');
	pad.style.paddingTop = '30px'; await wait(); S('padding');
	document.body.style.paddingTop = '40px'; await wait(); S('path');
	document.body.style.paddingTop = ''; await wait(); S('path back');
	p20.style.height = '300px'; await wait(); S('below');
	scrollTo(0, 0); await wait(); a.style.display = ''; await wait(); S('top');
	scrollTo(0, 840); await wait(); S('again');
	document.body.style.overflowAnchor = 'none'; a.style.height = '200px'; await wait(); S('off');
	document.body.style.overflowAnchor = ''; await wait(); a.style.height = '250px'; await wait(); S('on');
	document.documentElement.style.overflowAnchor = 'none'; a.style.height = '300px'; await wait(); S('root off');
	a.style.height = '350px'; await wait(); S('root stays off'); a.style.height = '300px'; await wait();
	document.documentElement.style.overflowAnchor = '';
	R('style', getComputedStyle(p5).overflowAnchor + ' ' + CSS.supports('overflow-anchor', 'none') + ' ' + CSS.supports('overflow-anchor', 'bogus'));
	document.body.style.overflowAnchor = 'none'; R('inherit', getComputedStyle(document.body).overflowAnchor + ' ' + getComputedStyle(p5).overflowAnchor);
	document.body.style.overflowAnchor = ''; await wait();
	a.style.height = '400px'; R('read now', scrollY + ' ' + p5.getBoundingClientRect().top + ' ' + scrollY); await wait(); S('read later');
};
</script>
PAGE
cat > "$work/want.txt" <<'WANT'
RES start 740 -20
RES insert 1240 -20
RES shrink 840 -20
RES hide 740 -20
RES image 830 -20
RES close 630 -20
RES open 830 -20
RES padding 860 -20
RES path 860 20
RES path back 860 -20
RES below 860 -20
RES top 0 940
RES again 840 100
RES off 840 200
RES on 890 200
RES root off 890 250
RES root stays off 890 300
RES style auto true false
RES inherit none auto
RES read now 990 250 990
RES read later 990 250
WANT

# The page's pictures are data: URLs, so no threads: the headless virtual clock runs the page's timers.  Each wait takes
# a frame first, as a shown page is laid out between its tasks (the headless clock alone lays nothing out).
timeout 60 "$browser" --run --settle-ms=6000 --width=800 --height=600 "$work/page.html" > "$work/out.txt" 2>&1
if grep '^RES ' "$work/out.txt" | diff - "$work/want.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
