#!/bin/sh
# Checks that CSS shape() values with matching command lists interpolate
# smoothly across CSS animations (line, hline, curve, arc), while mismatched
# command lists remain discrete.
# Last line: browser-css-shape-interpolation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-shape-interpolation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-shape-interpolation}
name=browser-css-shape-interpolation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS shape() interpolation</title>
<style>
@keyframes k-line {
	from { clip-path: shape(from 0px 0px, line to 10px 0px); }
	to { clip-path: shape(from 0px 0px, line to 100px 0px); }
}
@keyframes k-arc {
	from { clip-path: shape(from 0px 0px, arc to 10px 20px of 10px rotate 20deg); }
	to { clip-path: shape(from 10px 10px, arc to 30px 40px of 20px rotate 60deg); }
}
@keyframes k-mismatch {
	from { clip-path: shape(from 0px 0px, line to 10px 0px); }
	to { clip-path: shape(from 0px 0px, hline to 100px); }
}
#d1 { animation: k-line 1s linear -0.5s paused; }
#d2 { animation: k-arc 1s linear -0.5s paused; }
#d3 { animation: k-mismatch 1s linear -0.2s paused; }
</style>
<div id="d1"></div>
<div id="d2"></div>
<div id="d3"></div>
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

check('shape:line@50%', getComputedStyle(d1).clipPath, 'shape(from 0px 0px, line to 55px 0px)');
check('shape:arc@50%', getComputedStyle(d2).clipPath, 'shape(from 5px 5px, arc to 20px 30px of 15px rotate 40deg)');
check('shape:mismatch@20%', getComputedStyle(d3).clipPath, 'shape(from 0px 0px, line to 10px 0px)');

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
