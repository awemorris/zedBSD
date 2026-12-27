#!/bin/sh
# Checks that negative child margins never produce a negative block content
# height, that aspect-ratio blocks do not collapse their last child's bottom
# margin out of the box, and that intrinsic block sizes behave like auto for
# margin collapsing in vertical writing modes.
# Last line: browser-block-negative-height-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-block-negative-height-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-block-negative-height.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-block-negative-height-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>block-negative-height</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
i{display:inline-block;width:20px;height:10px;vertical-align:top}
</style>
<div id="p1" style="width:300px;padding-top:30px"><div style="margin-top:-43px;height:10px"><i></i></div></div>
<div id="p2" style="width:300px;border:1px solid"><div style="margin-top:-22px;height:10px"><i></i></div></div>
<div id="p3" style="width:300px"><section id="s3" style="width:40px;height:auto;aspect-ratio:2/1;margin:0"><div style="margin-bottom:-40px;height:30px"><i></i></div></section><b>x</b></div>
<div id="p4" style="writing-mode:vertical-rl;width:auto;height:auto"><section id="s4" style="width:auto;height:auto;aspect-ratio:2/1;margin:auto"><div style="margin-left:-46px;height:10px"><i></i></div></section><b>x</b></div>
<div id="p5" style="writing-mode:vertical-rl;width:200px;height:auto"><section id="s5" style="width:fit-content;height:auto;aspect-ratio:1/3;margin:auto"><div style="margin-left:-15px;height:auto"><i></i></div></section><b>x</b></div>
<script>
function wh(id) {
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.width) + "x" + Math.round(r.height);
}
addEventListener("load", function () {
	console.log("NEG " + ["p1", "p2", "p3", "s3", "p4", "s4", "p5", "s5"].map(function (id) {
		return id + "=" + wh(id);
	}).join(" "));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'NEG .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
NEG p1=300x30 p2=302x2 p3=300x50 s3=40x30 p4=40x10 s4=20x10 p5=200x10 s5=20x10
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-block-negative-height-host-test: PASS"
	exit 0
fi
echo "browser-block-negative-height-host-test: FAIL"
exit 1
