#!/bin/sh
# Checks that an inline-level absolutely positioned box following content
# that overflows a wrappable line gets its static position at the start of
# the next line in LTR, RTL, and vertical-rl, while non-overflowing or
# nowrap lines stay on the same line.
# Last line: browser-inline-abs-static-overflow-line-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-abs-static-overflow-line-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-inline-abs-static-overflow-line.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-inline-abs-static-overflow-line-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>inline-abs-static-overflow</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
</style>
<div id="c1" style="position:relative;width:100px">aaaaaaaaaaaa <span id="s1" style="position:absolute">bb bb bb</span></div>
<div id="c2" style="position:relative;width:100px">aaaaaaaaaaaa<span id="s2" style="position:absolute">bb bb bb</span></div>
<div id="c3" style="position:relative;width:100px"><span style="display:inline-block;width:100px;height:20px"></span> <span id="s3" style="position:absolute">bb bb bb</span></div>
<div id="c4" style="position:relative;width:100px">aaaaaaaaaaaa <span id="s4" style="position:absolute">bb bb bb</span> cc</div>
<div id="c5" dir="rtl" style="position:relative;width:100px">aaaaaaaaaaaa <span id="s5" style="position:absolute">bb bb bb</span></div>
<div id="c6" style="position:relative;writing-mode:vertical-rl;height:100px">aaaaaaaaaaaa <span id="s6" style="position:absolute">bb bb bb</span></div>
<div id="c7" style="position:relative;width:100px;white-space:nowrap">aaaaaaaaaaaa <span id="s7" style="position:absolute">bb bb bb</span></div>
<div id="c8" style="position:relative;width:100px;text-align:center">aaaaaaaaaaaa <span id="s8" style="position:absolute">bb bb bb</span></div>
<script>
function rel(id, pid) {
	var e = document.getElementById(id).getBoundingClientRect();
	var p = document.getElementById(pid).getBoundingClientRect();
	return Math.round((e.left - p.left) * 10) / 10 + "," +
	    Math.round((e.top - p.top) * 10) / 10 + "," +
	    Math.round(e.width * 10) / 10 + "x" +
	    Math.round(e.height * 10) / 10;
}
addEventListener("load", function () {
	var out = [];
	for (var i = 1; i <= 8; i++)
		out.push("s" + i + "=" + rel("s" + i, "c" + i));
	console.log("ABS " + out.join(" | "));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'ABS .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
ABS s1=0,20,77.1x20 | s2=0,20,77.1x20 | s3=100,0,19.3x60 | s4=0,20,77.1x20 | s5=22.9,20,77.1x20 | s6=-20,0,20x77.1 | s7=115.7,0,77.1x20 | s8=50,20,50x40
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-abs-static-overflow-line-host-test: PASS"
	exit 0
fi
echo "browser-inline-abs-static-overflow-line-host-test: FAIL"
exit 1
