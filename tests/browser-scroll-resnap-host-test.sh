#!/bin/sh
# Checks that a scroll container that snaps stays with what it rests on when the
# layout changes (css-scroll-snap, re-snapping): it takes a position at its
# first layout, follows its area when content above it grows or the area moves,
# stays with the focused area of those at the same position, takes another one
# when the area goes, keeps a place a proximity container was left at, and
# leaves a page that does not snap alone.  Also a removed container.
# Last line: browser-scroll-resnap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-resnap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-resnap}
name=browser-scroll-resnap-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'EOT'
<!DOCTYPE html>
<style>
body { margin: 0; }
.s { width: 200px; height: 200px; overflow: scroll; scrollbar-width: none; scroll-snap-type: y mandatory; position: relative; }
.a { height: 200px; scroll-snap-align: start; }
.grid { position: absolute; top: 400px; left: 0; width: 200px; display: flex; }
.grid div { width: 100px; height: 100px; scroll-snap-align: start; }
</style>
<div id="first" class="s"><div style="height:50px"></div><div class="a"></div><div style="height:400px"></div></div>
<div id="s" class="s"><div id="pad"></div><div class="a" id="one"></div><div class="a" id="two"></div><div class="a" id="three"></div><div class="a"></div></div>
<div id="focus" class="s" style="height:100px"><div style="height:1000px"></div><div class="grid"><div id="left" tabindex="0"></div><div id="right" tabindex="0"></div></div></div>
<div id="near" class="s" style="scroll-snap-type:y proximity"><div class="a" style="height:100px"></div><div style="height:700px"></div></div>
<div id="gone" class="s"><div class="a"></div><div class="a" id="goner"></div></div>
<script>
function note(what) { console.log('RES ' + what); }
var s = document.getElementById('s'), pad = document.getElementById('pad'), events = 0;
function top_of(id) { return document.getElementById(id).scrollTop; }
note('initial ' + top_of('first'));
s.scrollTop = 410;
note('placed ' + s.scrollTop);
s.addEventListener('scroll', function () { events++; });
pad.style.height = '100px';
note('grown ' + s.scrollTop);
document.getElementById('three').style.marginTop = '60px';
note('moved ' + s.scrollTop);
document.getElementById('three').remove();
note('removed ' + s.scrollTop);
var f = document.getElementById('focus');
f.scrollTop = 410;
note('grid ' + f.scrollTop);
document.getElementById('right').focus({ preventScroll: true });
document.getElementById('left').style.height = '100px';
document.getElementById('left').style.marginTop = '50px';
note('focused ' + f.scrollTop);
var near = document.getElementById('near');
near.scrollTop = 450;
note('proximity ' + near.scrollTop);
near.firstElementChild.style.height = '101px';
note('proximity-kept ' + near.scrollTop);
var gone = document.getElementById('gone');
gone.scrollTop = 200;
document.getElementById('goner').remove();
note('one-left ' + gone.scrollTop);
gone.remove();
note('container-gone ' + document.body.children.length);
document.body.offsetHeight;
requestAnimationFrame(function () { requestAnimationFrame(function () { note('events ' + (events > 0)); }); });
</script>
EOT
timeout 120 "$browser" --run --settle-ms=600 --width=800 --height=1200 "$work/page.html" > "$work/page.out" 2>&1
status=$?
failed=0
expect() {
	line=$(grep "^RES $1 " "$work/page.out" | head -n 1)
	if [ "$line" != "RES $1 $2" ]; then
		echo "$1: expected '$2', got '${line#RES $1 }'"
		failed=1
	fi
}
# The first area is 50 down: the first layout puts the scroller there.
expect initial 50
# 410 is nearest to the third area at 400; 100 px added above it, then the area
# moved 60 px further down, are followed.
expect placed 400
expect grown 500
expect moved 560
# With the area gone the nearest of those left (the fourth, now at 500) is taken.
expect removed 500
# Two areas side by side at 400: after the left one moves to 450, the focused
# right one, still at 400, is the one stayed with.
expect grid 400
expect focused 400
# A proximity container left far from any position stays where it was.
expect proximity 450
expect proximity-kept 451
# Removing the area a container rests on, then the container itself.
expect one-left 0
expect container-gone 5
expect events true
[ "$status" -eq 0 ] || { echo "exit $status"; failed=1; }
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
head -n 30 "$work/page.out"
echo "$name: FAIL"
exit 1
