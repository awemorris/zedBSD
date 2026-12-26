#!/bin/sh
# Checks block-axis auto margins on grid items spanning multiple rows:
# auto margins prevent stretching and absorb positive free space across
# the full spanned grid area.
# Last line: browser-grid-row-span-auto-margin-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-row-span-auto-margin-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-grid-row-span-auto-margin.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-grid-row-span-auto-margin-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-row-span-auto-margin</title>
<style>
body{margin:0}
.g{display:grid;grid-template-rows:50px 50px;grid-template-columns:200px 1fr;width:400px;height:200px;row-gap:30px;margin-bottom:10px}
.g>b{display:block;grid-row:1/span 2;grid-column:1;background:#c00}
.ga{display:grid;grid-template-rows:auto auto;grid-template-columns:200px 100px;width:400px;row-gap:20px;margin-bottom:10px}
.ga>b{display:block;grid-row:1/span 2;grid-column:1;background:#c00}
</style>
<div id="e1" class="g"><b style="aspect-ratio:1;justify-self:start;margin-top:auto"></b></div>
<div id="e2" class="g"><b style="height:40px;margin-top:auto"></b></div>
<div id="e3" class="g"><b style="height:40px;margin-top:auto;margin-bottom:auto"></b></div>
<div id="e4" class="g"><b style="height:40px;margin-bottom:auto"></b></div>
<div id="e5" class="g"><b style="margin-top:auto"><span style="display:block;height:30px"></span></b></div>
<div id="e6" class="g"><b style="height:160px;margin-top:auto"></b></div>
<div id="e7" class="ga"><b style="height:30px;margin-top:auto"></b><div style="grid-row:1;grid-column:2;height:60px"></div><div style="grid-row:2;grid-column:2;height:40px"></div></div>
<script>
addEventListener("load", function () {
	var out = [];
	document.querySelectorAll(".g,.ga").forEach(function (g) {
		var b = g.children[0];
		out.push(g.id + ":" + b.offsetWidth + "x" + b.offsetHeight + "@" + b.offsetLeft + "," + (b.offsetTop - g.offsetTop));
	});
	console.log("SPAN " + out.join(" | "));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'SPAN .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
SPAN e1:0x0@0,130 | e2:200x40@0,90 | e3:200x40@0,45 | e4:200x40@0,0 | e5:200x30@0,100 | e6:200x160@0,0 | e7:200x30@0,90
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-row-span-auto-margin-host-test: PASS"
	exit 0
fi
echo "browser-grid-row-span-auto-margin-host-test: FAIL"
exit 1
