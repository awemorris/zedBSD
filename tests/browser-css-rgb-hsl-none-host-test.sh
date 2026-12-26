#!/bin/sh
# Checks CSS Color 4 missing-component keyword (none) in modern-syntax
# rgb(), rgba(), hsl(), and hsla() color functions, and rejection in
# legacy comma-separated syntax.
# Last line: browser-css-rgb-hsl-none-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-rgb-hsl-none-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-rgb-hsl-none}
name=browser-css-rgb-hsl-none-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS Color 4 none in rgb/hsl</title>
<style>
#rgb-r { color: rgb(none 0 0); }
#rgb-ga { color: rgb(255 none 0 / none); }
#rgba-b { color: rgba(10 20 none / 50%); }
#hsl-h { color: hsl(none 100% 50%); }
#hsl-sa { color: hsl(120deg none 50% / none); }
#hsla-l { color: hsla(240deg 100% none / 0.5); }
#legacy-rgb { color: rgb(1, 2, 3); color: rgb(none, 0, 0); }
#legacy-hsl { color: rgb(1, 2, 3); color: hsl(none, 100%, 50%); }
</style>
<div id="rgb-r"></div>
<div id="rgb-ga"></div>
<div id="rgba-b"></div>
<div id="hsl-h"></div>
<div id="hsl-sa"></div>
<div id="hsla-l"></div>
<div id="legacy-rgb"></div>
<div id="legacy-hsl"></div>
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
function cs(id) {
	return getComputedStyle(document.getElementById(id)).color;
}

check('supports:rgb-none', CSS.supports('color', 'rgb(none 0 0)'), true);
check('supports:rgb-none-alpha', CSS.supports('color', 'rgb(255 none 0 / none)'), true);
check('supports:rgba-none', CSS.supports('color', 'rgba(10 20 none / 50%)'), true);
check('supports:hsl-none', CSS.supports('color', 'hsl(none 100% 50%)'), true);
check('supports:hsl-none-alpha', CSS.supports('color', 'hsl(120deg none 50% / none)'), true);
check('supports:hsla-none', CSS.supports('color', 'hsla(240deg 100% none / 0.5)'), true);
check('reject:rgb-legacy-none', CSS.supports('color', 'rgb(none, 0, 0)'), false);
check('reject:rgb-legacy-alpha', CSS.supports('color', 'rgb(0, 0, 0, none)'), false);
check('reject:hsl-legacy-none', CSS.supports('color', 'hsl(none, 100%, 50%)'), false);
check('reject:rgb-none-no-slash', CSS.supports('color', 'rgb(255 0 0 none)'), false);

check('cs:rgb-r', cs('rgb-r'), 'rgb(0, 0, 0)');
check('cs:rgb-ga', cs('rgb-ga'), 'rgba(255, 0, 0, 0)');
check('cs:hsl-h', cs('hsl-h'), 'rgb(255, 0, 0)');
check('cs:hsl-sa', cs('hsl-sa'), 'rgba(128, 128, 128, 0)');
check('cs:legacy-rgb', cs('legacy-rgb'), 'rgb(1, 2, 3)');
check('cs:legacy-hsl', cs('legacy-hsl'), 'rgb(1, 2, 3)');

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
