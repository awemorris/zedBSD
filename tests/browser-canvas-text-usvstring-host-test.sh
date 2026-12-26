#!/bin/sh
# Checks USVString conversion (lone surrogates replaced with U+FFFD, valid
# surrogate pairs preserved) for CanvasRenderingContext2D fillText, strokeText,
# and measureText.
# Last line: browser-canvas-text-usvstring-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-text-usvstring-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-canvas-text-usvstring}
name=browser-canvas-text-usvstring-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/canvas-text-usvstring.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>canvas text USVString</title>
<canvas id="c1" width="120" height="60"></canvas>
<canvas id="c2" width="120" height="60"></canvas>
<script>
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
	}
}

var c1 = document.getElementById('c1').getContext('2d');
var c2 = document.getElementById('c2').getContext('2d');
c1.font = '32px sans-serif';
c2.font = '32px sans-serif';

function pixelsEqual(ctxA, ctxB) {
	var a = ctxA.getImageData(0, 0, 120, 60).data;
	var b = ctxB.getImageData(0, 0, 120, 60).data;
	for (var i = 0; i < a.length; i++) {
		if (a[i] !== b[i]) return false;
	}
	return true;
}

function inkCount(ctx) {
	var a = ctx.getImageData(0, 0, 120, 60).data;
	var n = 0;
	for (var i = 3; i < a.length; i += 4) {
		if (a[i] > 0) n++;
	}
	return n;
}

/* 1. measureText with lone high/low/reversed surrogates must match U+FFFD. */
var wFFFD = c1.measureText('\uFFFD').width;
var w2FFFD = c1.measureText('\uFFFD\uFFFD').width;
var wHigh = c1.measureText('\uD800').width;
var wLow = c1.measureText('\uDC00').width;
var wRev = c1.measureText('\uDC00\uD800').width;
var wMid = c1.measureText('A\uD83DB').width;
var wMidFFFD = c1.measureText('A\uFFFDB').width;

check('measure-fffd-nonzero', wFFFD > 0, 'wFFFD=' + wFFFD);
check('measure-lone-high', wHigh === wFFFD, 'got ' + wHigh + ', want ' + wFFFD);
check('measure-lone-low', wLow === wFFFD, 'got ' + wLow + ', want ' + wFFFD);
check('measure-reversed-pair', wRev === w2FFFD, 'got ' + wRev + ', want ' + w2FFFD);
check('measure-mid-lone-high', wMid === wMidFFFD, 'got ' + wMid + ', want ' + wMidFFFD);

/* 2. fillText with lone high surrogate must render identically to U+FFFD. */
c1.clearRect(0, 0, 120, 60);
c2.clearRect(0, 0, 120, 60);
c1.fillText('\uD800', 10, 45);
c2.fillText('\uFFFD', 10, 45);
check('fillText-lone-high-ink', inkCount(c2) > 0, 'ink=' + inkCount(c2));
check('fillText-lone-high-pixels', pixelsEqual(c1, c2), 'ink1=' + inkCount(c1) + ', ink2=' + inkCount(c2));

/* 3. strokeText with lone low surrogate must render identically to U+FFFD. */
c1.clearRect(0, 0, 120, 60);
c2.clearRect(0, 0, 120, 60);
c1.strokeText('\uDC00', 10, 45);
c2.strokeText('\uFFFD', 10, 45);
check('strokeText-lone-low-ink', inkCount(c2) > 0, 'ink=' + inkCount(c2));
check('strokeText-lone-low-pixels', pixelsEqual(c1, c2), 'ink1=' + inkCount(c1) + ', ink2=' + inkCount(c2));

/* 4. Valid surrogate pair is NOT replaced with two U+FFFDs. */
var pair = '\uD83D\uDE00';
var wPair = c1.measureText(pair).width;
check('valid-pair-not-two-fffd', wPair !== w2FFFD, 'wPair=' + wPair + ', w2FFFD=' + w2FFFD);
c1.clearRect(0, 0, 120, 60);
c2.clearRect(0, 0, 120, 60);
c1.fillText(pair, 10, 45);
c2.fillText('\uFFFD\uFFFD', 10, 45);
check('valid-pair-fill-differs-from-two-fffd', !pixelsEqual(c1, c2), 'pair rendered identically to two U+FFFDs');

/* 5. Regression: plain ASCII text. */
check('ascii-measure-nonzero', c1.measureText('Hello').width > 0, 'width=' + c1.measureText('Hello').width);
</script>
HTML

timeout 60 "$browser" --run "$work/canvas-text-usvstring.html" > "$work/canvas-text-usvstring.out" 2>&1
grep -E '^(PASS|FAIL) ' "$work/canvas-text-usvstring.out" > "$work/canvas-text-usvstring.got" || true
cat "$work/canvas-text-usvstring.got"

if [ ! -s "$work/canvas-text-usvstring.got" ] || grep -q '^FAIL ' "$work/canvas-text-usvstring.got"; then
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
