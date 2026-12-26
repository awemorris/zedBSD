#!/bin/sh
# Checks legacy -webkit- logical property aliases, stroke-dasharray comma
# canonicalization, and page-break-* computed values (CSS Logical Properties 1;
# CSS Fragmentation 3 section 3.1; SVG 2).
# Last line: browser-webkit-logical-aliases-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webkit-logical-aliases-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-webkit-logical-aliases.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-webkit-logical-aliases-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>webkit logical aliases</title>
<body>
<div id="d" style="width:200px;height:100px"></div>
<div id="o"></div>
<script>
var d = document.getElementById('d');
var o = document.getElementById('o');
var failed = 0;

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

/* Target cases: legacy -webkit- logical aliases serialize to standard names. */
var pairs = [
	['-webkit-margin-start', '1px', 'margin-inline-start: 1px;'],
	['-webkit-margin-end', '2px', 'margin-inline-end: 2px;'],
	['-webkit-margin-before', '3px', 'margin-block-start: 3px;'],
	['-webkit-margin-after', '4px', 'margin-block-end: 4px;'],
	['-webkit-padding-start', '5px', 'padding-inline-start: 5px;'],
	['-webkit-padding-end', '6px', 'padding-inline-end: 6px;'],
	['-webkit-padding-before', '7px', 'padding-block-start: 7px;'],
	['-webkit-padding-after', '8px', 'padding-block-end: 8px;'],
	['-webkit-border-start', '1px solid red', 'border-inline-start: 1px solid red;'],
	['-webkit-border-end-width', '3px', 'border-inline-end-width: 3px;'],
	['-webkit-border-before-style', 'dotted', 'border-block-start-style: dotted;'],
	['-webkit-border-after-color', 'red', 'border-block-end-color: red;'],
	['-webkit-logical-width', '7px', 'inline-size: 7px;'],
	['-webkit-logical-height', '8px', 'block-size: 8px;'],
	['-webkit-min-logical-width', '9px', 'min-inline-size: 9px;'],
	['-webkit-min-logical-height', '10px', 'min-block-size: 10px;'],
	['-webkit-max-logical-width', '11px', 'max-inline-size: 11px;'],
	['-webkit-max-logical-height', '12px', 'max-block-size: 12px;']
];
for (var i = 0; i < pairs.length; i++) {
	d.style.cssText = '';
	d.style.setProperty(pairs[i][0], pairs[i][1]);
	check('alias ' + pairs[i][0], CSS.supports(pairs[i][0], pairs[i][1]) + ' | ' + d.style.cssText, 'true | ' + pairs[i][2]);
}

/* Script camelCase property access on CSSStyleDeclaration. */
check('camelCase names', [
	d.style.webkitMarginStart !== undefined,
	'webkitLogicalWidth' in d.style,
	'webkitBorderBefore' in d.style,
	'webkitMarginLeft' in d.style
].join(' '), 'true true true false');

/* stroke-dasharray comma canonicalization + round-trip re-parse. */
d.style.cssText = 'stroke-dasharray: 1 2';
check('stroke-dasharray 1 2', d.style.strokeDasharray + ' | ' + d.style.cssText, '1, 2 | stroke-dasharray: 1, 2;');
var rt = d.style.cssText;
d.style.cssText = '';
d.style.cssText = rt;
check('stroke-dasharray round-trip', d.style.cssText, 'stroke-dasharray: 1, 2;');

d.style.cssText = 'stroke-dasharray: 1,2 3px';
check('stroke-dasharray mixed', d.style.strokeDasharray, '1, 2, 3px');

/* page-break-* computed values map page -> always. */
d.style.cssText = 'page-break-before: always; page-break-after: always; page-break-inside: avoid';
var cs = getComputedStyle(d);
check('page-break computed', [cs.pageBreakBefore, cs.pageBreakAfter, cs.pageBreakInside].join(' '), 'always always avoid');

/* A break the old properties have no word for is empty, and the computed list does not name them. */
check('page-break words', ['page', 'left', 'column', 'recto', 'avoid-page', 'avoid'].map(function(v) {
	d.style.cssText = 'break-before: ' + v;
	return '[' + getComputedStyle(d).pageBreakBefore + ']';
}).join(''), '[always][left][][][][avoid]');
d.style.cssText = 'break-inside: avoid-page';
check('page-break-inside avoid-page', getComputedStyle(d).pageBreakInside, 'avoid');
check('computed list', Array.prototype.indexOf.call(getComputedStyle(d), 'page-break-before'), -1);

/* Negative/non-target case 1: non-existent -webkit-margin-left and -webkit-padding stay invalid. */
check('invalid -webkit-margin-left', CSS.supports('-webkit-margin-left', '1px'), false);
check('invalid -webkit-padding', CSS.supports('-webkit-padding', '1px'), false);

/* Negative/non-target case 2: invalid values for valid aliases are rejected. */
check('invalid value color', CSS.supports('-webkit-margin-start', 'red'), false);
check('invalid value negative width', CSS.supports('-webkit-logical-width', '-1px'), false);

/* Negative/non-target case 3: dir=rtl swaps physical left and right. */
var dirs = ['ltr', 'rtl'].map(function(x) {
	o.innerHTML = '<div dir="' + x + '"><div id="t" style="-webkit-margin-start:10px;-webkit-padding-end:20px"></div></div>';
	var c = getComputedStyle(document.getElementById('t'));
	return [c.marginLeft, c.marginRight, c.paddingLeft, c.paddingRight].join(' ');
}).join(' | ');
check('ltr/rtl swap', dirs, '10px 0px 0px 20px | 0px 10px 20px 0px');

/* Negative/non-target case 4: later declaration wins regardless of alias vs physical order. */
d.style.cssText = '-webkit-margin-start: 10px; margin-left: 5px';
var ord1 = getComputedStyle(d).marginLeft;
d.style.cssText = 'margin-left: 5px; -webkit-margin-start: 10px';
var ord2 = getComputedStyle(d).marginLeft;
check('cascade order', ord1 + ' ' + ord2, '5px 10px');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
