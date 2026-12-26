#!/bin/sh
# Checks percentage row-gap in a grid container with height:auto and
# min-height: stretched auto rows account for the resolved percentage gap
# instead of overflowing the container.
# Last line: browser-grid-min-height-percent-row-gap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-min-height-percent-row-gap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-grid-min-height-percent-row-gap}
[ -x "$browser" ] || { echo "browser-grid-min-height-percent-row-gap-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-min-height-gap</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
.g{display:grid;width:100px;row-gap:10%;margin-bottom:20px}
</style>
<div class="g" id="g1" style="height:auto;min-height:100px"><div id="g1a">a</div><div id="g1b">b</div></div>
<div class="g" id="g2" style="min-height:100px;max-height:120px"><div id="g2a">a</div><div id="g2b">b</div></div>
<div class="g" id="g3" style="height:auto;min-height:100px;align-content:start"><div id="g3a">a</div><div id="g3b">b</div></div>
<div class="g" id="g4" style="height:auto;max-height:30px"><div id="g4a">a</div><div id="g4b">b</div></div>
<div class="g" id="g5" style="height:100px"><div id="g5a">a</div><div id="g5b">b</div></div>
<div class="g" id="g6" style="min-height:20px"><div id="g6a">a<br>b</div><div id="g6b">c</div></div>
<div class="g" id="gd" style="height:auto;min-height:100px"><div id="gda">a</div><div id="gdb">b</div></div>
<script>
function rep(g, a, b) {
	var pg = document.getElementById(g).getBoundingClientRect();
	var ra = document.getElementById(a).getBoundingClientRect();
	var rb = document.getElementById(b).getBoundingClientRect();
	return Math.round(pg.height) + ' ' + Math.round(ra.y - pg.y) + ',' + Math.round(ra.height) + ' ' + Math.round(rb.y - pg.y) + ',' + Math.round(rb.height);
}
document.fonts.load('16px M').then(function () {
	setTimeout(function () {
		console.log('GAP g1 ' + rep('g1','g1a','g1b'));
		console.log('GAP g2 ' + rep('g2','g2a','g2b'));
		console.log('GAP g3 ' + rep('g3','g3a','g3b'));
		console.log('GAP g4 ' + rep('g4','g4a','g4b'));
		console.log('GAP g5 ' + rep('g5','g5a','g5b'));
		console.log('GAP g6 ' + rep('g6','g6a','g6b'));
		console.log('GAP gd_before ' + rep('gd','gda','gdb'));
		document.getElementById('gd').style.minHeight = '200px';
		console.log('GAP gd_after ' + rep('gd','gda','gdb'));
	}, 100);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'GAP .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
GAP g1 100 0,45 55,45
GAP g2 100 0,45 55,45
GAP g3 100 0,20 30,20
GAP g4 30 0,20 23,20
GAP g5 100 0,45 55,45
GAP g6 60 0,40 46,20
GAP gd_before 100 0,45 55,45
GAP gd_after 200 0,90 110,90
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-min-height-percent-row-gap-host-test: PASS"
	exit 0
fi
echo "browser-grid-min-height-percent-row-gap-host-test: FAIL"
exit 1
