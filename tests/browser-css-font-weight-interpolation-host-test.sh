#!/bin/sh
# Checks that font-weight interpolates as a real number in [1, 1000] during
# CSS animations and transitions without truncating to integers.
# Last line: browser-css-font-weight-interpolation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-font-weight-interpolation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-font-weight-interpolation}
name=browser-css-font-weight-interpolation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS font-weight fractional interpolation</title>
<style>
@keyframes fw { from { font-weight: 400; } to { font-weight: 433; } }
#a1 { animation: fw 1s linear -0.5s paused; }
#a2 { animation: fw 1s linear -0.25s paused; }
#tr { font-weight: 400; transition: font-weight 1s linear -0.5s; }
</style>
<div id="a1">hello</div>
<div id="a2">hello</div>
<div id="tr">hello</div>
<script>
var failed = 0;
function checkNear(label, got, expected) {
	var v = parseFloat(got);
	if (!isNaN(v) && Math.abs(v - expected) < 0.05) {
		console.log('PASS ' + label + ' (' + got + ')');
	} else {
		console.log('FAIL ' + label + ': expected ~' + expected + ', got ' + got);
		failed = 1;
	}
}

checkNear('anim:50pct', getComputedStyle(document.getElementById('a1')).fontWeight, 416.5);
checkNear('anim:25pct', getComputedStyle(document.getElementById('a2')).fontWeight, 408.25);

var tr = document.getElementById('tr');
getComputedStyle(tr).fontWeight;
tr.style.fontWeight = '433';
checkNear('trans:50pct', getComputedStyle(tr).fontWeight, 416.5);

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
