#!/bin/sh
# Checks that animation shorthand rejects unknown functions (such as foo(1))
# and that animation-name and animation shorthand accept quoted string names.
# Last line: browser-css-animation-name-string-unknown-fn-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-animation-name-string-unknown-fn-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-animation-name-string-unknown-fn}
name=browser-css-animation-name-string-unknown-fn-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS animation string name and unknown function rejection</title>
<div id="d1" style="animation: a 1s foo(1)"></div>
<div id="d2" style='animation-name: "a"'></div>
<div id="d3" style='animation: "slide" 2s linear'></div>
<div id="d4" style="animation: a 1s cubic-bezier(0.2, 0.4, 0.6, 0.8)"></div>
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

check('reject:unknown-fn', d1.style.animation, '');
check('reject:supports-unknown-fn', CSS.supports('animation', 'a 1s foo(1)'), false);
check('accept:string-name', d2.style.animationName !== '', true);
check('accept:supports-string-name', CSS.supports('animation-name', '"a"'), true);
check('accept:shorthand-string', d3.style.animation !== '', true);
check('accept:supports-shorthand-string', CSS.supports('animation', '"slide" 2s linear'), true);
check('accept:cubic-bezier', d4.style.animation !== '', true);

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
