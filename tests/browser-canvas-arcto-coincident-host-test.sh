#!/bin/sh
# Checks Canvas 2D arcTo() when (x1, y1) coincides with the current point under
# fractional coordinates and transforms (translate, scale, rotate): must act as
# a degenerate lineTo with 0 spurious stroke pixels, while normal arcTo works.
# Last line: browser-canvas-arcto-coincident-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-arcto-coincident-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-canvas-arcto-coincident}
name=browser-canvas-arcto-coincident-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>canvas arcTo coincident</title>
<canvas id="c" width="120" height="120"></canvas>
<script>
var canvas = document.getElementById('c');
var ctx = canvas.getContext('2d');
var failed = 0;

function countDark() {
	var img = ctx.getImageData(0, 0, 120, 120).data;
	var n = 0;
	for (var i = 0; i < img.length; i += 4) {
		if (img[i + 3] > 0 && (img[i] < 250 || img[i + 1] < 250 || img[i + 2] < 250))
			n++;
	}
	return n;
}

function testDegenerate(label, setupFn, coords) {
	var spurious = 0;
	for (var k = 0; k < coords.length; k++) {
		var a = coords[k][0], b = coords[k][1];
		ctx.setTransform(1, 0, 0, 1, 0, 0);
		ctx.clearRect(0, 0, 120, 120);
		setupFn(ctx);
		ctx.strokeStyle = '#000';
		ctx.lineWidth = 2;
		ctx.lineCap = 'butt';
		ctx.beginPath();
		ctx.moveTo(a, b);
		ctx.arcTo(a, b, a + 20, b + 20, 5);
		ctx.stroke();
		if (countDark() > 0)
			spurious++;
	}
	if (spurious === 0) {
		console.log('PASS ' + label + ' (0/' + coords.length + ' spurious)');
	} else {
		console.log('FAIL ' + label + ': ' + spurious + '/' + coords.length + ' drew spurious pixels');
		failed = 1;
	}
}

var pts = [
	[10.1, 20.2], [12.345, 23.456], [33.333, 44.444], [0.7, 0.3],
	[17.125, 29.875], [50.7, 41.9], [7.77, 13.13], [25.6, 38.4],
	[19.3, 27.1], [41.8, 15.2], [3.14159, 2.71828], [61.9, 52.3]
];

testDegenerate('identity-frac', function () {}, pts);
testDegenerate('translate-frac', function (c) { c.translate(10.3, 17.7); }, pts);
testDegenerate('scale-frac', function (c) { c.scale(1.3, 0.7); }, pts);
testDegenerate('rotate-frac', function (c) { c.translate(60, 60); c.rotate(0.7); c.translate(-30, -30); }, pts);
testDegenerate('combined-xform', function (c) { c.translate(55.2, 48.6); c.rotate(1.23); c.scale(0.85, 1.15); c.translate(-25.4, -19.8); }, pts);

// Regression: normal arcTo draws a rounded corner.
ctx.setTransform(1, 0, 0, 1, 0, 0);
ctx.clearRect(0, 0, 120, 120);
ctx.strokeStyle = '#000';
ctx.lineWidth = 2;
ctx.beginPath();
ctx.moveTo(20, 20);
ctx.arcTo(100, 20, 100, 100, 20);
ctx.lineTo(100, 100);
ctx.stroke();
var normalPixels = countDark();
if (normalPixels > 100) {
	console.log('PASS normal-arcto (pixels=' + normalPixels + ')');
} else {
	console.log('FAIL normal-arcto: pixels=' + normalPixels);
	failed = 1;
}

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=200 --width=200 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
