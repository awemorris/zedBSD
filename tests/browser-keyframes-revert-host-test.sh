#!/bin/sh
# Checks that revert and revert-layer inside @keyframes roll back to the
# user-agent origin (revert) or the underlying author/UA cascaded value
# (revert-layer), including interpolation when only one endpoint reverts,
# while unset remains unchanged (CSS Cascading 5 sections 7.3.1 & 7.3.2).
# Last line: browser-keyframes-revert-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-keyframes-revert-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-keyframes-revert}
name=browser-keyframes-revert-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>keyframes revert and revert-layer</title>
<style>
p#k1 { animation: r1 5s paused both; margin-top: 3px; }
@keyframes r1 { from, to { margin-top: revert; } }

div#k2 { animation: r2 5s paused both; font-size: 30px; }
@keyframes r2 { from, to { font-size: revert; } }

b#k3 { animation: r3 5s paused both; font-weight: 100; }
@keyframes r3 { from, to { font-weight: revert; } }

p#k4 { animation: r4 5s paused both; margin-top: 3px; }
@keyframes r4 { from, to { margin-top: revert-layer; } }

p#k5 { animation: r5 5s paused both; margin-top: 3px; }
@keyframes r5 { from, to { margin-top: unset; } }

p#k6 { animation: r6 10s -5s linear paused both; margin-top: 3px; }
@keyframes r6 { from { margin-top: revert; } to { margin-top: 26px; } }

p#k7 { animation: r7 10s -5s linear paused both; margin-top: 6px; }
@keyframes r7 { from { margin-top: 26px; } to { margin-top: revert-layer; } }

div#k8 { animation: r8 10s -5s linear paused both; opacity: 0.2; }
@keyframes r8 { from { opacity: 0.4; } to { opacity: revert; } }
</style>
<body>
<p id=k1>a</p>
<div id=k2>b</div>
<b id=k3>c</b>
<p id=k4>d</p>
<p id=k5>e</p>
<p id=k6>f</p>
<p id=k7>g</p>
<div id=k8>h</div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ' want ' + want);
		failed = 1;
	}
}
var c = getComputedStyle;
check('p-margin-revert', c(k1).marginTop, '16px');
check('div-font-size-revert', c(k2).fontSize, '16px');
check('b-font-weight-revert', c(k3).fontWeight, '700');
check('p-margin-revert-layer', c(k4).marginTop, '3px');
check('p-margin-unset', c(k5).marginTop, '0px');
check('midpoint-from-revert', c(k6).marginTop, '21px');
check('midpoint-to-revert-layer', c(k7).marginTop, '16px');
check('midpoint-opacity-revert', String(Math.round(parseFloat(c(k8).opacity) * 100) / 100), '0.7');
console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
