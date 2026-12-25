#!/bin/sh
# Checks intrinsic width of a child with aspect-ratio and a percentage height
# inside definite-height flex items (block and grid), plus indefinite control
# and post-render dynamic height mutation.
# Last line: browser-aspect-ratio-percent-height-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-aspect-ratio-percent-height-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-aspect-ratio-percent-height-width}
[ -x "$browser" ] || { echo "browser-aspect-ratio-percent-height-width-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>ratio-pct-height</title>
<style>body{margin:0}</style>
<div style="display:flex;height:100px;width:400px"><div id="grid_box" style="display:grid;height:100%"><div style="aspect-ratio:1;height:100%"></div></div><b id="grid_b">x</b></div>
<div style="display:flex;height:100px;width:400px"><div id="blk_box" style="height:100%"><div style="aspect-ratio:1;height:100%"></div></div><b id="blk_b">x</b></div>
<div style="display:flex;height:100px;width:400px"><div id="half_box" style="height:50%"><div style="aspect-ratio:2/1;height:100%"></div></div><b id="half_b">x</b></div>
<div style="display:flex;width:400px"><div id="indef_box" style="height:100%"><div style="aspect-ratio:1;height:100%"></div></div><b id="indef_b">x</b></div>
<div style="display:flex;height:100px;width:400px"><div id="svg_box" style="display:grid;height:100%"><svg viewBox="0 0 2 1" style="height:100%"></svg></div><b id="svg_b">x</b></div>
<div id="dyn_outer" style="display:flex;height:100px;width:400px"><div id="dyn_box" style="height:100%"><div style="aspect-ratio:1;height:100%"></div></div><b id="dyn_b">x</b></div>
<script>
function w(id) { return Math.round(document.getElementById(id).getBoundingClientRect().width); }
function x(id) { return Math.round(document.getElementById(id).getBoundingClientRect().x); }
onload = function () {
	console.log('RES grid ' + w('grid_box') + ' ' + x('grid_b'));
	console.log('RES blk ' + w('blk_box') + ' ' + x('blk_b'));
	console.log('RES half ' + w('half_box') + ' ' + x('half_b'));
	console.log('RES indef ' + w('indef_box') + ' ' + x('indef_b'));
	console.log('RES svg ' + w('svg_box') + ' ' + x('svg_b'));
	console.log('RES dyn_before ' + w('dyn_box') + ' ' + x('dyn_b'));
	setTimeout(function () {
		document.getElementById('dyn_outer').style.height = '60px';
		console.log('RES dyn_after ' + w('dyn_box') + ' ' + x('dyn_b'));
	}, 50);
};
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=500 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'RES .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
RES grid 100 100
RES blk 100 100
RES half 100 100
RES indef 0 0
RES svg 200 200
RES dyn_before 100 100
RES dyn_after 60 60
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-aspect-ratio-percent-height-width-host-test: PASS"
	exit 0
fi
echo "browser-aspect-ratio-percent-height-width-host-test: FAIL"
exit 1
