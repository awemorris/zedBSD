#!/bin/sh
# Checks CSS Values 4 math constants (pi, e, infinity, -infinity, nan)
# inside @media / matchMedia calculations and anchor() calc() expressions.
# Last line: browser-css-media-anchor-calc-constants-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-media-anchor-calc-constants-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-media-anchor-calc-constants}
name=browser-css-media-anchor-calc-constants-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS math constants in media and anchor calc</title>
<style>
#pi-pass, #pi-fail, #e-pass, #inf-pass, #ninf-fail, #nan-fail, #bare-fail { width: 10px; }
@media (min-width: calc(pi * 100px)) { #pi-pass { width: 100px; } }
@media (min-width: calc(PI * 200px)) { #pi-fail { width: 100px; } }
@media (min-width: calc(e * 100px)) { #e-pass { width: 100px; } }
@media (max-width: calc(infinity * 1px)) { #inf-pass { width: 100px; } }
@media (max-width: calc(-infinity * 1px)) { #ninf-fail { width: 100px; } }
@media (min-width: calc(nan * 1px)) { #nan-fail { width: 100px; } }
@media (min-width: pi) { #bare-fail { width: 100px; } }

#wrap { position: relative; width: 300px; height: 200px; }
#anch { position: absolute; left: 20px; top: 10px; width: 40px; height: 30px; anchor-name: --a; }
#targ { position: absolute; position-anchor: --a; left: calc(anchor(right) + pi * 10px); }
</style>
<div id="pi-pass"></div>
<div id="pi-fail"></div>
<div id="e-pass"></div>
<div id="inf-pass"></div>
<div id="ninf-fail"></div>
<div id="nan-fail"></div>
<div id="bare-fail"></div>
<div id="wrap">
	<div id="anch"></div>
	<div id="targ"></div>
</div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + expected + ', got ' + got);
		failed = 1;
	}
}
function checkNear(label, got, expected) {
	if (typeof got === 'number' && Math.abs(got - expected) < 0.5) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ~' + expected + ', got ' + got);
		failed = 1;
	}
}
function w(id) {
	return getComputedStyle(document.getElementById(id)).width;
}

check('media:pi-pass', w('pi-pass'), '100px');
check('media:pi-fail', w('pi-fail'), '10px');
check('media:e-pass', w('e-pass'), '100px');
check('media:inf-pass', w('inf-pass'), '100px');
check('media:ninf-fail', w('ninf-fail'), '10px');
check('media:nan-fail', w('nan-fail'), '10px');
check('media:bare-fail', w('bare-fail'), '10px');
check('matchMedia:pi-true', matchMedia('(min-width: calc(pi * 100px))').matches, true);
check('matchMedia:pi-false', matchMedia('(min-width: calc(pi * 200px))').matches, false);
check('matchMedia:e-true', matchMedia('(min-width: calc(e * 100px))').matches, true);
check('matchMedia:inf-true', matchMedia('(max-width: calc(infinity * 1px))').matches, true);
check('matchMedia:nan-false', matchMedia('(min-width: calc(nan * 1px))').matches, false);
check('anchor:supports-pi', CSS.supports('left', 'calc(anchor(right) + pi * 10px)'), true);
checkNear('anchor:left-pi', parseFloat(getComputedStyle(document.getElementById('targ')).left), 60 + Math.PI * 10);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
