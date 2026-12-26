#!/bin/sh
# Checks that CSS custom property values preserve middle comments across
# style.cssText, getPropertyValue, and getComputedStyle, while trimming
# leading/trailing whitespace and comments and preserving comments through var().
# Last line: browser-css-custom-prop-comments-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-custom-prop-comments-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-css-custom-prop-comments-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-css-custom-prop-comments.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Custom property middle comments</title>
<style>
#c {
	--v:a/**/b;
	--w:a /*x*/ b;
	--x:/**/a/**/;
	--y: /*lead*/ a /*mid*/ b /*trail*/ ;
	--ref: var(--w);
	--mix: a /*m*/ var(--d);
	--d: z;
}
</style>
<body>
<div id="c">c</div>
<div id="d">d</div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}

var cs = getComputedStyle(c);
var rule = document.styleSheets[0].cssRules[0];

/* Middle comment preserved in stylesheet rule, getPropertyValue, and getComputedStyle. */
check('comp-w', cs.getPropertyValue('--w'), 'a /*x*/ b');
check('rule-w', rule.style.getPropertyValue('--w'), 'a /*x*/ b');
check('comp-v', cs.getPropertyValue('--v'), 'a/**/b');
check('rule-v', rule.style.getPropertyValue('--v'), 'a/**/b');

/* Negative guard 1: leading and trailing comments are stripped. */
check('neg1-comp-x', cs.getPropertyValue('--x'), 'a');
check('neg1-rule-x', rule.style.getPropertyValue('--x'), 'a');

/* Negative guard 2: leading/trailing whitespace and comments stripped, middle kept. */
check('neg2-comp-y', cs.getPropertyValue('--y'), 'a /*mid*/ b');
check('neg2-rule-y', rule.style.getPropertyValue('--y'), 'a /*mid*/ b');

/* Negative guard 3: var() substitution preserves middle comments. */
check('neg3-comp-ref', cs.getPropertyValue('--ref'), 'a /*x*/ b');
check('neg3-comp-mix', cs.getPropertyValue('--mix'), 'a /*m*/ z');

/* Inline style: style.cssText, getPropertyValue, and getComputedStyle all match. */
d.style.cssText = '--w:a /*x*/ b; --x:/**/a/**/';
check('inline-cssText', d.style.cssText, '--w: a /*x*/ b; --x: a;');
check('inline-getProp-w', d.style.getPropertyValue('--w'), 'a /*x*/ b');
check('inline-comp-w', getComputedStyle(d).getPropertyValue('--w'), 'a /*x*/ b');
check('inline-comp-x', getComputedStyle(d).getPropertyValue('--x'), 'a');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
