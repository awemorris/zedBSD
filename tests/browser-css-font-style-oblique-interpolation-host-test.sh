#!/bin/sh
# Checks that font-style oblique angles interpolate linearly in [-90deg, 90deg]
# during CSS animations, with bare oblique treated as 14deg and 0deg resolving
# to normal, while oblique-to-italic remains discrete.
# Last line: browser-css-font-style-oblique-interpolation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-font-style-oblique-interpolation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-font-style-oblique-interpolation}
name=browser-css-font-style-oblique-interpolation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS font-style oblique angle interpolation</title>
<style>
@keyframes k1 { from { font-style: oblique 30deg; } to { font-style: oblique 60deg; } }
@keyframes k2 { from { font-style: oblique; } to { font-style: oblique 34deg; } }
@keyframes k3 { from { font-style: oblique -20deg; } to { font-style: oblique 20deg; } }
@keyframes k4 { from { font-style: italic; } to { font-style: oblique 40deg; } }
#a1 { animation: k1 1s linear -0.2s paused; }
#a2 { animation: k2 1s linear -0.5s paused; }
#a3 { animation: k3 1s linear -0.5s paused; }
#a4 { animation: k4 1s linear -0.2s paused; }
</style>
<div id="a1">hello</div>
<div id="a2">hello</div>
<div id="a3">hello</div>
<div id="a4">hello</div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}

check('oblique:30-60@20%', getComputedStyle(document.getElementById('a1')).fontStyle, 'oblique 36deg');
check('oblique:bare-34@50%', getComputedStyle(document.getElementById('a2')).fontStyle, 'oblique 24deg');
check('oblique:-20-20@50%', getComputedStyle(document.getElementById('a3')).fontStyle, 'normal');
check('discrete:italic-oblique@20%', getComputedStyle(document.getElementById('a4')).fontStyle, 'italic');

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
