#!/bin/sh
# Checks that an empty inline element inside a list item with
# list-style-position:inside is offset past the inside marker in LTR, RTL,
# and vertical writing modes.
# Last line: browser-inline-empty-li-inside-marker-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-empty-li-inside-marker-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-inline-empty-li-inside-marker.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-inline-empty-li-inside-marker-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>empty-li-inside-marker</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
ul{margin:0;padding:0;width:200px}
li{list-style-position:inside}
</style>
<ul><li id="l1"><span id="s1"></span></li></ul>
<ul dir="rtl"><li id="l2"><span id="s2"></span></li></ul>
<ul style="writing-mode:vertical-rl;height:200px"><li id="l3"><span id="s3"></span></li></ul>
<ul><li id="l4" style="list-style-position:outside"><span id="s4"></span></li></ul>
<script>
addEventListener("load", function () {
	var r1 = document.getElementById("s1").getBoundingClientRect();
	var p1 = document.getElementById("l1").getBoundingClientRect();
	var r2 = document.getElementById("s2").getBoundingClientRect();
	var p2 = document.getElementById("l2").getBoundingClientRect();
	var r3 = document.getElementById("s3").getBoundingClientRect();
	var p3 = document.getElementById("l3").getBoundingClientRect();
	var r4 = document.getElementById("s4").getBoundingClientRect();
	var p4 = document.getElementById("l4").getBoundingClientRect();
	var x1 = Math.round((r1.left - p1.left) * 10) / 10;
	var x2 = Math.round((p2.right - r2.left) * 10) / 10;
	var y3 = Math.round((r3.top - p3.top) * 10) / 10;
	var x4 = Math.round((r4.left - p4.left) * 10) / 10;
	console.log("MARK " +
	    (x1 > 10 ? "ok" : "bad:" + x1) + " " +
	    (x2 > 10 ? "ok" : "bad:" + x2) + " " +
	    (y3 > 10 ? "ok" : "bad:" + y3) + " " +
	    (x4 === 0 ? "ok" : "bad:" + x4));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=400 "$work/page.html" > "$work/out" 2>&1
grep -o 'MARK .*' "$work/out" > "$work/actual"
printf 'MARK ok ok ok ok\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-empty-li-inside-marker-host-test: PASS"
	exit 0
fi
echo "browser-inline-empty-li-inside-marker-host-test: FAIL"
exit 1
