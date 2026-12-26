#!/bin/sh
# Checks that extreme margins and paddings on grid items saturate within the
# layout coordinate range instead of wrapping around 32-bit signed integers.
# Last line: browser-grid-extreme-margin-overflow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-extreme-margin-overflow-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-grid-extreme-margin-overflow.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-grid-extreme-margin-overflow-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-extreme-margin</title>
<style>
body{margin:0}
.g{display:grid;grid-template-columns:100px;grid-template-rows:100px;width:200px;height:200px;overflow:auto}
.ga{display:grid;grid-template-columns:100px;grid-template-rows:auto;width:200px}
</style>
<div id="g3" class="g"><div id="i3" style="margin-top:30000000px;height:30000000px;margin-left:30000000px;width:30000000px">c</div></div>
<div id="g1" class="g"><div id="i1" style="margin:-30000000px">a</div></div>
<div id="g4" class="g" style="align-items:baseline"><div id="i4a" style="margin:30000000px">d</div><div id="i4b" style="margin:-30000000px">e</div></div>
<div id="g2" class="ga"><div id="i2" style="margin:30000000px">b</div></div>
<script>
addEventListener("load", function () {
	var h1 = document.getElementById("i1").offsetHeight;
	var h2 = document.getElementById("g2").offsetHeight;
	var s3h = document.getElementById("g3").scrollHeight;
	var s3w = document.getElementById("g3").scrollWidth;
	var h4 = document.getElementById("g4").offsetHeight;
	console.log("OVF " + (h1 > 1000000 ? "ok" : "bad:" + h1) + " " +
	    (h2 > 1000000 ? "ok" : "bad:" + h2) + " " +
	    (s3h > 1000000 ? "ok" : "bad:" + s3h) + " " +
	    (s3w > 1000000 ? "ok" : "bad:" + s3w) + " " +
	    (h4 === 200 ? "ok" : "bad:" + h4));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=400 "$work/page.html" > "$work/out" 2>&1
if grep -q 'layout/grid\.c:.*runtime error:\|layout/scroll\.c:.*runtime error:' "$work/out"; then
	grep -E 'layout/(grid|scroll)\.c:.*runtime error:' "$work/out"
	echo "browser-grid-extreme-margin-overflow-host-test: FAIL (ubsan)"
	exit 1
fi
grep -o 'OVF .*' "$work/out" > "$work/actual"
printf 'OVF ok ok ok ok ok\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-extreme-margin-overflow-host-test: PASS"
	exit 0
fi
echo "browser-grid-extreme-margin-overflow-host-test: FAIL"
exit 1
