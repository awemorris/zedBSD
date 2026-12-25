#!/bin/sh
# Checks that table-internal boxes (table-cell, table-row, table-row-group,
# table-caption, and ::before table-cell) inside an inline parent are wrapped
# in an anonymous inline-table, while block parents and real display:table
# elements remain block-level (CSS Tables 3 section 2.2 / CSS 2.2 section 17.2.1).
# Last line: browser-inline-anon-table-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-anon-table-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-inline-anon-table}
name=browser-inline-anon-table-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>anonymous inline-table inside inline parent</title>
<style>
body { margin: 0; font: 16px sans-serif; }
.c { display: table-cell; width: 40px; }
.r { display: table-row; }
.g { display: table-row-group; }
.k { display: table-caption; }
.t { display: table; }
.ps::before { content: "P"; display: table-cell; width: 40px; }
</style>
<body>
<div id=w style="width:600px;line-height:20px"></div>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}
var w = document.getElementById('w');
function layout(h) {
	w.innerHTML = h;
	var res = { h: w.offsetHeight, boxes: {} };
	var v = w.getBoundingClientRect();
	w.querySelectorAll('[id]').forEach(function (e) {
		var b = e.getBoundingClientRect();
		res.boxes[e.id] = {
			l: Math.round(b.left - v.left),
			t: Math.round(b.top - v.top),
			w: Math.round(b.width)
		};
	});
	return res;
}
function fmt(b) { return b.l + ',' + b.t + ',' + b.w; }
var A = '<b id=x style="display:inline-block;width:30px">A</b>';
var Z = '<b id=y style="display:inline-block;width:30px">C</b>';

var r = layout('<span>' + A + '<span id=e class=c>B</span>' + Z + '</span>');
check('cell', fmt(r.boxes.x) === '0,0,30' && fmt(r.boxes.e) === '30,0,40' && fmt(r.boxes.y) === '70,0,30' && r.h === 20,
	JSON.stringify(r));

r = layout('<span>' + A + '<span class=r><span id=e class=c>B</span></span>' + Z + '</span>');
check('row', fmt(r.boxes.x) === '0,0,30' && fmt(r.boxes.e) === '30,0,40' && fmt(r.boxes.y) === '70,0,30' && r.h === 20,
	JSON.stringify(r));

r = layout('<span>' + A + '<span class=g><span class=r><span id=e class=c>B</span></span></span>' + Z + '</span>');
check('group', fmt(r.boxes.x) === '0,0,30' && fmt(r.boxes.e) === '30,0,40' && fmt(r.boxes.y) === '70,0,30' && r.h === 20,
	JSON.stringify(r));

r = layout('<span>' + A + '<span id=e class=c>B</span> <span id=f class=c>D</span>' + Z + '</span>');
check('twocells', fmt(r.boxes.x) === '0,0,30' && fmt(r.boxes.e) === '30,0,40' && fmt(r.boxes.f) === '70,0,40' && fmt(r.boxes.y) === '110,0,30' && r.h === 20,
	JSON.stringify(r));

r = layout('<span><span id=e class=c>B</span> ' + Z + '</span>');
check('space-after-dropped', fmt(r.boxes.e) === '0,0,40' && fmt(r.boxes.y) === '40,0,30' && r.h === 20,
	JSON.stringify(r));

r = layout('<span><span id=e class=c>B</span></span> ' + Z);
check('space-after-parent-kept', fmt(r.boxes.e) === '0,0,40' && r.boxes.y.l > 40 && r.h === 20,
	JSON.stringify(r));

r = layout('<span>' + A + '<span id=e class=k>B</span>' + Z + '</span>');
check('caption', r.boxes.x.l === 0 && r.boxes.e.l === 30 && r.boxes.y.l === 30 + r.boxes.e.w && r.boxes.e.w > 0 && r.boxes.e.w < 40,
	JSON.stringify(r));

r = layout('<span>' + A + '<span id=e class=t>B</span>' + Z + '</span>');
check('real-table-stays-block', r.boxes.x.t === 0 && r.boxes.e.l === 0 && r.boxes.e.t === 20 && r.boxes.y.t === 40 && r.h === 60,
	JSON.stringify(r));

r = layout('<div>' + A + '<span id=e class=c>B</span>' + Z + '</div>');
check('block-parent-cell-stays-block', fmt(r.boxes.x) === '0,0,30' && fmt(r.boxes.e) === '0,20,40' && fmt(r.boxes.y) === '0,40,30' && r.h === 60,
	JSON.stringify(r));

r = layout('<div><span class=r><span id=e class=c>B</span></span></div>');
check('block-parent-row', fmt(r.boxes.e) === '0,0,40' && r.h === 20,
	JSON.stringify(r));

r = layout('<span><i>' + A + '<span id=e class=c>B</span></i>' + Z + '</span>');
check('nested-inline', fmt(r.boxes.x) === '0,0,30' && fmt(r.boxes.e) === '30,0,40' && fmt(r.boxes.y) === '70,0,30' && r.h === 20,
	JSON.stringify(r));

r = layout('<span class=ps>' + Z + '</span>');
check('pseudo-cell', fmt(r.boxes.y) === '40,0,30' && r.h === 20,
	JSON.stringify(r));

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
