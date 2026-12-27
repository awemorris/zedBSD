#!/bin/sh
# Checks that font-family rejects extra unquoted identifiers following a
# generic family keyword (such as "serif normal") and mixed quoted/unquoted
# tokens, while accepting multi-word non-generic family names and comma lists.
# Last line: browser-css-font-family-generic-extra-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-font-family-generic-extra-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-font-family-generic-extra}
name=browser-css-font-family-generic-extra-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS font-family generic keyword validation</title>
<style>
#a { font-family: Arial; font-family: serif normal; }
#b { font-family: Arial; font-family: sans-serif foo; }
#c { font-family: Arial; font-family: "serif" normal; }
#d { font-family: Arial; font-family: foo serif; }
#e { font-family: Arial, serif; }
</style>
<div id="a"></div>
<div id="b"></div>
<div id="c"></div>
<div id="d"></div>
<div id="e"></div>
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
function ff(id) {
	return getComputedStyle(document.getElementById(id)).fontFamily;
}

check('reject:serif-normal', CSS.supports('font-family', 'serif normal'), false);
check('reject:sans-serif-foo', CSS.supports('font-family', 'sans-serif foo'), false);
check('reject:monospace-bar', CSS.supports('font-family', 'monospace bar'), false);
check('reject:system-ui-extra', CSS.supports('font-family', 'system-ui extra'), false);
check('reject:quoted-plus-ident', CSS.supports('font-family', '"serif" normal'), false);
check('reject:trailing-comma', CSS.supports('font-family', 'serif,'), false);
check('reject:leading-comma', CSS.supports('font-family', ', serif'), false);
check('accept:foo-serif', CSS.supports('font-family', 'foo serif'), true);
check('accept:comma-list', CSS.supports('font-family', 'Arial, serif'), true);
check('accept:quoted-serif-normal', CSS.supports('font-family', '"serif normal"'), true);

check('cs:a-fallback', ff('a'), 'Arial');
check('cs:b-fallback', ff('b'), 'Arial');
check('cs:c-fallback', ff('c'), 'Arial');
check('cs:d-valid', ff('d'), '"foo serif"');
check('cs:e-valid', ff('e'), 'Arial, serif');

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
