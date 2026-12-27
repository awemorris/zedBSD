#!/bin/sh
# Checks that collapsible trailing spaces before closing inline padding/border
# edges are removed at line end across LTR, RTL, and vertical-rl while keeping
# spaces that are not at line end.
# Last line: browser-inline-trailing-space-before-edge-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-trailing-space-before-edge-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-inline-trailing-space-before-edge.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-inline-trailing-space-before-edge-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>trailing-space-before-edge</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
</style>
<div id="p1" style="display:inline-block"><span id="s1" style="padding-right:10px">ab </span></div>
<div id="p2" style="width:50px"><span id="s2" style="padding-right:10px">ab </span>cd</div>
<div id="p3" style="display:inline-block"><span id="s3" style="padding:0 10px"> </span></div>
<div id="p4" style="display:inline-block">ab <span id="s4" style="padding-right:10px"></span></div>
<div id="p5" dir="rtl" style="display:inline-block"><span id="s5" style="padding-left:10px">ab </span></div>
<div id="p6" style="display:inline-block;writing-mode:vertical-rl"><span id="s6" style="padding-bottom:10px">ab </span></div>
<div id="p7" style="width:60px"><span id="s7" style="padding-right:10px">ab </span>cd</div>
<script>
function w(id, vertical) {
	var e = document.getElementById(id).getBoundingClientRect();
	return Math.round((vertical ? e.height : e.width) * 10) / 10;
}
addEventListener("load", function () {
	console.log("EDGE p1=" + w("p1", false) +
	    " s2=" + w("s2", false) +
	    " p3=" + w("p3", false) +
	    " p4=" + w("p4", false) +
	    " p5=" + w("p5", false) +
	    " p6=" + w("p6", true) +
	    " s7=" + w("s7", false));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'EDGE .*' "$work/out" > "$work/actual"
printf 'EDGE p1=29.3 s2=29.3 p3=20 p4=29.3 p5=29.3 p6=29.3 s7=38.9\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-trailing-space-before-edge-host-test: PASS"
	exit 0
fi
echo "browser-inline-trailing-space-before-edge-host-test: FAIL"
exit 1
