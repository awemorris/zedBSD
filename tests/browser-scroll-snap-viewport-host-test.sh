#!/bin/sh
# Checks scroll snapping of a document's viewport (the root element's
# scroll-snap-type) and in frames, and scrolling to a fragment: a script's
# scrolls of the window and of a frame's elements go to snap positions, a new
# layout keeps the viewport and a frame on what they rest on, a page takes a
# position at its first layout, and a fragment's target comes to the start of
# its scroll container and document with scroll-margin and scroll-padding.
# Last line: browser-scroll-snap-viewport-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-snap-viewport-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-snap-viewport}
name=browser-scroll-snap-viewport-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/viewport.html" <<'EOT'
<!DOCTYPE html>
<style>
html { scroll-snap-type: y mandatory; }
body { margin: 0; }
.a { height: 500px; scroll-snap-align: start; }
</style>
<div id="pad"></div><div class="a"></div><div class="a"></div><div class="a"></div><div class="a"></div>
<script>
function note(what) { console.log('RES ' + what); }
window.scrollTo(0, 300);
note('to-next ' + window.scrollY);
window.scrollTo(0, 200);
note('to-first ' + window.scrollY);
window.scrollBy(0, 10);
note('by ' + window.scrollY);
document.documentElement.scrollTop = 900;
note('top-setter ' + document.documentElement.scrollTop);
window.scrollTo(0, 500);
document.getElementById('pad').style.height = '100px';
note('grown ' + window.scrollY);
</script>
EOT

cat > "$work/load.html" <<'EOT'
<!DOCTYPE html>
<style>
html { scroll-snap-type: y mandatory; }
body { margin: 0; }
.a { height: 500px; scroll-snap-align: start; }
</style>
<div style="height:80px"></div><div class="a"></div><div class="a"></div><div class="a"></div>
<script>
console.log('RES initial ' + window.scrollY);
</script>
EOT

cat > "$work/frames.html" <<'EOT'
<!DOCTYPE html>
<style>body { margin: 0; } iframe { width: 300px; height: 200px; border: 0; }</style>
<iframe id="inner" srcdoc="<style>body { margin: 0; } .s { width: 200px; height: 100px; overflow: scroll; scrollbar-width: none; scroll-snap-type: y mandatory; } .a { height: 100px; scroll-snap-align: start; }</style><div class=s id=s><div id=pad></div><div class=a></div><div class=a></div><div class=a></div></div>"></iframe>
<iframe id="view" srcdoc="<style>html { scroll-snap-type: y mandatory; } body { margin: 0; } .a { height: 200px; scroll-snap-align: start; }</style><div id=pad></div><div class=a></div><div class=a></div><div class=a></div><div class=a></div>"></iframe>
<script>
function note(what) { console.log('RES ' + what); }
window.onload = function () {
	var d = document.getElementById('inner').contentDocument, s = d.getElementById('s');
	s.scrollTo(0, 130);
	note('frame-element ' + s.scrollTop);
	d.getElementById('pad').style.height = '30px';
	note('frame-element-grown ' + s.scrollTop);
	var w = document.getElementById('view').contentWindow;
	w.scrollTo(0, 260);
	note('frame-viewport ' + w.scrollY);
	w.document.getElementById('pad').style.height = '40px';
	note('frame-viewport-grown ' + w.scrollY);
};
</script>
EOT

cat > "$work/fragment.html" <<'EOT'
<!DOCTYPE html>
<style>
html { scroll-padding-top: 30px; }
body { margin: 0; }
.s { width: 200px; height: 200px; overflow: scroll; scrollbar-width: none; }
</style>
<div id="s" class="s"><div style="height:500px"></div><div id="t" style="height:20px;scroll-margin-top:20px"></div><div style="height:500px"></div></div>
<div style="height:1000px"></div><div id="u" style="height:20px"></div><div style="height:1000px"></div>
<script>
function note(what) { console.log('RES ' + what); }
location.hash = '#t';
note('in-scroller ' + document.getElementById('s').scrollTop);
location.hash = '#u';
note('in-document ' + window.scrollY);
</script>
EOT

cat > "$work/child.html" <<'EOT'
<!DOCTYPE html>
<style>body { margin: 0; }</style>
<div style="height:300px"></div><div id="t" style="height:20px"></div><div style="height:300px"></div>
EOT
cat > "$work/parent.html" <<'EOT'
<!DOCTYPE html>
<style>body { margin: 0; } iframe { width: 300px; height: 100px; border: 0; }</style>
<div style="height:1000px"></div><iframe id="f" src="child.html#t"></iframe><div style="height:1000px"></div>
<script>
window.onload = function () {
	console.log('RES load-frame ' + document.getElementById('f').contentWindow.scrollY);
	console.log('RES load-outer ' + window.scrollY);
};
</script>
EOT

: > "$work/all.out"
status=0
for page in viewport load frames fragment parent; do
	timeout 120 "$browser" --run --settle-ms=600 --width=800 --height=600 "$work/$page.html" > "$work/$page.out" 2>&1
	code=$?
	[ "$code" -eq 0 ] || status=$code
	cat "$work/$page.out" >> "$work/all.out"
done
failed=0
expect() {
	line=$(grep "^RES $1 " "$work/all.out" | head -n 1)
	if [ "$line" != "RES $1 $2" ]; then
		echo "$1: expected '$2', got '${line#RES $1 }'"
		failed=1
	fi
}
# Sections at 0, 500, 1000 and 1500 (the last past the end at 1400): the nearest
# to 300 is 500, to 200 is 0; a scroll by 10 goes on to the next; 900 is
# nearest to 1000; 100 px added above the section at 500 are followed.
expect to-next 500
expect to-first 0
expect by 500
expect top-setter 1000
expect grown 600
# The first section is 80 down: the first layout puts the viewport there.
expect initial 80
# A frame's element at 100 px sections, then 30 px added above them; a frame's
# viewport at 200 px sections, then 40 px added above them.
expect frame-element 100
expect frame-element-grown 130
expect frame-viewport 200
expect frame-viewport-grown 240
# The target at 500 less its margin of 20; then the second one, at 1200, less
# the root's padding of 30.
expect in-scroller 480
expect in-document 1170
# A fragment at load scrolls its frame and leaves the page where it is.
expect load-frame 300
expect load-outer 0
[ "$status" -eq 0 ] || { echo "exit $status"; failed=1; }
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
head -n 40 "$work/all.out"
echo "$name: FAIL"
exit 1
