#!/bin/sh
# Checks cyclic percentage heights and max-height percentages on items in auto
# grid rows: track sizing treats percentage heights in auto rows as auto, then
# resolves them once against the resulting row height.
# Last line: browser-grid-auto-row-percent-height-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-auto-row-percent-height-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-grid-auto-row-percent-height}
[ -x "$browser" ] || { echo "browser-grid-auto-row-percent-height-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-auto-row-pct</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
</style>
<div id="g1" style="display:grid;grid-template-rows:auto;width:100px"><div id="i1" style="height:50%">a<br>b</div></div>
<div id="g2" style="display:grid;grid-template-rows:auto auto;width:100px;height:100px"><div id="i2a" style="height:50%">a<br>b</div><div id="i2b">c</div></div>
<div id="g3" style="display:grid;grid-template-rows:auto;width:100px"><div id="i3" style="max-height:50%;height:60px">a<br>b</div></div>
<div id="g4" style="display:grid;grid-template-rows:auto auto;width:100px;height:100px"><div id="i4a" style="max-height:50%;height:60px">a<br>b</div><div id="i4b">c</div></div>
<div id="g5" style="display:grid;grid-template-rows:auto auto;width:100px;height:100px"><div id="i5a" style="height:100%">a<br>b</div><div id="i5b">c</div></div>
<div id="g6" style="display:grid;grid-template-rows:80px;width:100px"><div id="i6" style="height:50%">a<br>b</div></div>
<div id="g7" style="display:grid;width:100px"><div id="i7" style="height:10px;min-height:80%">a<br>b<br>c</div><div id="i7b" style="height:20px"></div></div>
<div id="g8" style="display:grid;height:120px;grid-template-rows:1fr;grid-template-columns:auto auto;align-items:start;width:300px"><div id="i8" style="height:25%;aspect-ratio:1"></div><div></div></div>
<div id="g10" style="display:grid;height:400px;grid-template-columns:1fr 1fr;width:300px"><div id="i10" style="height:130%;aspect-ratio:1"></div><div></div></div>
<div id="g11" style="display:grid;height:200px;grid-template-columns:auto auto;width:120px"><div id="i11" style="height:100%;aspect-ratio:1;margin:6px"></div></div>
<div id="g9" style="display:grid;grid-auto-rows:40px;align-items:start;width:300px"><canvas id="i9" width="40" height="20" style="height:50%;aspect-ratio:1"></canvas><canvas id="i9b" width="40" height="20" style="height:10px;min-height:80%"></canvas></div>
<div style="display:grid;height:90px;width:300px"><img id="ia" src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='40' height='20'/%3E" style="height:100%;max-width:50px"></div>
<div style="display:grid;height:90px;width:300px"><div id="ib" style="aspect-ratio:2;height:50%;max-width:40px"><div style="width:140px;height:5px"></div></div></div>
<div style="display:grid;height:90px;width:200px;grid-template-columns:60px auto"><div id="ic" style="aspect-ratio:2;height:50%;justify-self:stretch">a</div></div>
<div style="display:grid;height:90px;width:200px"><div id="ie" style="aspect-ratio:2;height:50%;justify-self:stretch;margin:auto">a</div></div>
<div id="gd" style="display:grid;grid-template-rows:auto;width:100px"><div id="id1" style="height:50%">a<br>b</div></div>
<script>
function h(id) { return Math.round(document.getElementById(id).getBoundingClientRect().height * 10) / 10; }
function v(id) { return Math.round(document.getElementById(id).getBoundingClientRect().width * 10) / 10; }
document.fonts.load('16px M').then(function () {
	setTimeout(function () {
		console.log('ROW g1 ' + h('g1') + ' ' + h('i1'));
		console.log('ROW g2 ' + h('g2') + ' ' + h('i2a') + ' ' + h('i2b'));
		console.log('ROW g3 ' + h('g3') + ' ' + h('i3'));
		console.log('ROW g4 ' + h('g4') + ' ' + h('i4a') + ' ' + h('i4b'));
		console.log('ROW g5 ' + h('g5') + ' ' + h('i5a') + ' ' + h('i5b'));
		console.log('ROW g6 ' + h('g6') + ' ' + h('i6'));
		console.log('ROW g7 ' + h('g7') + ' ' + h('i7'));
		console.log('ROW g8 ' + h('i8') + ' ' + v('i8'));
		console.log('ROW g10 ' + h('i10') + ' ' + v('i10') + ' g11 ' + h('i11') + ' ' + v('i11'));
		console.log('ROW g9 ' + h('i9') + ' ' + v('i9') + ' ' + h('i9b') + ' ' + v('i9b'));
		console.log('ROW widths ' + ['ia', 'ib', 'ic', 'ie'].map(v).join(' '));
		console.log('ROW gd_before ' + h('gd') + ' ' + h('id1'));
		document.getElementById('id1').style.height = '25%';
		console.log('ROW gd_after ' + h('gd') + ' ' + h('id1'));
	}, 100);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'ROW .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
ROW g1 40 20
ROW g2 100 30 40
ROW g3 60 30
ROW g4 100 35 30
ROW g5 100 60 40
ROW g6 80 40
ROW g7 30 10
ROW g8 42.2 42.2
ROW g10 676 676 g11 212 212
ROW g9 20 20 32 64
ROW widths 50 40 60 90
ROW gd_before 40 20
ROW gd_after 40 10
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-auto-row-percent-height-host-test: PASS"
	exit 0
fi
echo "browser-grid-auto-row-percent-height-host-test: FAIL"
exit 1
