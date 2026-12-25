#!/bin/sh
# Checks HTML presentational hints for table cellpadding, table border=0,
# font size and face, and ol/ul/li type (HTML Standard sections 15.3.4,
# 15.3.6, 15.3.9).
# Last line: browser-presentational-hints-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-presentational-hints-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-presentational-hints}
name=browser-presentational-hints-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>presentational hints</title>
<body>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}
function add(html) {
	var d = document.createElement('div');
	d.innerHTML = html;
	document.body.append(d);
	return d;
}

add('<table id=t0 cellpadding=0 border=1><tr><td id=c0>a</table>' +
    '<table id=t7 cellpadding=7 cellspacing=3><tr><td id=c7>a<th id=h7>b</table>' +
    '<table id=tb border=5><tr><td id=cb>a</table>' +
    '<table id=tz border=0><tr><td id=cz>a</table>' +
    '<table id=te border><tr><td id=ce>a</table>' +
    '<table cellpadding=9><tr><td><table><tr><td id=cn>a</table></table>' +
    '<table cellpadding=9><tr><td id=cs style="padding:2px">a</table>' +
    '<table cellpadding=x><tr><td id=cx>a</table>' +
    '<table cellpadding="10%"><tr><td id=cp>a</table>');

var cellCases = [
	['c0', '0px 0px 1px inset'],
	['c7', '7px 7px 0px none'],
	['h7', '7px 7px 0px none'],
	['cb', '1px 1px 1px inset'],
	['cz', '1px 1px 0px none'],
	['ce', '1px 1px 1px inset'],
	['cn', '1px 1px 0px none'],
	['cs', '2px 2px 0px none'],
	['cx', '0px 0px 0px none'],
	['cp', '10px 10px 0px none']
];
for (var i = 0; i < cellCases.length; i++) {
	var s = getComputedStyle(document.getElementById(cellCases[i][0]));
	check('cell-' + cellCases[i][0], s.paddingTop + ' ' + s.paddingLeft + ' ' + s.borderTopWidth + ' ' + s.borderTopStyle, cellCases[i][1]);
}

/* A change of cellpadding after the first style reaches the table's own cells alone. */
var pt = add('<table cellpadding=7><tr><td>a<table><tr><td>b</table></table>').firstChild;
function pads() {
	return [].map.call(pt.querySelectorAll('td'), function (c) { return getComputedStyle(c).paddingLeft; }).join(' ');
}
check('cellpadding-first', pads(), '7px 1px');
var padCases = [['12', '12px 1px'], [' 4 ', '4px 1px'], ['+5', '5px 1px'], ['1.5', '1px 1px'], ['-3', '0px 1px'], ['', '1px 1px']];
for (var i = 0; i < padCases.length; i++) {
	pt.setAttribute('cellpadding', padCases[i][0]);
	check('cellpadding-set-' + padCases[i][0], pads(), padCases[i][1]);
}
pt.setAttribute('cellpadding', '9');
pads();
pt.removeAttribute('cellpadding');
check('cellpadding-removed', pads(), '1px 1px');

var tableCases = [
	['t0', '1px outset 2px separate'],
	['t7', '0px none 3px separate'],
	['tb', '5px outset 2px separate'],
	['tz', '0px none 2px separate'],
	['te', '1px outset 2px separate']
];
for (var i = 0; i < tableCases.length; i++) {
	var s = getComputedStyle(document.getElementById(tableCases[i][0]));
	check('table-' + tableCases[i][0], s.borderTopWidth + ' ' + s.borderTopStyle + ' ' + s.borderSpacing + ' ' + s.borderCollapse, tableCases[i][1]);
}

var fontCases = [
	['1', '10px'], ['2', '13px'], ['3', '16px'], ['4', '18px'],
	['5', '24px'], ['6', '32px'], ['7', '48px'], ['9', '48px'],
	['0', '10px'], ['+1', '18px'], ['+2', '24px'], ['-1', '13px'],
	['-9', '10px'], ['+9', '48px'], ['x', '16px'], ['5px', '24px'],
	[' 4', '18px']
];
for (var i = 0; i < fontCases.length; i++) {
	var f = add('<font size="' + fontCases[i][0] + '">a</font>').firstChild;
	check('font-size-' + fontCases[i][0], getComputedStyle(f).fontSize, fontCases[i][1]);
}

var ff = add('<font face="Foo, monospace" color=red>a</font>').firstChild;
check('font-face', getComputedStyle(ff).fontFamily + ' | ' + getComputedStyle(ff).color, 'Foo, monospace | rgb(255, 0, 0)');

var listCases = [
	['1', 'decimal', 'decimal'],
	['disc', 'decimal', 'disc'],
	['x', 'decimal', 'decimal']
];
for (var i = 0; i < listCases.length; i++) {
	var o = add('<ol type="' + listCases[i][0] + '"><li>a</ol>').firstChild;
	var l = add('<ol><li type="' + listCases[i][0] + '">a</ol>').querySelector('li');
	check('ol-type-' + listCases[i][0], getComputedStyle(o).listStyleType, listCases[i][1]);
	check('li-type-' + listCases[i][0], getComputedStyle(l).listStyleType, listCases[i][2]);
}

var ulCases = [
	['disc', 'disc'], ['circle', 'circle'], ['square', 'square'],
	['none', 'none'], ['DISC', 'disc']
];
for (var i = 0; i < ulCases.length; i++) {
	var u = add('<ul type="' + ulCases[i][0] + '"><li>a</ul>').firstChild;
	check('ul-type-' + ulCases[i][0], getComputedStyle(u).listStyleType, ulCases[i][1]);
}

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
