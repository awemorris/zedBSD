#!/bin/sh
# Checks that CSS zoom scales inherited font-size and related inherited
# pixel lengths when explicitly inherited or reset via inherit, unset,
# all: inherit, or all: unset.
# Last line: browser-css-zoom-font-size-inherit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-zoom-font-size-inherit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-zoom-font-size-inherit}
name=browser-css-zoom-font-size-inherit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS zoom with inherited font-size</title>
<style>
#parent { font-size: 10px; line-height: 20px; text-indent: 12px; letter-spacing: 2px; word-spacing: 4px; }
#plain { zoom: 2; }
#inherit { zoom: 2; font-size: inherit; line-height: inherit; text-indent: inherit; letter-spacing: inherit; word-spacing: inherit; }
#unset { zoom: 2; font-size: unset; line-height: unset; text-indent: unset; letter-spacing: unset; word-spacing: unset; }
#all-unset { all: unset; zoom: 2; }
#all-inherit { all: inherit; zoom: 2; }
#all-unset-after { zoom: 2; all: unset; }
#nested-outer { zoom: 2; }
#nested-inner { zoom: 0.5; font-size: inherit; }
</style>
<div id="parent">
	<div id="plain"></div>
	<div id="inherit"></div>
	<div id="unset"></div>
	<div id="all-unset"></div>
	<div id="all-inherit"></div>
	<div id="all-unset-after"></div>
	<div id="nested-outer"><div id="nested-inner"></div></div>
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
function cs(id, prop) {
	return getComputedStyle(document.getElementById(id)).getPropertyValue(prop);
}

check('plain:font-size', cs('plain', 'font-size'), '10px');
check('inherit:font-size', cs('inherit', 'font-size'), '10px');
check('inherit:line-height', cs('inherit', 'line-height'), '20px');
check('inherit:text-indent', cs('inherit', 'text-indent'), '12px');
check('inherit:letter-spacing', cs('inherit', 'letter-spacing'), '2px');
check('inherit:word-spacing', cs('inherit', 'word-spacing'), '4px');
check('unset:font-size', cs('unset', 'font-size'), '10px');
check('unset:line-height', cs('unset', 'line-height'), '20px');
check('unset:text-indent', cs('unset', 'text-indent'), '12px');
check('unset:letter-spacing', cs('unset', 'letter-spacing'), '2px');
check('unset:word-spacing', cs('unset', 'word-spacing'), '4px');
check('all-unset:font-size', cs('all-unset', 'font-size'), '10px');
check('all-inherit:font-size', cs('all-inherit', 'font-size'), '10px');
check('all-unset-after:font-size', cs('all-unset-after', 'font-size'), '10px');
check('nested:font-size', cs('nested-inner', 'font-size'), '10px');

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
