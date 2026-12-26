#!/bin/sh
# Checks intrinsic max-content contribution of block children with
# max-width: min-content inside shrink-to-fit containers (CSS Sizing 3
# sections 4.1, 5.1).
# Last line: browser-max-width-min-content-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-max-width-min-content-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-max-width-min-content.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-max-width-min-content-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>max-width min-content</title>
<style>body{margin:0;font:16px/20px monospace}</style>
<body>
<div id="o"></div>
<script>
var o = document.getElementById('o');
var failed = 0;

function measure(html) {
	o.innerHTML = html;
	var r = document.getElementById('t').getBoundingClientRect();
	return { w: r.width, h: r.height };
}

function checkRange(label, got, minVal, maxVal) {
	if (got >= minVal && got <= maxVal) {
		console.log('PASS ' + label + ' = ' + got.toFixed(2));
	} else {
		console.log('FAIL ' + label + ': got ' + got.toFixed(2) + ', want [' + minVal + ', ' + maxVal + ']');
		failed = 1;
	}
}

/* Measure single-word min-content width and full unwrapped width as baselines. */
var oneWord = measure('<div id="t" style="float:left">aaa</div>');
var fullLine = measure('<div id="t" style="float:left">aaa bbb cc</div>');

/* Target cases: float, abspos, and border-box with padding. */
var fl = measure('<div id="t" style="float:left"><div style="max-width:min-content">aaa bbb cc</div></div>');
checkRange('float width', fl.w, oneWord.w - 0.5, oneWord.w + 0.5);
checkRange('float height', fl.h, 59.5, 60.5);

var ab = measure('<div id="t" style="position:absolute"><div style="max-width:min-content">aaa bbb cc</div></div>');
checkRange('abs width', ab.w, oneWord.w - 0.5, oneWord.w + 0.5);
checkRange('abs height', ab.h, 59.5, 60.5);

var bb = measure('<div id="t" style="float:left"><div style="max-width:min-content;padding:5px;box-sizing:border-box">aaa bbb cc</div></div>');
checkRange('border-box pad width', bb.w, oneWord.w + 9.5, oneWord.w + 10.5);
checkRange('border-box pad height', bb.h, 69.5, 70.5);

/* Negative/non-target case 1: min-width wins over max-width: min-content. */
var mw = measure('<div id="t" style="float:left"><div style="min-width:60px;max-width:min-content">aaa bbb cc</div></div>');
checkRange('min-width wins', mw.w, 59.5, 60.5);

/* Negative/non-target case 2: max-width: max-content stays full-line width. */
var mc = measure('<div id="t" style="float:left"><div style="width:500px;max-width:max-content">aaa bbb cc</div></div>');
checkRange('max-width max-content', mc.w, fullLine.w - 0.5, fullLine.w + 0.5);

/* Negative/non-target case 3: flex item and grid item stay at min-content. */
var fx = measure('<div id="t" style="float:left;display:flex"><div style="max-width:min-content">aaa bbb cc</div></div>');
checkRange('flex item width', fx.w, oneWord.w - 0.5, oneWord.w + 0.5);
var gr = measure('<div id="t" style="float:left;display:grid"><div style="max-width:min-content">aaa bbb cc</div></div>');
checkRange('grid item width', gr.w, oneWord.w - 0.5, oneWord.w + 0.5);

/* Negative/non-target case 4: single short word is unchanged. */
var sw = measure('<div id="t" style="float:left"><div style="max-width:min-content">aaa</div></div>');
checkRange('single word width', sw.w, oneWord.w - 0.5, oneWord.w + 0.5);
checkRange('single word height', sw.h, 19.5, 20.5);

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
