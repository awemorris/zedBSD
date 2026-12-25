#!/bin/sh
# Checks that HTMLElement.prototype.innerText and LargestContentfulPaint use
# the prelude's captured getComputedStyle (including animation.js's wrapper)
# rather than looking up a page-overwritten window.getComputedStyle.
# Last line: browser-computed-style-tamper-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-computed-style-tamper-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-computed-style-tamper}
name=browser-computed-style-tamper-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>getComputedStyle tamper</title>
<style>
#box { font-size: 24px; }
#hidden { display: none; }
#gen::before { content: "prefix"; font-size: 20px; }
</style>
<div id="box">hello <span id="hidden">secret</span>world</div>
<div id="gen"></div>
<script>
var failed = 0;
var tamperCalls = 0;
var origGetComputedStyle = window.getComputedStyle;
window.getComputedStyle = function () {
	tamperCalls++;
	throw new Error('tampered getComputedStyle');
};

function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}

// 1. innerText must not call page's overwritten window.getComputedStyle.
var box = document.getElementById('box');
var text = null;
var err = null;
try {
	text = box.innerText;
} catch (e) {
	err = String(e);
}
check('innerText-no-throw', err === null, 'threw ' + err);
check('innerText-value', text === 'hello world', 'got ' + JSON.stringify(text));
check('innerText-no-tamper-call', tamperCalls === 0, 'tamperCalls=' + tamperCalls);

// 2. LCP observer must still report entries without calling page's overwritten getComputedStyle.
var lcpCount = 0;
var po = new PerformanceObserver(function (list) {
	lcpCount += list.getEntries().length;
});
po.observe({ type: 'largest-contentful-paint', buffered: true });

// Trigger a DOM change so LCP scans after tamper.
var p = document.createElement('p');
p.style.fontSize = '36px';
p.textContent = 'Largest Contentful Paint Candidate Text';
document.body.appendChild(p);

setTimeout(function () {
	check('lcp-reported', lcpCount > 0, 'lcpCount=' + lcpCount);
	check('lcp-no-tamper-call', tamperCalls === 0, 'tamperCalls=' + tamperCalls);
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 250);
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
