#!/bin/sh
# Checks that CSS shape() arc rotate accepts calc() angle expressions
# while rejecting non-angle calc() expressions.
# Last line: browser-css-shape-arc-rotate-calc-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-shape-arc-rotate-calc-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-shape-arc-rotate-calc}
name=browser-css-shape-arc-rotate-calc-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS shape() arc rotate calc()</title>
<div id="d1" style="clip-path: shape(from 0px 0px, arc to 10px 10px of 5px rotate calc(10deg + 20deg))"></div>
<div id="d2" style="clip-path: shape(from 0px 0px, arc to 10px 10px of 5px rotate calc(0.25turn))"></div>
<div id="d3" style="clip-path: shape(from 0px 0px, arc to 10px 10px of 5px rotate calc(10px + 20px))"></div>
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

check('accept:deg-calc', getComputedStyle(d1).clipPath, 'shape(from 0px 0px, arc to 10px 10px of 5px rotate 30deg)');
check('accept:turn-calc', getComputedStyle(d2).clipPath, 'shape(from 0px 0px, arc to 10px 10px of 5px rotate 90deg)');
check('reject:px-calc', getComputedStyle(d3).clipPath, 'none');
check('supports:deg-calc', CSS.supports('clip-path', 'shape(from 0px 0px, arc to 10px 10px of 5px rotate calc(10deg + 20deg))'), true);
check('supports:px-calc', CSS.supports('clip-path', 'shape(from 0px 0px, arc to 10px 10px of 5px rotate calc(10px + 20px))'), false);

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
