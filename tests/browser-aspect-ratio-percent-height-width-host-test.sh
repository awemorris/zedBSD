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
<div style="display:flex;height:100px;width:400px"><div id="minh_box" style="display:grid;height:40px;min-height:80px"><div style="aspect-ratio:1;height:100%"></div></div><b id="minh_b">x</b></div>
<div style="display:flex;height:100px;width:400px"><div id="maxh_box" style="display:grid;height:100px;max-height:60px"><div style="aspect-ratio:1;height:100%"></div></div><b id="maxh_b">x</b></div>
<div style="display:flex;height:120px;width:400px"><div id="bbox_box" style="display:grid;height:100px;padding:10px;border:5px solid;box-sizing:border-box"><div style="aspect-ratio:1;height:100%"></div></div><b id="bbox_b">x</b></div>
<div style="display:flex;height:140px;width:400px"><div id="cbox_box" style="display:grid;height:100px;padding:10px;border:5px solid;box-sizing:content-box"><div style="aspect-ratio:1;height:100%"></div></div><b id="cbox_b">x</b></div>
<div style="display:flex;height:100px;width:400px"><div id="gap1_box" style="display:grid;height:100px;row-gap:20px"><div style="aspect-ratio:1;height:100%"></div></div><b id="gap1_b">x</b></div>
<div style="display:flex;height:100px;width:400px"><div id="ac_box" style="display:grid;height:100px;align-content:start"><div style="aspect-ratio:1;height:100%"></div></div><b id="ac_b">x</b></div>
<div style="display:flex;height:100px;width:400px"><div id="two_fixed_box" style="display:grid;height:100px;row-gap:20px;grid-template-rows:30px 40px"><div style="aspect-ratio:1;height:100%"></div><div style="height:20px"></div></div><b id="two_fixed_b">x</b></div>
<div style="display:flex;height:100px;width:400px"><div id="two_start_box" style="display:grid;height:100px;row-gap:20px;align-content:start"><div style="aspect-ratio:1;height:100%"></div><div style="height:20px"></div></div><b id="two_start_b">x</b></div>
<div style="width:400px"><div id="stf_box" style="display:inline-block"><div style="display:inline-grid;height:80px"><div style="aspect-ratio:1;height:100%"></div></div></div><b id="stf_b">x</b></div>
<div style="width:400px"><div id="long_box" style="display:inline-grid;height:80px"><div style="aspect-ratio:1;width:auto"><div style="display:inline-block;width:70px">a</div><div style="display:inline-block;width:70px">b</div></div></div><b id="long_b">x</b></div>
<div style="width:400px"><div id="clip_box" style="display:inline-grid;height:80px"><div style="aspect-ratio:1;overflow:hidden"><div style="width:140px;height:5px"></div></div></div><b id="clip_b">x</b></div>
<div style="width:400px"><div id="limit_box" style="display:inline-grid;height:80px"><div style="aspect-ratio:1;height:100%;max-height:50%"></div></div><b id="limit_b">x</b></div>
<div style="display:inline-flex"><div id="rows_box" style="display:grid"><div style="display:grid;height:100%"><div style="aspect-ratio:1;height:100%"></div></div><div style="width:48px;height:20px"></div></div></div><b id="rows_b">x</b>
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
	console.log('RES minh ' + w('minh_box') + ' ' + x('minh_b'));
	console.log('RES maxh ' + w('maxh_box') + ' ' + x('maxh_b'));
	console.log('RES bbox ' + w('bbox_box') + ' ' + x('bbox_b'));
	console.log('RES cbox ' + w('cbox_box') + ' ' + x('cbox_b'));
	console.log('RES gap1 ' + w('gap1_box') + ' ' + x('gap1_b'));
	console.log('RES ac ' + w('ac_box') + ' ' + x('ac_b'));
	console.log('RES two_fixed ' + w('two_fixed_box') + ' ' + x('two_fixed_b'));
	console.log('RES two_start ' + w('two_start_box') + ' ' + x('two_start_b'));
	console.log('RES stf ' + w('stf_box') + ' ' + x('stf_b'));
	console.log('RES long ' + w('long_box') + ' ' + x('long_b'));
	console.log('RES clip ' + w('clip_box') + ' ' + x('clip_b'));
	console.log('RES limit ' + w('limit_box') + ' ' + x('limit_b'));
	console.log('RES rows ' + w('rows_box') + ' ' + document.getElementById('rows_box').offsetHeight);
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
RES minh 80 80
RES maxh 60 60
RES bbox 100 100
RES cbox 130 130
RES gap1 100 100
RES ac 0 0
RES two_fixed 30 30
RES two_start 0 0
RES stf 80 80
RES long 140 140
RES clip 80 80
RES limit 40 40
RES rows 48 68
RES dyn_before 100 100
RES dyn_after 60 60
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-aspect-ratio-percent-height-width-host-test: PASS"
	exit 0
fi
echo "browser-aspect-ratio-percent-height-width-host-test: FAIL"
exit 1
