#!/bin/sh
# Checks shorthand expansion, canonical serialization, !important mixing,
# @page-only descriptors, removal, and tamper resistance for CSSPageRule.style
# and CSSPositionTryRule.style.
# Last line: browser-page-try-shorthands-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-page-try-shorthands-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-page-try-shorthands.XXXXXX")}
name=browser-page-try-shorthands-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>page and position-try shorthands</title>
<style id="st">
@page { margin: 1in; }
@page :first { margin: 1px 2px; size: a4; }
@position-try --p { margin: 2px; inset: 0; }
@font-face { font-family: keepme; src: local("sans-serif"); }
</style>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}

var R = st.sheet.cssRules;

// 1. @page expands margin shorthand to 4 longhands and serializes canonically.
var ps = R[0].style;
check('page-initial',
	ps.length === 4 && [...ps].join() === 'margin-top,margin-right,margin-bottom,margin-left' &&
	ps.cssText === 'margin: 1in;' && ps.marginTop === '1in' && ps.margin === '1in' &&
	R[0].cssText === '@page { margin: 1in; }',
	[ps.length, [...ps].join(), ps.cssText, ps.marginTop, ps.margin, R[0].cssText].join('|'));

// 2. @page with @page-only descriptor (size).
var ps2 = R[1].style;
check('page-size',
	ps2.length === 5 && [...ps2].join() === 'margin-top,margin-right,margin-bottom,margin-left,size' &&
	ps2.cssText === 'margin: 1px 2px; size: a4;' && R[1].cssText === '@page :first { margin: 1px 2px; size: a4; }',
	[ps2.length, [...ps2].join(), ps2.cssText, R[1].cssText].join('|'));

// 3. @page dynamic setProperty, mixed !important, and removeProperty('margin').
ps.margin = '3px';
ps.marginLeft = '4px';
check('page-set-one-side', ps.length === 4 && ps.margin === '3px 3px 3px 4px' && ps.cssText === 'margin: 3px 3px 3px 4px;',
	ps.length + '|' + ps.margin + '|' + ps.cssText);
ps.setProperty('margin-left', '5px', 'important');
check('page-mixed-important', ps.margin === '' && ps.getPropertyPriority('margin-left') === 'important' &&
	ps.cssText.indexOf('margin-left: 5px !important;') >= 0,
	ps.margin + '|' + ps.cssText);
ps.removeProperty('margin');
check('page-remove-shorthand', ps.length === 0 && ps.cssText === '', ps.length + '|' + ps.cssText);

// 4. @position-try expands margin + inset to 8 longhands and serializes canonically.
var ts = R[2].style;
check('try-initial',
	ts.length === 8 && [...ts].join() === ',,,,,,,' &&
	ts.cssText === 'margin: 2px; inset: 0px;' && R[2].cssText === '@position-try --p { margin: 2px; inset: 0px; }',
	[ts.length, [...ts].join(), ts.cssText, R[2].cssText].join('|'));

// 5. @position-try dynamic mutation and removal.
ts.inset = '1px 2px';
ts.left = '9px';
check('try-set-side', ts.length === 8 && ts.left === '9px' && ts.inset === '1px 2px 1px 9px' &&
	ts.cssText === 'margin: 2px; inset: 1px 2px 1px 9px;',
	ts.length + '|' + ts.inset + '|' + ts.cssText);
ts.removeProperty('inset');
check('try-remove-shorthand', ts.length === 4 && ts.cssText === 'margin: 2px;', ts.length + '|' + ts.cssText);

ts.setProperty('margin-top', '3px', 'important');
check('try-important', ts.getPropertyPriority('margin-top') === 'important' && ts.marginTop === '3px', ts.cssText);
ts.setProperty('margin-top', '2px');
ts.color = 'red';
check('try-other-property', ts.color === 'red' && ts.background === undefined && ts.cssText === 'margin: 2px;' && ts.parentRule === R[2], ts.cssText);

// 6. Unchanged control: @font-face descriptor style still works.
check('font-face-control', R[3].style.fontFamily === 'keepme', R[3].style.fontFamily);

// 7. Tampered prototypes do not break @page or @position-try style operations.
var origMap = Array.prototype.map;
var origJoin = Array.prototype.join;
var origSlice = String.prototype.slice;
Array.prototype.map = function () { throw new Error('tampered map'); };
Array.prototype.join = function () { throw new Error('tampered join'); };
String.prototype.slice = function () { throw new Error('tampered slice'); };
ps.setProperty('margin', '8px');
ts.setProperty('inset', '4px');
var tamperOk = ps.length === 4 && ps.cssText === 'margin: 8px;' && ts.length === 8 && ts.cssText === 'margin: 2px; inset: 4px;';
Array.prototype.map = origMap;
Array.prototype.join = origJoin;
String.prototype.slice = origSlice;
check('tamper-safe', tamperOk, String(tamperOk));

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
