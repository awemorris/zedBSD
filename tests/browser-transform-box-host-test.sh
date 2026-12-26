#!/bin/sh
# Checks CSS transform-box reference box for transform-origin and transform
# percentages: content-box and fill-box use the content box; border-box,
# stroke-box, and view-box use the border box (CSS Transforms 1 section 5).
# Last line: browser-transform-box-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-transform-box-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-transform-box.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-transform-box-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>transform-box</title>
<style>body{margin:0;font:16px/20px monospace}</style>
<body>
<div id="o"></div>
<script>
var o = document.getElementById('o');
var failed = 0;

function R(x) { return Math.round(x * 100) / 100; }

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

function measureBox(box, extra) {
	o.innerHTML = '<div id="t" style="width:200px;height:100px;padding:10px 20px 30px 40px;border:solid;border-width:1px 2px 3px 4px;transform-box:' + box + ';' + extra + '"></div>';
	var e = document.getElementById('t');
	var r = e.getBoundingClientRect();
	return [R(r.left), R(r.top), R(r.width), R(r.height)].join(' ');
}

/* Target cases: content-box and fill-box use content box. */
check('content-box rotate(90deg)', measureBox('content-box', 'transform:rotate(90deg)'), '61 -83 144 266');
check('content-box translate(10%,20%)', measureBox('content-box', 'transform:translate(10%,20%)'), '20 20 266 144');
check('content-box translate prop', measureBox('content-box', 'translate:10% 20%'), '20 20 266 144');
check('content-box origin 0 0 rotate', measureBox('content-box', 'transform-origin:0 0;transform:rotate(90deg)'), '-89 -33 144 266');
check('fill-box rotate(90deg)', measureBox('fill-box', 'transform:rotate(90deg)'), '61 -83 144 266');
check('fill-box translate(10%,20%)', measureBox('fill-box', 'transform:translate(10%,20%)'), '20 20 266 144');

o.innerHTML = '<img id="t" style="width:100px;height:100px;padding-left:50px;transform-box:content-box;transform:rotate(90deg)">';
var ir = document.getElementById('t').getBoundingClientRect();
check('replaced img content-box rotate', [R(ir.left), R(ir.top), R(ir.width)].join(' '), '50 -50 100');

function checkNums(label, got, want) {
	var a = got.split(' ').map(Number);
	var b = want.split(' ').map(Number);
	var ok = a.length === b.length;
	for (var i = 0; ok && i < a.length; i++) {
		if (Math.abs(a[i] - b[i]) > 0.1)
			ok = false;
	}
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

/* Negative/non-target case 1: border-box, stroke-box, view-box keep border box reference. */
checkNums('border-box rotate(90deg)', measureBox('border-box', 'transform:rotate(90deg)'), '61 -61 144 266');
checkNums('stroke-box rotate(90deg)', measureBox('stroke-box', 'transform:rotate(90deg)'), '61 -61 144 266');
checkNums('view-box rotate(90deg)', measureBox('view-box', 'transform:rotate(90deg)'), '61 -61 144 266');
checkNums('border-box translate(10%,20%)', measureBox('border-box', 'transform:translate(10%,20%)'), '26.6 28.8 266 144');

/* Negative/non-target case 2: zero padding and border gives identical rects for all values. */
var zboxes = ['border-box', 'content-box', 'fill-box', 'stroke-box', 'view-box'];
var zres = zboxes.map(function(b) {
	o.innerHTML = '<div id="t" style="width:100px;height:50px;transform-box:' + b + ';transform:translate(10%,20%)"></div>';
	var r = document.getElementById('t').getBoundingClientRect();
	return R(r.left) + ',' + R(r.top);
}).join(' ');
check('zero frame identical', zres, '10,10 10,10 10,10 10,10 10,10');

/* Negative/non-target case 3: hit testing matches content-box rotated geometry. */
o.innerHTML = '<div id="t" style="width:100px;height:100px;padding-left:100px;transform-box:content-box;transform:rotate(90deg);background:red"></div>';
var hit = [[150, 150], [150, 50], [50, 50], [150, -1], [110, 190]].map(function(p) {
	var e = document.elementFromPoint(p[0], p[1]);
	return (e && e.id) || '-';
}).join(' ');
check('hit test', hit, '- t o - -');

/* Negative/non-target case 4: dynamic script change updates position. */
o.innerHTML = '<div id="t" style="width:200px;height:100px;padding:10px;transform-box:content-box;transform:translateX(10%)"></div>';
var e = document.getElementById('t');
var beforeLeft = R(e.getBoundingClientRect().left);
e.style.transformBox = 'border-box';
var afterLeft = R(e.getBoundingClientRect().left);
check('script transformBox update', beforeLeft + ' ' + afterLeft, '20 22');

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
