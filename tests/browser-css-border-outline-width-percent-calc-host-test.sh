#!/bin/sh
# Checks that border-*-width and outline-width reject calc() expressions
# containing percentages (including calc(infinity * 1%)), while still
# accepting pure-length calc() expressions.
# Last line: browser-css-border-outline-width-percent-calc-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-border-outline-width-percent-calc-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-border-outline-width-percent-calc}
name=browser-css-border-outline-width-percent-calc-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Border and outline width percentage calc rejection</title>
<style>
#blw { border-left-style: solid; border-left-width: 5px; border-left-width: calc(infinity * 1%); }
#btw { border-top-style: solid; border-top-width: 6px; border-top-width: calc(10% + 2px); }
#ow { outline-style: solid; outline-width: 7px; outline-width: calc(infinity * 1%); }
#ok { border-left-style: solid; border-left-width: calc(4px + 3px); outline-style: solid; outline-width: calc(2px * 4); }
</style>
<div id="blw"></div>
<div id="btw"></div>
<div id="ow"></div>
<div id="ok"></div>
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
function cs(id, prop) {
	return getComputedStyle(document.getElementById(id)).getPropertyValue(prop);
}

check('reject:blw-inf-pct', CSS.supports('border-left-width', 'calc(infinity * 1%)'), false);
check('reject:btw-inf-pct', CSS.supports('border-top-width', 'calc(infinity * 1%)'), false);
check('reject:brw-pct', CSS.supports('border-right-width', 'calc(10% + 1px)'), false);
check('reject:bbw-zero-pct', CSS.supports('border-bottom-width', 'calc(0 * 1%)'), false);
check('reject:ow-inf-pct', CSS.supports('outline-width', 'calc(infinity * 1%)'), false);
check('reject:ow-pct', CSS.supports('outline-width', 'calc(50%)'), false);
check('accept:blw-px-calc', CSS.supports('border-left-width', 'calc(4px + 3px)'), true);
check('accept:ow-px-calc', CSS.supports('outline-width', 'calc(2px * 4)'), true);
check('cs:blw-fallback', cs('blw', 'border-left-width'), '5px');
check('cs:btw-fallback', cs('btw', 'border-top-width'), '6px');
check('cs:ow-fallback', cs('ow', 'outline-width'), '7px');
check('cs:ok-blw', cs('ok', 'border-left-width'), '7px');
check('cs:ok-ow', cs('ok', 'outline-width'), '8px');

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
