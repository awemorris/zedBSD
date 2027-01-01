#!/bin/sh
# Checks on the Linux host that a canvas draws a text with right-to-left characters in the bidirectional order: the
# picture of the whole text is that of its pieces, in the order they show from the left, each drawn by itself where
# the one before it ends.  Arabic letters are written as their presentation forms in the pieces.
# Last line: browser-canvas-bidi-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-bidi-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-canvas-bidi}
[ -x "$browser" ] || { echo "browser-canvas-bidi-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>canvas bidi</title>
<canvas id="whole" width="600" height="100"></canvas><canvas id="pieces" width="600" height="100"></canvas>
<script>
const cases = [
	['hebrew', 'ltr', '\u05E9\u05DC\u05D5\u05DD', ['\u05DD', '\u05D5', '\u05DC', '\u05E9']],
	['hebrew in latin', 'ltr', 'ab \u05E9\u05DC xy', ['ab ', '\u05DC', '\u05E9', ' xy']],
	['a number after hebrew', 'ltr', 'ab \u05E9\u05DC 12', ['ab ', '12', ' ', '\u05DC', '\u05E9']],
	['a right-to-left text', 'rtl', '\u05E9\u05DC ab', ['ab', ' ', '\u05DC', '\u05E9']],
	['brackets', 'rtl', '(\u05E9) \u05DC', ['\u05DC', ' ', '(', '\u05E9', ')']],
	['arabic', 'ltr', '\u0633\u0644\u0627\u0645', ['\uFEE1', '\uFEFC', '\uFEB3']],
	['latin', 'ltr', 'plain', ['plain']],
];
const pictures = ['whole', 'pieces'].map(id => document.getElementById(id).getContext('2d', {willReadFrequently: true}));
for (const context of pictures) {
	context.font = '40px sans-serif';
	context.textAlign = 'left';
}
for (const [name, direction, text, pieces] of cases) {
	for (const context of pictures) {
		context.fillStyle = '#fff';
		context.fillRect(0, 0, 600, 100);
		context.fillStyle = '#000';
	}
	pictures[0].direction = direction;
	pictures[0].fillText(text, 20, 60);
	let pen = 20;
	for (const piece of pieces) {
		pictures[1].direction = 'ltr';
		pictures[1].fillText(piece, pen, 60);
		pen += pictures[1].measureText(piece).width;
	}
	const one = pictures[0].getImageData(0, 0, 600, 100).data;
	const other = pictures[1].getImageData(0, 0, 600, 100).data;
	let apart = 0, ink = 0;
	for (let i = 0; i < one.length; i += 4) {
		if (one[i] < 128) ink++;
		if (Math.abs(one[i] - other[i]) > 96) apart++;
	}
	const wide = Math.abs(pictures[0].measureText(text).width - (pen - 20)) < 0.1;
	console.log('CB ' + name + ': ' + (ink > 50 && apart === 0 && wide ? 'ok' : 'differs in ' + apart + ' pixels, ink ' + ink + ', width ' + wide));
}
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=700 --height=400 "$work/page.html" > "$work/out" 2>&1
grep -o 'CB .*' "$work/out"
good=$(grep -c 'CB .*: ok$' "$work/out")
if [ "$good" -eq 7 ]; then
	echo "browser-canvas-bidi-host-test: PASS"
	exit 0
fi
echo "browser-canvas-bidi-host-test: FAIL ($good of 7)"
exit 1
